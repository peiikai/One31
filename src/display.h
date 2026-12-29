// The native half of W31DISP.DRV: a screen of any size in 256 or 16.7 million colours and everything GDI asks a display driver to draw.
// Included by host.cpp. Colours in GDI's calls are "physical": the palette index in the low byte, and for
// monochrome bitmaps bit 8 (white). With millions of colours ("deep") they are 0xRRGGBB, as the pixels in memory.
// While drawing a pixel is a u32: palette index, 0xRRGGBB, or for mono 0 and 0xffffff.
#pragma once

struct NeedSel {
    u16 sel;
}; // the 16-bit side must load this selector first, then call again

struct Display {
    int w = 1024, h = 768;
    bool on = false, deep = false;
    std::vector<u32> px;
    u8 pal[256][4] = {};
    std::atomic<u64> version{0};
    int cx = 0, cy = 0, hx = 0, hy = 0;
    bool curOn = false;
    u8 cAnd[32][32] = {}, cXor[32][32] = {};
    bool tr = false;
    u8 fwd[256], inv[256]; // logical <-> physical while a program's palette is not the system's
    std::map<u32, std::array<u8, 64>> dithers;
    std::atomic<int> d0{0}, d1{0}; // rows changed since the window last looked; written after the pixels

    void dirty(int a, int b) {
        if (a < d0.load()) d0.store(a);
        if (b > d1.load()) d1.store(b);
    }
};

static Display ds;
static const u8 Static20[20][3] = {{0, 0, 0}, {128, 0, 0}, {0, 128, 0}, {128, 128, 0}, {0, 0, 128},
    {128, 0, 128}, {0, 128, 128}, {192, 192, 192}, {192, 220, 192}, {164, 200, 240}, {255, 251, 240},
    {160, 160, 164}, {128, 128, 128}, {255, 0, 0}, {0, 255, 0}, {255, 255, 0}, {0, 0, 255}, {255, 0, 255},
    {0, 255, 255}, {255, 255, 255}};
typedef u32 Px;
constexpr Px White = 0xffffff;

static u8 statIdx(int i) {
    return i < 10 ? i : i + 236;
}

static void displaySize(int w, int h) {
    ds.w = w;
    ds.h = h;
    ds.px.assign(w * h, 0);
    for (int i = 0; i < 256; i++) ds.fwd[i] = ds.inv[i] = i;
    for (int i = 0; i < 20; i++) memcpy(ds.pal[statIdx(i)], Static20[i], 3);
}

// ---- guest pointers
static u32 selLin(u16 sel) {
    u32 lo, hi;
    if (!c.desc(sel, lo, hi)) throw NeedSel{sel};
    if (!(hi & 0x8000)) throw NeedSel{sel};
    return baseOf(sel);
}

static u32 far(u32 a) {
    u16 s = g16(a + 2);
    return s & ~3 ? selLin(s) + g16(a) : 0;
} // the far pointer stored at a, 0 for NULL

static s16 gs(u32 a) {
    return (s16)g16(a);
}

struct Rc {
    int l, t, r, b;

    bool cut(const Rc &o) {
        l = std::max(l, o.l);
        t = std::max(t, o.t);
        r = std::min(r, o.r);
        b = std::min(b, o.b);
        return l < r && t < b;
    }
};

static Rc rect(u32 a) {
    return {gs(a), gs(a + 2), gs(a + 4), gs(a + 6)};
}

// ---- surfaces: the screen, or a bitmap in the guest's memory (huge ones span several selectors)
struct Surf {
    bool scr = false, mono = false, ok = false;
    int w = 0, h = 0, wb = 0;
    u32 off = 0;
    int per = 0;
    std::vector<u32> seg;

    explicit Surf(u32 a) {
        if (!a) return;
        w = g16(a + 2);
        h = g16(a + 4);
        wb = g16(a + 6);
        int pl = c.mem[a + 8], bp = c.mem[a + 9];
        ok = pl == 1 && (bp == 1 || bp == (ds.deep ? 24 : 8));
        if (g16(a)) {
            scr = true;
            w = ds.w;
            h = ds.h;
            return;
        }
        mono = bp == 1;
        u16 inc = g16(a + 22), sel = g16(a + 12);
        per = inc ? g16(a + 24) : 0;
        off = g16(a + 10);
        if (!(sel & ~3)) {
            ok = false;
            return;
        }
        for (int y = 0; y < std::max(h, 1); y += per ? per : h) {
            u32 lo, hi;
            bool gone = y && (!c.desc(sel, lo, hi) || !(hi & 0x1000));
            seg.push_back(gone ? Gone | sel : selLin(sel));
            sel += inc;
            if (!h) break;
        }
    } // WinG passes the later pieces of a bitmap with the whole height: pieces past the end matter only when used

    static constexpr u32 Gone = 0xffff0000;

    u8 *row(int y) const {
        u32 b = per ? seg[y / per] : seg[0];
        if (b >= Gone) throw NeedSel{(u16)b};
        return c.lin(b + off + (per ? y % per : y) * wb, wb);
    }

    Rc rc() const { return {0, 0, w, h}; }

    void get(int x, int y, int n, Px *o) const {
        if (scr) {
            memcpy(o, &ds.px[y * w + x], n * 4);
            return;
        }
        u8 *p = row(y);
        if (mono)
            for (int i = 0; i < n; i++, x++) o[i] = p[x >> 3] >> (7 - (x & 7)) & 1 ? White : 0;
        else if (ds.deep)
            for (p += x * 3; n--; p += 3) *o++ = p[0] | p[1] << 8 | p[2] << 16;
        else
            for (int i = 0; i < n; i++) o[i] = p[x + i];
    }

    void put(int x, int y, int n, const Px *v) const {
        if (scr) {
            Px *q = &ds.px[y * w + x], m = ds.deep ? White : 255;
            for (int i = 0; i < n; i++) q[i] = v[i] & m;
            ds.dirty(y, y + 1);
            return;
        }
        u8 *p = row(y);
        if (mono)
            for (int i = 0; i < n; i++, x++) {
                u8 m = 0x80 >> (x & 7);
                if (v[i] & 1)
                    p[x >> 3] |= m;
                else
                    p[x >> 3] &= ~m;
            }
        else if (ds.deep)
            for (p += x * 3; n--; p += 3, v++) p[0] = *v, p[1] = *v >> 8, p[2] = *v >> 16;
        else
            for (int i = 0; i < n; i++) p[x + i] = v[i];
    }
};

static bool white(int r, int g, int b) {
    return r * 30 + g * 59 + b * 11 >= 12800;
}

static Px swap(u32 v) {
    return (v & 255) << 16 | (v & 0xff00) | (v >> 16 & 255);
} // COLORREF and 0xRRGGBB

static bool whitePx(Px v) {
    if (ds.deep) return white(v >> 16 & 255, v >> 8 & 255, v & 255);
    u8 *p = ds.pal[v & 255];
    return white(p[0], p[1], p[2]);
}

static Px col(const Surf &d, u32 v) { // a physical colour as a pixel of d
    if (ds.deep) return !d.mono ? v & White : whitePx(v) ? White : 0;
    if (!d.mono) return d.scr && ds.tr ? ds.fwd[v & 255] : v & 255;
    if (v >> 8 & 1) return White;
    if (v >> 9 & 1) return 0;
    u8 *p = ds.pal[v & 255];
    return white(p[0], p[1], p[2]) ? White : 0;
}

static u32 nearest(u32 rgb) {
    int b = 0, bd = 1 << 30;
    for (int i = 0; i < 20; i++) {
        int r = (int)(rgb & 255) - Static20[i][0], g = (int)(rgb >> 8 & 255) - Static20[i][1],
            l = (int)(rgb >> 16 & 255) - Static20[i][2], d = r * r + g * g + l * l;
        if (d < bd) bd = d, b = i;
    }
    return 0xff000000 | statIdx(b) | (white(rgb & 255, rgb >> 8 & 255, rgb >> 16 & 255) ? 0x100 : 0x200);
}

static bool isIndex(u32 rgb) {
    return (rgb >> 24 & 0xee) != 0;
}

static u32 phys(u32 rgb) {
    if (ds.deep) {
        if (rgb >> 24 == 1) {
            u8 *p = ds.pal[rgb & 255];
            return p[0] << 16 | p[1] << 8 | p[2];
        }
        return swap(rgb);
    }
    return isIndex(rgb) ? 0xff000000 | (rgb & 255) : nearest(rgb);
}

// ---- raster operations
static Px rop3(u8 rop, Px p, Px s, Px d) {
    Px o = 0;
    for (int i = 0; i < 8; i++)
        if (rop >> i & 1) o |= (i & 4 ? p : ~p) & (i & 2 ? s : ~s) & (i & 1 ? d : ~d);
    return o;
}

static Px rop2(int r, Px p, Px d) {
    switch (r) {
    case 1: return 0;
    case 2: return ~(d | p);
    case 3: return d & ~p;
    case 4: return ~p;
    case 5: return p & ~d;
    case 6: return ~d;
    case 7: return d ^ p;
    case 8: return ~(d & p);
    case 9: return d & p;
    case 10: return ~(d ^ p);
    case 11: return d;
    case 12: return d | ~p;
    case 14: return p | ~d;
    case 15: return p | d;
    case 16: return White;
    }
    return p;
}

// ---- brushes. Realized form: 0 style (0 solid, 1 hollow, 2 hatched, 3 colour pattern, 4 mono pattern), 4 colours 8x8, 260 mono 8x8 bits, 268 hatch bits
constexpr int BrushSize = 276, PenSize = 8;
static const u8 Bayer[64] = {0, 32, 8, 40, 2, 34, 10, 42, 48, 16, 56, 24, 50, 18, 58, 26, 12, 44, 4, 36, 14,
    46, 6, 38, 60, 28, 52, 20, 62, 30, 54, 22, 3, 35, 11, 43, 1, 33, 9, 41, 51, 19, 59, 27, 49, 17, 57, 25,
    15, 47, 7, 39, 13, 45, 5, 37, 63, 31, 55, 23, 61, 29, 53, 21};

static const std::array<u8, 64> &dither(u32 rgb) { // the 20 fixed colours mixed in an 8x8 pattern
    rgb &= 0xffffff;
    auto f = ds.dithers.find(rgb);
    if (f != ds.dithers.end()) return f->second;
    if (ds.dithers.size() > 4096) ds.dithers.clear();
    std::array<u8, 64> o;
    int t[3] = {(int)(rgb & 255), (int)(rgb >> 8 & 255), (int)(rgb >> 16 & 255)};
    for (int i = 0; i < 20; i++)
        if (Static20[i][0] == t[0] && Static20[i][1] == t[1] && Static20[i][2] == t[2]) {
            o.fill(statIdx(i));
            return ds.dithers[rgb] = o;
        }
    int pick[64], e[3] = {};
    for (int k = 0; k < 64; k++) {
        int b = 0, bd = 1 << 30;
        for (int i = 0; i < 20; i++) {
            int d = 0;
            for (int j = 0; j < 3; j++) {
                int q = t[j] + e[j] - Static20[i][j];
                d += q * q;
            }
            if (d < bd) bd = d, b = i;
        }
        pick[k] = b;
        for (int j = 0; j < 3; j++) e[j] = std::clamp(e[j] + t[j] - Static20[b][j], -255, 255);
    }
    auto lum = [](int i) {
        return Static20[i][0] * 30 + Static20[i][1] * 59 + Static20[i][2] * 11;
    };
    std::stable_sort(pick, pick + 64, [&](int a, int b) { return lum(a) < lum(b); });
    for (int i = 0; i < 64; i++) o[i] = statIdx(pick[Bayer[i]]);
    return ds.dithers[rgb] = o;
}

static void realizeBrush(u32 in, u32 out, int ox, int oy) {
    int st = g16(in);
    Px cp[64] = {};
    u8 mp[8] = {}, hp[8] = {};
    int style = st > 3 ? 0 : st;
    auto fill = [&](u32 rgb) {
        if (ds.deep) {
            Px v = phys(rgb);
            std::fill(cp, cp + 64, v);
            rgb = swap(v);
        } else if (isIndex(rgb)) {
            std::fill(cp, cp + 64, rgb & 255);
            u8 *p = ds.pal[rgb & 255];
            memset(mp, white(p[0], p[1], p[2]) ? 255 : 0, 8);
            return;
        } else {
            auto &t = dither(rgb);
            std::copy(t.begin(), t.end(), cp);
        }
        int l = ((rgb & 255) * 30 + (rgb >> 8 & 255) * 59 + (rgb >> 16 & 255) * 11) / 100;
        for (int i = 0; i < 64; i++)
            if (l * 64 / 255 > Bayer[i]) mp[i / 8] |= 0x80 >> (i & 7);
    };
    static const u8 H[6][8] = {{0, 0, 0, 0, 255, 0, 0, 0}, {8, 8, 8, 8, 8, 8, 8, 8},
        {0x80, 0x40, 0x20, 0x10, 8, 4, 2, 1}, {1, 2, 4, 8, 0x10, 0x20, 0x40, 0x80},
        {8, 8, 8, 8, 255, 8, 8, 8}, {0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81}};
    if (style == 2 && g16(in + 6) > 5) style = 0;
    if (style == 0)
        fill(g32(in + 2));
    else if (style == 2) {
        memcpy(hp, H[g16(in + 6)], 8);
        u32 f = phys(g32(in + 2)), b = phys(g32(in + 8));
        Surf m(0);
        m.mono = true;
        Px fm = col(m, f), bm = col(m, b);
        for (int i = 0; i < 64; i++) {
            bool on = hp[i / 8] >> (7 - (i & 7)) & 1;
            cp[i] = (on ? f : b) & (ds.deep ? White : 255);
            if ((on ? fm : bm) & 1) mp[i / 8] |= 0x80 >> (i & 7);
        }
    } else if (style == 3) {
        Surf b(far(in + 2));
        if (b.ok && b.w >= 8 && b.h >= 8)
            for (int y = 0; y < 8; y++) {
                Px r[8];
                b.get(0, y, 8, r);
                for (int x = 0; x < 8; x++) {
                    cp[y * 8 + x] = r[x];
                    bool on = r[x];
                    if (!b.mono) on = whitePx(r[x]);
                    if (on) mp[y] |= 0x80 >> x;
                }
            }
        if (b.mono) style = 4;
    }
    p16(out, style);
    u8 *o = c.lin(out, BrushSize);
    memset(o + 260, 0, 16);
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            int sx = (x - ox) & 7, sy = (y - oy) & 7;
            p32(out + 4 + (y * 8 + x) * 4, cp[sy * 8 + sx]);
            u8 m = 0x80 >> x;
            if (mp[sy] >> (7 - sx) & 1) o[260 + y] |= m;
            if (hp[sy] >> (7 - sx) & 1) o[268 + y] |= m;
        }
}

struct Brush {
    int style = 1;
    Px px[64];
    bool hatch[64]; // as pixels of the destination

    Brush(u32 a, const Surf &d, u32 dm) {
        if (!a) return;
        style = g16(a);
        u8 *q = c.lin(a, BrushSize);
        Px t = 0, b = White;
        if (style == 4 && !d.mono && dm) t = col(d, g32(dm + 8)), b = col(d, g32(dm + 4));
        for (int i = 0; i < 64; i++) {
            bool on = q[260 + i / 8] >> (7 - (i & 7)) & 1;
            hatch[i] = q[268 + i / 8] >> (7 - (i & 7)) & 1;
            Px v;
            memcpy(&v, q + 4 + i * 4, 4);
            px[i] = d.mono           ? (on ? White : 0)
                    : style == 4     ? (on ? b : t)
                    : d.scr && ds.tr ? ds.fwd[v & 255]
                                     : v;
        }
    }

    Px at(int x, int y) const { return px[(y & 7) * 8 + (x & 7)]; }
};

// ---- BitBlt: get(y, n, buffer) delivers a row of the source as pixels of the destination
template <class F>
static void blt(const Surf &d, int dx, int dy, int w, int h, u8 rop, const Brush &br, bool up, F get) {
    std::vector<Px> s(w), t(w);
    bool useS = ((rop >> 2 ^ rop) & 0x33) != 0, useD = ((rop >> 1 ^ rop) & 0x55) != 0;
    for (int k = 0; k < h; k++) {
        int i = up ? h - 1 - k : k, y = dy + i;
        if (useS) get(i, s.data());
        if (rop == 0xcc) {
            d.put(dx, y, w, s.data());
            continue;
        }
        if (useD) d.get(dx, y, w, t.data());
        Px pr[8];
        for (int x = 0; x < 8; x++) pr[x] = br.style == 1 ? 0 : br.at(x, y);
        if (rop == 0xf0)
            for (int x = 0; x < w; x++) t[x] = pr[(dx + x) & 7];
        else if (rop == 0x5a)
            for (int x = 0; x < w; x++) t[x] ^= pr[(dx + x) & 7];
        else if (rop == 0x88)
            for (int x = 0; x < w; x++) t[x] &= s[x];
        else if (rop == 0x66)
            for (int x = 0; x < w; x++) t[x] ^= s[x];
        else if (rop == 0xee)
            for (int x = 0; x < w; x++) t[x] |= s[x];
        else
            for (int x = 0; x < w; x++) t[x] = rop3(rop, pr[(dx + x) & 7], s[x], t[x]);
        d.put(dx, y, w, t.data());
    }
}

static void convert(const Surf &d, const Surf &s, u32 dm, Px *p, int n) { // pixels of s to pixels of d
    if (s.mono && d.mono) return;
    u32 bk = dm ? g32(dm + 4) : 0xff0001ff, tx = dm ? g32(dm + 8) : 0xff000200;
    if (s.mono) {
        Px b = col(d, bk), t = col(d, tx);
        for (int i = 0; i < n; i++) p[i] = p[i] ? b : t;
    } else if (d.mono) {
        Px b = bk & (ds.deep ? White : 255);
        for (int i = 0; i < n; i++) p[i] = (s.scr && ds.tr ? ds.inv[p[i] & 255] : p[i]) == b ? White : 0;
    } else if (ds.tr && s.scr != d.scr) {
        const u8 *m = d.scr ? ds.fwd : ds.inv;
        for (int i = 0; i < n; i++) p[i] = m[p[i] & 255];
    }
}

static bool trim(int &dx, int &sx, int &w, int dw, int sw) {
    int k = std::max(0, std::max(-dx, -sx));
    dx += k;
    sx += k;
    w = std::min({w - k, dw - dx, sw - sx});
    return w > 0;
}

static int bitBlt(u32 dst, int dx, int dy, u32 src, int sx, int sy, int w, int h, u8 rop, u32 br, u32 dm) {
    Surf d(dst);
    if (!d.ok) return 0;
    bool useS = ((rop >> 2 ^ rop) & 0x33) != 0;
    Surf s(useS ? src : 0);
    if (useS && !s.ok) return 0;
    Brush b(br, d, dm);
    if (!useS) sx = sy = 0;
    if (!trim(dx, sx, w, d.w, useS ? s.w : 1 << 20) || !trim(dy, sy, h, d.h, useS ? s.h : 1 << 20)) return 1;
    blt(d, dx, dy, w, h, rop, b, useS && sy < dy, [&](int i, Px *o) {
        s.get(sx, sy + i, w, o);
        convert(d, s, dm, o, w);
    });
    return 1;
}

// ---- StretchBlt: whole pixel steps like the original, with the three stretch modes (1 and, 2 or, 3 drop)
static void shrink(const std::vector<Px> &in, int sw, int sh, std::vector<Px> &out, int dw, int dh, int mode,
    bool mx, bool my, bool mono) {
    auto lum = [&](Px v) {
        if (mono) return (int)(v & 1);
        if (ds.deep) return (int)((v >> 16 & 255) * 30 + (v >> 8 & 255) * 59 + (v & 255) * 11);
        u8 *p = ds.pal[v & 255];
        return p[0] * 30 + p[1] * 59 + p[2] * 11;
    };
    out.assign(dw * dh, 0);
    for (int y = 0; y < dh; y++)
        for (int x = 0; x < dw; x++) {
            int X = mx ? dw - 1 - x : x, Y = my ? dh - 1 - y : y, x0 = (2 * (s64)X + 1) * sw / (2 * dw),
                y0 = (2 * (s64)Y + 1) * sh / (2 * dh);
            Px v = in[y0 * sw + x0];
            if (mode != 3 && (sw > dw || sh > dh)) {
                x0 = (s64)X * sw / dw;
                y0 = (s64)Y * sh / dh;
                int x1 = std::max<s64>(x0 + 1, (s64)(X + 1) * sw / dw),
                    y1 = std::max<s64>(y0 + 1, (s64)(Y + 1) * sh / dh);
                for (int j = y0; j < y1; j++)
                    for (int i = x0; i < x1; i++) {
                        Px k = in[j * sw + i];
                        if (mode == 2 ? lum(k) > lum(v) : lum(k) < lum(v)) v = k;
                    }
            }
            out[y * dw + x] = v;
        }
}

static int stretch(const Surf &d, int dx, int dy, int dw, int dh, std::vector<Px> &in, int sw, int sh, u8 rop,
    u32 br, u32 dm, u32 clip, bool mx, bool my) { // in: already pixels of d
    if (!dw || !dh || sw <= 0 || sh <= 0) return 1;
    if (dw < 0) dx += dw, dw = -dw, mx = !mx;
    if (dh < 0) dy += dh, dh = -dh, my = !my;
    if (dw > 16384 || dh > 16384) return -1;
    int mode = dm ? g16(dm + 36) : 3;
    std::vector<Px> t;
    shrink(in, sw, sh, t, dw, dh, mode < 1 || mode > 3 ? 3 : mode, mx, my, d.mono);
    Rc r{dx, dy, dx + dw, dy + dh};
    if (!r.cut(d.rc()) || (clip && !r.cut(rect(clip)))) return 1;
    Brush b(br, d, dm);
    blt(d, r.l, r.t, r.r - r.l, r.b - r.t, rop, b, false,
        [&](int i, Px *o) { memcpy(o, &t[(r.t - dy + i) * dw + r.l - dx], (r.r - r.l) * 4); });
    return 1;
}

// ---- device independent bitmaps
struct Dib {
    int w, h, bits, comp, wb;

    Dib(u32 i) {
        w = g32(i + 4);
        h = g32(i + 8);
        bits = g16(i + 14);
        comp = g32(i + 16);
        wb = (w * bits + 31) / 32 * 4;
    }

    bool ok() const {
        return w > 0 && w < 32768 && h > 0 &&
               (comp == 0      ? bits == 1 || bits == 4 || bits == 8 || bits == 24
                   : comp == 1 ? bits == 8
                               : comp == 2 && bits == 4);
    }
};

struct Huge {
    u16 sel;
    u32 off;
    u32 base;

    Huge(u32 a) : sel(g16(a + 2)), off(g16(a)), base(sel & ~3 ? selLin(sel) : 0) {}

    u8 *at(u32 o, u32 n) const { return c.lin(base + off + o, n); }
}; // Windows gives large blocks one linear range

static u32 dibTable(u32 info) {
    return info + g32(info);
} // 256 colours: GDI has replaced the colour table with physical colours, a word each; millions: the table as the program gave it

static Px dibPx(const Surf &d, u32 t, int i) { // the pixel for entry i of a colour table
    if (ds.deep) {
        u8 *p = c.lin(t + i * 4, 4);
        return d.mono ? (white(p[2], p[1], p[0]) ? White : 0) : p[0] | p[1] << 8 | p[2] << 16;
    }
    u8 v = g16(t + i * 2);
    return d.mono ? (v & 1 ? White : 0) : d.scr && ds.tr ? ds.fwd[v] : v;
}

static Px rgbPixel(const Surf &d, int r, int g, int b) {
    if (d.mono) return white(r, g, b) ? White : 0;
    if (ds.deep) return r << 16 | g << 8 | b;
    static u32 lastRgb = ~0u;
    static u64 lastVer = 0;
    static u8 last = 0;
    extern u64 palVersion;
    u32 k = r | g << 8 | b << 16;
    if (k == lastRgb && lastVer == palVersion) return last;
    int o = 0, bd = 1 << 30;
    for (int i = 0; i < 256; i++) {
        u8 *p = ds.pal[i];
        if (i > 9 && i < 246 && !(p[0] | p[1] | p[2])) continue;
        int e = (p[0] - r) * (p[0] - r) + (p[1] - g) * (p[1] - g) + (p[2] - b) * (p[2] - b);
        if (e < bd) bd = e, o = i;
    }
    lastRgb = k;
    lastVer = palVersion;
    return last = d.scr ? o : ds.tr ? ds.inv[o] : o;
}

u64 palVersion = 1;

static void dibRow(
    const Dib &q, const u8 *p, const Px *tab, const Surf &d, int x, int n, Px *o) { // n pixels from x on
    if (q.bits == 24) {
        for (int i = 0; i < n; i++) {
            const u8 *t = p + (x + i) * 3;
            o[i] = rgbPixel(d, t[2], t[1], t[0]);
        }
        return;
    }
    if (q.bits == 8) {
        p += x;
        for (int i = 0; i < n; i++) o[i] = tab[p[i]];
        return;
    }
    for (int i = 0; i < n; i++, x++) {
        u8 v = q.bits == 8   ? p[x]
               : q.bits == 4 ? (x & 1 ? p[x >> 1] & 15 : p[x >> 1] >> 4)
                             : p[x >> 3] >> (7 - (x & 7)) & 1;
        o[i] = tab[v];
    }
}

struct Table {
    Px v[256];

    Table(const Dib &q, u32 t, const Surf &d) {
        if (q.bits < 9)
            for (int i = 0; i < 1 << q.bits; i++) v[i] = dibPx(d, t, i);
    }
};

// run length coded: calls out(x, y from the first scan, pixel); returns the scans used
template <class F> static int rle(const Dib &q, const u8 *p, const u8 *e, int scans, F out) {
    int x = 0, y = 0;
    bool four = q.comp == 2;
    auto px = [&](const u8 *t, int i) {
        return four ? (i & 1 ? t[i / 2] & 15 : t[i / 2] >> 4) : t[i];
    };
    while (p + 2 <= e && y < scans) {
        int n = p[0], v = p[1];
        p += 2;
        if (n) {
            for (int i = 0; i < n; i++, x++)
                if (x < q.w) out(x, y, four ? (i & 1 ? v & 15 : v >> 4) : v);
        } else if (v == 0)
            x = 0, y++;
        else if (v == 1)
            return y + 1;
        else if (v == 2) {
            if (p + 2 > e) break;
            x += p[0];
            y += p[1];
            p += 2;
        } else {
            int l = four ? (v + 1) / 2 : v;
            if (p + l > e) break;
            for (int i = 0; i < v; i++, x++)
                if (x < q.w && y < scans) out(x, y, px(p, i));
            p += (l + 1) & ~1;
        }
    }
    return std::min(y, scans);
}

static int setDib(const Surf &d, int dx, int dy, int start, int scans, const Rc &clip, const Huge &bits,
    u32 info, u32 trans) { // dy: where the top of the whole picture goes
    Dib q(info);
    if (!q.ok()) return 0;
    Rc cl = d.rc();
    if (!cl.cut(clip)) return scans;
    scans = std::min(scans, q.h - start);
    int bottom = dy + q.h - 1 - start;
    Table tab(q, trans, d);
    if (q.comp) {
        u32 size = g32(info + 20);
        u32 room = MemSize - (bits.base + bits.off);
        if (!size || size > room) size = std::min<u32>(room, q.wb * scans * 2 + 65536);
        const u8 *p = bits.at(0, size);
        return rle(q, p, p + size, scans, [&](int x, int y, u8 v) {
            int X = dx + x, Y = bottom - y;
            if (X < cl.l || X >= cl.r || Y < cl.t || Y >= cl.b) return;
            Px o = tab.v[v];
            d.put(X, Y, 1, &o);
        });
    }
    int l = std::max(dx, cl.l), r = std::min(dx + q.w, cl.r);
    if (l >= r) return scans;
    std::vector<Px> t(r - l);
    for (int i = 0; i < scans; i++) {
        int y = bottom - i;
        if (y < cl.t || y >= cl.b) continue;
        dibRow(q, bits.at((u32)i * q.wb, q.wb), tab.v, d, l - dx, r - l, t.data());
        d.put(l, y, r - l, t.data());
    }
    return scans;
}

static int getDib(const Surf &s, int start, int scans, const Huge &bits, u32 info, u32 trans) {
    Dib q(info);
    if (!q.ok() || q.comp) return 0;
    std::vector<Px> t(s.w);
    scans = std::min(scans, q.h - start);
    u8 tab[256][3];
    int n = q.bits < 9 && ds.deep ? 1 << q.bits
                                  : 0; // millions of colours: we choose the table and match every pixel
    for (int i = 0; i < n; i++) {
        u8 *p = tab[i];
        if (n == 2)
            p[0] = p[1] = p[2] = i * 255;
        else if (n == 16) {
            static const u8 V[16] = {0, 4, 2, 6, 1, 5, 3, 12, 7, 16, 14, 18, 13, 17, 15, 19};
            memcpy(p, Static20[V[i]], 3);
        } else if (i < 20)
            memcpy(p, Static20[i], 3);
        else if (i < 236) {
            int k = i - 20;
            p[0] = k / 36 * 51;
            p[1] = k / 6 % 6 * 51;
            p[2] = k % 6 * 51;
        } else
            p[0] = p[1] = p[2] = (i - 235) * 12;
        u8 *o = c.lin(dibTable(info) + i * 4, 4);
        o[0] = p[2];
        o[1] = p[1];
        o[2] = p[0];
        o[3] = 0;
    }
    Px last = ~0u;
    int hit = 0;
    auto match = [&](Px v) {
        if (v == last) return hit;
        last = v;
        if (n == 2) return hit = whitePx(v);
        int bd = 1 << 30, r = v >> 16 & 255, g = v >> 8 & 255, b = v & 255;
        for (int i = 0; i < n; i++) {
            u8 *p = tab[i];
            int e = (p[0] - r) * (p[0] - r) + (p[1] - g) * (p[1] - g) + (p[2] - b) * (p[2] - b);
            if (e < bd) bd = e, hit = i;
        }
        return hit;
    };
    for (int i = 0; i < scans; i++) {
        int y = q.h - 1 - start - i;
        u8 *o = bits.at((u32)i * q.wb, q.wb);
        memset(o, 0, q.wb);
        if (y < 0 || y >= s.h) continue;
        int w = std::min(q.w, s.w);
        s.get(0, y, w, t.data());
        for (int x = 0; x < w; x++) {
            Px p = t[x];
            if (q.bits == 24) {
                if (ds.deep)
                    o[x * 3] = p, o[x * 3 + 1] = p >> 8, o[x * 3 + 2] = p >> 16;
                else
                    memcpy(o + x * 3, c.lin(trans + (p & 255) * 4, 3), 3);
                continue;
            }
            u8 v = n ? match(p) : trans ? c.mem[trans + (s.mono ? p & 1 : p & 255)] : p;
            if (q.bits == 8)
                o[x] = v;
            else if (q.bits == 4)
                o[x >> 1] |= (v & 15) << (x & 1 ? 0 : 4);
            else
                o[x >> 3] |= (v & 1) << (7 - (x & 7));
        }
    }
    return scans;
}

// ---- lines and spans
static void span(const Surf &d, int x0, int x1, int y, const Rc &cl, const Brush &b, s64 solid, int rop,
    bool see) { // solid >= 0: that pixel instead of the brush
    if (y < cl.t || y >= cl.b) return;
    x0 = std::max(x0, cl.l);
    x1 = std::min(x1, cl.r);
    int n = x1 - x0;
    if (n <= 0 || (solid < 0 && b.style == 1)) return;
    static std::vector<Px> t;
    t.resize(n);
    d.get(x0, y, n, t.data());
    for (int i = 0; i < n; i++) {
        int x = x0 + i;
        if (solid < 0 && see && b.style == 2 && !b.hatch[(y & 7) * 8 + (x & 7)]) continue;
        t[i] = rop2(rop, solid >= 0 ? solid : b.at(x, y), t[i]);
    }
    d.put(x0, y, n, t.data());
}

static void polyline(const Surf &d, u32 pts, int n, u32 pen, u32 dm, const Rc &cl) {
    int style = g16(pen + 4);
    if (style == 5) return;
    Px fg = col(d, g32(pen)), bg = col(d, g32(dm + 4));
    int rop = g16(dm);
    bool opaque = g16(dm + 2) != 1;
    static const int dash[5][7] = {{1}, {18, 6, 0}, {3, 3, 0}, {9, 6, 3, 6, 0}, {9, 3, 3, 3, 3, 3, 0}};
    if (style > 4) style = 0;
    int di = 0, left = dash[style][0];
    for (int k = 0; k + 1 < n; k++) {
        int x = gs(pts + k * 4), y = gs(pts + k * 4 + 2), X = gs(pts + k * 4 + 4), Y = gs(pts + k * 4 + 6),
            ax = abs(X - x), ay = abs(Y - y), ux = X < x ? -1 : 1, uy = Y < y ? -1 : 1,
            len = std::max(ax, ay);
        int e = ax >= ay ? 2 * ay - ax : 2 * ax - ay;
        bool tie = ax >= ay ? uy > 0 || true : ux > 0 || true;
        for (int i = 0; i < len; i++) {
            bool on = true;
            if (style) {
                on = !(di & 1);
                if (!--left) {
                    di++;
                    if (!dash[style][di]) di = 0;
                    left = dash[style][di];
                }
            }
            if (x >= cl.l && x < cl.r && y >= cl.t && y < cl.b && (on || opaque)) {
                Px v;
                d.get(x, y, 1, &v);
                v = rop2(rop, on ? fg : bg, v);
                d.put(x, y, 1, &v);
            }
            if (ax >= ay) {
                x += ux;
                if (e > 0 || (e == 0 && tie)) y += uy, e -= 2 * ax;
                e += 2 * ay;
            } else {
                y += uy;
                if (e > 0 || (e == 0 && tie)) x += ux, e -= 2 * ay;
                e += 2 * ax;
            }
        }
    }
}

// ---- text. A font is a 3.0 font file in memory; the pointer is to offset 66 of it
struct Font {
    u32 f, bits;
    int ver, h, first, last, def, brk, tab, step;
    bool ok = false;

    explicit Font(u32 p) {
        if (!p) return;
        f = p - 66;
        ver = g16(f);
        h = g16(f + 88);
        first = c.mem[f + 95];
        last = c.mem[f + 96];
        def = c.mem[f + 97];
        brk = c.mem[f + 98];
        tab = ver >= 0x300 ? 148 : 118;
        step = ver >= 0x300 ? 6 : 4;
        bits = selLin(g16(f + 111));
        ok = ver == 0x200 || ver == 0x300;
    }

    u32 ent(int ch) const {
        int i = ch - first;
        if (ch < first || ch > last) i = def;
        return f + tab + i * step;
    }

    int width(int ch) const { return g16(ent(ch)); }

    u32 glyph(int ch) const {
        u32 e = ent(ch);
        return bits + (step == 6 ? g32(e + 2) : g16(e + 2));
    }
};

static u32 text(
    u32 dst, int x, int y, u32 clip, u32 str, int count, u32 font, u32 dm, u32 widths, u32 opq, int opt) {
    Surf d(dst);
    Font f(font);
    if (!f.ok) {
        lg("display: font version %x", f.ver);
        return 0x80000000;
    }
    int extra = gs(dm + 22), tb = gs(dm + 12), be = gs(dm + 14), err = gs(dm + 16), rem = gs(dm + 18),
        bc = gs(dm + 20);
    auto adv = [&](int i, u8 ch) {
        if (widths) return (int)gs(widths + i * 2);
        int w = f.width(ch) + extra;
        if (tb && ch == f.brk + f.first) {
            w += be;
            if (bc) {
                err -= rem;
                if (err <= 0) err += bc, w++;
            }
        }
        return std::max(w, 0);
    };
    if (count < 0) {
        int w = 0;
        for (int i = 0; i < -count; i++) w += adv(i, c.mem[str + i]);
        return (u32)f.h << 16 | (w & 0xffff);
    }
    if (!d.ok) return 0x80000000;
    Rc cl = d.rc();
    if (clip && !cl.cut(rect(clip))) return 0;
    Px fg = col(d, g32(dm + 8)), bg = col(d, g32(dm + 4));
    Brush none(0, d, 0);
    if (opq && (opt & 4) && !cl.cut(rect(opq))) return 0;
    bool filled = false;
    if (opq && (opt & 2)) {
        Rc r = rect(opq);
        if (r.cut(cl))
            for (int i = r.t; i < r.b; i++) span(d, r.l, r.r, i, cl, none, bg, 13, false);
    }
    std::vector<int> at(count + 1);
    int w = 0;
    for (int i = 0; i < count; i++) at[i] = w, w += adv(i, c.mem[str + i]);
    if (g16(dm + 2) != 1 && !filled)
        for (int i = 0; i < f.h; i++) span(d, x, x + w, y + i, cl, none, bg, 13, false);
    for (int i = 0; i < count; i++) {
        u8 ch = c.mem[str + i];
        int gw = f.width(ch), gx = x + at[i];
        if (gx >= cl.r || gx + gw <= cl.l) continue;
        const u8 *g = c.lin(f.glyph(ch), (gw + 7) / 8 * f.h);
        int bw = (gw + 7) / 8, l = std::max(gx, cl.l), e = std::min(gx + bw * 8, cl.r);
        if (l >= e) continue;
        static Px t[8192];
        if (e - l > 8192) e = l + 8192;
        for (int r = 0; r < f.h; r++) {
            int Y = y + r;
            if (Y < cl.t || Y >= cl.b) continue;
            d.get(l, Y, e - l, t);
            bool any = false;
            for (int X = l; X < e; X++) {
                int k = X - gx;
                if (g[(k >> 3) * f.h + r] >> (7 - (k & 7)) & 1) t[X - l] = fg, any = true;
            }
            if (any) d.put(l, Y, e - l, t);
        }
    }
    return 0;
}

// ---- the calls
static void displayCall() {
    int f = c.w(BX);
    u32 a = at(SS, c.w(BP)) + 6;
    auto W = [&](int o) {
        return g16(a + o);
    };
    auto S = [&](int o) {
        return (int)gs(a + o);
    };
    auto P = [&](int o) {
        return far(a + o);
    };
    u32 r = 0;
    bool drew = false;
    if (trace > 1) lg("display %d", f);
    try {
        switch (f) {
        case 1:
            r = bitBlt(P(28), S(26), S(24), P(20), S(18), S(16), S(14), S(12), g32(a + 8) >> 16, P(4), P(0));
            drew = true;
            break;
        case 2: {
            u32 v = g32(a + 4), o = P(0);
            if (ds.deep) {
                if (o) {
                    v = phys(v);
                    p32(o, v);
                }
                r = swap(v);
                break;
            }
            if (o) {
                v = phys(v);
                p32(o, v);
            }
            int i = v & 255;
            r = !o && i >= 10 && i < 246 ? 0xff000000 | i
                                         : ds.pal[i][0] | ds.pal[i][1] << 8 | ds.pal[i][2] << 16;
            break;
        }
        case 3: {
            u32 in = P(4), o = P(0);
            if (W(8) == 8 && in)
                r = g16(in) == 8 || (g16(in) == 5 && !ds.deep);
            else if (W(8) == 5 && !ds.deep && in && o && g16(in) < 256) {
                memcpy(c.lin(o, 4), ds.pal[g16(in)], 3);
                c.mem[o + 3] = 0;
                r = 1;
            }
            break;
        }
        case 4:
            ds.on = false;
            r = 0xffff;
            break;
        case 5: {
            u32 o = P(14);
            if (W(12) & 1) {
                u16 g[55] = {0x30a, 1, 0, 0, 0, 0, 8, 1, 0xffff, 100, 0, 0, 20, 34, 0, 0x22, 8, 0x2004, 1,
                    0x2f99, 0x24, 0x24, 0x33, 0x66, 15, 15, 4, 0xfffc, 0x96, 0x96, 4, 0xfffc, 0x177, 0x177,
                    0xfe, 0xff02, 0xea6, 0xea6, 0xfe, 0xff02, 0x1518, 0x1518, 0xfe, 0xff02, 96, 96, 4, 0, 0,
                    0, 0, 0, 256, 20, 18};
                if (ds.deep) {
                    g[6] = 24;
                    g[12] = 0x7fff;
                    g[19] &= ~0x100;
                    g[52] = g[53] = g[54] = 0;
                }
                g[4] = ds.w;
                g[5] = ds.h;
                g[2] = ds.w * 240 / 640;
                g[3] = ds.h * 180 / 480;
                memcpy(c.lin(o, 110), g, 110);
                r = 110;
                break;
            }
            u16 d[17] = {0xffff, (u16)ds.w, (u16)ds.h, (u16)(ds.deep ? ds.w * 3 : ds.w),
                (u16)(ds.deep ? 0x1801 : 0x801)};
            memcpy(c.lin(o, 34), d, 34);
            ds.on = true;
            std::fill(ds.px.begin(), ds.px.end(), 0);
            ds.dirty(0, ds.h);
            drew = true;
            r = 1;
            break;
        }
        case 7: {
            int i = c.w(SI), st = W(8);
            u32 o = at(SS, c.w(DI));
            int n = st == 1 ? 5 * 20 : 20 + 6 * 20;
            if ((st != 1 && st != 2) || i >= n) break;
            const u8 *q = Static20[i % 20];
            u32 rgb = q[0] | q[1] << 8 | q[2] << 16;
            memset(c.lin(o, 14), 0, 14);
            if (st == 1)
                p16(o, i / 20), p32(o + 6, rgb);
            else {
                p16(o, i < 20 ? 0 : 2);
                p32(o + 2, rgb);
                p16(o + 6, i < 20 ? 0 : i / 20 - 1);
                p32(o + 8, 0xffffff);
            }
            r = 1;
            break;
        }
        case 8: {
            int st = W(22), n = S(20);
            if (st == 0x50 || st == 0x51) {
                r = 1;
                break;
            }
            if (st != 4 && st != 18) {
                r = 0xffff;
                break;
            }
            Surf d(P(24));
            if (!d.ok) break;
            u32 pt = P(16), pen = P(12), br = P(8), dm = P(4), cr = P(0);
            Rc cl = d.rc();
            if (cr && !cl.cut(rect(cr))) {
                r = 1;
                break;
            }
            if (st == 18) {
                if (pen) polyline(d, pt, n, pen, dm, cl);
            } else {
                Brush b(br, d, dm);
                s64 solid = br ? -1 : pen && g16(pen + 4) != 5 ? (s64)col(d, g32(pen)) : -1;
                int y = gs(pt + 2);
                for (int i = 1; i < n; i++)
                    span(d, gs(pt + i * 4), gs(pt + i * 4 + 2), y, cl, b, solid, g16(dm), g16(dm + 2) == 1);
            }
            r = 1;
            drew = true;
            break;
        }
        case 9: {
            Surf d(P(12));
            int x = S(10), y = S(8);
            r = 0x80000000;
            if (!d.ok || x < 0 || y < 0 || x >= d.w || y >= d.h) break;
            u32 dm = P(0);
            Px v;
            d.get(x, y, 1, &v);
            if (!dm) {
                r = v;
                if (d.scr && ds.tr) r = ds.inv[v & 255];
                break;
            }
            v = rop2(g16(dm), col(d, g32(a + 4)), v);
            d.put(x, y, 1, &v);
            r = 1;
            drew = true;
            break;
        }
        case 10: {
            int st = S(12);
            u32 in = P(8), o = P(4);
            if (st < 0) {
                r = 1;
                break;
            }
            if (st == 1) {
                if (o) {
                    u32 v = phys(g32(in + 6));
                    int k = g16(in);
                    p32(o, v);
                    p16(o + 4, k == 5 ? 5 : k > 5 || g16(in + 2) > 1 ? 0 : k);
                    p16(o + 6, 0);
                }
                r = PenSize;
            } else if (st == 2) {
                if (o) realizeBrush(in, o, S(0), S(2));
                r = BrushSize;
            }
            break;
        }
        case 11:
            r = text(P(26), S(24), S(22), P(18), P(14), S(12), P(8), P(4), 0, 0, 0);
            drew = true;
            break;
        case 12: {
            Surf d(P(10));
            int x = S(8), y = S(6), st = W(0);
            if (!d.ok || x < 0 || y < 0 || x >= d.w || y >= d.h) {
                r = 0x8000;
                break;
            }
            Px v = col(d, g32(a + 2));
            std::vector<Px> t(d.w);
            d.get(0, y, d.w, t.data());
            int k = st & 2 ? -1 : 1;
            while (x >= 0 && x < d.w && (t[x] == v) != (bool)(st & 1)) x += k;
            r = (u16)x;
            break;
        }
        case 14:
            r = text(P(36), S(34), S(32), P(28), P(24), S(22), P(18), P(14), P(6), P(2), W(0));
            drew = true;
            break;
        case 15: {
            u32 o = P(16);
            Font q(P(8));
            if (!q.ok || !o) break;
            for (int i = W(14); i <= W(12) && i < 256; i++, o += 2) p16(o, q.width(i));
            r = 1;
            break;
        }
        case 17: {
            Rc q = rect(P(24));
            int hb = S(22), vb = S(20);
            u8 rop = g32(a + 16) >> 16;
            Surf d(P(12));
            if (!d.scr) break;
            Brush b(P(8), d, P(4));
            u32 cr = P(0);
            Rc cl = d.rc();
            r = 1;
            if (cr && !cl.cut(rect(cr))) break;
            auto pat = [&](Rc k) {
                if (k.cut(cl)) blt(d, k.l, k.t, k.r - k.l, k.b - k.t, rop, b, false, [](int, Px *) {});
            };
            pat({q.l, q.t, q.r, q.t + vb});
            pat({q.l, q.b - vb, q.r, q.b});
            pat({q.l, q.t + vb, q.l + hb, q.b - vb});
            pat({q.r - hb, q.t + vb, q.r, q.b - vb});
            drew = true;
            break;
        }
        case 19: {
            Surf d(P(22));
            int get = W(20), st = W(18), n = W(16);
            u32 info = P(8), tr = P(0);
            Huge b(a + 12);
            if (get && !b.base) {
                Dib q(info);
                if (!q.ok() || q.comp) break;
                p32(info + 20, q.wb * n);
                r = n;
                break;
            }
            if (!d.ok || !b.base) break;
            Dib q(info);
            if (!q.ok()) break;
            if (trace)
                lg("dib %s %dx%dx%d comp %d scans %d+%d %s", get ? "get" : "set", q.w, q.h, q.bits, q.comp,
                    st, n, d.mono ? "mono" : "");
            r = get ? getDib(d, st, n, b, info, tr) : setDib(d, 0, 0, st, n, d.rc(), b, info, dibTable(info));
            break;
        }
        case 21: {
            Surf d(P(28));
            u32 cr = P(16), info = P(4);
            Huge b(a + 8);
            r = d.ok && b.base
                    ? setDib(d, S(26), S(24), W(22), W(20), cr ? rect(cr) : d.rc(), b, info, dibTable(info))
                    : 0;
            drew = true;
            break;
        }
        case 22: {
            u32 q = P(0);
            if (q)
                for (int i = 0; i < W(4) && W(6) + i < 256; i++)
                    memcpy(ds.pal[W(6) + i], c.lin(q + i * 4, 4), 4);
            palVersion++;
            ds.dirty(0, ds.h);
            drew = true;
            break;
        }
        case 23: {
            u32 q = P(0);
            if (q)
                for (int i = 0; i < W(4) && W(6) + i < 256; i++) {
                    memcpy(c.lin(q + i * 4, 4), ds.pal[W(6) + i], 3);
                    c.mem[q + i * 4 + 3] = 0;
                }
            break;
        }
        case 24: {
            u32 q = P(0);
            ds.tr = q != 0;
            for (int i = 0; i < 256; i++) ds.fwd[i] = q ? c.mem[q + i * 2] : i;
            for (int i = 255; i >= 0; i--) ds.inv[ds.fwd[i]] = i;
            break;
        }
        case 25: {
            u32 q = P(0);
            if (q)
                for (int i = 0; i < 256; i++) p16(q + i * 2, ds.fwd[i]);
            break;
        }
        case 26: {
            u32 q = P(0);
            Rc k{S(10), S(8), S(10) + S(6), S(8) + S(4)};
            if (q && k.cut({0, 0, ds.w, ds.h}))
                for (int y = k.t; y < k.b; y++)
                    for (int x = k.l; x < k.r; x++) {
                        Px &v = ds.px[y * ds.w + x];
                        v = c.mem[q + v * 2];
                    }
            ds.dirty(0, ds.h);
            drew = true;
            break;
        }
        case 27: {
            Surf d(P(36)), s(P(24));
            int sx = S(22), sy = S(20), sw = S(18), sh = S(16);
            u32 dm = P(4);
            r = 0xffff;
            if (!d.ok || !s.ok) break;
            bool mx = sw < 0, my = sh < 0;
            if (mx) sx += sw, sw = -sw;
            if (my) sy += sh, sh = -sh;
            if (sx < 0 || sy < 0 || sx + sw > s.w || sy + sh > s.h) break;
            std::vector<Px> t(sw * sh);
            for (int y = 0; y < sh; y++) {
                s.get(sx, sy + y, sw, &t[y * sw]);
                convert(d, s, dm, &t[y * sw], sw);
            }
            r = stretch(d, S(34), S(32), S(30), S(28), t, sw, sh, g32(a + 12) >> 16, P(8), dm, P(0), mx, my);
            drew = true;
            break;
        }
        case 28: {
            Surf d(P(46));
            r = 0xffff;
            if (W(44) || !d.ok) break;
            int sx = S(34), sy = S(32), sw = S(30), sh = S(28);
            u32 info = P(20);
            Huge b(a + 24);
            Dib q(info);
            if (!q.ok() || q.comp || !b.base || sw <= 0 || sh <= 0 || sx < 0 || sy < 0 || sx + sw > q.w ||
                sy + sh > q.h)
                break;
            int dx = S(42), dy = S(40), dw = S(38), dh = S(36),
                all = sh; // same size: only the part inside the clip rectangle is worth converting
            if (dw == sw && dh == sh) {
                Rc cl = d.rc(), k{dx, dy, dx + dw, dy + dh};
                u32 cr = P(0);
                if ((cr && !cl.cut(rect(cr))) || !k.cut(cl)) {
                    r = all;
                    break;
                }
                sx += k.l - dx;
                sy += dy + dh - k.b; /* counted from the bottom */
                dx = k.l;
                dy = k.t;
                dw = sw = k.r - k.l;
                dh = sh = k.b - k.t;
            }
            Table tab(q, dibTable(info), d);
            std::vector<Px> t(sw * sh);
            for (int y = 0; y < sh; y++)
                dibRow(q, b.at((u32)(sy + sh - 1 - y) * q.wb, q.wb), tab.v, d, sx, sw, &t[y * sw]);
            r = stretch(d, dx, dy, dw, dh, t, sw, sh, g32(a + 12) >> 16, P(8), P(4), P(0), false, false);
            if (r == 1) r = all;
            drew = true;
            break;
        }
        case 101: {
            u32 o = P(0);
            p16(o, 1);
            p16(o + 2, 2);
            r = 4;
            break;
        }
        case 102: {
            u32 q = P(0);
            ds.dirty(std::max(0, ds.cy - ds.hy), std::min(ds.h, ds.cy - ds.hy + 32));
            ds.curOn = q != 0;
            if (q) {
                ds.hx = gs(q);
                ds.hy = gs(q + 2);
                int cw = std::min<int>(g16(q + 4), 32), ch = std::min<int>(g16(q + 6), 32), b = g16(q + 8);
                u32 m = q + 12, x = m + b * g16(q + 6);
                for (int j = 0; j < 32; j++)
                    for (int i = 0; i < 32; i++) {
                        bool in = i < cw && j < ch;
                        ds.cAnd[j][i] = in ? c.mem[m + j * b + i / 8] >> (7 - (i & 7)) & 1 : 1;
                        ds.cXor[j][i] = in ? c.mem[x + j * b + i / 8] >> (7 - (i & 7)) & 1 : 0;
                    }
            }
            ds.dirty(std::max(0, ds.cy - ds.hy), std::min(ds.h, ds.cy - ds.hy + 32));
            drew = true;
            break;
        }
        case 103: {
            int o = ds.cy - ds.hy;
            ds.cx = S(2);
            ds.cy = S(0);
            int k = ds.cy - ds.hy;
            ds.dirty(std::max(0, std::min(o, k)), std::min(ds.h, std::max(o, k) + 32));
        }
            drew = true;
            break;
        case 104:
        case 500: break;
        default: lg("display call %d", f);
        }
    } catch (NeedSel &n) {
        if (!(n.sel & 4)) {
            lg("display %d: bad selector %04x", f, n.sel);
            c.w(AX) = 0;
            c.w(DX) = 0;
            return cf(false);
        }
        c.w(DX) = n.sel;
        return cf(true);
    }
    if (drew) ds.version++;
    c.w(AX) = r;
    c.w(DX) = r >> 16;
    cf(false);
}

// gdi.cpp: our own GDI. It draws everything that programs draw, into plain pictures in memory, and keeps the
// objects that programs create for it: pens, brushes, fonts, bitmaps, regions, palettes, device contexts.
//
// It does not know the Mac's screen. Every top level window has a picture (Surf) of its own, the desktop
// another one; user.cpp decides which one a DC draws into and mac.mm shows them.
//
// The order of the file:
//   regions           rectangles and how to combine them
//   objects           handles, pictures shared with a program (WinG), selecting
//   mapping           logical coordinates to dots
//   painting          brushes, clipping, masks, lines, ovals, polygons
//   pictures          copying, stretching, DIBs
//   fonts, start      choice of a font, drawing text, gdiInit()
//   the functions     what programs call, by subject; below them metafiles and WinG
//
// API(GDI, Name, "wwl") defines a function that programs import. The letters are its arguments, w for a word
// and l or p for a long or a pointer; a[i] is argument i, a.s(i) the same as a signed word. Results of two
// words are one u32 with the first in the low half. A pointer that may be null is tested with HI(a[i]).
//
// Before changing anything read the rules at the top of gdi.h. Which dots are painted was compared with
// Microsoft's GDI (tools/probe), so odd roundings and exceptions are usually meant. A new function that only
// reads or changes settings can be added to pixelFree() in kernel.cpp, which keeps WinG programs fast.

#include <fstream>
#include "gdi.h"
#include <fstream>
#include <cmath>
#include <functional>
#include "shapes.h"

// ---- Regions

// A region is a list of rectangles in bands from top to bottom, and from left to right in a band. All
// rectangles of a band have the same top and bottom. Bands that lie on each other and have the same columns
// are one, so that equal regions have equal lists; EqualRgn relies on it.
//
// combine: op is RGN_AND (1), RGN_OR (2), RGN_XOR (3) or RGN_DIFF (4, a without b).
Rgn combine(const Rgn &a, const Rgn &b, int op) {
    // the simple cases, which are most of them
    if (op == 1 && (a.empty() || b.empty())) return {};
    if (op == 4 && (a.empty() || b.empty() || isect(a.box(), b.box()).empty())) return a;
    if (op == 2 || op == 3) {
        if (a.empty()) return b;
        if (b.empty()) return a;
    }
    if (op == 1 && a.v.size() == 1 && b.v.size() == 1) return Rgn(isect(a.v[0], b.v[0]));
    // Cut both at every top and bottom that occurs. Between two of these lines nothing changes.
    vector<int> ys;
    for (auto &r : a.v) {
        ys.push_back(r.t);
        ys.push_back(r.b);
    }
    for (auto &r : b.v) {
        ys.push_back(r.t);
        ys.push_back(r.b);
    }
    std::sort(ys.begin(), ys.end());
    ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
    // prev, prevN: where the last band begins in the result, and how many rectangles it has
    Rgn o;
    size_t prev = 0, prevN = 0;
    vector<std::pair<int, int>> e;
    for (size_t i = 0; i + 1 < ys.size(); i++) {
        int y = ys[i], y2 = ys[i + 1];
        // The left and right edges in this band. a counts in steps of 1, b in steps of 256, so that one sum
        // tells how many rectangles of each cover a place.
        e.clear();
        for (auto &r : a.v)
            if (r.t <= y && r.b > y) {
                e.push_back({r.l, 1});
                e.push_back({r.r, -1});
            }
        for (auto &r : b.v)
            if (r.t <= y && r.b > y) {
                e.push_back({r.l, 256});
                e.push_back({r.r, -256});
            }
        // Walk from left to right and write a rectangle wherever the condition holds.
        std::sort(e.begin(), e.end());
        size_t start = o.v.size();
        int s = 0, x0 = 0;
        bool in = false;
        for (size_t k = 0; k < e.size();) {
            int x = e[k].first;
            while (k < e.size() && e[k].first == x) s += e[k++].second;
            bool p = s & 255, q = s >> 8;
            bool n = op == 1 ? p && q : op == 2 ? p || q : op == 3 ? p != q : p && !q;
            if (n && !in) x0 = x;
            if (!n && in) o.v.push_back({x0, y, x, y2});
            in = n;
        }
        // The same columns as the band directly above: make that one taller instead.
        size_t n = o.v.size() - start;
        bool m = n && n == prevN && o.v[prev].b == y;
        for (size_t k = 0; m && k < n; k++)
            m = o.v[prev + k].l == o.v[start + k].l && o.v[prev + k].r == o.v[start + k].r;
        if (m) {
            for (size_t k = 0; k < n; k++) o.v[prev + k].b = y2;
            o.v.resize(start);
        } else {
            prev = start;
            prevN = n;
        }
    }
    return o;
}

// ---- Objects

// All objects and DCs by handle. Handles go up in steps of 4 from 100h and are shared by both lists, so a
// number is never an object and a DC at the same time.
static std::map<u16, OP> objs;
static std::map<u16, DC *> dcs;
static u16 nextH = 0x100;

// the handles of the stock objects, by the numbers of GetStockObject
static u16 stock[20];

// the picture of the desktop
std::shared_ptr<Surf> screenSurf;

static u16 freshH() {
    do {
        nextH += 4;
        if (nextH >= 0xfe00) nextH = 0x100;
    } while (objs.count(nextH) || dcs.count(nextH));
    return nextH;
}

// Pictures shared with a program (WinG and the DIB driver). The program writes 8 bit dots into its memory at
// any time, without telling us, and our drawing works on 32 bit dots. So both are brought together around
// each call:
//   dibPull     before: obj() and dcOf() call it for every picture that a function gets. Lines that
//               the program has changed are turned into 32 bits.
//   dibFlush    after: invoke() in kernel.cpp calls it. Dots that we have changed go back as 8 bits.
// Both compare with copies from the last time (Dib::idx and sh), because most lines stay as they are.
Dib::~Dib() {
    if (mem) gfree(mem);
}

// the ones that were pulled during this call
static vector<std::shared_ptr<Surf>> dibs;

// Where the dots are in the memory of the guest. 0: the program has freed it.
static u32 dibBase(Dib &d) {
    if (d.mem) return baseOf(HI(glock(d.mem)));
    return limitOf(HI(d.bits)) ? baseOf(HI(d.bits)) + LO(d.bits) : 0;
}

// at the end of this file
static void dibPalette(Surf &s);

// Reads the color table of the DIB driver again. True if it has changed. WinG has a function to set it
// instead.
static bool dibTableNew(Dib &d) {
    bool ch = false;
    if (!d.hdr) return false;
    // The table follows the 40 bytes of the header: blue, green, red, 0.
    const u8 *q = c.lin(baseOf(HI(d.hdr)) + LO(d.hdr) + 40, d.cols * 4);
    for (int i = 0; i < d.cols; i++) {
        u32 v = q[i * 4] | q[i * 4 + 1] << 8 | q[i * 4 + 2] << 16;
        ch |= v != d.pal[i];
        d.pal[i] = v;
    }
    return ch;
}

// line y of the picture, counted from the top
static u8 *dibRow(Surf &s, u32 base, int y) {
    Dib &d = *s.dib;
    return &c.mem[base + (u32)(d.down ? y : s.h - 1 - y) * d.pitch];
}

static void dibPull(const std::shared_ptr<Surf> &p) {
    // noPixels: the function will not look at any dot
    if (noPixels) return;
    Surf &s = *p;
    Dib &d = *s.dib;
    for (auto &q : dibs)
        if (q == p) return;
    u32 base = dibBase(d);
    if (!base) return;
    dibs.push_back(p);
    // new colors change every dot, also in lines the program did not touch
    if (dibTableNew(d)) dibPalette(s);
    for (int y = 0; y < s.h; y++) {
        u8 *m = dibRow(s, base, y), *i = &d.idx[(size_t)y * s.w];
        if (!memcmp(m, i, s.w)) continue;
        memcpy(i, m, s.w);
        u32 *o = s.row(y), *k = &d.sh[(size_t)y * s.w];
        for (int x = 0; x < s.w; x++) o[x] = k[x] = d.pal[i[x]];
    }
}

// The entry of the color table that is nearest to p. Green counts most, then red, then blue.
static u8 dibNear(Dib &d, u32 p) {
    auto it = d.near.find(p);
    if (it != d.near.end()) return it->second;
    int best = 0, bd = 1 << 30;
    for (int i = 0; i < 256 && bd; i++) {
        int r = (int)(d.pal[i] >> 16 & 255) - (int)(p >> 16 & 255),
            g = (int)(d.pal[i] >> 8 & 255) - (int)(p >> 8 & 255), b = (int)(d.pal[i] & 255) - (int)(p & 255),
            e = r * r * 3 + g * g * 6 + b * b;
        if (e < bd) {
            bd = e;
            best = i;
        }
    }
    if (d.near.size() > 60000) d.near.clear();
    return d.near[p] = best;
}

void dibFlush() {
    if (dibs.empty()) return;
    for (auto &p : dibs) {
        Surf &s = *p;
        Dib &d = *s.dib;
        if (!s.dirty) continue;
        s.dirty = false;
        u32 base = dibBase(d);
        if (!base) continue;
        // Only dots that differ from the copy were drawn by us. The program's other dots are left alone,
        // since two entries with the same color would otherwise be mixed up. Our dot then takes the color
        // that the table really has.
        for (int y = 0; y < s.h; y++) {
            u32 *o = s.row(y), *k = &d.sh[(size_t)y * s.w];
            if (!memcmp(o, k, s.w * 4)) continue;
            u8 *m = dibRow(s, base, y), *i = &d.idx[(size_t)y * s.w];
            for (int x = 0; x < s.w; x++)
                if (o[x] != k[x]) {
                    m[x] = i[x] = dibNear(d, o[x]);
                    o[x] = k[x] = d.pal[i[x]];
                }
        }
    }
    dibs.clear();
}

// The functions from here to selectObj are explained in gdi.h.
OP obj(u16 h, int t) {
    auto it = objs.find(h);
    if (it == objs.end() || (t && it->second->type != t)) return nullptr;
    if (it->second->bmp && it->second->bmp->dib) dibPull(it->second->bmp);
    return it->second;
}

u16 addObj(OP o) {
    u16 h = freshH();
    objs[h] = o;
    return h;
}

DC *dcOf(u16 h) {
    auto it = dcs.find(h);
    if (it == dcs.end()) return nullptr;
    // A window may have moved since the last call.
    if (it->second->hwnd || it->second->kind) userDc(it->second);
    if (it->second->s && it->second->s->dib) dibPull(it->second->s);
    return it->second;
}

u16 stockObj(int i) {
    return i >= 0 && i < 20 ? stock[i] : 0;
}

// Puts a pen, a brush or a font into a DC.
static void setObj(DC *d, u16 h, OP o) {
    switch (o->type) {
    case OPen:
        d->pen = o;
        d->hpen = h;
        break;
    case OBrush:
        d->brush = o;
        d->hbrush = h;
        break;
    case OFont:
        d->font = o;
        d->hfont = h;
        break;
    }
}

// A new DC has the black pen, the white brush, the system font and the default palette.
u16 newDC() {
    DC *d = new DC;
    d->h = freshH();
    dcs[d->h] = d;
    setObj(d, stock[7], obj(stock[7]));
    setObj(d, stock[0], obj(stock[0]));
    setObj(d, stock[13], obj(stock[13]));
    d->hpal = stock[15];
    d->pal = obj(stock[15]);
    return d->h;
}

void freeDC(u16 h) {
    auto it = dcs.find(h);
    if (it == dcs.end()) return;
    delete it->second;
    dcs.erase(it);
}

u16 bitmapFrom(std::shared_ptr<Surf> s) {
    OP o = std::make_shared<Obj>(OBitmap);
    o->bmp = s;
    return addObj(o);
}

u16 makeBrush(u32 color) {
    OP o = std::make_shared<Obj>(OBrush);
    o->color = color;
    return addObj(o);
}

u16 makePen(int style, int w, u32 color) {
    OP o = std::make_shared<Obj>(OPen);
    o->style = style;
    o->width = w;
    o->color = color;
    return addObj(o);
}

// in metafile.h
static void metaForget(u16 h);

void deleteObj(u16 h) {
    metaForget(h);
    auto it = objs.find(h);
    if (it != objs.end() && !it->second->stock) objs.erase(it);
}

u16 selectObj(u16 hdc, u16 h) {
    DC *d = dcOf(hdc);
    OP o = obj(h);
    if (!d || !o) return 0;
    u16 old = 0;
    switch (o->type) {
    case OPen:
        old = d->hpen;
        setObj(d, h, o);
        break;
    case OBrush:
        old = d->hbrush;
        // A pattern keeps the origin it had when its brush was selected, until another one is.
        if (d->brush != o) {
            d->sbx = d->bx;
            d->sby = d->by;
        }
        setObj(d, h, o);
        break;
    case OFont:
        old = d->hfont;
        setObj(d, h, o);
        break;
    // Only a memory DC takes a bitmap; from then on it draws into it.
    case OBitmap:
        if (!d->mem) return 0;
        old = d->hbitmap;
        d->bitmap = o;
        d->hbitmap = h;
        d->s = o->bmp;
        d->vis = Rgn(Rc{0, 0, o->bmp->w, o->bmp->h});
        break;
    // Selecting a region means clipping with it. The DC gets a copy.
    case ORgn:
        d->clip = o->rgn;
        d->clipped = true;
        return d->clip.empty() ? 1 : d->clip.v.size() == 1 ? 2 : 3;
    default: return 0;
    }
    return old;
}

// ---- Mapping

// v * num / den, rounded, a half away from zero. 0 instead of a division by zero.
static int scale(int v, int num, int den) {
    s64 p = (s64)v * num;
    if (!den) return 0;
    if (den < 0) {
        den = -den;
        p = -p;
    }
    return (int)(p >= 0 ? (p + den / 2) / den : -((-p + den / 2) / den));
}

void lp2dp(DC *d, int &x, int &y) {
    x = scale(x - d->wox, d->vex, d->wex) + d->vox;
    y = scale(y - d->woy, d->vey, d->wey) + d->voy;
}

void dp2lp(DC *d, int &x, int &y) {
    x = scale(x - d->vox, d->wex, d->vex) + d->wox;
    y = scale(y - d->voy, d->wey, d->vey) + d->woy;
}

// Lengths: d for device, l for logical, w across, h down. dw: a logical width in dots; lh: a height in dots
// as a logical one. Never negative.
static int dw(DC *d, int v) {
    return abs(scale(v, d->vex, d->wex));
}

static int dh(DC *d, int v) {
    return abs(scale(v, d->vey, d->wey));
}

static int lw(DC *d, int v) {
    return abs(scale(v, d->wex, d->vex));
}

static int lh(DC *d, int v) {
    return abs(scale(v, d->wey, d->vey));
}

// A logical rectangle in device units. The corners are put in order, as an axis can be reversed.
static Rc devRc(DC *d, int l, int t, int r, int b) {
    lp2dp(d, l, t);
    lp2dp(d, r, b);
    if (l > r) std::swap(l, r);
    if (t > b) std::swap(t, b);
    return {l, t, r, b};
}

// A RECT in the program's memory: four signed words, left, top, right, bottom.
Rc getRc(FP p) {
    return {(s16)r16(p), (s16)r16(p + 2), (s16)r16(p + 4), (s16)r16(p + 6)};
}

void putRc(FP p, const Rc &r) {
    w16(p, r.l);
    w16(p + 2, r.t);
    w16(p + 4, r.r);
    w16(p + 6, r.b);
}

// ---- Painting

u32 pix(DC *d, u32 cr) {
    // The top byte of a COLORREF: 0 a color, 1 an index into the palette, 2 a color to be looked up in the
    // palette. Our screen has all colors, so 2 is the same as 0.
    int k = cr >> 24;
    u32 p;
    if (k == 1) {
        OP q = d->pal;
        u32 i = cr & 0xffff;
        p = q && i < q->pal.size() ? q->pal[i] & 0xffffff : 0;
    } else
        p = swapRB(cr) & 0xffffff;
    return p;
}

// Brightness, 0 to 255. bw: black or white, whichever is nearer. pixS: like pix(), but fit for the DC's
// picture.
static int lum(u32 p) {
    return ((p >> 16 & 255) * 77 + (p >> 8 & 255) * 151 + (p & 255) * 28) >> 8;
}

static u32 bw(u32 p) {
    return lum(p) >= 128 ? 0xffffff : 0;
}

static u32 pixS(DC *d, u32 cr) {
    u32 p = pix(d, cr);
    return d->s && d->s->mono ? bw(p) : p;
}

// A brush ready for painting: a color or a pattern of w x h dots that repeats. x, y are surface dots; ox, oy
// is where the pattern begins. none: paints nothing. holes: hatched and transparent, the dots between the
// lines stay as they are.
struct Paint {
    bool none = false, solid = true, holes = false;
    u32 c = 0;
    int w = 8, h = 8, ox = 0, oy = 0;
    vector<u32> pat;
    vector<u8> hole;

    u32 at(int x, int y) const {
        // % can be negative left of the origin, hence twice
        return solid ? c : pat[(((y - oy) % h + h) % h) * w + ((x - ox) % w + w) % w];
    }

    bool skip(int x, int y) const {
        return holes && hole[(((y - oy) % h + h) % h) * w + ((x - ox) % w + w) % w];
    }
};

static Paint paintOf(DC *d, OP b) {
    Paint p;
    if (!b || b->style == 1) {
        p.none = true;
        return p;
    }
    // the origin of the pattern, on the surface; see sbx in gdi.h
    p.ox = d->ox + (b == d->brush ? d->sbx : d->bx);
    p.oy = d->oy + (b == d->brush ? d->sby : d->by);
    bool mono = d->s && d->s->mono;
    // Solid. In a monochrome picture shades become a pattern of 4 x 4 dots with 16 thresholds.
    if (b->style == 0) {
        p.c = pix(d, b->color);
        if (mono) {
            int l = lum(p.c);
            if (l > 8 && l < 247) {
                static const u8 dith[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
                p.solid = false;
                p.w = p.h = 4;
                for (int i = 0; i < 16; i++) p.pat.push_back(l > dith[i] * 16 + 8 ? 0xffffff : 0);
            } else
                p.c = bw(p.c);
        }
        return p;
    }
    // Hatched: 0 horizontal, 1 vertical, 2 and 3 diagonal, 4 cross, 5 diagonal cross.
    if (b->style == 2) {
        p.solid = false;
        u32 c = pixS(d, b->color), k = pixS(d, d->bk);
        if (d->bkmode == 1) p.holes = true;
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++) {
                bool on = false;
                switch (b->hatch) {
                case 0: on = y == 4; break;
                case 1: on = x == 4; break;
                case 2: on = x == y; break;
                case 3: on = x == 7 - y; break;
                case 4: on = x == 4 || y == 4; break;
                case 5: on = x == y || x == 7 - y; break;
                }
                p.pat.push_back(on ? c : k);
                if (p.holes) p.hole.push_back(!on);
            }
        return p;
    }
    // Pattern. The two values of a monochrome bitmap stand for the DC's colors: 0 text, 1 background.
    if (b->bmp) {
        p.solid = false;
        p.w = b->bmp->w;
        p.h = b->bmp->h;
        p.pat = b->bmp->px;
        if (b->bmp->mono && !mono) {
            u32 t = pix(d, d->text), k = pix(d, d->bk);
            for (u32 &x : p.pat) x = x ? k : t;
        } else if (mono && !b->bmp->mono)
            for (u32 &x : p.pat) x = bw(x);
    }
    return p;
}

// The raster operations with three operands: P pattern, S source, D what is there. r is the third byte of the
// code, CCh in 00CC0020h. It is a truth table: bit P*4 + S*2 + D is the result for these three bits. The
// usual ones are done directly.
static inline u32 rop3(u8 r, u32 P, u32 S, u32 D) {
    switch (r) {
    case 0xcc: return S;
    case 0xf0: return P;
    case 0x88: return S & D;
    case 0xee: return S | D;
    case 0x66: return S ^ D;
    case 0x5a: return P ^ D;
    case 0x55: return ~D & 0xffffff;
    case 0: return 0;
    case 0xff: return 0xffffff;
    case 0xaa: return D;
    }
    u32 o = 0;
    if (r & 1) o |= ~P & ~S & ~D;
    if (r & 2) o |= ~P & ~S & D;
    if (r & 4) o |= ~P & S & ~D;
    if (r & 8) o |= ~P & S & D;
    if (r & 16) o |= P & ~S & ~D;
    if (r & 32) o |= P & ~S & D;
    if (r & 64) o |= P & S & ~D;
    if (r & 128) o |= P & S & D;
    return o & 0xffffff;
}

// The same for pens and brushes, without a source. r is the value for SetROP2, 1 to 16: a truth table plus 1.
static inline u32 rop2(int r, u32 P, u32 D) {
    if (r == 13) return P;
    int k = r - 1;
    u32 o = 0;
    if (k & 1) o |= ~P & ~D;
    if (k & 2) o |= ~P & D;
    if (k & 4) o |= P & ~D;
    if (k & 8) o |= P & D;
    return o & 0xffffff;
}

// All that may be painted, on the surface: visible part and clip region, never more than the picture has.
static Rgn clipOf(DC *d) {
    if (!d->s || d->info) return {};
    Rgn r = d->vis;
    if (d->clipped) {
        Rgn c = d->clip;
        c.move(d->ox, d->oy);
        r = combine(r, c, 1);
    }
    if (!r.empty()) {
        Rc all{0, 0, d->s->w, d->s->h};
        if (isect(r.box(), all) != r.box()) r = combine(r, Rgn(all), 1);
    }
    return r;
}

// Calls f for the visible parts of r (device units). f gets rectangles on the surface. Marks the picture as
// changed.
template <class F> static void each(DC *d, Rc r, F f) {
    r = r.off(d->ox, d->oy);
    d->s->dirty = true;
    for (Rc q : clipOf(d).v) {
        q = isect(q, r);
        if (!q.empty()) f(q);
    }
}

void fillBrush(DC *d, Rc r, OP b, u8 rop) {
    if (!d->s || r.empty()) return;
    Paint p = paintOf(d, b);
    // Does the operation depend on the pattern at all? Its half of the table must differ from the other.
    bool needP = (rop >> 4) != (rop & 15);
    if (needP && p.none) return;
    each(d, r, [&](Rc q) {
        for (int y = q.t; y < q.b; y++) {
            u32 *o = d->s->row(y);
            if (rop == 0xf0 && p.solid)
                std::fill(o + q.l, o + q.r, p.c);
            else
                for (int x = q.l; x < q.r; x++) {
                    if (needP && p.holes && p.skip(x, y)) continue;
                    o[x] = rop3(rop, needP ? p.at(x, y) : 0, 0, o[x]);
                }
        }
    });
}

// solid, whatever brush the DC has
void fillRect(DC *d, Rc r, u32 color) {
    static OP b = std::make_shared<Obj>(OBrush);
    b->color = color;
    fillBrush(d, r, b);
}

void frame(DC *d, Rc r, u32 c) {
    fillRect(d, {r.l, r.t, r.r, r.t + 1}, c);
    fillRect(d, {r.l, r.b - 1, r.r, r.b}, c);
    fillRect(d, {r.l, r.t, r.l + 1, r.b}, c);
    fillRect(d, {r.r - 1, r.t, r.r, r.b}, c);
}

void invert(DC *d, Rc r) {
    fillBrush(d, r, nullptr, 0x55);
}

// The dots of a shape, in device units. A shape is first collected here and then painted once: with rop2 a
// dot that is painted twice would be wrong. b: the area covered, m: one byte per dot.
struct Mask {
    Rc b;
    vector<u8> m;

    Mask(Rc r) : b(r), m((size_t)std::max(0, r.w()) * std::max(0, r.h())) {}

    void set(int x, int y) {
        if (b.has(x, y)) m[(size_t)(y - b.t) * b.w() + x - b.l] = 1;
    }

    bool get(int x, int y) const { return b.has(x, y) && m[(size_t)(y - b.t) * b.w() + x - b.l]; }
};

static void paintMask(DC *d, const Mask &m, const Paint &p, int rop) {
    if (!d->s || p.none || m.m.empty()) return;
    each(d, m.b, [&](Rc q) {
        for (int y = q.t; y < q.b; y++) {
            u32 *o = d->s->row(y);
            // k is moved so that it can be indexed with the x of the surface
            const u8 *k = &m.m[(size_t)(y - d->oy - m.b.t) * m.b.w()] - m.b.l - d->ox;
            for (int x = q.l; x < q.r; x++)
                if (k[x] && !p.skip(x, y)) o[x] = rop2(rop, p.at(x, y), o[x]);
        }
    });
}

// The part of r that can be seen, so that masks stay small.
static Rc limit(DC *d, Rc r) {
    Rc c = clipOf(d).box().off(-d->ox, -d->oy);
    return isect(r, c);
}

typedef shapes::Pt Pt;

// the width of the DC's pen in dots, at least 1
static int penW(DC *d) {
    return std::max(1, d->pen->width <= 1 ? 1 : dw(d, d->pen->width));
}

// The rectangle around some points, w dots larger on each side.
static Rc around(const vector<Pt> &p, int w) {
    Rc b{1 << 30, 1 << 30, -(1 << 30), -(1 << 30)};
    for (auto &q : p) {
        b.l = std::min(b.l, q.first);
        b.t = std::min(b.t, q.second);
        b.r = std::max(b.r, q.first + 1);
        b.b = std::max(b.b, q.second + 1);
    }
    return {b.l - w, b.t - w, b.r + w, b.b + w};
}

// Fills polygons in a mask with v (0 takes away).
static void fillMask(Mask &m, const vector<vector<Pt>> &ps, bool winding, u8 v = 1, bool close = true) {
    shapes::fill(ps, winding, close, m.b.t, m.b.b, [&](int y, int x0, int x1) {
        x0 = std::max(x0, m.b.l);
        x1 = std::min(x1, m.b.r);
        if (x0 < x1) memset(&m.m[(size_t)(y - m.b.t) * m.b.w() + x0 - m.b.l], v, x1 - x0);
    });
}

// Draws lines from point to point with the DC's pen, without the last point.
static void strokePts(DC *d, const vector<Pt> &p) {
    if (!d->s || p.size() < 2 || d->pen->style == 5) return;
    int w = penW(d);
    Rc b = limit(d, around(p, w));
    if (b.empty()) return;
    // Only thin pens have dashes. With an opaque background the gaps are painted too, in the background
    // color.
    shapes::Dash dash(w == 1 ? d->pen->style : 0);
    bool gap = dash.on && d->bkmode == 2;
    Mask m(b), gaps(gap ? b : Rc{});
    if (w == 1)
        for (size_t i = 0; i + 1 < p.size(); i++) {
            dash.begin(abs(p[i].first - p[i + 1].first) >= abs(p[i].second - p[i + 1].second));
            shapes::line(p[i].first, p[i].second, p[i + 1].first, p[i + 1].second, [&](int x, int y) {
                if (dash.next())
                    m.set(x, y);
                else
                    gaps.set(x, y);
            });
        }
    else {
        // thick: each piece is the outline of the pen's tip moved along
        auto t = shapes::tip(w);
        for (size_t i = 0; i + 1 < p.size(); i++) fillMask(m, {shapes::stroke(t, p[i], p[i + 1])}, true);
    }
    Paint q;
    q.c = pixS(d, d->pen->color);
    if (gap) {
        Paint g;
        g.c = pixS(d, d->bk);
        paintMask(d, gaps, g, d->rop2);
    }
    paintMask(d, m, q, d->rop2);
}

// see gdi.h; does not use the pen
void lineTo(DC *d, int x0, int y0, int x1, int y1, u32 color) {
    Rc b = limit(d, {std::min(x0, x1), std::min(y0, y1), std::max(x0, x1) + 1, std::max(y0, y1) + 1});
    if (b.empty()) return;
    Mask m(b);
    shapes::line(x0, y0, x1, y1, [&](int x, int y) { m.set(x, y); });
    Paint q;
    q.c = pixS(d, color);
    paintMask(d, m, q, 13);
}

// Fills polygons with a brush. mode: 1 alternate, 2 winding. close: see shapes::fill.
static void polyFill(DC *d, const vector<vector<Pt>> &ps, OP brush, int mode, bool close = true) {
    Rc b{1 << 30, 1 << 30, -(1 << 30), -(1 << 30)};
    for (auto &p : ps)
        if (!p.empty()) {
            Rc q = around(p, 0);
            b = {std::min(b.l, q.l), std::min(b.t, q.t), std::max(b.r, q.r), std::max(b.b, q.b)};
        }
    b = limit(d, b);
    if (b.empty()) return;
    Mask m(b);
    fillMask(m, ps, mode == 2, 1, close);
    paintMask(d, m, paintOf(d, brush), d->rop2);
}

// An ellipse, a rounded rectangle or a part of an ellipse. r: the box, ew and eh: size of the oval at the
// corners, as large as the box for an ellipse. mode: 0 closed shape, 1 arc, 2 chord, 3 pie. from, to: the
// points that give the directions in which a part begins and ends, against the clock.
static void roundShape(DC *d, Rc r, int ew, int eh, int mode, Pt from = {}, Pt to = {}) {
    if (r.w() < 2 || r.h() < 2 || !d->s) return;
    bool pen = d->pen->style != 5;
    int w = pen ? penW(d) : 0;
    if (limit(d, {r.l - w, r.t - w, r.r + w, r.b + w}).empty()) return;
    // The edge of the box q; gw makes the corners larger or smaller, for outlines at a distance.
    auto ring = [&](Rc q, int gw) {
        return shapes::ring(q.l, q.t, q.w(), q.h(), ew >= r.w() ? q.w() : std::max(0, ew + gw),
            eh >= r.h() ? q.h() : std::max(0, eh + gw));
    };
    vector<Pt> p = ring(r, 0);
    if (p.empty()) return;
    // A part: find the dots of the edge that lie in the two directions.
    if (mode) {
        double cx = (r.l + r.r - 1) / 2.0, cy = (r.t + r.b - 1) / 2.0, W = std::max(1, r.w() - 1),
               H = std::max(1, r.h() - 1);
        int n = p.size();
        // Angles are measured as if the ellipse were a circle.
        auto near = [&](Pt q) {
            double a = atan2(-(q.second - cy) * W, (q.first - cx) * H), bd = 9;
            int best = 0;
            for (int i = 0; i < n; i++) {
                double e =
                    fabs(remainder(atan2(-(p[i].second - cy) * W, (p[i].first - cx) * H) - a, 2 * M_PI));
                if (e < bd) {
                    bd = e;
                    best = i;
                }
            }
            return best;
        };
        int s = near(from), e = near(to);
        vector<Pt> q;
        // collect the dots in between; a chord leaves out the last one
        for (int i = s;;) {
            q.push_back(p[i]);
            i = (i + 1) % n;
            if (i == e) {
                if (mode != 2 || q.size() < 2) q.push_back(p[i]);
                break;
            }
        }
        // a pie also goes to the middle
        if (mode == 3) q.push_back({(r.l + r.r - 1) >> 1, (r.t + r.b - 1) >> 1});
        if (mode != 1) {
            polyFill(d, {q}, d->brush, 1);
            q.push_back(q[0]);
        }
        strokePts(d, q);
        return;
    }
    // A thick pen inside the frame (style 6): the outline stays in the box. Everything between the edge and a
    // smaller shape belongs to the pen, the smaller shape to the brush.
    if (d->pen->style == 6 && w > 1) {
        Rc b = limit(d, r);
        Mask m(b);
        auto o = ring(r, 0);
        fillMask(m, {o}, false);
        for (size_t i = 0; i < o.size(); i++) {
            Pt u = o[i], v = o[(i + 1) % o.size()];
            shapes::line(u.first, u.second, v.first, v.second, [&](int x, int y) { m.set(x, y); });
        }
        Rc in{r.l + w, r.t + w, r.r - w, r.b - w};
        if (!in.empty()) {
            auto q = ring({in.l, in.t, in.r + 1, in.b + 1}, 1 - 2 * w);
            polyFill(d, {q}, d->brush, 1);
            fillMask(m, {q}, false, 0);
        }
        Paint k;
        k.c = pixS(d, d->pen->color);
        paintMask(d, m, k, d->rop2);
        return;
    }
    // The normal pen lies on the edge, half of it outside.
    polyFill(d, {p}, d->brush, 1);
    if (!pen) return;
    if (w == 1) {
        p.push_back(p[0]);
        strokePts(d, p);
        return;
    }
    // a, z: the thickness outside and inside
    int a = w / 2, z = w - a;
    Mask m(limit(d, {r.l - a, r.t - a, r.r + z, r.b + z}));
    fillMask(m, {ring({r.l - a, r.t - a, r.r + z, r.b + z}, w)}, false);
    Rc in{r.l + z, r.t + z, r.r - a, r.b - a};
    if (!in.empty()) {
        // no rounding left at the inner corners: take a plain box
        if (ew < r.w() && eh < r.h() && ew - w < 2 && eh - w < 2)
            fillMask(m, {{{in.l, in.t}, {in.r, in.t}, {in.r, in.b}, {in.l, in.b}}}, false, 0);
        else
            fillMask(m, {ring(in, -w)}, false, 0);
    }
    Paint k;
    k.c = pixS(d, d->pen->color);
    paintMask(d, m, k, d->rop2);
}

// A rectangle, r in device units.
static void rectangle(DC *d, Rc r) {
    // One dot: Windows paints nothing.
    if (r.w() == 1 && r.h() == 1) return;
    if (d->pen->style == 5) r.r--, r.b--;
    if (r.empty() || !d->s) return; // without a pen the last column and row stay out
    int w = d->pen->style == 5 ? 0 : penW(d);
    // A thick pen lies on the edge, except with style 6, where it stays inside.
    if (d->pen->style != 6 && w > 1) {
        r.l -= w / 2;
        r.t -= w / 2;
        r.r += (w - 1) / 2;
        r.b += (w - 1) / 2;
    }
    // put: fills a rectangle. First the inside with the brush, then the frame.
    Rc in{r.l + w, r.t + w, r.r - w, r.b - w};
    auto put = [&](Rc q, const Paint &p) {
        q = limit(d, q);
        if (q.empty()) return;
        Mask m(q);
        std::fill(m.m.begin(), m.m.end(), 1);
        paintMask(d, m, p, d->rop2);
    };
    put(in, paintOf(d, d->brush));
    // thin pens with dashes
    if (w == 1 && d->pen->style && d->pen->style < 5) {
        strokePts(d, {{r.l, r.t}, {r.r - 1, r.t}, {r.r - 1, r.b - 1}, {r.l, r.b - 1}, {r.l, r.t}});
        return;
    }
    if (w) {
        Paint p;
        p.c = pixS(d, d->pen->color);
        // Four bars that do not overlap, for the sake of rop2.
        put({r.l, r.t, r.r, std::min(r.t + w, r.b)}, p);
        put({r.l, std::max(r.b - w, r.t + w), r.r, r.b}, p);
        put({r.l, r.t + w, std::min(r.l + w, r.r), r.b - w}, p);
        put({std::max(r.r - w, r.l + w), r.t + w, r.r, r.b - w}, p);
    }
}

// ---- Pictures

// Copies `from` on the surface src to `to` in the DC, see gdi.h.
void blit(DC *d, Rc to, Surf *src, Rc from, u32 rop, u32 srcBk) {
    if (!d->s || !src) return;
    // Mirrored rectangles are put in order. mx, my: the copy itself has to be mirrored, left to right or
    // upside down.
    bool mx = to.r < to.l, my = to.b < to.t;
    if (mx) std::swap(to.l, to.r);
    if (my) std::swap(to.t, to.b);
    if (from.r < from.l) {
        std::swap(from.l, from.r);
        mx = !mx;
    }
    if (from.b < from.t) {
        std::swap(from.t, from.b);
        my = !my;
    }
    if (to.empty() || from.empty()) return;
    Rc box = limit(d, to);
    if (to.w() == from.w() && to.h() == from.h() && !mx && !my)
        // Without stretching nothing is copied from beyond the edge of the source.
        box = isect(box, Rc{0, 0, src->w, src->h}.off(to.l - from.l, to.t - from.t));
    if (box.empty()) return;
    // conv: from monochrome to colors, 0 becomes the text color, 1 the background. down: the other way round.
    bool dm = d->s->mono, conv = src->mono && !dm, down = !src->mono && dm;
    u32 t = pix(d, d->text), k = pix(d, d->bk);
    int w = box.w(), h = box.h();
    // S: the source, cut out, stretched and converted, as large as box. Because of this copy source and
    // destination may overlap.
    vector<u32> S((size_t)w * h);
    bool same1 = to.w() == from.w() && to.h() == from.h() && !mx && !my;
    // xs: the source column for each column
    vector<int> xs(w);
    for (int x = 0; x < w; x++) {
        int q = box.l + x - to.l;
        xs[x] = same1 ? from.l + q
                : mx  ? from.r - 1 - shapes::lines(q, from.w(), to.w(), false).first
                      : from.l + shapes::lines(q, from.w(), to.w(), false).first;
    }
    // When a two-color picture shrinks, black on white (stretch mode 1) keeps thin black lines and white on
    // black (2) thin white ones: all dots that fall together count. With mode 3 lines are left out.
    bool merge = src->mono && !same1 && d->stretch != 3 && (from.w() > to.w() || from.h() > to.h());
    for (int y = 0; y < h; y++) {
        int q = box.t + y - to.t;
        // ln: the source lines for this line, from first to before second
        auto ln = same1 ? std::make_pair(q, q + 1) : shapes::lines(q, from.h(), to.h(), true);
        if (my) ln = {from.h() - ln.second, from.h() - ln.first};
        int sy = from.t + (my ? ln.second - 1 : ln.first);
        if (sy < 0 || sy >= src->h) continue;
        const u32 *in = src->row(sy);
        u32 *o = &S[(size_t)y * w];
        for (int x = 0; x < w; x++) {
            int sx = xs[x];
            if (sx < 0 || sx >= src->w) continue;
            u32 v = in[sx];
            if (merge) {
                int X = box.l + x - to.l;
                auto cn = shapes::lines(X, from.w(), to.w(), false);
                if (mx) cn = {from.w() - cn.second, from.w() - cn.first};
                for (int j = std::max(0, from.t + ln.first); j < std::min(from.t + ln.second, src->h); j++)
                    for (int i = std::max(0, from.l + cn.first); i < std::min(from.l + cn.second, src->w);
                        i++)
                        if (d->stretch == 2)
                            v |= src->row(j)[i];
                        else
                            v &= src->row(j)[i];
            }
            o[x] = conv ? (v ? k : t) : down ? (v == srcBk ? 0xffffff : 0) : v;
        }
    }
    // combine with what is there
    u8 r = rop >> 16;
    Paint p = paintOf(d, d->brush);
    bool needP = (r >> 4) != (r & 15);
    each(d, box, [&](Rc q) {
        for (int y = q.t; y < q.b; y++) {
            u32 *o = d->s->row(y);
            const u32 *in = &S[(size_t)(y - d->oy - box.t) * w] - box.l - d->ox;
            if (r == 0xcc)
                memcpy(o + q.l, in + q.l, q.w() * 4);
            else
                for (int x = q.l; x < q.r; x++)
                    o[x] = rop3(r, needP && !p.none ? p.at(x, y) : 0, in[x], o[x]);
        }
    });
}

// Icons and cursors: AND with a, then XOR with b. The colors must be black and white, as a is monochrome.
void maskDraw(DC *d, int x, int y, Surf *a, Surf *b) {
    u32 t = d->text, k = d->bk;
    d->text = 0;
    d->bk = 0xffffff;
    Rc r{x, y, x + a->w, y + a->h}, f{0, 0, a->w, a->h};
    blit(d, r, a, f, 0x8800c6);
    blit(d, r, b, f, 0x660046);
    d->text = t;
    d->bk = k;
}

// a number in memory, low byte first, 2 or 4 bytes
static u16 le(const u8 *p) {
    return p[0] | p[1] << 8;
}

static u32 le4(const u8 *p) {
    return le(p) | (u32)le(p + 2) << 16;
}

// Bytes of a DIB header with its color table. A header of 12 bytes is the old one of OS/2, whose table has 3
// bytes per color, else 4. The number of colors is at offset 32, 0 for all that the depth allows. With
// compression 3 (offset 16) three masks follow.
u32 dibColors(const u8 *h) {
    u32 n = le4(h);
    if (n == 12) {
        int b = le(h + 10);
        return 12 + (b <= 8 ? 3 << b : 0);
    }
    int b = le(h + 14);
    u32 used = n >= 36 ? le4(h + 32) : 0;
    return n + 4 * (b <= 8 ? (used && used <= (1u << b) ? used : 1u << b) : used) +
           (b > 8 && n >= 20 && le4(h + 16) == 3 ? 12 : 0);
}

// The color table as 00RRGGBB, filled up to all values that a dot can have. Empty for more than 8 bits per
// dot.
static vector<u32> dibTable(const u8 *h, DC *d, int usage) {
    vector<u32> v;
    u32 n = le4(h);
    int b = n == 12 ? le(h + 10) : le(h + 14);
    if (b > 8) return v;
    int cnt = 1 << b;
    if (n >= 36 && le4(h + 32) && (int)le4(h + 32) < cnt) cnt = le4(h + 32);
    const u8 *q = h + n;
    for (int i = 0; i < cnt; i++) {
        // usage 1 (DIB_PAL_COLORS): words that are indexes into the DC's palette
        if (usage == 1) {
            u32 k = le(q + i * 2);
            v.push_back(d && d->pal && k < d->pal->pal.size() ? d->pal->pal[k] & 0xffffff : 0);
        } else if (n == 12)
            v.push_back(q[i * 3 + 2] << 16 | q[i * 3 + 1] << 8 | q[i * 3]);
        else
            v.push_back(q[i * 4 + 2] << 16 | q[i * 4 + 1] << 8 | q[i * 4]);
    }
    v.resize(1 << b);
    return v;
}

// see gdi.h
std::shared_ptr<Surf> dibSurf(const u8 *h, const u8 *bits, DC *d, int usage, bool *mono) {
    u32 n = le4(h);
    int w = n == 12 ? le(h + 4) : (s32)le4(h + 4), ht = n == 12 ? le(h + 6) : (s32)le4(h + 8),
        b = n == 12 ? le(h + 10) : le(h + 14);
    u32 comp = n == 12 ? 0 : le4(h + 16);
    // A negative height means that the first line is the top one.
    bool top = ht < 0;
    if (top) ht = -ht;
    if (w <= 0 || ht <= 0 || w > 32000 || ht > 32000) return nullptr;
    vector<u32> t = dibTable(h, d, usage);
    // Black and white in this order: the callers then make a monochrome bitmap of it.
    if (mono) *mono = b == 1 && t[0] == 0 && t[1] == 0xffffff;
    auto s = std::make_shared<Surf>(w, ht);
    // lines are filled up to 4 bytes
    int pitch = ((w * b + 31) / 32) * 4;
    // Compressed: 1 = RLE8, 2 = RLE4. Pairs of bytes: a count and a value (for RLE4 two colors that take
    // turns). Count 0 is a sign: 0 end of the line, 1 end of the picture, 2 move by x, y, else so many single
    // dots, filled up to an even number of bytes.
    if (comp == 1 || comp == 2) {
        int x = 0, y = 0;
        const u8 *p = bits;
        for (;;) {
            int c0 = *p++, v = *p++;
            auto put = [&](int i) {
                if (x < w && y < ht) s->row(ht - 1 - y)[x] = t[i & (t.size() - 1)];
                x++;
            };
            if (c0) {
                for (int i = 0; i < c0; i++) put(comp == 1 ? v : i & 1 ? v & 15 : v >> 4);
            } else if (v == 0) {
                x = 0;
                if (++y >= ht) break;
            } else if (v == 1)
                break;
            else if (v == 2) {
                x += *p++;
                y += *p++;
            } else {
                const u8 *q = p;
                for (int i = 0; i < v; i++) put(comp == 1 ? q[i] : i & 1 ? q[i / 2] & 15 : q[i / 2] >> 4);
                p += ((comp == 1 ? v : (v + 1) / 2) + 1) & ~1;
            }
        }
        return s;
    }
    // not compressed
    for (int y = 0; y < ht; y++) {
        const u8 *q = bits + (size_t)pitch * (top ? y : ht - 1 - y);
        u32 *o = s->row(y);
        switch (b) {
        case 1:
            for (int x = 0; x < w; x++) o[x] = t[q[x >> 3] >> (7 - (x & 7)) & 1];
            break;
        case 4:
            for (int x = 0; x < w; x++) o[x] = t[x & 1 ? q[x >> 1] & 15 : q[x >> 1] >> 4];
            break;
        case 8:
            for (int x = 0; x < w; x++) o[x] = t[q[x]];
            break;
        // 5 bits per color
        case 16:
            for (int x = 0; x < w; x++) {
                u16 v = le(q + x * 2);
                o[x] = (v >> 10 & 31) << 19 | (v >> 5 & 31) << 11 | (v & 31) << 3;
            }
            break;
        case 24:
            for (int x = 0; x < w; x++) o[x] = q[x * 3 + 2] << 16 | q[x * 3 + 1] << 8 | q[x * 3];
            break;
        case 32:
            for (int x = 0; x < w; x++) o[x] = le4(q + x * 4) & 0xffffff;
            break;
        }
    }
    return s;
}

// ---- Fonts: the .FON files of the Windows folder and TrueType

// A bitmap font as it is in the file. p points to its header; the offsets used here and in realize():
//    0  version, 200h or 300h     76  internal leading       88  height         96  last character
//   66  type, bit 0 = vector      78  external leading       90  pitch, family  97  default character - first
//   74  ascent                    83  weight                 91  average width  98  space - first
//   80  italic                    85  character set          93  widest         105 offset of the name
//                                 86  width, 0 = variable    95  first character
struct Fnt {
    const u8 *p;
    string face;

    u32 at(int o, int n) const {
        u32 v = 0;
        memcpy(&v, p + o, n);
        return v;
    }

    int height() const { return at(88, 2); }

    int il() const { return at(76, 2); }

    u8 charset() const { return p[85]; }
};

// all bitmap fonts, filled by gdiInit()
static vector<Fnt> fnts;

// A bitmap font in use. k, kx: how many times larger it is drawn. bold and ital are imitated: a second dot to
// the right, and a slant.
struct RFont : Font {
    Fnt f;
    int k = 1, kx = 1;
    bool bold, ital;
    std::map<int, Glyph> g;

    const Glyph &glyph(u8 ch) override {
        auto it = g.find(ch);
        if (it != g.end()) return it->second;
        Glyph &o = g[ch];
        // A character the font does not have shows the default one.
        int first = f.p[95], last = f.p[96];
        int i = ch >= first && ch <= last ? ch - first : f.p[97];
        // The table of widths and offsets of the pictures begins at 148 (version 3, entries of 6 bytes) or
        // 118 (4).
        bool v3 = f.at(0, 2) >= 0x300;
        const u8 *e = f.p + (v3 ? 148 + i * 6 : 118 + i * 4);
        int w = le(e);
        u32 off = v3 ? le4(e + 2) : le(e + 2);
        int H = f.height();
        int slant = ital ? H / 4 : 0;
        o.w = (w + slant + bold) * kx;
        o.h = H * k;
        o.adv = w * kx + bold;
        o.a.assign((size_t)o.w * o.h, 0);
        // The picture is stored in columns of 8 dots: first the left column from top to bottom, then the
        // next.
        for (int y = 0; y < o.h; y++) {
            int sy = y / k, sh = ital ? (H - 1 - sy) / 4 : 0;
            for (int x = 0; x < w; x++)
                if (f.p[off + (x >> 3) * H + sy] >> (7 - (x & 7)) & 1)
                    for (int q = 0; q < kx + bold; q++) {
                        int X = (x + sh) * kx + q;
                        if (X < o.w) o.a[(size_t)y * o.w + X] = 255;
                    }
        }
        return o;
    }
};

// The font that WIN.INI puts in the place of another ([FontSubstitutes]). The two old names always work.
static string subst(const string &f) {
    string v = iniGet("WIN.INI", "FontSubstitutes", f, "");
    if (v.empty()) {
        if (same(f, "Helv")) return "MS Sans Serif";
        if (same(f, "Tms Rmn")) return "MS Serif";
        return f;
    }
    return v;
}

// Finds the font that comes closest to what a program asks for and makes it. height as in LOGFONT but in
// dots: a positive one is the cell, a negative one the characters without internal leading. width is in dots,
// 0 for the natural one. Never fails. The result is kept, as programs select the same few fonts all the time.
static Font *realize(const LogFont &l0, int height, int width) {
    LogFont l = l0;
    char key[200];
    snprintf(key, 200, "%s|%d|%d|%d|%d|%d|%d|%d|%d", upper(l.face).c_str(), height, width, l.weight, l.italic,
        l.under, l.strike, l.charset, l.pitch);
    static std::map<string, Font *> cache;
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    // no height given
    if (!height) height = -16;
    int want = abs(height);
    string face = subst(l.face);
    auto known = [&](const string &f) {
        for (auto &x : fnts)
            if (same(x.face, f)) return true;
        for (auto &x : ttFonts())
            if (same(x.family, f)) return true;
        return false;
    };
    // A font of signs only comes when it is asked for with its character set (2); " " is a name nothing has.
    // Terminal has the character set 255 and is treated the same way.
    bool sym = l.charset == 2;
    if (!l.charset && !same(face, "Symbol")) {
        for (auto &x : ttFonts())
            if (x.symbol && same(x.family, face)) face = " ";
        if (same(face, "Terminal")) face = " ";
    }
    // There is no such font. Choose one by character set (255 = OEM), fixed width, and family: 10h Roman,
    // 30h Modern. Up to 20 dots a bitmap font, above a TrueType one. A name without a family gives Times New
    // Roman.
    if (!known(face)) {
        bool big = want > 20;
        int fam = l.pitch & 0xf0;
        if (l.charset == 255)
            face = "Terminal";
        else if (sym)
            face = "Symbol";
        else if ((l.pitch & 3) == 1 || fam == 0x30)
            face = big ? "Courier New" : "Courier";
        else if (face == " ")
            face = "MS Sans Serif";
        else if (fam == 0x10)
            face = big ? "Times New Roman" : "MS Serif";
        else if (!fam && !face.empty() && face != " " && known("Times New Roman"))
            face = "Times New Roman";
        else
            face = big ? "Arial" : "MS Sans Serif";
        if (!known(face)) face = "System";
    }
    // The best size among the bitmap fonts. Too small costs 2 per dot and too large 40, so nearly always the
    // next smaller one.
    const Fnt *best = nullptr;
    int score = 1 << 30, bestH = 0;
    for (auto &x : fnts)
        if (same(x.face, face)) {
            int h = height > 0 ? x.height() : x.height() - x.il();
            int s = h <= want ? (want - h) * 2 : (h - want) * 40;
            // Terminal has sizes that differ only in width.
            if (width && same(face, "Terminal")) s += abs((int)x.at(86, 2) - width) * 10;
            if (s < score) {
                score = s;
                best = &x;
                bestH = h;
            }
        }
    // the TrueType file with the right style: bold counts more than italic
    const TTInfo *tt = nullptr;
    int ts = 99;
    for (auto &x : ttFonts())
        if (same(x.family, face)) {
            int s = (x.bold != (l.weight > 550)) * 2 + (x.italic != !!l.italic);
            if (s < ts) {
                ts = s;
                tt = &x;
            }
        }
    Font *o = nullptr;
    // TrueType is taken when no bitmap font fits within 2 dots.
    if (tt && (!best || score > 4))
        o = ttMake(*tt, height < 0 ? want : ttEmFor(*tt, want), width, l.weight > 550, l.italic);
    if (!o) {
        if (!best) best = &fnts[0];
        RFont *r = new RFont;
        r->f = *best;
        // A bitmap font grows by whole factors only. System and Fixedsys never do.
        r->k = std::clamp(bestH ? want / bestH : 1, 1, 8);
        if (same(face, "System") || same(face, "Fixedsys")) r->k = 1;
        r->kx = r->k;
        r->bold = l.weight > 550 && best->at(83, 2) < 600;
        r->ital = l.italic && !best->p[80];
        Metrics &m = r->m;
        int k = r->k;
        m.h = best->height() * k;
        m.asc = best->at(74, 2) * k;
        m.desc = m.h - m.asc;
        m.il = best->il() * k;
        m.el = best->at(78, 2) * k;
        m.avg = best->at(91, 2) * k + r->bold;
        m.max = best->at(93, 2) * k + r->bold;
        m.weight = r->bold ? 700 : best->at(83, 2);
        m.italic = l.italic;
        m.first = best->p[95];
        m.last = best->p[96];
        m.def = m.first + best->p[97];
        m.brk = m.first + best->p[98];
        m.pitch = best->p[90];
        m.charset = best->charset();
        m.over = r->bold;
        m.face = best->face;
        o = r;
    }
    // Underline and strikeout do not change the characters; glyphs() draws the bars.
    o->m.under = l.under;
    o->m.strike = l.strike;
    return cache[key] = o;
}

// The heights of stock fonts are in dots already and ignore the mapping. For others 0 must stay 0 (default
// size) and a negative height stay negative.
Font *fontOf(DC *d) {
    LogFont &l = d->font->lf;
    return realize(l,
        d->font->stock ? l.h
        : l.h < 0      ? -std::max(1, dh(d, l.h))
                       : dh(d, l.h),
        d->font->stock ? 0
        : l.w          ? dw(d, l.w)
                       : 0);
}

int textWidth(DC *d, const string &s) {
    Font *f = fontOf(d);
    int w = 0;
    for (u8 x : s) w += f->glyph(x).adv;
    return w;
}

// SetTextJustification: the dots that the spaces in s get in addition
static int breaks(DC *d, const string &s) {
    if (!d->brkN || !d->brk) return 0;
    int n = std::count(s.begin(), s.end(), ' ');
    return n * dw(d, d->brk) / d->brkN;
}

// Draws characters at x, y (top left corner of the first cell, device units), without background. dx: the
// distances between characters or null. clip is on the surface.
static void glyphs(DC *d, int x, int y, const string &s, u32 cr, const int *dx, const Rgn &clip) {
    Font *f = fontOf(d);
    u32 c0 = pixS(d, cr);
    bool mono = d->s->mono;
    // X, Y: the place on the surface; ex: additional space, which can be negative
    int X = x + d->ox, Y = y + d->oy, ex = d->extra ? dw(d, d->extra) * (d->extra < 0 ? -1 : 1) : 0,
        start = X;
    Rc cb = clip.box();
    for (size_t i = 0; i < s.size(); i++) {
        const Glyph &g = f->glyph(s[i]);
        Rc r{X + g.x, Y + g.y, X + g.x + g.w, Y + g.y + g.h};
        if (!g.a.empty() && !isect(r, cb).empty())
            for (auto &q : clip.v) {
                Rc z = isect(q, r);
                for (int yy = z.t; yy < z.b; yy++) {
                    u32 *o = d->s->row(yy);
                    const u8 *a = &g.a[(size_t)(yy - r.t) * g.w] - r.l;
                    for (int xx = z.l; xx < z.r; xx++)
                        // v: how much ink. TrueType edges are mixed with what is there; a monochrome picture
                        // takes a dot from the middle on.
                        if (u32 v = a[xx]) {
                            if (v == 255 || mono) {
                                if (v >= 128) o[xx] = c0;
                            } else {
                                u32 D = o[xx];
                                auto m = [&](int sh) {
                                    int p = c0 >> sh & 255, q = D >> sh & 255;
                                    return (u32)(q + (p - q) * (int)v / 255) << sh;
                                };
                                o[xx] = m(16) | m(8) | m(0);
                            }
                        }
                }
            }
        if (dx)
            X += dx[i];
        else {
            X += g.adv + ex;
            if (s[i] == ' ' && d->brkN) X += dw(d, d->brk) / d->brkN;
        }
    }
    // a bar under or through the text, thicker for large fonts
    auto bar = [&](int yy) {
        for (auto &q : clip.v) {
            Rc z = isect(q, {start, yy, X, yy + std::max(1, f->m.h / 18)});
            for (int b = z.t; b < z.b; b++) std::fill(d->s->row(b) + z.l, d->s->row(b) + z.r, c0);
        }
    };
    if (f->m.under) bar(Y + f->m.asc + 1);
    if (f->m.strike) bar(Y + f->m.asc * 2 / 3);
}

void textAt(DC *d, int x, int y, const string &s, u32 c0) {
    if (!d->s) return;
    d->s->dirty = true;
    glyphs(d, x, y, s, c0, nullptr, clipOf(d));
}

// The whole of TextOut. x and y are logical, rc and dx in device units. fl: 2 fills rc with the background
// color, 4 clips the text to it (ETO_OPAQUE, ETO_CLIPPED).
void textOut(DC *d, int x, int y, const string &s, int fl, const Rc *rc, const int *dx) {
    if (!d->s) return;
    Font *f = fontOf(d);
    // TA_UPDATECP: the text begins at the current position, whatever x and y say
    if (d->align & 1) {
        x = d->px;
        y = d->py;
    }
    int X = x, Y = y;
    lp2dp(d, X, Y);
    // w: the width of the whole text
    int w = 0;
    if (dx)
        for (size_t i = 0; i < s.size(); i++) w += dx[i];
    else
        w = textWidth(d, s) + breaks(d, s) +
            (int)s.size() * (d->extra ? dw(d, d->extra) * (d->extra < 0 ? -1 : 1) : 0);
    // Alignment. Across: 0 left, 2 right, 6 center. Down: 0 top, 8 bottom, 24 baseline.
    int ha = d->align & 6, va = d->align & 24;
    if (ha == 2)
        X -= w;
    else if (ha == 6)
        X -= w / 2;
    if (va == 24)
        Y -= f->m.asc;
    else if (va == 8)
        Y -= f->m.h;
    Rgn clip = clipOf(d);
    d->s->dirty = true;
    if (rc && (fl & 4)) clip = combine(clip, Rgn(rc->off(d->ox, d->oy)), 1);
    auto fill = [&](Rc r) {
        u32 k = pixS(d, d->bk);
        r = r.off(d->ox, d->oy);
        for (Rc q : clip.v) {
            q = isect(q, r);
            for (int yy = q.t; yy < q.b; yy++) std::fill(d->s->row(yy) + q.l, d->s->row(yy) + q.r, k);
        }
    };
    if (rc && (fl & 2)) fill(*rc);
    // An opaque background covers the cells of the text.
    if (d->bkmode == 2 && !s.empty()) fill({X, Y, X + w, Y + f->m.h});
    glyphs(d, X, Y, s, d->text, dx, clip);
    // Move the current position behind the text; to its start if it is right aligned, not at all if centered.
    if (d->align & 1) {
        int lx = X + (ha == 2 ? 0 : w), ly = 0;
        dp2lp(d, lx, ly);
        if (ha != 6) d->px = lx;
    }
}

// ---- Start: stock objects and the bitmap fonts

// Reads the fonts and creates the objects. Called once, before any program runs.
void gdiInit() {
    // The fonts keep pointing into the files, so these stay in memory.
    static vector<vector<u8>> keep;
    for (const char *n : {"VGASYS.FON", "VGAFIX.FON", "VGAOEM.FON", "SSERIFE.FON", "SERIFE.FON", "COURE.FON",
             "SMALLE.FON", "SYMBOLE.FON"}) {
        string h;
        if (!hostPath(string("C:\\WINDOWS\\SYSTEM\\") + n, h)) {
            lg("font file %s is missing", n);
            continue;
        }
        FILE *f = fopen(h.c_str(), "rb");
        vector<u8> b(4 << 20);
        b.resize(fread(b.data(), 1, b.size(), f));
        fclose(f);
        keep.push_back(b);
        const u8 *p = keep.back().data();
        // A .FON file is a library in the NE format whose resources are the fonts. ne: its header (its place
        // is at offset 60), r: the table of resources, whose first word says by how much offsets are shifted.
        u32 ne = le4(p + 60), r = ne + le(p + ne + 0x24);
        int sh = le(p + r);
        const u8 *q = p + r + 2;
        while (le(q)) {
            // a group: type, count, 4 bytes unused; then 12 bytes for each resource, the first word is its
            // place
            int t = le(q), cnt = le(q + 2);
            q += 8;
            while (cnt--) {
                // 8008h: a font
                if (t == 0x8008) {
                    Fnt x;
                    x.p = p + ((u32)le(q) << sh);
                    // no vector fonts
                    if (!(le(x.p + 66) & 1)) {
                        x.face = (const char *)x.p + le4(x.p + 105);
                        fnts.push_back(x);
                    }
                }
                q += 12;
            }
        }
    }
    if (fnts.empty()) {
        fprintf(stderr, "No fonts: C:\\WINDOWS\\SYSTEM\\VGASYS.FON is needed\n");
        exit(1);
    }
    // Stock objects, by number: brushes 0 white to 4 black, 5 none; pens 6 white, 7 black, 8 none; fonts 10
    // to 14 and 16; 15 the palette.
    auto add = [&](int i, OP o) {
        o->stock = true;
        stock[i] = addObj(o);
    };
    static const u32 g[] = {0xffffff, 0xc0c0c0, 0x808080, 0x404040, 0};
    for (int i = 0; i < 5; i++) {
        OP o = std::make_shared<Obj>(OBrush);
        o->color = g[i];
        add(i, o);
    }
    {
        OP o = std::make_shared<Obj>(OBrush);
        o->style = 1;
        add(5, o);
    }
    {
        OP o = std::make_shared<Obj>(OPen);
        o->color = 0xffffff;
        add(6, o);
    }
    add(7, std::make_shared<Obj>(OPen));
    {
        OP o = std::make_shared<Obj>(OPen);
        o->style = 5;
        o->color = 0xffffff;
        add(8, o);
    }
    // i: number, h: cell height, cs: character set, pitch: pitch and family
    auto fnt = [&](int i, const char *face, int h, int cs, int pitch, int weight) {
        OP o = std::make_shared<Obj>(OFont);
        o->lf.face = face;
        o->lf.h = h;
        o->lf.charset = cs;
        o->lf.pitch = pitch;
        o->lf.weight = weight;
        add(i, o);
    };
    fnt(10, "Terminal", 12, 255, 0x31, 400);
    fnt(11, "Courier", 13, 0, 1, 400);
    fnt(12, "Helv", 13, 0, 2, 400);
    fnt(13, "System", 16, 0, 0x22, 700);
    fnt(14, "System", 16, 0, 0x22, 700);
    fnt(16, "Fixedsys", 15, 0, 0x31, 400);
    // the 20 colors that Windows itself uses on a screen with 256
    {
        OP o = std::make_shared<Obj>(OPal);
        static const u32 p[20] = {0, 0x800000, 0x8000, 0x808000, 0x80, 0x800080, 0x8080, 0xc0c0c0, 0xc0dcc0,
            0xa6caf0, 0xfffbf0, 0xa0a0a4, 0x808080, 0xff0000, 0xff00, 0xffff00, 0xff, 0xff00ff, 0xffff,
            0xffffff};
        o->pal.assign(p, p + 20);
        add(15, o);
    }
    screenSurf = std::make_shared<Surf>(scrW, scrH);
    std::fill(screenSurf->px.begin(), screenSurf->px.end(), 0xc0c0c0);
}

// ---- The functions

// D(i): the DC in argument i as d; the function returns 0 if there is none. PT: two words as one result.
#define D(i)                                                                                                 \
    DC *d = dcOf(a[i]);                                                                                      \
    if (!d) return 0
#define PT(x, y) ((u32)(u16)(y) << 16 | (u16)(x))

API(GDI, SelectObject, "ww") {
    return selectObj(a[0], a[1]);
}

// Programs also delete DCs with it.
API(GDI, DeleteObject, "w") {
    if (dcs.count(a[0])) {
        freeDC(a[0]);
        return 1;
    }
    bool ok = obj(a[0]) != nullptr;
    deleteObj(a[0]);
    return ok;
}

API(GDI, GetStockObject, "w") {
    return stockObj(a[0]);
}

API(GDI, IsGDIObject, "w") {
    return obj(a[0]) != nullptr || dcs.count(a[0]);
}

// A new origin counts from the next time the brush is selected, so there is nothing to do here.
API(GDI, UnrealizeObject, "w") {
    return 1;
}

// Brushes. Styles and hatches are the numbers of Windows, see Obj in gdi.h.
API(GDI, CreateSolidBrush, "l") {
    return makeBrush(a[0]);
}

API(GDI, CreateHatchBrush, "wl") {
    u16 h = makeBrush(a[1]);
    OP o = obj(h);
    o->style = 2;
    o->hatch = a[0];
    return h;
}

API(GDI, CreatePatternBrush, "w") {
    // A pattern has at most 8 x 8 dots, taken from the top left corner of the bitmap.
    OP b = obj(a[0], OBitmap);
    if (!b) return 0;
    OP o = std::make_shared<Obj>(OBrush);
    o->style = 3;
    auto s = std::make_shared<Surf>(std::min(b->bmp->w, 8), std::min(b->bmp->h, 8), b->bmp->mono);
    for (int y = 0; y < s->h; y++) memcpy(s->row(y), b->bmp->row(y), s->w * 4);
    o->bmp = s;
    return addObj(o);
}

// The handle is a memory block with a DIB in it: header, colors, dots.
API(GDI, CreateDIBPatternBrush, "ww") {
    FP p = glock(a[0]);
    if (!p) return 0;
    const u8 *h = gp(p);
    OP o = std::make_shared<Obj>(OBrush);
    o->style = 5;
    bool m = false;
    o->bmp = dibSurf(h, h + dibColors(h), nullptr, a[1], &m);
    if (!o->bmp) return 0;
    o->bmp->mono = m;
    return addObj(o);
}

// LOGBRUSH: style, color (long), hatch. For a pattern (3) the last word is the bitmap.
API(GDI, CreateBrushIndirect, "p") {
    int st = r16(a[0]);
    if (st == 3) {
        return GDI_CreatePatternBrush(*[&] {
            static Args b;
            b.v[0] = r16(a[0] + 6);
            return &b;
        }());
    }
    u16 h = makeBrush(r32(a[0] + 2));
    obj(h)->style = st;
    obj(h)->hatch = r16(a[0] + 6);
    return h;
}

API(GDI, CreatePen, "wwl") {
    return makePen(a[0], a.s(1), a[2]);
}

// LOGPEN: style, width as a POINT whose y does not count, color
API(GDI, CreatePenIndirect, "p") {
    return makePen(r16(a[0]), (s16)r16(a[0] + 2), r32(a[0] + 6));
}

// LOGFONT, 50 bytes: height, width, angle, angle of the characters, weight (words), eight bytes, the name
// (32).
static LogFont getLf(FP p) {
    LogFont l;
    l.h = (s16)r16(p);
    l.w = (s16)r16(p + 2);
    l.esc = (s16)r16(p + 4);
    l.weight = r16(p + 8);
    l.italic = r8(p + 10);
    l.under = r8(p + 11);
    l.strike = r8(p + 12);
    l.charset = r8(p + 13);
    l.out = r8(p + 14);
    l.clip = r8(p + 15);
    l.quality = r8(p + 16);
    l.pitch = r8(p + 17);
    l.face = gstr(p + 18, 32);
    return l;
}

static void putLf(u8 *q, const LogFont &l) {
    memset(q, 0, 50);
    s16 v[5] = {(s16)l.h, (s16)l.w, (s16)l.esc, 0, (s16)l.weight};
    memcpy(q, v, 10);
    u8 b[8] = {l.italic, l.under, l.strike, l.charset, l.out, l.clip, l.quality, l.pitch};
    memcpy(q + 10, b, 8);
    strncpy((char *)q + 18, l.face.c_str(), 31);
}

API(GDI, CreateFontIndirect, "p") {
    OP o = std::make_shared<Obj>(OFont);
    o->lf = getLf(a[0]);
    return addObj(o);
}

API(GDI, CreateFont, "wwwwwwwwwwwwwp") {
    OP o = std::make_shared<Obj>(OFont);
    LogFont &l = o->lf;
    l.h = a.s(0);
    l.w = a.s(1);
    l.esc = a.s(2);
    l.weight = a[4];
    l.italic = a[5];
    l.under = a[6];
    l.strike = a[7];
    l.charset = a[8];
    l.out = a[9];
    l.clip = a[10];
    l.quality = a[11];
    l.pitch = a[12];
    l.face = gstr(a[13], 32);
    return addObj(o);
}

// Fills in the structure that describes the object: LOGPEN, LOGBRUSH, LOGFONT, BITMAP, or the size of a
// palette. Returns the number of bytes.
API(GDI, GetObject, "wwp") {
    OP o = obj(a[0]);
    if (!o) return 0;
    u8 b[64];
    memset(b, 0, 64);
    int n = 0;
    auto p2 = [&](int i, u16 v) {
        memcpy(b + i, &v, 2);
    };
    auto p4 = [&](int i, u32 v) {
        memcpy(b + i, &v, 4);
    };
    switch (o->type) {
    case OPen:
        p2(0, o->style);
        p2(2, o->width);
        p4(6, o->color);
        n = 10;
        break;
    case OBrush:
        p2(0, o->style);
        p4(2, o->color);
        p2(6, o->hatch);
        n = 8;
        break;
    case OFont:
        putLf(b, o->lf);
        n = 50;
        break;
    // BITMAP: type 0, width, height, bytes per line, planes, bits per dot, pointer to the dots (only WinG)
    case OBitmap:
        p2(2, o->bmp->w);
        p2(4, o->bmp->h);
        p2(6, o->bmp->dib    ? o->bmp->dib->pitch
              : o->bmp->mono ? (o->bmp->w + 15) / 16 * 2
                             : (o->bmp->w * 3 + 1) & ~1);
        b[8] = 1;
        b[9] = o->bmp->dib ? 8 : o->bmp->mono ? 1 : 24;
        if (o->bmp->dib) p4(10, glock(o->bmp->dib->mem));
        n = 14;
        break;
    case OPal:
        p2(0, o->pal.size());
        n = 2;
        break;
    }
    if (!HI(a[2])) return 0;
    n = std::min<int>(n, a[1]);
    if (n) memcpy(gp(a[2], n), b, n);
    // for a font only up to the end of its name
    return o->type == OFont ? std::min<int>(n, 19 + o->lf.face.size()) : n;
}

// Calls the program's function for each pen (type 1) or brush (2) that the display has: solid ones in 16
// colors.
API(GDI, EnumObjects, "wwpp") {
    D(0);
    static u16 seg = galloc(0, 64, 0xffff);
    static const u32 col[] = {0, 0xffffff, 0xff, 0xff00, 0xff0000, 0xffff, 0xff00ff, 0xffff00, 0x80, 0x8000,
        0x800000, 0x8080, 0x800080, 0x808000, 0x808080, 0xc0c0c0};
    u32 r = 0;
    for (u32 x : col) {
        FP p = mk(seg, 0);
        w16(p, 0);
        if (a[1] == 1) {
            w32(p + 2, 1);
            w32(p + 6, x);
        } else {
            w32(p + 2, x);
            w16(p + 6, 0);
        }
        r = callProc(a[2], {HI(p), LO(p), HI(a[3]), LO(a[3])}, cur->inst);
        if (!LO(r)) break;
    }
    return r;
}

// ---- Bitmaps

// An empty bitmap, black. 0 if the size makes no sense.
static u16 blank(int w, int h, bool mono) {
    if (w <= 0 || h <= 0 || (s64)w * h > 200000000) return 0;
    return bitmapFrom(std::make_shared<Surf>(w, h, mono));
}

// Fills a picture from the bytes of a bitmap: lines from the top, each filled up to 2 bytes (a DIB has 4).
// n: how many bytes there are. bpp: 1 or 24, 0 for what the picture has.
static void setBits(Surf &s, const u8 *q, u32 n, int bpp = 0) {
    if (!bpp) bpp = s.mono ? 1 : 24;
    int pitch = (s.w * bpp + 15) / 16 * 2;
    for (int y = 0; y < s.h && (u32)(y + 1) * pitch <= n; y++, q += pitch) {
        u32 *o = s.row(y);
        if (bpp == 1)
            for (int x = 0; x < s.w; x++) o[x] = q[x >> 3] >> (7 - (x & 7)) & 1 ? 0xffffff : 0;
        else
            for (int x = 0; x < s.w; x++) o[x] = q[x * 3 + 2] << 16 | q[x * 3 + 1] << 8 | q[x * 3];
    }
    s.dirty = true;
}

// Every bitmap that is not monochrome gets the depth of our screen. Bits are only taken with 24 bits per dot;
// those for other depths have no known colors.
API(GDI, CreateBitmap, "wwwwp") {
    bool mono = a[2] * a[3] == 1;
    // Without a size there is a bitmap of one dot.
    u16 h = a[0] && a[1] ? blank(a.s(0), a.s(1), mono) : blank(1, 1, true);
    if (h && HI(a[4])) {
        Surf &s = *obj(h)->bmp;
        if (mono || a[3] == 24) {
            int p = (s.w * (mono ? 1 : 24) + 15) / 16 * 2;
            u32 n = p * s.h;
            setBits(s, gp(a[4], std::min(n, limitOf(HI(a[4])) + 1 - LO(a[4]))), n);
        }
    }
    return h;
}

// BITMAP, see GetObject
API(GDI, CreateBitmapIndirect, "p") {
    FP p = a[0];
    bool mono = r8(p + 8) * r8(p + 9) == 1;
    u16 h = blank((s16)r16(p + 2), (s16)r16(p + 4), mono);
    FP b = r32(p + 10);
    if (h && HI(b)) {
        Surf &s = *obj(h)->bmp;
        u32 n = (s.w * (mono ? 1 : 24) + 15) / 16 * 2 * s.h;
        setBits(s, gp(b, 1), n);
    }
    return h;
}

API(GDI, CreateCompatibleBitmap, "www") {
    D(0);
    return blank(a.s(1), a.s(2), d->s && d->s->mono);
}

API(GDI, CreateDiscardableBitmap, "www") {
    D(0);
    return blank(a.s(1), a.s(2), d->s && d->s->mono);
}

API(GDI, SetBitmapBits, "wlp") {
    OP o = obj(a[0], OBitmap);
    if (!o) return 0;
    setBits(*o->bmp, gp(a[2], a[1]), a[1]);
    return a[1];
}

// The bytes as SetBitmapBits takes them. Without a buffer it returns how many there are.
API(GDI, GetBitmapBits, "wlp") {
    OP o = obj(a[0], OBitmap);
    if (!o) return 0;
    Surf &s = *o->bmp;
    int bpp = s.mono ? 1 : 24, pitch = (s.w * bpp + 15) / 16 * 2;
    u32 n = std::min<u32>(a[1], pitch * s.h);
    if (!HI(a[2])) return pitch * s.h;
    if (!n) return 0;
    u8 *q = gp(a[2], n);
    vector<u8> l(pitch);
    // l holds the current line; a program can ask for a part of the last one
    for (u32 i = 0; i < n; i++) {
        if (i % pitch == 0) {
            std::fill(l.begin(), l.end(), 0);
            u32 *in = s.row(i / pitch);
            for (int x = 0; x < s.w; x++)
                if (bpp == 1) {
                    if (in[x]) l[x >> 3] |= 128 >> (x & 7);
                } else {
                    l[x * 3] = in[x];
                    l[x * 3 + 1] = in[x] >> 8;
                    l[x * 3 + 2] = in[x] >> 16;
                }
        }
        q[i] = l[i % pitch];
    }
    return n;
}

// Only a note that programs leave for each other, not the size of the bitmap.
API(GDI, SetBitmapDimension, "www") {
    OP o = obj(a[0], OBitmap);
    if (!o) return 0;
    u32 r = PT(o->dimX, o->dimY);
    o->dimX = a.s(1);
    o->dimY = a.s(2);
    return r;
}

API(GDI, GetBitmapDimension, "w") {
    OP o = obj(a[0], OBitmap);
    return o ? PT(o->dimX, o->dimY) : 0;
}

// The later variants store the size through a pointer and return whether the bitmap exists.
API(GDI, SetBitmapDimensionEx, "wwwp") {
    if (!obj(a[0], OBitmap)) return 0;
    u32 r = GDI_SetBitmapDimension(a);
    if (HI(a[3])) w32(a[3], r);
    return 1;
}

API(GDI, GetBitmapDimensionEx, "wp") {
    if (!obj(a[0], OBitmap)) return 0;
    w32(a[1], GDI_GetBitmapDimension(a));
    return 1;
}

// Arguments: DC, header, flags, dots, header with colors, usage. Flag 4 (CBM_INIT) fills the bitmap from the
// dots, without it only the size and the depth count.
API(GDI, CreateDIBitmap, "wplppw") {
    D(0);
    FP hp = HI(a[1]) ? a[1] : a[4];
    const u8 *h = gp(hp, 12);
    if (a[2] & 4) {
        bool m = false;
        if (!HI(a[4])) return 0;
        auto s = dibSurf(gp(a[4], 12), gp(a[3]), d, a[5], &m);
        if (!s) return 0;
        if (m || (d->s && d->s->mono)) {
            s->mono = true;
            for (u32 &x : s->px) x = bw(x);
        }
        return bitmapFrom(s);
    }
    bool core = le4(h) == 12;
    return blank(core ? le(h + 4) : le4(h + 4), core ? le(h + 6) : le4(h + 8),
        (d->s && d->s->mono) || le(h + (core ? 10 : 14)) == 1);
}

// Arguments: DC, bitmap, first line, number of lines, dots, header with colors, usage. Lines count from the
// bottom.
API(GDI, SetDIBits, "wwwwppw") {
    DC *d = dcOf(a[0]);
    OP o = obj(a[1], OBitmap);
    if (!o) return 0;
    // A copy of the header, in which the height becomes the number of lines that there really are. Only
    // possible without compression.
    vector<u8> h(
        gp(a[5]), gp(a[5]) + std::min<u32>(dibColors(gp(a[5], 12)), limitOf(HI(a[5])) + 1 - LO(a[5])));
    int full = le4(&h[0]) == 12 ? le(&h[6]) : le4(&h[8]);
    if (le4(&h[0]) >= 40 && !le4(&h[16])) {
        u32 n = a[3];
        memcpy(&h[8], &n, 4);
    }
    auto s = dibSurf(h.data(), gp(a[4]), d, a[6]);
    if (!s) return 0;
    for (u32 y = 0; y < a[3] && (int)y < s->h; y++) {
        // ty: the line in the bitmap, from the top
        int ty = full - 1 - (int)a[2] - (int)y;
        if (ty < 0 || ty >= o->bmp->h) continue;
        u32 *in = s->row(s->h - 1 - y), *q = o->bmp->row(ty);
        for (int x = 0; x < std::min(s->w, o->bmp->w); x++) q[x] = o->bmp->mono ? bw(in[x]) : in[x];
    }
    o->bmp->dirty = true;
    return a[3];
}

// The other direction, same arguments. With no dots wanted it fills in the header, with 0 bits per dot in
// the header it only tells size and depth.
API(GDI, GetDIBits, "wwwwppw") {
    OP o = obj(a[1], OBitmap);
    if (!o) return 0;
    Surf &s = *o->bmp;
    FP h = a[5];
    bool core = r32(h) == 12;
    int bpp = core ? r16(h + 10) : r16(h + 14);
    if (!bpp && !core) {
        w32(h + 4, s.w);
        w32(h + 8, s.h);
        w16(h + 12, 1);
        w16(h + 14, s.mono ? 1 : 24);
        w32(h + 16, 0);
        w32(h + 20, ((s.w * (s.mono ? 1 : 24) + 31) / 32) * 4 * s.h);
        return 1;
    }
    int w = core ? r16(h + 4) : r32(h + 4), ht = core ? r16(h + 6) : r32(h + 8),
        pitch = ((w * bpp + 31) / 32) * 4;
    if (!core) {
        w32(h + 16, 0);
        w32(h + 20, pitch * ht);
    }
    // The color table we give: black and white, the 16 VGA colors, or with 8 bits these, a cube of 6 x 6 x 6
    // colors and grays.
    vector<u32> t;
    if (bpp <= 8) {
        if (bpp == 1)
            t = {0, 0xffffff};
        else {
            static const u32 v[16] = {0, 0x800000, 0x8000, 0x808000, 0x80, 0x800080, 0x8080, 0x808080,
                0xc0c0c0, 0xff0000, 0xff00, 0xffff00, 0xff, 0xff00ff, 0xffff, 0xffffff};
            t.assign(v, v + 16);
            if (bpp == 8)
                for (int i = 16; i < 256; i++) {
                    int q = i - 16;
                    t.push_back(q < 216 ? (q / 36 * 51) << 16 | (q / 6 % 6 * 51) << 8 | q % 6 * 51
                                        : (q - 216) * 10 * 0x10101);
                }
        }
        FP q = h + (core ? 12 : r32(h));
        for (size_t i = 0; i < t.size(); i++) {
            // usage 1: the numbers of the palette instead of colors
            if (a[6] == 1)
                w16(q + i * 2, i);
            else {
                w8(q, t[i]);
                w8(q + 1, t[i] >> 8);
                w8(q + 2, t[i] >> 16);
                q += 3;
                if (!core) w8(q++, 0);
            }
        }
    }
    if (!HI(a[4])) return a[3];
    // near: colors already looked up
    std::map<u32, int> near;
    u8 *b = gp(a[4], pitch * a[3]);
    for (u32 k = 0; k < a[3]; k++) {
        int y = ht - 1 - (int)(a[2] + k);
        u8 *q = b + pitch * k;
        memset(q, 0, pitch);
        if (y < 0 || y >= s.h) continue;
        u32 *in = s.row(y);
        for (int x = 0; x < std::min(w, s.w); x++) {
            u32 p = in[x];
            if (bpp == 24) {
                q[x * 3] = p;
                q[x * 3 + 1] = p >> 8;
                q[x * 3 + 2] = p >> 16;
                continue;
            }
            // the nearest color of the table
            auto it = near.find(p);
            if (it == near.end()) {
                int bi = 0, bd = 1 << 30;
                for (size_t i = 0; i < t.size(); i++) {
                    int r = (p >> 16 & 255) - (t[i] >> 16 & 255), g = (p >> 8 & 255) - (t[i] >> 8 & 255),
                        z = (p & 255) - (t[i] & 255), e = r * r + g * g + z * z;
                    if (e < bd) {
                        bd = e;
                        bi = i;
                    }
                }
                it = near.insert({p, bi}).first;
            }
            int i = it->second;
            if (bpp == 8)
                q[x] = i;
            else if (bpp == 4)
                q[x >> 1] |= x & 1 ? i : i << 4;
            else if (i)
                q[x >> 3] |= 128 >> (x & 7);
        }
    }
    return a[3];
}

// Draws a part of a DIB. dx, dy, w, h: where, logical. sx, sy, sw, sh: which part, counted from the bottom.
static u32 stretchDib(DC *d, int dx, int dy, int w, int h, int sx, int sy, int sw, int sh, FP bits, FP bmi,
    int usage, u32 rop) {
    const u8 *hd = gp(bmi, 12);
    auto s = dibSurf(hd, gp(bits), d, usage);
    if (!s) return 0;
    int x1 = dx + w, y1 = dy + h;
    lp2dp(d, dx, dy);
    lp2dp(d, x1, y1);
    int t = s->h - sy - sh;
    blit(d, {dx, dy, x1, y1}, s.get(), {sx, t, sx + sw, t + sh}, rop);
    return s->h;
}

API(GDI, StretchDIBits, "wwwwwwwwwppwl") {
    D(0);
    return stretchDib(
        d, a.s(1), a.s(2), a.s(3), a.s(4), a.s(5), a.s(6), a.s(7), a.s(8), a[9], a[10], a[11], a[12]);
}

// Without stretching. Arguments: DC, x, y, width, height, source x, source y, first line, number of lines,
// dots, header, usage. The program may pass the picture in strips; w and h are dots, not logical units.
API(GDI, SetDIBitsToDevice, "wwwwwwwwwppw") {
    D(0);
    vector<u8> h(
        gp(a[10]), gp(a[10]) + std::min<u32>(dibColors(gp(a[10], 12)), limitOf(HI(a[10])) + 1 - LO(a[10])));
    // As in SetDIBits: the height becomes the number of lines in this strip.
    bool core = le4(&h[0]) == 12;
    int full = core ? le(&h[6]) : le4(&h[8]), start = a[7], n = std::min<int>(a[8], full);
    if (!core && !le4(&h[16])) memcpy(&h[8], &n, 4);
    auto s = dibSurf(h.data(), gp(a[9]), d, a[11]);
    if (!s) return 0;
    int x = a.s(1), y = a.s(2), w = a.s(3), ht = a.s(4), sx = a.s(5), sy = a.s(6);
    lp2dp(d, x, y);
    // top: the wanted part in the whole picture from its top, off: where this strip begins
    int top = full - sy - ht, off = full - start - s->h;
    blit(d, {x, y, x + w, y + ht}, s.get(), {sx, top - off, sx + w, top - off + ht}, 0xcc0020);
    return n;
}

// BitBlt, StretchBlt and PatBlt in one. All coordinates are logical, s is the DC of the source or null.
static u32 stretch(DC *d, int x, int y, int w, int h, DC *s, int sx, int sy, int sw, int sh, u32 rop) {
    u8 r = rop >> 16;
    // Does the operation depend on the source? If not it is a matter of brush and destination only.
    bool needS = (r >> 2 & 0x33) != (r & 0x33);
    int x1 = x + w, y1 = y + h;
    lp2dp(d, x, y);
    lp2dp(d, x1, y1);
    if (!needS) {
        Rc q{std::min(x, x1), std::min(y, y1), std::max(x, x1), std::max(y, y1)};
        fillBrush(d, q, d->brush, r);
        return 1;
    }
    if (!s || !s->s) return 0;
    int u = sx + sw, v = sy + sh;
    lp2dp(s, sx, sy);
    lp2dp(s, u, v);
    // A mirrored rectangle from x to x1 < x covers the dots x1 + 1 to x. Move it by one, as our rectangles
    // leave out the right side.
    if (x1 < x) x++, x1++;
    if (y1 < y) y++, y1++;
    if (u < sx) sx++, u++;
    if (v < sy) sy++, v++;
    blit(d, {x, y, x1, y1}, s->s.get(), {sx + s->ox, sy + s->oy, u + s->ox, v + s->oy}, rop, pix(s, s->bk));
    return 1;
}

API(GDI, BitBlt, "wwwwwwwwl") {
    D(0);
    return stretch(d, a.s(1), a.s(2), a.s(3), a.s(4), dcOf(a[5]), a.s(6), a.s(7), a.s(3), a.s(4), a[8]);
}

API(GDI, StretchBlt, "wwwwwwwwwwl") {
    D(0);
    return stretch(d, a.s(1), a.s(2), a.s(3), a.s(4), dcOf(a[5]), a.s(6), a.s(7), a.s(8), a.s(9), a[10]);
}

// A frame of four bars, w and h thick, painted with the brush. Arguments: DC, rectangle, w, h, operation.
API(GDI, FastWindowFrame, "wpwwl") {
    int x = (s16)r16(a[1]), y = (s16)r16(a[1] + 2), r = (s16)r16(a[1] + 4), b = (s16)r16(a[1] + 6),
        w = a.s(2), h = a.s(3);
    D(0);
    auto bar = [&](int x, int y, int w, int h) {
        stretch(d, x, y, w, h, nullptr, 0, 0, 0, 0, a[4]);
    };
    bar(x, y, r - x, h);
    bar(x, b - h, r - x, h);
    bar(x, y + h, w, b - y - 2 * h);
    bar(r - w, y + h, w, b - y - 2 * h);
    return 1;
}

API(GDI, PatBlt, "wwwwwl") {
    D(0);
    return stretch(d, a.s(1), a.s(2), a.s(3), a.s(4), nullptr, 0, 0, 0, 0, a[5]);
}

// -1 outside of the picture
API(GDI, GetPixel, "www") {
    D(0);
    int x = a.s(1), y = a.s(2);
    lp2dp(d, x, y);
    x += d->ox;
    y += d->oy;
    if (!d->s || x < 0 || y < 0 || x >= d->s->w || y >= d->s->h) return -1;
    return swapRB(d->s->row(y)[x]);
}

API(GDI, SetPixel, "wwwl") {
    D(0);
    int x = a.s(1), y = a.s(2);
    lp2dp(d, x, y);
    if (!d->s || !clipOf(d).has(x + d->ox, y + d->oy)) return -1;
    fillRect(d, {x, y, x + 1, y + 1}, a[3]);
    return swapRB(pix(d, a[3]));
}

// Fills an area with the brush, starting at x, y (logical). type 0: up to a border in the color cr. type 1:
// as far as the color cr goes. Neighbors are the four dots beside, above and below.
static u32 flood(DC *d, int x, int y, u32 cr, int type) {
    lp2dp(d, x, y);
    x += d->ox;
    y += d->oy;
    Rgn cl = clipOf(d);
    if (!cl.has(x, y)) return 0;
    Surf &s = *d->s;
    u32 c0 = pixS(d, cr);
    auto in = [&](int px, int py) {
        u32 v = s.row(py)[px];
        return type ? v == c0 : v != c0;
    };
    if (!in(x, y)) return 0;
    Rc b = cl.box();
    // m: the dots found, device units. ok: the dots that may be painted, surface.
    Mask m(b.off(-d->ox, -d->oy));
    Mask ok(b);
    for (auto &r : cl.v)
        for (int j = r.t; j < r.b; j++)
            for (int i = r.l; i < r.r; i++) ok.set(i, j);
    vector<Pt> st{{x, y}};
    while (!st.empty()) {
        auto [px, py] = st.back();
        st.pop_back();
        if (!ok.get(px, py) || m.get(px - d->ox, py - d->oy) || !in(px, py)) continue;
        m.set(px - d->ox, py - d->oy);
        st.push_back({px + 1, py});
        st.push_back({px - 1, py});
        st.push_back({px, py + 1});
        st.push_back({px, py - 1});
    }
    paintMask(d, m, paintOf(d, d->brush), d->rop2);
    return 1;
}

API(GDI, FloodFill, "wwwl") {
    D(0);
    return flood(d, a.s(1), a.s(2), a[3], 0);
}

API(GDI, ExtFloodFill, "wwwlw") {
    D(0);
    return flood(d, a.s(1), a.s(2), a[3], a[4]);
}

// ---- Lines and shapes

API(GDI, MoveTo, "www") {
    D(0);
    u32 r = PT(d->px, d->py);
    d->px = a.s(1);
    d->py = a.s(2);
    return r;
}

API(GDI, GetCurrentPosition, "w") {
    D(0);
    return PT(d->px, d->py);
}

API(GDI, LineTo, "www") {
    D(0);
    int x0 = d->px, y0 = d->py, x1 = a.s(1), y1 = a.s(2);
    d->px = x1;
    d->py = y1;
    lp2dp(d, x0, y0);
    lp2dp(d, x1, y1);
    strokePts(d, {{x0, y0}, {x1, y1}});
    return 1;
}

// n points in the program's memory, as device units
static vector<Pt> pts(DC *d, FP p, int n) {
    vector<Pt> v;
    for (int i = 0; i < n; i++) {
        int x = (s16)r16(p + i * 4), y = (s16)r16(p + i * 4 + 2);
        lp2dp(d, x, y);
        v.push_back({x, y});
    }
    return v;
}

API(GDI, Polyline, "wpw") {
    D(0);
    strokePts(d, pts(d, a[1], a[2]));
    return 1;
}

// Several polygons as one shape. PolyPolygon leaves closing to the program.
static void polygon(DC *d, const vector<vector<Pt>> &v, bool close) {
    polyFill(d, v, d->brush, d->poly, close);
    for (auto p : v) {
        if (p.empty()) continue;
        if (close) p.push_back(p[0]);
        strokePts(d, p);
    }
}

API(GDI, Polygon, "wpw") {
    D(0);
    polygon(d, {pts(d, a[1], a[2])}, true);
    return 1;
}

// Arguments: DC, points of all polygons, number of points of each, number of polygons.
API(GDI, PolyPolygon, "wppw") {
    D(0);
    vector<vector<Pt>> v;
    FP p = a[1];
    for (u32 i = 0; i < a[3]; i++) {
        int n = r16(a[2] + i * 2);
        v.push_back(pts(d, p, n));
        p += n * 4;
    }
    polygon(d, v, false);
    return 1;
}

API(GDI, Rectangle, "wwwww") {
    D(0);
    rectangle(d, devRc(d, a.s(1), a.s(2), a.s(3), a.s(4)));
    return 1;
}

API(GDI, Ellipse, "wwwww") {
    D(0);
    Rc r = devRc(d, a.s(1), a.s(2), a.s(3), a.s(4));
    roundShape(d, r, r.w(), r.h(), 0);
    return 1;
}

API(GDI, RoundRect, "wwwwwww") {
    D(0);
    Rc r = devRc(d, a.s(1), a.s(2), a.s(3), a.s(4));
    roundShape(d, r, std::min(r.w(), dw(d, a.s(5))), std::min(r.h(), dh(d, a.s(6))), 0);
    return 1;
}

// Arguments: DC, box (4), start point (2), end point (2). mode: see roundShape.
static u32 arc(Args &a, int mode) {
    D(0);
    Rc r = devRc(d, a.s(1), a.s(2), a.s(3), a.s(4));
    int x0 = a.s(5), y0 = a.s(6), x1 = a.s(7), y1 = a.s(8);
    lp2dp(d, x0, y0);
    lp2dp(d, x1, y1);
    roundShape(d, r, r.w(), r.h(), mode, {x0, y0}, {x1, y1});
    return 1;
}

API(GDI, Arc, "wwwwwwwww") {
    return arc(a, 1);
}

API(GDI, Chord, "wwwwwwwww") {
    return arc(a, 2);
}

API(GDI, Pie, "wwwwwwwww") {
    return arc(a, 3);
}

// Calls the program's function for each dot of a line. No DC.
API(GDI, LineDDA, "wwwwpp") {
    shapes::line(a.s(0), a.s(1), a.s(2), a.s(3),
        [&](int x, int y) { callProc(a[4], {(u16)x, (u16)y, HI(a[5]), LO(a[5])}, cur->inst); });
    return 1;
}

// ---- Attributes

// Defines a function that sets a member of the DC and returns the old value, and one that reads it.
#define SETGET(N, G, F)                                                                                      \
    API(GDI, N, "ww") {                                                                                      \
        D(0);                                                                                                \
        int o = d->F;                                                                                        \
        d->F = a.s(1);                                                                                       \
        return o;                                                                                            \
    }                                                                                                        \
    API(GDI, G, "w") {                                                                                       \
        D(0);                                                                                                \
        return d->F;                                                                                         \
    }

SETGET(SetBkMode, GetBkMode, bkmode)

SETGET(SetROP2, GetROP2, rop2)

SETGET(SetPolyFillMode, GetPolyFillMode, poly)

SETGET(SetStretchBltMode, GetStretchBltMode, stretch)
SETGET(SetTextAlign, GetTextAlign, align) SETGET(SetTextCharacterExtra, GetTextCharacterExtra, extra)
    API(GDI, SetTextColor, "wl") {
    D(0);
    u32 o = d->text;
    d->text = a[1];
    return o;
}

API(GDI, GetTextColor, "w") {
    D(0);
    return d->text;
}

API(GDI, SetBkColor, "wl") {
    D(0);
    u32 o = d->bk;
    d->bk = a[1];
    return o;
}

API(GDI, GetBkColor, "w") {
    D(0);
    return d->bk;
}

// Counts for brushes that are selected from now on.
API(GDI, SetBrushOrg, "www") {
    D(0);
    u32 o = PT(d->bx, d->by);
    d->bx = a.s(1);
    d->by = a.s(2);
    return o;
}

API(GDI, GetBrushOrg, "w") {
    D(0);
    return PT(d->bx, d->by);
}

// Where the DC begins on the screen. d->ox is the place in the picture of the window; userOrg adds the
// window's.
API(GDI, GetDCOrg, "w") {
    D(0);
    int x = d->ox, y = d->oy;
    extern void userOrg(DC *, int &, int &);
    userOrg(d, x, y);
    return PT(x, y);
}

API(GDI, SetMapperFlags, "wl") {
    D(0);
    int o = d->mapper;
    d->mapper = a[1] & 1;
    return o;
}

API(GDI, GetNearestColor, "wl") {
    D(0);
    return swapRB(pixS(d, a[1]));
}

// always 1 = absolute
API(GDI, GetRelAbs, "w") {
    return 1;
}

API(GDI, SetTextJustification, "www") {
    D(0);
    d->brk = a.s(1);
    d->brkN = a.s(2);
    return 1;
}

// Mapping modes: 1 dots; 2 tenths and 3 hundredths of a millimeter; 4 hundredths and 5 thousandths of an
// inch; 6 twips (1440 to an inch); 7 and 8 set by the program, 7 with equal scales across and down.
API(GDI, SetMapMode, "ww") {
    D(0);
    int o = d->map, m = a[1];
    if (m < 1 || m > 8) return 0;
    d->map = m;
    // Extents of window and viewport. All give 0.375 mm per dot. 7 begins like 2, 8 keeps what was there.
    static const int e[][2] = {{1, 1}, {15, 4}, {150, 4}, {375, 254}, {3750, 254}, {5400, 254}, {15, 4}};
    if (m < 8) {
        d->wex = d->wey = e[m - 1][0];
        d->vex = d->vey = e[m - 1][1];
        // except with dots y grows upwards
        if (m > 1) d->vey = -d->vey;
    }
    return o;
}

API(GDI, GetMapMode, "w") {
    D(0);
    return d->map;
}

// Mode 7: makes the viewport smaller in one direction, so that a unit is as long across as down.
static void iso(DC *d) {
    if (d->map != 7) return;
    double fx = fabs((double)d->vex / d->wex), fy = fabs((double)d->vey / d->wey);
    auto sg = [](int v) {
        return v < 0 ? -1 : 1;
    };
    if (fx > fy)
        d->vex = sg(d->vex) * std::max(1, (int)lround(fy * abs(d->wex)));
    else
        d->vey = sg(d->vey) * std::max(1, (int)lround(fx * abs(d->wey)));
}

// Origins and extents. The results are the old values. Extents can only be changed in the modes 7 and 8, and
// a scale of 0 is refused.
API(GDI, SetWindowOrg, "www") {
    D(0);
    u32 o = PT(d->wox, d->woy);
    d->wox = a.s(1);
    d->woy = a.s(2);
    return o;
}

API(GDI, GetWindowOrg, "w") {
    D(0);
    return PT(d->wox, d->woy);
}

API(GDI, SetViewportOrg, "www") {
    D(0);
    u32 o = PT(d->vox, d->voy);
    d->vox = a.s(1);
    d->voy = a.s(2);
    return o;
}

API(GDI, GetViewportOrg, "w") {
    D(0);
    return PT(d->vox, d->voy);
}

API(GDI, SetWindowExt, "www") {
    D(0);
    u32 o = PT(d->wex, d->wey);
    if (!a.s(1) || !a.s(2)) return 0;
    if (d->map >= 7) {
        d->wex = a.s(1);
        d->wey = a.s(2);
        iso(d);
    }
    return o;
}

API(GDI, GetWindowExt, "w") {
    D(0);
    return PT(d->wex, d->wey);
}

API(GDI, SetViewportExt, "www") {
    D(0);
    u32 o = PT(d->vex, d->vey);
    if (!a.s(1) || !a.s(2)) return 0;
    if (d->map >= 7) {
        d->vex = a.s(1);
        d->vey = a.s(2);
        iso(d);
    }
    return o;
}

API(GDI, GetViewportExt, "w") {
    D(0);
    return PT(d->vex, d->vey);
}

API(GDI, OffsetWindowOrg, "www") {
    D(0);
    u32 o = PT(d->wox, d->woy);
    d->wox += a.s(1);
    d->woy += a.s(2);
    return o;
}

API(GDI, OffsetViewportOrg, "www") {
    D(0);
    u32 o = PT(d->vox, d->voy);
    d->vox += a.s(1);
    d->voy += a.s(2);
    return o;
}

// arguments: multiply x by, divide by, multiply y by, divide by
API(GDI, ScaleWindowExt, "wwwww") {
    D(0);
    u32 o = PT(d->wex, d->wey);
    if (d->map >= 7 && a.s(2) && a.s(4)) {
        d->wex = d->wex * a.s(1) / a.s(2);
        d->wey = d->wey * a.s(3) / a.s(4);
        if (!d->wex) d->wex = 1;
        if (!d->wey) d->wey = 1;
        iso(d);
    }
    return o;
}

API(GDI, ScaleViewportExt, "wwwww") {
    D(0);
    u32 o = PT(d->vex, d->vey);
    if (d->map >= 7 && a.s(2) && a.s(4)) {
        d->vex = d->vex * a.s(1) / a.s(2);
        d->vey = d->vey * a.s(3) / a.s(4);
        if (!d->vex) d->vex = 1;
        if (!d->vey) d->vey = 1;
        iso(d);
    }
    return o;
}

API(GDI, LPtoDP, "wpw") {
    D(0);
    for (u32 i = 0; i < a[2]; i++) {
        FP p = a[1] + i * 4;
        int x = (s16)r16(p), y = (s16)r16(p + 2);
        lp2dp(d, x, y);
        w16(p, std::clamp(x, -32768, 32767));
        w16(p + 2, std::clamp(y, -32768, 32767));
    }
    return 1;
}

API(GDI, DPtoLP, "wpw") {
    D(0);
    for (u32 i = 0; i < a[2]; i++) {
        FP p = a[1] + i * 4;
        int x = (s16)r16(p), y = (s16)r16(p + 2);
        dp2lp(d, x, y);
        w16(p, std::clamp(x, -32768, 32767));
        w16(p + 2, std::clamp(y, -32768, 32767));
    }
    return 1;
}

// SaveDC returns how many states are saved now. RestoreDC takes such a number, or a negative one counted from
// the last (-1); later states are dropped.
API(GDI, SaveDC, "w") {
    D(0);
    d->saved.push_back(*d);
    return d->saved.size();
}

API(GDI, RestoreDC, "ww") {
    D(0);
    int n = a.s(1);
    if (n < 0) n = d->saved.size() + 1 + n;
    if (n < 1 || n > (int)d->saved.size()) return 0;
    u16 ob = d->hbitmap;
    (DcState &)*d = d->saved[n - 1];
    d->saved.resize(n - 1);
    // the bitmap has changed back, so the DC draws into another picture
    if (d->mem && d->hbitmap != ob && d->bitmap) {
        d->s = d->bitmap->bmp;
        d->vis = Rgn(Rc{0, 0, d->s->w, d->s->h});
    }
    return 1;
}

API(GDI, CreateCompatibleDC, "w") {
    u16 h = newDC();
    DC *d = dcs[h];
    d->mem = true;
    // A new memory DC has a bitmap of one monochrome dot, always the same one.
    static u16 def = 0;
    if (!def) {
        def = blank(1, 1, true);
        obj(def)->stock = true;
    }
    selectObj(h, def);
    return h;
}

// CreateDC("DIB", ...): the DIB driver. A DC that draws into a picture in the memory of the program. p points
// to header, colors and dots, one after the other. Only 8 bits per dot without compression.
static u32 dibDc(FP p) {
    if (!HI(p)) return 0;
    int w = (s32)r32(p + 4), h = (s32)r32(p + 8), n = r32(p + 32);
    if (r32(p) < 40 || r16(p + 14) != 8 || r32(p + 16) || w <= 0 || !h || w > 8192 || abs(h) > 8192) {
        lg("DIB driver: only 8 bits a pixel");
        return 0;
    }
    if (n <= 0 || n > 256) n = 256;
    auto s = std::make_shared<Surf>(w, abs(h));
    s->dib = std::make_shared<Dib>();
    Dib &d = *s->dib;
    d.down = h < 0;
    d.pitch = (w + 3) & ~3;
    d.hdr = p;
    d.cols = n;
    d.bits = p + 40 + n * 4;
    gp(d.bits, 1);
    d.idx.assign(s->px.size(), 0);
    d.sh.resize(s->px.size());
    dibTableNew(d);
    dibPalette(*s);
    u16 hd = newDC();
    DC *dc = dcs[hd];
    dc->mem = true;
    dc->s = s;
    dc->vis = Rgn(Rc{0, 0, w, abs(h)});
    return hd;
}

// Arguments: driver, device, port, data. There is only the screen, no printer. Its DC draws on the desktop.
static u32 createDc(Args &a) {
    string n = HI(a[0]) ? upper(gstr(a[0])) : "";
    if (n == "DIB" || n == "DIB.DRV") return dibDc(a[3]);
    if (!n.empty() && n.find("DISPLAY") == string::npos) return 0;
    u16 h = newDC();
    DC *d = dcs[h];
    d->s = screenSurf;
    d->vis = Rgn(Rc{0, 0, scrW, scrH});
    return h;
}

API(GDI, CreateDC, "pppp") {
    return createDc(a);
}

API(GDI, CreateIC, "pppp") {
    return createDc(a);
}

API(GDI, DeleteDC, "w") {
    DC *d = dcOf(a[0]);
    // DCs of windows go back with ReleaseDC
    if (!d || d->hwnd) return 0;
    freeDC(a[0]);
    return 1;
}

API(GDI, ResetDC, "wp") {
    return a[0];
}

// The screen has all colors at once. A few games insist on one with 256 colors and a palette, so they are
// told that it is one. More of them: Palette256=FILE.EXE,FILE.EXE under [One31] in WIN.INI.
static bool wants256() {
    static std::map<string, bool> m;
    if (!cur || !cur->mod) return false;
    string n = upper(cur->mod->path);
    n = n.substr(n.rfind('\\') + 1);
    auto it = m.find(n);
    if (it != m.end()) return it->second;
    string l = ",SCURKW.EXE,MARTY.EXE," + upper(iniGet("WIN.INI", "One31", "Palette256", "")) + ",";
    return m[n] = l.find("," + n + ",") != string::npos;
}

// What the screen can do, by the numbers of Windows. The number of colors (24) must be positive: Minesweeper
// turns black and white at -1.
API(GDI, GetDeviceCaps, "ww") {
    D(0);
    bool mono = d->mem && d->s && d->s->mono;
    // bits per dot, colors, abilities (100h = palette), size of the palette, reserved colors, bits of color
    if (!mono && wants256()) switch (a[1]) {
        case 12: return 8;
        case 24: return 20;
        case 38: return 0x3e99 | 0x100;
        case 104: return 256;
        case 106: return 20;
        case 108: return 18;
        }
    // 0 version 3.10; 2 kind (1 = raster display); 4, 6 size in mm; 8, 10 size in dots; 12 bits per dot; 14
    // planes; 16 brushes, 18 pens, 20 markers, 22 fonts; 24 colors; 28 curves, 30 lines, 32 polygons, 34
    // text, 36 clipping, 38 raster: bits for what the driver can do; 40, 42, 44 shape of a dot; 88, 90 dots
    // per inch.
    switch (a[1]) {
    case 0: return 0x30a;
    case 2: return 1;
    case 4: return scrW * 254 / 960;
    case 6: return scrH * 254 / 960;
    case 8: return scrW;
    case 10: return scrH;
    case 12: return mono ? 1 : d->mem && d->s && d->s->dib ? 8 : 24;
    case 14: return 1;
    case 16: return -1;
    case 18: return 100;
    case 20: return 0;
    case 22: return 6;
    case 24: return mono ? 2 : 2048;
    case 28: return 0x1ff;
    case 30: return 0xfe;
    case 32: return 0xff;
    case 34: return 0x2004;
    case 36: return 1;
    case 38: return 0x3e99;
    case 40:
    case 42: return 36;
    case 44: return 51;
    case 88:
    case 90: return 96;
    }
    return 0;
}

// Printing and printer settings do not exist: Escape and GetEnvironment return 0, StartDoc and the like an
// error (-1).
API(GDI, Escape, "wwwpp") {
    return 0;
}

API(GDI, GetEnvironment, "ppw") {
    return 0;
}

API(GDI, SetEnvironment, "ppw") {
    return 0;
}

// a * b / c, rounded. 8000h (-32768) means an error.
API(GDI, MulDiv, "www") {
    int c0 = a.s(2);
    if (!c0) return 0x8000;
    return scale(a.s(0), a.s(1), c0);
}

API(GDI, GetSpoolJob, "wl") {
    return 0;
}

API(GDI, SetAbortProc, "wp") {
    return 0;
}

API(GDI, StartDoc, "wp") {
    return -1;
}

API(GDI, EndDoc, "w") {
    return -1;
}

API(GDI, StartPage, "w") {
    return -1;
}

API(GDI, EndPage, "w") {
    return -1;
}

API(GDI, AbortDoc, "w") {
    return -1;
}

// ---- Text

// Arguments: DC, x, y, text, length.
API(GDI, TextOut, "wwwpw") {
    D(0);
    textOut(d, a.s(1), a.s(2), string((char *)gp(a[3], a[4]), a[4]), 0, nullptr, nullptr);
    return 1;
}

// Arguments: DC, x, y, flags, rectangle, text, length, distances.
API(GDI, ExtTextOut, "wwwwppwp") {
    D(0);
    Rc r;
    bool hr = HI(a[4]);
    if (hr) {
        r = getRc(a[4]);
        r = devRc(d, r.l, r.t, r.r, r.b);
    }
    int n = a[6];
    string s = n ? string((char *)gp(a[5], n), n) : "";
    vector<int> dx;
    // Turn the distances into dots. Rounding the sum and not each one keeps errors from adding up.
    if (HI(a[7])) {
        s64 sum = 0;
        int last = 0;
        for (int i = 0; i < n; i++) {
            sum += (s16)r16(a[7] + i * 2);
            int q = d->map == 1 ? sum : (int)(sum * abs(d->vex) / std::max(1, abs(d->wex)));
            dx.push_back(q - last);
            last = q;
        }
    }
    textOut(d, a.s(1), a.s(2), s, a[3], hr ? &r : nullptr, dx.empty() ? nullptr : dx.data());
    return 1;
}

// Width and height of a text in logical units, as one result.
static u32 extent(DC *d, const string &s) {
    return PT(lw(d, textWidth(d, s) + breaks(d, s)) + (int)s.size() * d->extra, lh(d, fontOf(d)->m.h));
}

API(GDI, GetTextExtent, "wpw") {
    D(0);
    return a[2] ? extent(d, string((char *)gp(a[1], a[2]), a[2])) : 0;
}

API(GDI, GetTextExtentPoint, "wpwp") {
    D(0);
    u32 e = a[2] ? extent(d, string((char *)gp(a[1], a[2]), a[2])) : 0;
    w16(a[3], LO(e));
    w16(a[3] + 2, HI(e));
    return 1;
}

// TEXTMETRIC, 31 bytes: eight words in logical units, nine bytes, overhang and the dots per inch of the font
static void putTm(u8 *b, DC *d, const Metrics &m) {
    s16 v[8] = {(s16)lh(d, m.h), (s16)lh(d, m.asc), (s16)lh(d, m.desc), (s16)lh(d, m.il), (s16)lh(d, m.el),
        (s16)lw(d, m.avg), (s16)lw(d, m.max), (s16)m.weight};
    memcpy(b, v, 16);
    u8 q[9] = {(u8)(m.italic ? 255 : 0), (u8)(m.under ? 255 : 0), (u8)(m.strike ? 255 : 0), m.first, m.last,
        m.def, m.brk, m.pitch, m.charset};
    memcpy(b + 16, q, 9);
    s16 z[3] = {(s16)m.over, 96, 96};
    memcpy(b + 25, z, 6);
}

API(GDI, GetTextMetrics, "wp") {
    D(0);
    putTm(gp(a[1], 31), d, fontOf(d)->m);
    return 1;
}

// The name of the font that was really chosen. For the two old names a program gets back what it asked for.
API(GDI, GetTextFace, "wwp") {
    D(0);
    string f = fontOf(d)->m.face;
    for (auto [q, z] : {std::pair("Helv", "MS Sans Serif"), {"Tms Rmn", "MS Serif"}})
        if (same(d->font->lf.face, q) && f == z) f = q;
    pstr(a[2], f, a[1]);
    return f.size();
}

// a width in logical units that keeps its sign
static int lw2(DC *d, int v) {
    return v < 0 ? -lw(d, -v) : lw(d, v);
}

API(GDI, GetCharWidth, "wwwp") {
    D(0);
    Font *f = fontOf(d);
    for (u32 i = a[1]; i <= a[2] && i < 256; i++) w16(a[3] + (i - a[1]) * 2, lw(d, f->glyph(i).adv));
    return 1;
}

// Only TrueType: the space before a character, its own width, the space after. Our pictures have a margin, 1
// dot at the left and 2 at the right.
API(GDI, GetCharABCWidths, "wwwp") {
    D(0);
    Font *f = fontOf(d);
    if (!f->m.tt) return 0;
    for (u32 i = a[1]; i <= a[2] && i < 256; i++) {
        FP p = a[3] + (i - a[1]) * 6;
        const Glyph &g = f->glyph(i);
        int l = g.w ? g.x + 1 : 0, r = g.w ? g.x + g.w - 2 : g.adv;
        w16(p, lw2(d, l));
        w16(p + 2, lw2(d, r - l));
        w16(p + 4, lw2(d, g.adv - r));
    }
    return 1;
}

// Calls the program's function for every font, or for the sizes and styles of one face. The function gets a
// structure, TEXTMETRIC, type (1 bitmap, 4 TrueType) and the caller's value; it returns 0 to stop.
static u32 enumFonts(DC *d, const string &face, FP proc, u32 data, bool fam) {
    static u16 seg = galloc(0, 256, 0xffff);
    u32 r = 1;
    // without a name each face comes only once
    std::set<string> seen;
    auto call = [&](const LogFont &l, const Metrics &m, int type, const string &style) {
        // At 0 ENUMLOGFONT: LOGFONT (50 bytes), full name (64), style (32). At 160 NEWTEXTMETRIC: TEXTMETRIC
        // (31 bytes), then flags: 1 italic, 20h bold, 40h regular.
        FP p = mk(seg, 0);
        u8 *q = gp(p, 256);
        memset(q, 0, 256);
        putLf(q, l);
        strncpy((char *)q + 50, l.face.c_str(), 63);
        strncpy((char *)q + 114, style.c_str(), 31);
        putTm(q + 160, d, m);
        u32 fl = (m.italic ? 1 : 0) | (m.weight > 550 ? 32 : 0) | (m.weight <= 550 && !m.italic ? 64 : 0);
        memcpy(q + 191, &fl, 4);
        FP t = p + 160;
        r = callProc(proc, {HI(p), LO(p), HI(t), LO(t), (u16)type, HI(data), LO(data)}, cur->inst);
        return LO(r) != 0;
    };
    for (auto &x : fnts) {
        if (face.empty() ? !seen.insert(upper(x.face)).second : !same(x.face, face)) continue;
        LogFont l;
        l.face = x.face;
        l.h = x.height();
        l.w = x.at(91, 2);
        l.weight = x.at(83, 2);
        l.charset = x.charset();
        // Pitch in LOGFONT: 1 fixed, 2 variable. In the font's own byte a set lowest bit means variable.
        l.pitch = (x.p[90] & 0xf0) | (x.p[90] & 1 ? 2 : 1);
        l.out = 1;
        l.clip = 2;
        Font *f = realize(l, l.h, 0);
        Metrics m = f->m;
        m.h = x.height();
        if (!call(l, m, 1, "")) return r;
    }
    // TrueType fonts have no sizes of their own; show them at 36 dots per em.
    for (auto &x : ttFonts()) {
        if (face.empty() ? !seen.insert(upper(x.family)).second : !same(x.family, face)) continue;
        LogFont l;
        l.face = x.family;
        l.h = 48;
        l.weight = x.bold ? 700 : 400;
        l.italic = x.italic ? 255 : 0;
        l.charset = x.symbol ? 2 : 0;
        Font *f = realize(l, -36, 0);
        l.h = f->m.h;
        l.w = f->m.avg;
        l.pitch = (f->m.pitch & 0xf0) | (f->m.pitch & 1 ? 2 : 1);
        l.out = 3;
        l.clip = 2;
        l.quality = 1;
        if (!call(l, f->m, 4,
                x.bold && x.italic ? "Bold Italic"
                : x.bold           ? "Bold"
                : x.italic         ? "Italic"
                                   : "Regular"))
            return r;
    }
    (void)fam;
    return r;
}

API(GDI, EnumFonts, "wppp") {
    D(0);
    return enumFonts(d, HI(a[1]) ? gstr(a[1]) : "", a[2], a[3], false);
}

API(GDI, EnumFontFamilies, "wppp") {
    D(0);
    return enumFonts(d, HI(a[1]) ? gstr(a[1]) : "", a[2], a[3], true);
}

// Fonts are read at the start and stay, so these only say that all went well.
API(GDI, AddFontResource, "p") {
    return 1;
}

API(GDI, RemoveFontResource, "p") {
    return 1;
}

API(GDI, CreateScalableFontResource, "wppp") {
    return 0;
}

// Size of the structure, 3 = TrueType is there and turned on, language 409h (US English).
API(GDI, GetRasterizerCaps, "pw") {
    w16(a[0], 6);
    w16(a[0] + 2, 3);
    if (a[1] >= 6) w16(a[0] + 4, 0x409);
    return 1;
}

API(GDI, GetAspectRatioFilter, "w") {
    return 0;
}

API(GDI, GetAspectRatioFilterEx, "wp") {
    w32(a[1], 0);
    return 1;
}

// Triples of words: first character, second one, distance. Without a buffer the number of pairs.
API(GDI, GetKerningPairs, "wwp") {
    D(0);
    auto k = ttKern(fontOf(d));
    if (!HI(a[2])) return k.size();
    u32 n = std::min<u32>(a[1], k.size());
    for (u32 i = 0; i < n; i++) {
        w16(a[2] + i * 6, k[i].a);
        w16(a[2] + i * 6 + 2, k[i].b);
        w16(a[2] + i * 6 + 4, k[i].n);
    }
    return n;
}

// without a buffer the size that is needed
API(GDI, GetOutlineTextMetrics, "wwp") {
    D(0);
    Font *f = fontOf(d);
    u8 tm[31];
    putTm(tm, d, f->m);
    vector<u8> v = ttOutline(f, tm);
    if (v.empty()) return 0;
    if (!HI(a[2])) return v.size();
    u32 n = std::min<u32>(a[1], v.size());
    memcpy(gp(a[2], n), v.data(), n);
    return 1;
}

// Bytes from the font file. Arguments: DC, table, offset, buffer, length. The tag of the table comes with its
// first letter in the low byte.
API(GDI, GetFontData, "wllpl") {
    D(0);
    vector<u8> v = ttTable(fontOf(d), __builtin_bswap32(a[1]));
    if (v.empty()) return -1;
    if (!HI(a[3])) return v.size();
    u32 n = a[2] < v.size() ? std::min<u32>(a[4], v.size() - a[2]) : 0;
    for (u32 i = 0; i < n; i++) w8(a[3] + i, v[a[2] + i]);
    return n;
}

// -1: not available
API(GDI, GetGlyphOutline, "wwwplpp") {
    return -1;
}

// ---- Regions

static u16 newRgn(const Rgn &r) {
    OP o = std::make_shared<Obj>(ORgn);
    o->rgn = r;
    return addObj(o);
}

// What many functions return: 1 empty, 2 one rectangle, 3 more.
static u32 cx(const Rgn &r) {
    return r.empty() ? 1 : r.v.size() == 1 ? 2 : 3;
}

API(GDI, CreateRectRgn, "wwww") {
    return newRgn(Rgn(Rc{a.s(0), a.s(1), a.s(2), a.s(3)}));
}

API(GDI, CreateRectRgnIndirect, "p") {
    return newRgn(Rgn(getRc(a[0])));
}

API(GDI, SetRectRgn, "wwwww") {
    if (OP o = obj(a[0], ORgn)) o->rgn = Rgn(Rc{a.s(1), a.s(2), a.s(3), a.s(4)});
    return 1;
}

// The set dots of a mask as a region in the usual form, with bands as in combine().
static Rgn fromMask(const Mask &m) {
    Rgn o;
    size_t prev = 0, pn = 0;
    for (int y = m.b.t; y < m.b.b; y++) {
        size_t st = o.v.size();
        for (int x = m.b.l; x < m.b.r;) {
            if (!m.get(x, y)) {
                x++;
                continue;
            }
            int s = x;
            while (m.get(x, y)) x++;
            o.v.push_back({s, y, x, y + 1});
        }
        size_t n = o.v.size() - st;
        bool q = n && n == pn && o.v[prev].b == y;
        for (size_t k = 0; q && k < n; k++)
            q = o.v[prev + k].l == o.v[st + k].l && o.v[prev + k].r == o.v[st + k].r;
        if (q) {
            for (size_t k = 0; k < n; k++) o.v[prev + k].b = y + 1;
            o.v.resize(st);
        } else {
            prev = st;
            pn = n;
        }
    }
    return o;
}

// An oval or a rounded box as a region. Too large ones come out empty.
static u16 shapeRgn(Rc r, int ew, int eh) {
    if (r.empty() || r.w() > 4000 || r.h() > 4000) return newRgn({});
    Mask m(r);
    fillMask(m, {shapes::ring(r.l, r.t, r.w(), r.h(), ew, eh)}, false);
    return newRgn(fromMask(m));
}

API(GDI, CreateEllipticRgn, "wwww") {
    Rc r{a.s(0), a.s(1), a.s(2), a.s(3)};
    return shapeRgn(r, r.w(), r.h());
}

API(GDI, CreateEllipticRgnIndirect, "p") {
    Rc r = getRc(a[0]);
    return shapeRgn(r, r.w(), r.h());
}

API(GDI, CreateRoundRectRgn, "wwwwww") {
    return shapeRgn({a.s(0), a.s(1), a.s(2), a.s(3)}, a.s(4), a.s(5));
}

// Paints the polygon white into a picture of its own and takes the white dots.
API(GDI, CreatePolygonRgn, "pww") {
    static std::shared_ptr<Surf> s;
    vector<Pt> p;
    Rc b;
    for (u32 i = 0; i < a[1]; i++) {
        int x = (s16)r16(a[0] + i * 4), y = (s16)r16(a[0] + i * 4 + 2);
        p.push_back({x, y});
        b = join(b, {x, y, x + 1, y + 1});
    }
    if (b.empty() || b.w() > 4000 || b.h() > 4000) return newRgn({});
    DC t;
    t.s = std::make_shared<Surf>(b.w(), b.h(), true);
    t.vis = Rgn(Rc{0, 0, b.w(), b.h()});
    for (auto &q : p) {
        q.first -= b.l;
        q.second -= b.t;
    }
    polyFill(&t, {p}, obj(stock[0]), a[2]);
    Mask m(b);
    for (int y = 0; y < b.h(); y++)
        for (int x = 0; x < b.w(); x++)
            if (t.s->row(y)[x]) m.set(x + b.l, y + b.t);
    return newRgn(fromMask(m));
}

// result, first, second, operation as in combine(); 5 copies the first
API(GDI, CombineRgn, "wwww") {
    OP o = obj(a[0], ORgn), p = obj(a[1], ORgn), q = obj(a[2], ORgn);
    if (!o || !p) return 0;
    o->rgn = a[3] == 5 || !q ? p->rgn : combine(p->rgn, q->rgn, a[3]);
    return cx(o->rgn);
}

API(GDI, EqualRgn, "ww") {
    OP p = obj(a[0], ORgn), q = obj(a[1], ORgn);
    return p && q && p->rgn.v == q->rgn.v;
}

API(GDI, OffsetRgn, "www") {
    OP o = obj(a[0], ORgn);
    if (!o) return 0;
    o->rgn.move(a.s(1), a.s(2));
    return cx(o->rgn);
}

API(GDI, GetRgnBox, "wp") {
    OP o = obj(a[0], ORgn);
    if (!o) return 0;
    putRc(a[1], o->rgn.box());
    return cx(o->rgn);
}

API(GDI, PtInRegion, "www") {
    OP o = obj(a[0], ORgn);
    return o && o->rgn.has(a.s(1), a.s(2));
}

API(GDI, RectInRegion, "wp") {
    OP o = obj(a[0], ORgn);
    return o && o->rgn.hits(getRc(a[1]));
}

// Coordinates of a region are logical when it is painted, but device units when it clips.
static void fillRgn(DC *d, const Rgn &r, OP b) {
    for (auto &q : r.v) fillBrush(d, devRc(d, q.l, q.t, q.r, q.b), b);
}

API(GDI, FillRgn, "www") {
    D(0);
    OP o = obj(a[1], ORgn), b = obj(a[2], OBrush);
    if (!o) return 0;
    fillRgn(d, o->rgn, b);
    return 1;
}

API(GDI, PaintRgn, "ww") {
    D(0);
    OP o = obj(a[1], ORgn);
    if (!o) return 0;
    fillRgn(d, o->rgn, d->brush);
    return 1;
}

API(GDI, InvertRgn, "ww") {
    D(0);
    OP o = obj(a[1], ORgn);
    if (!o) return 0;
    for (auto &q : o->rgn.v) invert(d, devRc(d, q.l, q.t, q.r, q.b));
    return 1;
}

// Makes the region smaller by w and h on each side and paints the difference. A region gets smaller when it
// is intersected with itself moved to both sides; as it shrinks the next step can be longer.
API(GDI, FrameRgn, "wwwww") {
    D(0);
    OP o = obj(a[1], ORgn), b = obj(a[2], OBrush);
    if (!o) return 0;
    Rgn in = o->rgn;
    int w = a.s(3), h = a.s(4);
    for (int k = 0; k < 2; k++)
        for (int n = k ? h : w, i = 0; i < n;) {
            int z = std::min(n - i, i + 1);
            i += z;
            Rgn u = in, v = in;
            u.move(k ? 0 : z, k ? z : 0);
            v.move(k ? 0 : -z, k ? -z : 0);
            in = combine(combine(in, u, 1), v, 1);
        }
    fillRgn(d, combine(o->rgn, in, 4), b);
    return 1;
}

// region 0: no clipping
API(GDI, SelectClipRgn, "ww") {
    D(0);
    OP o = obj(a[1], ORgn);
    d->clipped = o != nullptr;
    d->clip = o ? o->rgn : Rgn();
    return o ? cx(o->rgn) : 2;
}

// The clip region, or the visible part if there is none, in device units.
static Rgn curClip(DC *d) {
    if (d->clipped) return d->clip;
    Rgn r = d->vis;
    r.move(-d->ox, -d->oy);
    return r;
}

API(GDI, IntersectClipRect, "wwwww") {
    D(0);
    d->clip = combine(curClip(d), Rgn(devRc(d, a.s(1), a.s(2), a.s(3), a.s(4))), 1);
    d->clipped = true;
    return cx(d->clip);
}

API(GDI, ExcludeClipRect, "wwwww") {
    D(0);
    d->clip = combine(curClip(d), Rgn(devRc(d, a.s(1), a.s(2), a.s(3), a.s(4))), 4);
    d->clipped = true;
    return cx(d->clip);
}

API(GDI, OffsetClipRgn, "www") {
    D(0);
    if (d->clipped) d->clip.move(a.s(1), a.s(2));
    return cx(d->clip);
}

// Does nothing. 2: one rectangle
API(GDI, ExcludeVisRect, "wwwww") {
    return 2;
}

// the box in logical units, although clipping works in dots
API(GDI, GetClipBox, "wp") {
    D(0);
    Rgn r = clipOf(d);
    Rc b = r.box();
    if (!b.empty()) b = b.off(-d->ox, -d->oy);
    dp2lp(d, b.l, b.t);
    dp2lp(d, b.r, b.b);
    putRc(a[1], b);
    return cx(r);
}

API(GDI, PtVisible, "www") {
    D(0);
    int x = a.s(1), y = a.s(2);
    lp2dp(d, x, y);
    return clipOf(d).has(x + d->ox, y + d->oy);
}

API(GDI, RectVisible, "wp") {
    D(0);
    Rc r = getRc(a[1]);
    return clipOf(d).hits(devRc(d, r.l, r.t, r.r, r.b).off(d->ox, d->oy));
}

// ---- Palettes: the screen has all colors, so a palette is only a table

// PALETTEENTRY in memory: red, green, blue, flags. We keep flags << 24 | RRGGBB.
static u32 pe(FP p) {
    return (u32)r8(p + 3) << 24 | r8(p) << 16 | r8(p + 1) << 8 | r8(p + 2);
}

// LOGPALETTE: version, number, entries
API(GDI, CreatePalette, "p") {
    OP o = std::make_shared<Obj>(OPal);
    int n = r16(a[0] + 2);
    for (int i = 0; i < n; i++) o->pal.push_back(pe(a[0] + 4 + i * 4));
    return addObj(o);
}

API(GDI, GetPaletteEntries, "wwwp") {
    OP o = obj(a[0], OPal);
    if (!o) return 0;
    if (!HI(a[3])) return o->pal.size();
    u32 n = 0;
    for (; n < a[2] && a[1] + n < o->pal.size(); n++)
        w32(a[3] + n * 4, swapRB(o->pal[a[1] + n]) | (o->pal[a[1] + n] & 0xff000000));
    return n;
}

// Arguments: palette, first entry, number, entries. AnimatePalette changes nothing that is already on the
// screen.
static u32 setPal(Args &a) {
    OP o = obj(a[0], OPal);
    if (!o) return 0;
    u32 n = 0;
    for (; n < a[2] && a[1] + n < o->pal.size(); n++) o->pal[a[1] + n] = pe(a[3] + n * 4);
    return n;
}

API(GDI, SetPaletteEntries, "wwwp") {
    return setPal(a);
}

API(GDI, AnimatePalette, "wwwp") {
    return setPal(a);
}

API(GDI, ResizePalette, "ww") {
    OP o = obj(a[0], OPal);
    if (o) o->pal.resize(a[1]);
    return 1;
}

API(GDI, GetNearestPaletteIndex, "wl") {
    OP o = obj(a[0], OPal);
    if (!o) return 0;
    u32 p = swapRB(a[1]) & 0xffffff;
    int bi = 0, bd = 1 << 30;
    for (size_t i = 0; i < o->pal.size(); i++) {
        u32 t = o->pal[i];
        int r = (p >> 16 & 255) - (t >> 16 & 255), g = (p >> 8 & 255) - (t >> 8 & 255),
            z = (p & 255) - (t & 255), e = r * r + g * g + z * z;
        if (e < bd) {
            bd = e;
            bi = i;
        }
    }
    return bi;
}

// the 20 colors of Windows, then black
API(GDI, GetSystemPaletteEntries, "wwwp") {
    OP o = obj(stock[15]);
    if (!HI(a[3])) return 0;
    for (u32 i = 0; i < a[2]; i++) w32(a[3] + i * 4, a[1] + i < 20 ? swapRB(o->pal[a[1] + i]) : 0);
    return a[2];
}

// 1: the system keeps its 20 colors
API(GDI, GetSystemPaletteUse, "w") {
    return 1;
}

API(GDI, SetSystemPaletteUse, "ww") {
    return 1;
}

API(GDI, UpdateColors, "w") {
    return 0;
}

// USER's SelectPalette ends here too. The third argument (background palette) makes no difference.
API(GDI, GDISelectPalette, "www") {
    D(0);
    OP o = obj(a[1], OPal);
    if (!o) return 0;
    u16 old = d->hpal;
    d->pal = o;
    d->hpal = a[1];
    return old;
}

API(GDI, GDIRealizePalette, "w") {
    return 0;
}

API(USER, SelectPalette, "www") {
    return GDI_GDISelectPalette(a);
}

API(USER, RealizePalette, "w") {
    return 0;
}

#include "metafile.h"

// A DC without bringing it up to date.
DC *rawDc(u16 h) {
    auto it = dcs.find(h);
    return it == dcs.end() ? nullptr : it->second;
}

// The later variants of Windows 3.1, which store the old value through a pointer and return 1. P: which
// argument the pointer is.
#define EX(N, S, P)                                                                                          \
    API(GDI, N##Ex, S) {                                                                                     \
        u32 r = GDI_##N(a);                                                                                  \
        if (HI(a[P])) w32(a[P], r);                                                                          \
        return 1;                                                                                            \
    }

EX(MoveTo, "wwwp", 3)

EX(SetWindowOrg, "wwwp", 3)
EX(SetWindowExt, "wwwp", 3)
EX(SetViewportOrg, "wwwp", 3)
EX(SetViewportExt, "wwwp", 3)
EX(OffsetWindowOrg, "wwwp", 3)
EX(OffsetViewportOrg, "wwwp", 3)
EX(GetWindowOrg, "wp", 1)
EX(GetWindowExt, "wp", 1)
EX(GetViewportOrg, "wp", 1)
EX(GetViewportExt, "wp", 1)
EX(GetCurrentPosition, "wp", 1)
EX(ScaleWindowExt, "wwwwwp", 5)
EX(ScaleViewportExt, "wwwwwp", 5)
EX(GetBrushOrg, "wp", 1)

API(GDI, SetObjectOwner, "ww") {
    return 1;
}

API(GDI, MakeObjectPrivate, "ww") {
    return 0;
}

// ---- WinG

// The documented functions of WING.DLL, on top of our GDI. The original cannot be used, as it reaches into
// the memory of Microsoft's GDI. See dibPull for how a picture is shared with a program.

// RGBQUAD
static u32 rgbq(FP p) {
    return r32(p) & 0xffffff;
}

// A new color table: work out all dots again and forget the nearest colors.
static void dibPalette(Surf &s) {
    Dib &d = *s.dib;
    d.near.clear();
    for (size_t i = 0; i < d.idx.size(); i++) s.px[i] = d.sh[i] = d.pal[d.idx[i]];
}

API(WING, WinGCreateDC, "") {
    static Args z;
    return GDI_CreateCompatibleDC(z);
}

// The format that we recommend: 8 bits, lines from the bottom. The height is only a sign, 1.
API(WING, WinGRecommendDIBFormat, "p") {
    FP p = a[0];
    for (int i = 0; i < 40; i += 4) w32(p + i, 0);
    w32(p, 40);
    w32(p + 4, scrW);
    w32(p + 8, 1);
    w16(p + 12, 1);
    w16(p + 14, 8);
    return 1;
}

// Arguments: DC, header with colors, where to store the pointer to the dots.
API(WING, WinGCreateBitmap, "wpp") {
    FP p = a[1];
    int w = (s32)r32(p + 4), h = (s32)r32(p + 8);
    if (r16(p + 14) != 8 || r32(p + 16) || w <= 0 || !h || w > 8192 || abs(h) > 8192) return 0;
    auto s = std::make_shared<Surf>(w, abs(h));
    s->dib = std::make_shared<Dib>();
    Dib &d = *s->dib;
    d.down = h < 0;
    d.pitch = (w + 3) & ~3;
    // 40h: filled with zeros. The owner FFFFh keeps the block when the program ends; the bitmap frees it.
    d.mem = galloc(0x40, d.pitch * abs(h), 0xffff);
    if (!d.mem) return 0;
    u32 n = r32(p + 32);
    if (!n || n > 256) n = 256;
    for (u32 i = 0; i < n; i++) d.pal[i] = rgbq(p + 40 + i * 4);
    d.idx.assign(s->px.size(), 0);
    d.sh.resize(s->px.size());
    dibPalette(*s);
    if (HI(a[2])) w32(a[2], glock(d.mem));
    return bitmapFrom(s);
}

// The pointer to the dots, and a header if the program wants one.
API(WING, WinGGetDIBPointer, "wp") {
    OP o = obj(a[0], OBitmap);
    if (!o || !o->bmp->dib) return 0;
    Surf &s = *o->bmp;
    if (HI(a[1])) {
        FP p = a[1];
        for (int i = 0; i < 40; i += 4) w32(p + i, 0);
        w32(p, 40);
        w32(p + 4, s.w);
        w32(p + 8, s.dib->down ? -s.h : s.h);
        w16(p + 12, 1);
        w16(p + 14, 8);
    }
    return glock(s.dib->mem);
}

// Arguments: DC, first color, number, colors.
API(WING, WinGGetDIBColorTable, "wwwp") {
    D(0);
    if (!d->s || !d->s->dib) return 0;
    u32 n = 0;
    for (u32 i = a[1]; i < 256 && n < a[2]; i++, n++) w32(a[3] + n * 4, d->s->dib->pal[i]);
    return n;
}

API(WING, WinGSetDIBColorTable, "wwwp") {
    D(0);
    if (!d->s || !d->s->dib) return 0;
    u32 n = 0;
    bool ch = false;
    for (u32 i = a[1]; i < 256 && n < a[2]; i++, n++) {
        u32 q = rgbq(a[3] + n * 4);
        ch |= q != d->s->dib->pal[i];
        d->s->dib->pal[i] = q;
    }
    if (ch) dibPalette(*d->s);
    return n;
}

// 256 colors: the first 10 of Windows, a cube of 6 x 6 x 6 colors, 20 grays, the last 10 of Windows.
API(WING, WinGCreateHalftonePalette, "") {
    OP o = std::make_shared<Obj>(OPal);
    auto &v = o->pal;
    OP st = obj(stock[15]);
    for (int i = 0; i < 10; i++) v.push_back(st->pal[i]);
    for (int b = 0; b < 6; b++)
        for (int g = 0; g < 6; g++)
            for (int r = 0; r < 6; r++) v.push_back(r * 51 << 16 | g * 51 << 8 | b * 51);
    while (v.size() < 246) {
        int k = (v.size() - 226 + 1) * 255 / 21;
        v.push_back(k << 16 | k << 8 | k);
    }
    for (int i = 10; i < 20; i++) v.push_back(st->pal[i]);
    return addObj(o);
}

// The color itself is enough, since we do not need halftones.
API(WING, WinGCreateHalftoneBrush, "wlw") {
    return makeBrush(a[1] & 0xffffff);
}

// plain copies, 00CC0020h = SRCCOPY
API(WING, WinGStretchBlt, "wwwwwwwwww") {
    D(0);
    return stretch(d, a.s(1), a.s(2), a.s(3), a.s(4), dcOf(a[5]), a.s(6), a.s(7), a.s(8), a.s(9), 0xcc0020);
}

API(WING, WinGBitBlt, "wwwwwwww") {
    D(0);
    return stretch(d, a.s(1), a.s(2), a.s(3), a.s(4), dcOf(a[5]), a.s(6), a.s(7), a.s(3), a.s(4), 0xcc0020);
}

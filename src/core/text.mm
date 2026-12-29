// TrueType fonts of the user's Windows folder, drawn with Core Text.
#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>
#include "gdi.h"
#include <cmath>
#include <dirent.h>

static u16 be(const u8 *p) {
    return p[0] << 8 | p[1];
}

static u32 be4(const u8 *p) {
    return (u32)be(p) << 16 | be(p + 2);
}

struct Tab {
    int upm = 2048, asc = 0, desc = 0, gap = 0, hasc = 0, hdesc = 0, avg = 0;
};

struct VRec {
    int asc, desc;
}; // the tables of a font for the screen: heights (VDMX) and letter widths (hdmx) by dots per em, as Windows uses them

struct TT {
    CGFontRef cg = nullptr;
    Tab t;
    std::map<int, VRec> v;
    std::map<int, vector<u8>> adv;
};

static std::map<string, TT> open_;

static TT &face(const string &path) {
    TT &f = open_[path];
    if (f.cg) return f;
    NSData *d = [NSData dataWithContentsOfFile:@(path.c_str())];
    if (!d) return f;
    CGDataProviderRef p = CGDataProviderCreateWithCFData((__bridge CFDataRef)d);
    f.cg = CGFontCreateWithDataProvider(p);
    CGDataProviderRelease(p);
    if (!f.cg) return f;
    auto tab = [&](u32 tag) {
        return (__bridge_transfer NSData *)CGFontCopyTableForTag(f.cg, tag);
    };
    NSData *h = tab('head'), *o = tab('OS/2'), *a = tab('hhea');
    if (h.length > 20) f.t.upm = be((u8 *)h.bytes + 18);
    if (a.length > 10) {
        const u8 *q = (u8 *)a.bytes;
        f.t.hasc = (s16)be(q + 4);
        f.t.hdesc = -(s16)be(q + 6);
        f.t.gap = (s16)be(q + 8);
    }
    f.t.asc = f.t.hasc;
    f.t.desc = f.t.hdesc;
    if (o.length >= 78) {
        const u8 *q = (u8 *)o.bytes;
        f.t.avg = (s16)be(q + 2);
        f.t.asc = be(q + 74);
        f.t.desc = be(q + 76);
    }
    if (NSData *z = tab('VDMX'); z.length > 6) {
        const u8 *q = (u8 *)z.bytes;
        u32 n = z.length;
        int k = be(q + 4);
        for (int i = 0; i < k; i++) {
            const u8 *r = q + 6 + i * 4;
            if (6u + k * 6 > n || !((!r[1]) || (r[1] == 1 && r[2] <= 1 && r[3] >= 1))) continue;
            u32 o2 = be(q + 6 + k * 4 + i * 2);
            if (o2 + 4 > n) break;
            int c = be(q + o2);
            for (int j = 0; j < c && o2 + 4 + j * 6 + 6 <= n; j++) {
                const u8 *e = q + o2 + 4 + j * 6;
                f.v[be(e)] = {(s16)be(e + 2), -(s16)be(e + 4)};
            }
            break;
        }
    }
    if (NSData *z = tab('hdmx'); z.length > 8) {
        const u8 *q = (u8 *)z.bytes;
        int c = be(q + 2);
        u32 sz = be4(q + 4);
        if (sz > 2)
            for (int i = 0; i < c && 8 + (u64)(i + 1) * sz <= z.length; i++)
                f.adv[q[8 + i * sz]].assign(q + 8 + i * sz + 2, q + 8 + (i + 1) * sz);
    }
    return f;
}

const vector<TTInfo> &ttFonts() {
    static vector<TTInfo> v;
    static bool done;
    if (done) return v;
    done = true;
    string dir;
    if (!hostPath("C:\\WINDOWS\\SYSTEM", dir)) return v;
    if (DIR *d = opendir(dir.c_str())) {
        while (dirent *e = readdir(d)) {
            string n = upper(e->d_name);
            if (n.size() < 5 || n.substr(n.size() - 4) != ".TTF") continue;
            string p = dir + "/" + e->d_name;
            NSData *f = [NSData dataWithContentsOfFile:@(p.c_str())];
            if (f.length < 100) continue;
            const u8 *b = (const u8 *)f.bytes;
            TTInfo t;
            t.path = p;
            t.bold = t.italic = t.symbol = false;
            int nt = be(b + 4);
            for (int i = 0; i < nt && 12u + i * 16 + 16 <= f.length; i++) {
                const u8 *q = b + 12 + i * 16;
                u32 tag = be4(q), o = be4(q + 8), l = be4(q + 12);
                if (o + l > f.length) continue;
                if (tag == 'head') {
                    int m = be(b + o + 44);
                    t.bold = m & 1;
                    t.italic = m & 2;
                }
                if (tag == 'name') {
                    int c = be(b + o + 2), so = be(b + o + 4);
                    for (int k = 0; k < c; k++) {
                        const u8 *r = b + o + 6 + k * 12;
                        if (be(r) == 3 && be(r + 6) == 1 && (be(r + 4) == 0x409 || t.family.empty())) {
                            string s;
                            const u8 *z = b + o + so + be(r + 10);
                            for (int j = 1; j < be(r + 8); j += 2) s += z[j];
                            t.family = s;
                            t.symbol = be(r + 2) == 0;
                        }
                    }
                }
            }
            if (!t.family.empty()) v.push_back(t);
        }
        closedir(d);
    }
    std::sort(v.begin(), v.end(), [](const TTInfo &a, const TTInfo &b) { return a.family < b.family; });
    return v;
}

double ttEmFor(const TTInfo &f, int cell) {
    TT &q = face(f.path);
    Tab &t = q.t;
    int em = 0;
    for (auto &[p, r] : q.v)
        if (r.asc + r.desc <= cell) em = p;
    if (em && cell <= q.v.rbegin()->second.asc + q.v.rbegin()->second.desc) return em;
    return t.asc + t.desc ? std::max(1., floor((double)cell * t.upm / (t.asc + t.desc) + .01)) : cell;
}

u16 ansiToUni(u8 ch) {
    static const u16 hi[32] = {0x20ac, 0x81, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021, 0x2c6, 0x2030,
        0x160, 0x2039, 0x152, 0x8d, 0x17d, 0x8f, 0x90, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
        0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0x9d, 0x17e, 0x178};
    return ch >= 0x80 && ch < 0xa0 ? hi[ch - 0x80] : ch;
}

struct TTFont : Font {
    const TT *t = nullptr;
    double em = 0;
    CTFontRef f;
    bool sym, fakeBold;
    const vector<u8> *wid = nullptr;
    std::map<int, Glyph> g;

    const Glyph &glyph(u8 ch) override {
        auto it = g.find(ch);
        if (it != g.end()) return it->second;
        Glyph &o = g[ch];
        UniChar u = sym ? 0xf000 + ch : ansiToUni(ch);
        CGGlyph id = 0;
        if (!CTFontGetGlyphsForCharacters(f, &u, &id, 1) && sym) {
            u = ch;
            CTFontGetGlyphsForCharacters(f, &u, &id, 1);
        }
        CGSize a;
        CTFontGetAdvancesForGlyphs(f, kCTFontOrientationHorizontal, &id, &a, 1);
        o.adv =
            (wid && id < wid->size() ? (*wid)[id] : std::max(0, (int)lround(a.width))) + (fakeBold ? 1 : 0);
        CGRect b = CTFontGetBoundingRectsForGlyphs(f, kCTFontOrientationHorizontal, &id, nullptr, 1);
        if (ch < 32 || b.size.width <= 0 || b.size.height <= 0) return o;
        int x0 = floor(b.origin.x) - 1, x1 = ceil(CGRectGetMaxX(b)) + 2, y0 = floor(b.origin.y) - 1,
            y1 = ceil(CGRectGetMaxY(b)) + 1;
        o.x = x0;
        o.y = m.asc - y1;
        o.w = x1 - x0;
        o.h = y1 - y0;
        o.a.assign((size_t)o.w * o.h, 0);
        CGContextRef x =
            CGBitmapContextCreate(o.a.data(), o.w, o.h, 8, o.w, nullptr, (CGBitmapInfo)kCGImageAlphaOnly);
        CGContextSetShouldSmoothFonts(x, false);
        CGContextSetAllowsFontSubpixelPositioning(x, false);
        CGPoint p = CGPointMake(-x0, -y0);
        CTFontDrawGlyphs(f, &id, &p, 1, x);
        if (fakeBold) {
            p.x += 1;
            CTFontDrawGlyphs(f, &id, &p, 1, x);
        }
        CGContextRelease(x);
        return o;
    }
};

Font *ttMake(const TTInfo &i, double em, int width, bool bold, bool italic) {
    TT &t = face(i.path);
    if (!t.cg) return nullptr;
    TTFont *f = new TTFont;
    em = std::max(em, 2.0);
    double k = em / t.t.upm;
    double sx = 1;
    if (width > 0 && t.t.avg) sx = width / std::max(1., round(t.t.avg * k));
    CGAffineTransform m = CGAffineTransformMake(sx, 0, italic && !i.italic ? 0.25 : 0, 1, 0, 0);
    f->f = CTFontCreateWithGraphicsFont(t.cg, em, &m, nullptr);
    f->t = &t;
    f->em = em;
    f->sym = i.symbol;
    f->fakeBold = bold && !i.bold;
    if (auto w = t.adv.find((int)em); sx == 1 && w != t.adv.end() && em == (int)em) f->wid = &w->second;
    Metrics &q = f->m;
    q.asc = lround(t.t.asc * k);
    q.desc = lround(t.t.desc * k);
    if (auto v = t.v.find((int)em); v != t.v.end() && em == (int)em)
        q.asc = v->second.asc, q.desc = v->second.desc;
    q.h = q.asc + q.desc;
    q.il = std::max(0, q.h - (int)lround(em));
    q.el = std::max(0, (int)lround((t.t.gap - ((t.t.asc + t.t.desc) - (t.t.hasc + t.t.hdesc))) * k));
    q.avg = std::max(1, (int)lround(t.t.avg * k * sx));
    CGRect b = CGFontGetFontBBox(t.cg);
    q.max = std::max(1, (int)lround(b.size.width * k * sx));
    q.weight = bold || i.bold ? 700 : 400;
    q.italic = italic || i.italic;
    q.first = 30;
    q.last = 255;
    q.def = 31;
    q.brk = 32;
    q.charset = i.symbol ? 2 : 0;
    q.tt = true;
    q.face = i.family;
    bool fixed = f->glyph('i').adv == f->glyph('W').adv;
    string u = upper(i.family);
    int fam = u.find("COURIER") != string::npos ? 0x30
              : u.find("TIMES") != string::npos || u.find("BOOK") != string::npos ||
                      u.find("SCHOOL") != string::npos
                  ? 0x10
              : i.symbol                         ? 0x10
              : u.find("SCRIPT") != string::npos ? 0x40
                                                 : 0x20;
    q.pitch = fam | 6 | (fixed ? 0 : 1);
    return f;
}

// ---- what a program may read of a TrueType font: its tables, letter pairs and outline measures
static TTFont *ttOf(Font *f) {
    return f->m.tt ? static_cast<TTFont *>(f) : nullptr;
}

vector<u8> ttTable(Font *f, u32 tag) {
    TTFont *t = ttOf(f);
    if (!t) return {};
    NSData *d = (__bridge_transfer NSData *)CGFontCopyTableForTag(t->t->cg, tag);
    const u8 *p = (const u8 *)d.bytes;
    return d ? vector<u8>(p, p + d.length) : vector<u8>();
}

vector<LetterPair> ttKern(Font *f) {
    vector<LetterPair> r;
    TTFont *t = ttOf(f);
    if (!t) return r;
    vector<u8> k = ttTable(f, 'kern');
    if (k.size() < 18 || be(&k[8]) >> 8) return r;
    std::map<int, int> ch;
    for (int c = 32; c < 256; c++) {
        UniChar u = t->sym ? 0xf000 + c : ansiToUni(c);
        CGGlyph g;
        if (CTFontGetGlyphsForCharacters(t->f, &u, &g, 1) && g) ch[g] = c;
    }
    int n = be(&k[10]);
    for (int i = 0; i < n && 18u + i * 6 + 6 <= k.size(); i++) {
        const u8 *q = &k[18 + i * 6];
        auto a = ch.find(be(q)), b = ch.find(be(q + 2));
        if (a != ch.end() && b != ch.end())
            r.push_back({a->second, b->second, (int)lround((s16)be(q + 4) * t->em / t->t->t.upm)});
    }
    return r;
}

static string ttName(const vector<u8> &b, int id) {
    if (b.size() < 6) return "";
    int c = be(&b[2]), so = be(&b[4]);
    string s;
    for (int k = 0; k < c && 6u + k * 12 + 12 <= b.size(); k++) {
        const u8 *r = &b[6 + k * 12];
        u32 at = so + be(r + 10), l = be(r + 8);
        if (be(r) != 3 || be(r + 6) != id || at + l > b.size() || (!s.empty() && be(r + 4) != 0x409))
            continue;
        s.clear();
        for (u32 j = 1; j < l; j += 2) s += (char)b[at + j];
    }
    return s;
}

vector<u8> ttOutline(Font *f, const u8 *tm) {
    vector<u8> v;
    TTFont *t = ttOf(f), *z = t;
    vector<u8> o = ttTable(f, 'OS/2'), h = ttTable(f, 'head'), a = ttTable(f, 'hhea'), p = ttTable(f, 'post'),
               nm = ttTable(f, 'name');
    if (!z || o.size() < 78 || h.size() < 54 || a.size() < 36 || p.size() < 12) return v;
    auto w = [&](int x) {
        v.push_back(x);
        v.push_back(x >> 8);
    };
    auto e = [&](const vector<u8> &b, int at) {
        w((int)lround((s16)be(&b[at]) * t->em / t->t->t.upm));
    };
    w(0);
    v.insert(v.end(), tm, tm + 31);
    v.push_back(0);
    v.insert(v.end(), &o[32], &o[42]);
    w(be(&o[62]));
    w(be(&o[8]));
    w((s16)be(&a[18]));
    w((s16)be(&a[20]));
    w((s16)be(&p[4]) * 10);
    w(t->t->t.upm);
    e(o, 68);
    e(o, 70);
    e(o, 72);
    w((int)t->em / 2);
    w((int)t->em / 4);
    e(h, 36);
    e(h, 42);
    e(h, 40);
    e(h, 38);
    e(a, 4);
    e(a, 6);
    e(a, 8);
    w(0);
    for (int i = 10; i < 26; i += 2) e(o, i);
    e(o, 26);
    e(o, 28);
    e(p, 8);
    e(p, 10);
    string s[4] = {ttName(nm, 1), ttName(nm, 4), ttName(nm, 2), ttName(nm, 3)};
    int at = 114;
    for (auto &x : s) {
        w(at);
        at += x.size() + 1;
    }
    for (auto &x : s) {
        v.insert(v.end(), x.begin(), x.end());
        v.push_back(0);
    }
    v[0] = v.size();
    v[1] = v.size() >> 8;
    return v;
}

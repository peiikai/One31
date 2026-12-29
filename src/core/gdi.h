// GDI: device contexts, bitmaps, regions, fonts. Pixels are 32 bit 00RRGGBB everywhere; a monochrome bitmap holds only 000000 and FFFFFF.
#pragma once
#include "core.h"

struct Rc {
    int l = 0, t = 0, r = 0, b = 0;

    int w() const { return r - l; }

    int h() const { return b - t; }

    bool empty() const { return l >= r || t >= b; }

    bool has(int x, int y) const { return x >= l && x < r && y >= t && y < b; }

    Rc off(int x, int y) const { return {l + x, t + y, r + x, b + y}; }

    bool operator==(const Rc &) const = default;
};

inline Rc isect(const Rc &a, const Rc &b) {
    Rc q{std::max(a.l, b.l), std::max(a.t, b.t), std::min(a.r, b.r), std::min(a.b, b.b)};
    if (q.empty()) return {};
    return q;
}

inline Rc join(const Rc &a, const Rc &b) {
    return a.empty()   ? b
           : b.empty() ? a
                       : Rc{std::min(a.l, b.l), std::min(a.t, b.t), std::max(a.r, b.r), std::max(a.b, b.b)};
}

struct Rgn {
    vector<Rc> v;

    Rgn() {}

    Rgn(const Rc &r) {
        if (!r.empty()) v.push_back(r);
    }

    bool empty() const { return v.empty(); }

    Rc box() const {
        Rc q;
        for (auto &r : v) q = join(q, r);
        return q;
    }

    void move(int x, int y) {
        for (auto &r : v) r = r.off(x, y);
    }

    bool has(int x, int y) const {
        for (auto &r : v)
            if (r.has(x, y)) return true;
        return false;
    }

    bool hits(const Rc &q) const {
        for (auto &r : v)
            if (!isect(r, q).empty()) return true;
        return false;
    }
};

Rgn combine(const Rgn &a, const Rgn &b, int op); // 1 and, 2 or, 3 xor, 4 a without b

struct Dib {
    FP hdr = 0, bits = 0;
    int cols = 0; /* DIB driver: in the memory of the program itself */
    u16 mem = 0;
    int pitch = 0;
    bool down = false;
    u32 pal[256] = {};
    vector<u8> idx;
    vector<u32> sh;
    std::map<u32, u8> near;
    ~Dib();
}; // the 8 bit picture of WinG that a program writes into itself

struct Surf {
    std::shared_ptr<Dib> dib;
    int w = 0, h = 0;
    bool mono = false, dirty = true;
    vector<u32> px;

    Surf(int w, int h, bool m = false) : w(w), h(h), mono(m), px((size_t)w * h) {}

    u32 *row(int y) { return &px[(size_t)y * w]; }
};

struct LogFont {
    int h = 0, w = 0, esc = 0, weight = 0;
    u8 italic = 0, under = 0, strike = 0, charset = 0, out = 0, clip = 0, quality = 0, pitch = 0;
    string face;
};

struct Glyph {
    int adv = 0, x = 0, y = 0, w = 0, h = 0;
    vector<u8> a;
}; // x, y: from the cell's top left corner

struct Metrics {
    int h = 0, asc = 0, desc = 0, il = 0, el = 0, avg = 0, max = 0, weight = 400;
    u8 italic = 0, under = 0, strike = 0, first = 32, last = 255, def = 128, brk = 32, pitch = 0, charset = 0;
    int over = 0;
    bool tt = false;
    string face;
};

struct Font {
    Metrics m;
    virtual const Glyph &glyph(u8 ch) = 0;

    virtual ~Font() {}
};

struct TTInfo {
    string family, path;
    bool bold, italic, symbol;
};

const vector<TTInfo> &ttFonts();
Font *ttMake(const TTInfo &f, double em, int width, bool bold, bool italic);
double ttEmFor(const TTInfo &f, int cell);

struct LetterPair {
    int a, b, n;
};

vector<LetterPair> ttKern(Font *f);
vector<u8> ttTable(Font *f, u32 tag), ttOutline(Font *f, const u8 *tm); // text.mm

enum { OPen = 1, OBrush, OFont, OPal, OBitmap, ORgn, ODC, OMeta };

struct Obj {
    int type;
    int style = 0, width = 0;
    u32 color = 0;
    int hatch = 0;
    std::shared_ptr<Surf> bmp;
    bool stock = false;
    LogFont lf;
    vector<u32> pal;
    Rgn rgn;
    vector<u8> meta;
    int dimX = 0, dimY = 0;

    Obj(int t) : type(t) {}
};

typedef std::shared_ptr<Obj> OP;

struct DcState {
    int mapper = 0;
    OP pen, brush, font, bitmap, pal;
    u16 hpen = 0, hbrush = 0, hfont = 0, hbitmap = 0, hpal = 0;
    u32 text = 0, bk = 0xffffff;
    int bkmode = 2, rop2 = 13, poly = 1, stretch = 1, align = 0, map = 1, wox = 0, woy = 0, wex = 1, wey = 1,
        vox = 0, voy = 0, vex = 1, vey = 1, px = 0, py = 0, extra = 0, brk = 0, brkN = 0, bx = 0, by = 0,
        sbx = 0, sby = 0;
    bool clipped = false;
    Rgn clip;
}; // clip is in device units; sbx, sby: the brush origin when the brush was selected

struct DC : DcState {
    std::shared_ptr<Surf> s;
    int ox = 0, oy = 0;
    Rgn vis;
    u16 h = 0, hwnd = 0;
    int kind = 0;
    bool mem = false, info = false;
    u32 ver = ~0u;
    bool limited = false;
    Rgn lim;
    vector<DcState> saved;
    vector<u8> *meta = nullptr;
}; // ox, oy: the place of device 0,0 on the surface; vis: on the surface. kind: see user.cpp

OP obj(u16 h, int type = 0);
u16 addObj(OP o);
DC *dcOf(u16 h);
u16 newDC();
void freeDC(u16 h);
void userDc(DC *d); // user.cpp: brings surface, origin and visible region of a window's DC up to date
u32 pix(DC *d, u32 color);

inline u32 swapRB(u32 x) {
    return (x & 0xff00) | (x >> 16 & 255) | (x & 255) << 16;
}

u16 makeBrush(u32 color);
u16 makePen(int style, int w, u32 color);
u16 stockObj(int i);
u16 selectObj(u16 hdc, u16 h);
void deleteObj(u16 h);
void fillRect(DC *d, Rc r, u32 color);
void fillBrush(DC *d, Rc r, OP brush, u8 rop = 0xf0);
void frame(DC *d, Rc r, u32 color);
void invert(DC *d, Rc r);
void lineTo(DC *d, int x0, int y0, int x1, int y1, u32 color); // device units
int textWidth(DC *d, const string &s);
void textAt(DC *d, int x, int y, const string &s, u32 color);
Font *fontOf(DC *d); // device units, transparent
void textOut(DC *d, int x, int y, const string &s, int flags, const Rc *rc, const int *dx);
void blit(DC *d, Rc to, Surf *src, Rc from, u32 rop, u32 srcBk = 0xffffff);
std::shared_ptr<Surf> dibSurf(const u8 *hdr, const u8 *bits, DC *d, int usage, bool *mono = nullptr);
u32 dibColors(const u8 *hdr); // dibColors: bytes of header and colour table
void lp2dp(DC *d, int &x, int &y);
void dp2lp(DC *d, int &x, int &y);
Rc getRc(FP p);
void putRc(FP p, const Rc &r);
extern std::shared_ptr<Surf> screenSurf;
u16 bitmapFrom(std::shared_ptr<Surf> s);
void maskDraw(DC *d, int x, int y, Surf *andS, Surf *xorS);

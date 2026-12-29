// gdi.h: what our GDI offers to the rest of the native core: device contexts, bitmaps, brushes and pens,
// regions, fonts.
//
// Who implements what:
//   gdi.cpp      almost all of it, and the GDI functions that programs call
//   metafile.h   metafiles, included at the end of gdi.cpp
//   text.mm      TrueType fonts, drawn with Core Text
//   shapes.h     which dots belong to a line, an oval, a polygon
//   user.cpp     userDc(), which knows where a window is and how much of it is visible
//
// Rules for everything below:
//   - A picture (Surf) has one u32 per dot, 00RRGGBB, at every color depth. A monochrome one holds only
//     000000 and FFFFFF. What programs pass is a COLORREF, 00BBGGRR; pix() turns it into a dot.
//   - There are three systems of coordinates. Logical: what the program uses. Device: dots, counted from the
//     origin of the DC. Surface: dots of the picture itself. lp2dp() goes from logical to device, adding
//     DC::ox and oy goes from device to surface.
//   - The functions here take device coordinates unless noted; textOut() takes logical ones for x and y.
//   - Handles (u16) are what programs see. obj() and dcOf() turn them into objects, or null for a bad one.

#pragma once
#include "core.h"

// A rectangle. As in Windows the right column and the bottom row do not belong to it.
struct Rc {
    int l = 0, t = 0, r = 0, b = 0;

    int w() const { return r - l; }

    int h() const { return b - t; }

    bool empty() const { return l >= r || t >= b; }

    bool has(int x, int y) const { return x >= l && x < r && y >= t && y < b; }

    // moved by x, y
    Rc off(int x, int y) const { return {l + x, t + y, r + x, b + y}; }

    bool operator==(const Rc &) const = default;
};

// The part that both have. All zero if there is none, never a negative size.
inline Rc isect(const Rc &a, const Rc &b) {
    Rc q{std::max(a.l, b.l), std::max(a.t, b.t), std::min(a.r, b.r), std::min(a.b, b.b)};
    if (q.empty()) return {};
    return q;
}

// The smallest rectangle around both.
inline Rc join(const Rc &a, const Rc &b) {
    return a.empty()   ? b
           : b.empty() ? a
                       : Rc{std::min(a.l, b.l), std::min(a.t, b.t), std::max(a.r, b.r), std::max(a.b, b.b)};
}

// A region: rectangles that do not overlap. combine() keeps them sorted in bands, see there.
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

// A picture of 8 bits per dot that a program shares with us: it writes into the memory itself and also draws
// into it with GDI. WinG bitmaps are of this kind, and the DCs of the DIB driver, CreateDC("DIB", ...).
//
// The Surf it belongs to has the same picture in 32 bits. dibPull() and dibFlush() in gdi.cpp keep the two
// equal; idx and sh remember what both looked like the last time, which shows who changed what.
struct Dib {
    // hdr: the BITMAPINFO of the program, bits: its dots. Both only for the DIB driver, else 0.
    FP hdr = 0, bits = 0;
    // the number of colors in the table after hdr
    int cols = 0;
    // WinG: the memory block with the dots, which we allocated and which goes away with the bitmap
    u16 mem = 0;
    // bytes from one line to the next
    int pitch = 0;
    // The first line in memory is the top one. Usually a DIB begins with the bottom line.
    bool down = false;
    // The color table as 00RRGGBB, a copy of the program's bytes, a copy of Surf::px.
    u32 pal[256] = {};
    vector<u8> idx;
    vector<u32> sh;
    // color -> nearest entry of pal, filled as colors come up
    std::map<u32, u8> near;
    ~Dib();
};

// A picture: the screen, a window, a bitmap. px has w * h dots, line after line from the top.
struct Surf {
    // only for pictures shared with a program
    std::shared_ptr<Dib> dib;
    int w = 0, h = 0;
    // dirty: drawn on since the flag was last cleared
    bool mono = false, dirty = true;
    vector<u32> px;

    Surf(int w, int h, bool m = false) : w(w), h(h), mono(m), px((size_t)w * h) {}

    u32 *row(int y) { return &px[(size_t)y * w]; }
};

// LOGFONT, the description of a font that a program asks for. h and w are in logical units, weight is 400 for
// normal and 700 for bold, esc is the angle. The angle is stored and reported, but text is always level.
struct LogFont {
    int h = 0, w = 0, esc = 0, weight = 0;
    u8 italic = 0, under = 0, strike = 0, charset = 0, out = 0, clip = 0, quality = 0, pitch = 0;
    string face;
};

// The picture of one character. x, y is the place of its top left corner in the character cell, adv the
// distance to the next character. a has w * h bytes, 0 for no ink to 255 for full ink.
struct Glyph {
    int adv = 0, x = 0, y = 0, w = 0, h = 0;
    vector<u8> a;
};

// TEXTMETRIC in dots. il and el: internal and external leading, avg and max: widths, def: shown for
// characters the font does not have, brk: the space, over: overhang, tt: a TrueType font.
struct Metrics {
    int h = 0, asc = 0, desc = 0, il = 0, el = 0, avg = 0, max = 0, weight = 400;
    u8 italic = 0, under = 0, strike = 0, first = 32, last = 255, def = 128, brk = 32, pitch = 0, charset = 0;
    int over = 0;
    bool tt = false;
    string face;
};

// A font at one size and style. gdi.cpp has the kind for the bitmaps of .FON files, text.mm the TrueType one.
// Fonts are cached and never freed, so a Font * stays valid.
struct Font {
    Metrics m;
    virtual const Glyph &glyph(u8 ch) = 0;

    virtual ~Font() {}
};

// One TrueType file. symbol: a font of signs such as Symbol or Wingdings, with its own character set.
struct TTInfo {
    string family, path;
    bool bold, italic, symbol;
};

// text.mm. ttMake: `em` is the size in dots per em, `width` the average width wanted or 0. ttEmFor: the size
// whose cell (ascent + descent) is `cell` dots high.
const vector<TTInfo> &ttFonts();
Font *ttMake(const TTInfo &f, double em, int width, bool bold, bool italic);
double ttEmFor(const TTInfo &f, int cell);

// Kerning: when b follows a, move it by n dots.
struct LetterPair {
    int a, b, n;
};

// ttTable: a table of the font file by its tag, such as 'kern'. ttOutline: an OUTLINETEXTMETRIC, with `tm` as
// its TEXTMETRIC. Both are empty if the font is not TrueType.
vector<LetterPair> ttKern(Font *f);
vector<u8> ttTable(Font *f, u32 tag), ttOutline(Font *f, const u8 *tm);

// The kinds of objects. The numbers are ours; programs do not see them.
enum { OPen = 1, OBrush, OFont, OPal, OBitmap, ORgn, ODC, OMeta };

// Everything with a handle except DCs. Which members count depends on `type`:
//   OPen      style (PS_..: 0 solid, 1 to 4 dashed and dotted, 5 none, 6 inside the frame), width, color
//   OBrush    style (BS_..: 0 solid, 1 none, 2 hatched, 3 pattern, 5 pattern from a DIB), color, hatch, bmp
//   OFont     lf
//   OPal      pal: flags << 24 | RRGGBB
//   OBitmap   bmp; dimX, dimY only store what SetBitmapDimension gets
//   ORgn      rgn
// color is a COLORREF as the program gave it. `stock` objects survive DeleteObject.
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

// The part of a DC that SaveDC keeps and RestoreDC brings back.
//
// text, bk              COLORREFs of the text and of its background
// bkmode                1 transparent, 2 opaque
// rop2                  how pens and brushes mix with the picture, 1 to 16; 13 = R2_COPYPEN
// poly                  polygons: 1 alternate, 2 winding
// stretch               1 black on white, 2 white on black, 3 color on color
// align                 TA_ flags of SetTextAlign
// map                   the mapping mode, 1 = MM_TEXT
// wox woy wex wey       origin and extent of the window (logical units)
// vox voy vex vey       origin and extent of the viewport (dots)
// px py                 the current position, logical
// extra                 SetTextCharacterExtra
// brk brkN              SetTextJustification: brk units spread over brkN spaces
// bx by                 the origin of brush patterns
// sbx sby               that origin when the brush was selected; the selected brush uses this one
// clipped clip          the program's own clip region, device units; without `clipped` there is none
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
};

// A device context.
struct DC : DcState {
    std::shared_ptr<Surf> s;
    // the place of device 0,0 on the surface
    int ox = 0, oy = 0;
    // What may be painted, on the surface. For windows userDc() works it out.
    Rgn vis;
    u16 h = 0, hwnd = 0;
    // which part of the window: 1 client area, 2 whole window, plus flags; see visRgn() in user.cpp
    int kind = 0;
    // mem: a memory DC, which bitmaps can be selected into. info: nothing is ever drawn.
    bool mem = false, info = false;
    // the state of all windows for which s, ox, oy and vis are right (`layout` in user.cpp)
    u32 ver = ~0u;
    // BeginPaint: vis is also limited to lim, the region that needs painting
    bool limited = false;
    Rgn lim;
    vector<DcState> saved;
    // Not null for the DC of a metafile that is being recorded. It really points to a Meta, see metafile.h.
    vector<u8> *meta = nullptr;
};

// obj: null if the handle is bad, or if it is not of the kind `type` (0: any). dcOf also brings a window's DC
// up to date. Both first take over what a program has written into a shared picture.
OP obj(u16 h, int type = 0);
u16 addObj(OP o);
DC *dcOf(u16 h);
u16 newDC();
void freeDC(u16 h);
void userDc(DC *d); // user.cpp: brings surface, origin and visible region of a window's DC up to date

// The dot for a COLORREF, also for one that means an entry of the DC's palette.
u32 pix(DC *d, u32 color);

// 00RRGGBB <-> 00BBGGRR. The top byte is dropped.
inline u32 swapRB(u32 x) {
    return (x & 0xff00) | (x >> 16 & 255) | (x & 255) << 16;
}

u16 makeBrush(u32 color);
u16 makePen(int style, int w, u32 color);

// stockObj takes the numbers of GetStockObject. selectObj returns the handle of the old object, or for a
// region its complexity (1 empty, 2 one rectangle, 3 more).
u16 stockObj(int i);
u16 selectObj(u16 hdc, u16 h);
void deleteObj(u16 h);

// Drawing in device units, clipped. `color` is a COLORREF, `rop` the byte that says how pattern, source and
// picture mix (F0h = brush only, see rop3 in gdi.cpp). frame() is one dot wide. lineTo leaves out the last
// dot.
void fillRect(DC *d, Rc r, u32 color);
void fillBrush(DC *d, Rc r, OP brush, u8 rop = 0xf0);
void frame(DC *d, Rc r, u32 color);
void invert(DC *d, Rc r);
void lineTo(DC *d, int x0, int y0, int x1, int y1, u32 color);
int textWidth(DC *d, const string &s);

// Device units, no background, no alignment.
void textAt(DC *d, int x, int y, const string &s, u32 color);

// The font selected into the DC, at its size in dots.
Font *fontOf(DC *d);

// The whole of TextOut and ExtTextOut. x, y are logical, rc and dx in device units; `flags` are the ETO_
// flags, dx the distance from each character to the next, or null.
void textOut(DC *d, int x, int y, const string &s, int flags, const Rc *rc, const int *dx);

// Copies and stretches. `from` is on the surface src, `to` in device units; either may be mirrored (r < l).
// `rop` is the whole 32 bit code, 00CC0020h for a plain copy. srcBk: the dot of the source that becomes white
// when a color picture goes to a monochrome one.
void blit(DC *d, Rc to, Surf *src, Rc from, u32 rop, u32 srcBk = 0xffffff);

// A DIB as a picture. `hdr` is its header with the color table, `usage` 1 means that the table holds indexes
// into the DC's palette. `mono` tells whether it has one bit per dot in plain black and white. Null if the
// size makes no sense.
std::shared_ptr<Surf> dibSurf(const u8 *hdr, const u8 *bits, DC *d, int usage, bool *mono = nullptr);

// bytes of header and color table together
u32 dibColors(const u8 *hdr);

// logical to device units and back, in place
void lp2dp(DC *d, int &x, int &y);
void dp2lp(DC *d, int &x, int &y);

// a RECT in the program's memory
Rc getRc(FP p);
void putRc(FP p, const Rc &r);
extern std::shared_ptr<Surf> screenSurf;
u16 bitmapFrom(std::shared_ptr<Surf> s);

// Draws an icon or a cursor: first the AND picture, then the XOR picture.
void maskDraw(DC *d, int x, int y, Surf *andS, Surf *xorS);

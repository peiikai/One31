// The standard controls: button, static, scroll bar, edit, list box, combo box, MDI client.
//
// Each control is a window class of USER. The function declared with PROC(...) is its window procedure:
// programs reach it through the class, by CallWindowProc after subclassing, and we reach it through
// sendMsg(). The classes themselves are registered in user.cpp. Dialogs, which create most of the controls,
// are in menu.cpp.
//
// In this order: button, static, scroll bar, edit, list box, combo box, MDI (client window, DefFrameProc,
// DefMDIChildProc). Every part has
//   - a state struct (BtnSt, EditSt ...) kept in Wnd::st, which st<T>(w) creates on first use
//   - helpers with a common prefix: btn, ed, lb, cb, mdi
//   - the window procedure
//   - API functions that belong to the control, such as SetScrollPos or DlgDirList
//
// Good to know before changing anything:
//   - Messages and styles of a control are plain numbers here. Control messages start at WM_USER (0x400), so
//     WM_USER + 1 is BM_SETCHECK for a button, EM_SETSEL for an edit and LB_ADDSTRING for a list box.
//     Comments at the cases give the names.
//   - sendMsg() runs the program's code. After it the window may be gone and its DC may be a different
//     object. Hence the many W(h) checks (null once the window is destroyed), the repeated dcOf(h), and
//     `keep`, a second reference that keeps the state alive until the procedure returns. The Wnd object
//     itself is never freed.
//   - Colors come from sysColor(i) with the COLOR_ numbers of Windows: 0 scroll bar, 1 desktop, 4 menu, 5
//     window, 6 window frame, 8 window text, 13 and 14 highlight and its text, 15 button face, 16 button
//     shadow, 17 gray text, 18 button text, 20 button highlight.
//   - oem(id) is a picture from the display driver; the ids are the OBM_ numbers of Windows.
//   - Sizes are fixed: a scroll bar is 17 pixels wide, a caption 18 plus a line.
//   - w->cr and w->wr, the client area and the whole window, are in screen coordinates. Drawing in a DC from
//     getDC(w) and the mouse positions in client messages count from the corner of the client area.
#include "user.h"
#include <functional>
#include <dirent.h>
#include <sys/stat.h>
// From user.cpp: the caret (w = nullptr removes it) and the text on the clipboard.
void caretFor(Wnd *w, int x, int y, int cw, int h);
string clipText();
void clipSetText(const string &s);
// Declares a window procedure: a[0] window, a[1] message, a[2] wParam, a[3] lParam.
#define PROC(N) API(USER, N, "wwwl")

// Sends a notification to the parent, or to the owner of a top-level control: WM_COMMAND with the control's
// id in wParam, the notification code in the high word of lParam and the window handle in the low word.
static void tell(Wnd *w, int code) {
    Wnd *p = w->parent == desk && w->owner ? w->owner : w->parent;
    if (p) sendMsg(p, WM_COMMAND, w->id, (u32)(u16)code << 16 | w->h);
}

// The state of a control. Makes a new one if the window has none, or one of another type.
template <class T> static T *st(Wnd *w) {
    T *p = dynamic_cast<T *>(w->st.get());
    if (!p) {
        auto q = std::make_shared<T>();
        w->st = q;
        p = q.get();
    }
    return p;
}

static u32 grayText() {
    return sysColor(17);
}

// Gray text for a button. With gray buttons the normal gray text (17) can have the color of the face (15);
// then it is the color of the shadow (16).
static u32 grayOnFace() {
    return sysColor(17) == sysColor(15) ? sysColor(16) : sysColor(17);
}

// A DC of the client area for the length of a block. `d` may be null, so check it before use.
struct Draw {
    u16 h;
    DC *d;

    Draw(Wnd *w) {
        h = getDC(w);
        d = dcOf(h);
    }

    ~Draw() { releaseDC(h); }
};

// The face of a button with its 3D edges: two lines of light and shadow when up, a single dark line at the
// top and left when down.
static void bevel(DC *d, Rc r, bool down) {
    u32 hi = sysColor(20), lo = sysColor(16), f = sysColor(15);
    fillRect(d, r, f);
    if (down) {
        fillRect(d, {r.l, r.t, r.r, r.t + 1}, lo);
        fillRect(d, {r.l, r.t, r.l + 1, r.b}, lo);
        return;
    }
    for (int i = 0; i < 2; i++) {
        fillRect(d, {r.l + i, r.t + i, r.r - i, r.t + i + 1}, hi);
        fillRect(d, {r.l + i, r.t + i, r.l + i + 1, r.b - i}, hi);
        fillRect(d, {r.l + i, r.b - i - 1, r.r - i, r.b - i}, lo);
        fillRect(d, {r.r - i - 1, r.t + i, r.r - i, r.b - i}, lo);
    }
}

// A push button without its text. The corner pixels of the black outline stay untouched, which makes it look
// round.
// def: the default button of a dialog, with a second black line inside.
void pushButton(DC *d, Rc r, bool down, bool def) {
    u32 k = sysColor(6);
    fillRect(d, {r.l + 1, r.t, r.r - 1, r.t + 1}, k);
    fillRect(d, {r.l + 1, r.b - 1, r.r - 1, r.b}, k);
    fillRect(d, {r.l, r.t + 1, r.l + 1, r.b - 1}, k);
    fillRect(d, {r.r - 1, r.t + 1, r.r, r.b - 1}, k);
    Rc i{r.l + 1, r.t + 1, r.r - 1, r.b - 1};
    if (def) {
        frame(d, i, k);
        i = {i.l + 1, i.t + 1, i.r - 1, i.b - 1};
    }
    bevel(d, i, down);
}

// ---- buttons
// check: 0 off, 1 on, 2 gray (three-state boxes only). down: drawn pressed. foc: has the focus.
// byMouse: the focus is just arriving by a click, see WM_SETFOCUS.
//
// The low four bits of the style are the kind of button, called `k` below:
//   0 push   1 default push   2 check box   3 auto check box   4 radio   5 three-state   6 auto three-state
//   7 group box   8 user button   9 auto radio   10 push box   11 owner-draw
struct BtnSt : State {
    int check = 0;
    bool down = false, foc = false, byMouse = false;
    u16 font = 0;
};

// Asks the program to draw an item: WM_DRAWITEM with a DRAWITEMSTRUCT of 26 bytes on the program's stack.
//   type   4 button (list 2, combo 3, menu 1)
//   act    what to draw: 1 everything, 2 the selection changed, 4 the focus changed
//   state  1 selected, 2 grayed, 4 disabled, 8 checked, 16 focus
static void drawItem(Wnd *w, int type, int id, int act, int state, u16 hdc, Rc r, u32 data) {
    Stack q(26);
    w16(q.p, type);
    w16(q.p + 2, w->id);
    w16(q.p + 4, id);
    w16(q.p + 6, act);
    w16(q.p + 8, state);
    w16(q.p + 10, w->h);
    w16(q.p + 12, hdc);
    putRc(q.p + 14, r);
    w32(q.p + 22, data);
    Wnd *p = w->parent == desk && w->owner ? w->owner : w->parent;
    sendMsg(p, WM_DRAWITEM, w->id, q.p);
}

// Draws the button into DC `h`. act: as in drawItem(), only passed on for owner-draw buttons.
static void btnPaint(Wnd *w, u16 h, int act = 1) {
    BtnSt *s = st<BtnSt>(w);
    DC *d = dcOf(h);
    if (!d) return;
    int k = w->style & 15;
    Rc r{0, 0, w->cr.w(), w->cr.h()};
    if (s->font) selectObj(h, s->font);
    bool en = w->enabled();
    // Owner-draw: the program does it all.
    if (k == 11) {
        drawItem(w, 4, 0, act, (s->down ? 1 : 0) | (en ? 0 : 4) | (s->foc ? 16 : 0), h, r, 0);
        return;
    }
    Font *f = fontOf(d);
    string t = w->text;
    // Push buttons. The four corners belong to the background, so they get the parent's brush (WM_CTLCOLOR, 3
    // is "button").
    if (k <= 1) {
        u16 b = ctlColor(w, h, 3);
        d = dcOf(h);
        if (OP o = obj(b, OBrush))
            for (int x : {0, r.r - 1})
                for (int y : {0, r.b - 1}) fillBrush(d, {x, y, x + 1, y + 1}, o);
        pushButton(d, r, s->down, k == 1);
        // Measure the text first (0x420: calculate only, single line), then draw it centered (0x120: single
        // line, no clipping). Pressed, it moves one pixel to the right and down.
        Rc q{0, 0, r.r, r.b};
        drawText(d, t, q, 0x420);
        int x = (r.r - q.w()) / 2, y = (r.b - f->m.h) / 2;
        if (s->down) x++, y++;
        d->bkmode = 1;
        d->text = en ? sysColor(18) : grayOnFace();
        Rc z{x, y, x + q.w(), y + f->m.h};
        drawText(d, t, z, 0x120);
        if (s->foc) drawFocus(d, {x - 2, y - 1, x + q.w() + 2, y + f->m.h + 1});
        return;
    }
    u16 b = ctlColor(w, h, 3);
    d = dcOf(h);
    if (!d) return;
    OP br = obj(b, OBrush);
    // Group box: a frame that starts at half the height of the text, and the text in a gap of that frame.
    if (k == 7) {
        int top = f->m.h / 2;
        frame(d, {0, top, r.r, r.b}, sysColor(6));
        if (!t.empty()) {
            Rc q{0, 0, r.r, r.b};
            drawText(d, t, q, 0x420);
            if (br) fillBrush(d, {8, 0, 8 + q.w() + 4, f->m.h}, br);
            d->bkmode = 1;
            if (!en) d->text = sysColor(17);
            Rc z{10, 0, 10 + q.w(), f->m.h};
            drawText(d, t, z, 0x120);
        }
        return;
    }
    // Check boxes and radio buttons. When only the focus or the pressed state changes the background stays.
    if (br && act == 1) fillBrush(d, r, br);
    bool left = w->style & 0x20, rad = k == 4 || k == 9;
    // OBM_CHECKBOXES is one picture with 4 x 3 boxes. Columns: off, on, off pressed, on pressed.
    // Rows: check box, radio button, three-state box in its gray state.
    Surf *pic = oem(32759);
    int cw = pic ? pic->w / 4 : 14, ch = pic ? pic->h / 3 : 13, bx = left ? r.r - cw : 0, by = (r.b - ch) / 2;
    // The source rectangle picks one of the boxes. The first Rc only serves the test ">= 0", which always
    // holds.
    if (pic)
        blit(d, {bx, by, bx + cw, by + ch}, pic,
            Rc{(s->down ? 2 : 0) + (s->check ? 1 : 0),
                rad             ? 1
                : s->check == 2 ? 2
                                : 0,
                0, 0}
                            .l *
                        cw >=
                    0
                ? Rc{((s->down ? 2 : 0) + (s->check ? 1 : 0)) * cw,
                      (rad                ? 1
                          : s->check == 2 ? 2
                                          : 0) *
                          ch,
                      ((s->down ? 2 : 0) + (s->check ? 1 : 0) + 1) * cw,
                      ((rad                ? 1
                           : s->check == 2 ? 2
                                           : 0) +
                          1) *
                          ch}
                : Rc{},
            0xcc0020);
    d->bkmode = 1;
    if (!en) d->text = sysColor(17);
    // The text is beside the box, vertically centered. Style 0x20 (BS_LEFTTEXT) puts it left of the box.
    Rc q{0, 0, r.r, r.b};
    drawText(d, t, q, 0x420);
    int x = left ? 0 : cw + 4, y = (r.b - f->m.h) / 2;
    Rc z{x, y, x + q.w(), y + f->m.h};
    drawText(d, t, z, 0x120);
    if (s->foc && !t.empty()) drawFocus(d, {x - 1, y - 1, x + q.w() + 1, y + f->m.h + 1});
}

// Draws the button at once, without waiting for WM_PAINT.
static void btnDraw(Wnd *w, int act = 1) {
    if (!reallyVisible(w)) return;
    u16 h = getDC(w);
    btnPaint(w, h, act);
    releaseDC(h);
}

// What a click does: the "auto" kinds change their own check mark, then the parent gets BN_CLICKED (0).
static void btnClick(Wnd *w) {
    int k = w->style & 15;
    BtnSt *s = st<BtnSt>(w);
    if (k == 3)
        sendMsg(w, WM_USER + 1, !s->check);
    else if (k == 6)
        sendMsg(w, WM_USER + 1, (s->check + 1) % 3);
    else if (k == 9) {
        // Radio buttons: the group runs from the last sibling with WS_GROUP up to the next one with it. All
        // other auto radio buttons in it are switched off.
        auto &v = w->parent->kids;
        int n = v.size(), i = std::find(v.begin(), v.end(), w) - v.begin(), a = i, b = i + 1;
        while (a > 0 && !(v[a]->style & WsGroup)) a--;
        while (b < n && !(v[b]->style & WsGroup)) b++;
        vector<Wnd *> g(v.begin() + a, v.begin() + b);
        for (Wnd *q : g)
            if (q != w && same(q->cls->name, "Button") && (q->style & 15) == 9) sendMsg(q, WM_USER + 1, 0);
        sendMsg(w, WM_USER + 1, 1);
    }
    tell(w, 0);
}

PROC(ButtonWndProc) {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    BtnSt *s = st<BtnSt>(w);
    u16 h = w->h;
    int k = w->style & 15;
    bool rad = k == 4 || k == 9;
    auto keep = w->st;
    switch (a[1]) {
    // What the button tells the dialog manager: 0x2000 it is a button, plus 0x10 default push button, 0x20
    // push button, 0x40 radio button. A group box answers 0x100, "static".
    case WM_GETDLGCODE:
        return k == 0 || k == 8 || k == 10 ? 0x2020
               : k == 1                    ? 0x2010
               : rad                       ? 0x2040
               : k == 7                    ? 0x100
                                           : 0x2000;
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST:
        // -1 (HTTRANSPARENT): clicks on a group box go to what lies below it.
        if (k == 7) return -1;
        break;
    case WM_PAINT: {
        Rc r;
        u16 dc = beginPaint(w, r);
        btnPaint(w, dc);
        endPaint(w, dc);
        return 0;
    }
    case WM_SETFONT:
        s->font = a[2];
        if (LO(a[3])) invalidate(w);
        return 0;
    case WM_GETFONT: return s->font;
    case WM_ENABLE: btnDraw(w); return 0;
    case WM_SETTEXT:
        w->text = gstr(a[3]);
        if (reallyVisible(w)) {
            // Boxes also need the background redrawn, because the old text may be longer.
            if (k >= 2 && k != 11)
                invalidate(w);
            else
                btnDraw(w);
        }
        return 1;
    case WM_SETFOCUS:
        s->foc = true;
        // A radio button that gets the focus from the keyboard counts as clicked. With the mouse the click
        // follows anyway.
        if (k == 4 && !s->byMouse) tell(w, 0);
        if (W(h)) btnDraw(w, k == 11 ? 4 : 1);
        return 0;
    case WM_KILLFOCUS:
        s->foc = false;
        if (s->down) s->down = false;
        btnDraw(w, k == 11 ? 4 : 1);
        return 0;
    case WM_LBUTTONDBLCLK:
        // 5 is BN_DOUBLECLICKED. Other buttons take the second click of a double click as a normal one.
        if (rad || k == 11) {
            tell(w, 5);
            return 0;
        }
        [[fallthrough]];
    case WM_LBUTTONDOWN:
        capture = w;
        s->byMouse = true;
        setFocus(w);
        s->byMouse = false;
        if (!W(h)) return 0;
        s->down = true;
        btnDraw(w, k == 11 ? 2 : 1);
        return 0;
    case WM_MOUSEMOVE:
        // The button comes up while the pointer is outside, and only a release inside counts.
        if (capture == w) {
            bool in = Rc{0, 0, w->cr.w(), w->cr.h()}.has((s16)LO(a[3]), (s16)HI(a[3]));
            if (in != s->down) {
                s->down = in;
                btnDraw(w, k == 11 ? 2 : 1);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (capture == w || s->down) {
            capture = nullptr;
            bool in = s->down;
            s->down = false;
            btnDraw(w, k == 11 ? 2 : 1);
            if (in) btnClick(w);
        }
        return 0;
    case WM_KEYDOWN:
        // Bit 30 of lParam: the key was already down, so this is an automatic repeat.
        if (a[2] == ' ' && !(a[3] & 0x40000000)) {
            s->down = true;
            capture = w;
            btnDraw(w, k == 11 ? 2 : 1);
        }
        return 0;
    case WM_KEYUP:
        if (a[2] == ' ' && s->down) {
            s->down = false;
            capture = nullptr;
            btnDraw(w, k == 11 ? 2 : 1);
            btnClick(w);
        }
        return 0;
    case WM_CHAR: return 0;
    // BM_GETCHECK
    case WM_USER: return s->check;
    // BM_SETCHECK. Only a three-state box can become 2, others take every value but 0 as 1.
    case WM_USER + 1:
        if (k < 2 || k == 7 || k == 8 || k > 9) return 0;
        {
            int v = k != 5 && k != 6 && a[2] ? 1 : (int)a[2];
            if (s->check != v || rad) {
                s->check = v;
                // Tab stops at the radio button that is on.
                if (rad) w->style = a[2] ? w->style | WsTab : w->style & ~WsTab;
                btnDraw(w);
            }
        }
        return 0;
    // BM_GETSTATE
    case WM_USER + 2: return s->check | (s->down ? 4 : 0) | (s->foc ? 8 : 0);
    // BM_SETSTATE
    case WM_USER + 3:
        s->down = a[2];
        btnDraw(w, k == 11 ? 2 : 1);
        return 0;
    // BM_SETSTYLE. The dialog manager uses it to move the thick border of the default button.
    case WM_USER + 4:
        w->style = (w->style & ~0xff) | (a[2] & 0xff);
        if (LO(a[3])) btnDraw(w);
        return 0;
    }
    return defWindow(w, a[1], a[2], a[3]);
}

// ---- static text
// icon: the picture of an SS_ICON control (kind 3).
//
// The kinds, again in the low four bits of the style: 0 left, 1 centered, 2 right, 3 icon, 4 to 6 filled
// rectangles, 7 to 9 frames, 11 one simple line, 12 left without line breaks.
struct StaticSt : State {
    u16 font = 0, icon = 0;
};

PROC(StaticWndProc) {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    StaticSt *s = st<StaticSt>(w);
    int k = w->style & 15;
    switch (a[1]) {
    case WM_CREATE:
        // The text of an icon control is the name of the icon: "#12" is number 12. It is searched in the
        // program first and then among the system's icons. The control takes the size of the icon.
        if (k == 3 && w->text.size() > 0) {
            RName n = w->text[0] == '#' ? rid(atoi(w->text.c_str() + 1)) : RName{true, 0, upper(w->text)};
            s->icon = loadIcon(modOf(w->inst), n, false);
            if (!s->icon) s->icon = loadIcon(nullptr, n, false);
            setPos(w, 0, {w->wr.l, w->wr.t, w->wr.l + 32, w->wr.t + 32}, 0x1c);
        }
        return 0;
    // Clicks go through to the window below.
    case WM_NCHITTEST: return -1;
    case WM_GETDLGCODE: return 0x100;
    case WM_ERASEBKGND: return 1;
    case WM_SETFONT:
        s->font = a[2];
        if (LO(a[3])) invalidate(w);
        return 0;
    case WM_GETFONT: return s->font;
    case WM_ENABLE: invalidate(w); return 0;
    // A handle instead of a pointer has no high word: treated as empty text.
    case WM_SETTEXT:
        if (k == 3) return 0;
        w->text = HI(a[3]) ? gstr(a[3]) : "";
        invalidate(w);
        return 1;
    // STM_SETICON: returns the icon before.
    case WM_USER: {
        u16 o = s->icon;
        s->icon = a[2];
        invalidate(w);
        return o;
    }
    // STM_GETICON
    case WM_USER + 1: return s->icon;
    case WM_PAINT: {
        Rc r;
        u16 h = beginPaint(w, r);
        r = {0, 0, w->cr.w(), w->cr.h()};
        DC *d = dcOf(h);
        if (s->font) selectObj(h, s->font);
        u16 b = ctlColor(w, h, 6);
        d = dcOf(h);
        if (d) {
            OP o = obj(b, OBrush);
            if ((k < 4 || k > 9) && k != 10)
                if (o) fillBrush(d, r, o);
            // Rectangles and frames: window frame, desktop and window color ("black", "gray" and "white" in
            // the names of the styles).
            static const int col[] = {6, 1, 5};
            if (k == 3) {
                if (s->icon) drawIcon(d, 0, 0, s->icon);
            } else if (k >= 4 && k <= 6)
                fillRect(d, r, sysColor(col[k - 4]));
            else if (k >= 7 && k <= 9)
                frame(d, r, sysColor(col[k - 7]));
            else if (k == 10) {
            } else {
                d->bkmode = o ? 1 : 2;
                if (!w->enabled()) d->text = sysColor(17);
                // Flags of DrawText: 0x10 break lines, 0x20 single line, 0x40 expand tabs, 1 center, 2 right,
                // 0x800 no "&".
                u32 f = k == 1 ? 0x51 : k == 2 ? 0x52 : k == 0xb ? 0x20 : k == 0xc ? 0x40 : 0x50;
                if (w->style & 0x80) f |= 0x800;
                Rc q = r;
                drawText(d, w->text, q, f);
            }
        }
        endPaint(w, h);
        return 0;
    }
    }
    return defWindow(w, a[1], a[2], a[3]);
}

// ---- scroll bars
//
// The bars at the edge of a window and the scroll bar control share this code. `bar` is 0 for the horizontal
// bar of a window, 1 for its vertical one, 2 for a control, whose values are in sb[0]. Scr holds the range,
// the position, and `track`: where the thumb is while the mouse drags it (pixels from the start of its way),
// otherwise -1.
//
// Arrows and thumb are 17 pixels long and overlap their neighbor by one, so that they share the black line.
// The way of the thumb is therefore the length of the bar less 49 (2 * 16 + 16 + 1).

// Where the thumb begins, in the coordinates of `r`, the rectangle of the bar.
static int thumbPos(Rc r, bool v, Scr &s) {
    int len = (v ? r.h() : r.w()) - 2 * 16 - 16 - 1, b = (v ? r.t : r.l) + 16;
    if (s.track >= 0) return b + std::clamp(s.track, 0, std::max(0, len));
    if (s.max <= s.min || len <= 0) return b;
    return b + (int)((s64)len * (s.pos - s.min) / (s.max - s.min));
}

// Draws a whole bar. v: vertical, en: enabled, press: 1 first arrow is down, 2 last arrow.
// ctl: a scroll bar control. Its arrows stay black without a range, those of a window turn gray.
void drawScroll(DC *d, Rc r, bool v, Scr &s, bool en, int press, bool ctl) {
    if (r.empty()) return;
    // e0: the arrows are enabled. en: there is a range as well, and so a thumb.
    bool e0 = en;
    en = en && s.max > s.min;
    if (!ctl) e0 = en;
    frame(d, r, sysColor(6));
    int L = v ? r.h() : r.w();
    // In a very short bar the arrows shrink and the thumb disappears.
    int bw = std::min(17, (L + 1) / 2);
    auto arrow = [&](Rc q, int id) {
        Surf *p = oem(id);
        if (p) blit(d, {q.l, q.t, q.r, q.b}, p, {0, 0, p->w, p->h}, 0xcc0020);
    };
    bool e1 = e0 && !s.off1, e2 = e0 && !s.off2;
    Rc a = v ? Rc{r.l, r.t, r.r, r.t + bw} : Rc{r.l, r.t, r.l + bw, r.b},
       b = v ? Rc{r.l, r.b - bw, r.r, r.b} : Rc{r.r - bw, r.t, r.r, r.b};
    // OBM_ arrows. For each direction there is a normal picture (3275x), a pressed (3274x) and a gray one
    // (3273x).
    arrow(a, v ? (!e1 ? 32737 : press == 1 ? 32743 : 32753) : (!e1 ? 32734 : press == 1 ? 32740 : 32750));
    arrow(b, v ? (!e2 ? 32736 : press == 2 ? 32742 : 32752) : (!e2 ? 32735 : press == 2 ? 32741 : 32751));
    Rc t = v ? Rc{r.l + 1, a.b, r.r - 1, b.t} : Rc{a.r, r.t + 1, b.l, r.b - 1};
    fillRect(d, t, sysColor(0));
    if (en && (v ? t.h() : t.w()) >= 17) {
        int p = thumbPos(r, v, s);
        Rc q = v ? Rc{r.l, p, r.r, p + 17} : Rc{p, r.t, p + 17, r.b};
        // The thumb may cover the lines of the arrows beside it, but nothing more.
        q = isect(q, v ? Rc{r.l, a.b - 1, r.r, b.t + 1} : Rc{a.r - 1, r.t, b.l + 1, r.b});
        frame(d, q, sysColor(6));
        bevel(d, {q.l + 1, q.t + 1, q.r - 1, q.b - 1}, false);
    }
}

// Draws one bar of the window at once. press: as in drawScroll().
static void paintBar(Wnd *w, int bar, int press) {
    if (!reallyVisible(w) || w->iconic()) return;
    if (bar == 2) {
        Draw q(w);
        if (q.d)
            drawScroll(q.d, {0, 0, w->cr.w(), w->cr.h()}, w->style & 1, w->sb[0], w->enabled(), press, true);
        return;
    }
    Rc r = scrollRect(w, bar);
    if (r.empty()) return;
    // Kind 2 is a DC of the whole window, so the bar moves from screen to window coordinates.
    u16 h = getDC(w, 2);
    if (DC *d = dcOf(h)) {
        r = r.off(-w->wr.l, -w->wr.t);
        drawScroll(d, isect(r, {0, 0, w->wr.w(), w->wr.h()}), bar, w->sb[bar], true, press,
            w->cls->name == "ScrollBar");
    }
    releaseDC(h);
}

// SetScrollRange (range = true: mn, mx) and SetScrollPos (range = false: pos).
void setScroll(Wnd *w, int bar, int mn, int mx, int pos, bool redraw, bool range) {
    Scr &s = w->sb[bar == 2 ? 0 : bar];
    if (range) {
        // A range of nothing hides the bar of a window, any other range shows it again. The change of the
        // client area draws the bar as well.
        bool hide = mn == mx && bar != 2;
        s.min = mn;
        s.max = mx;
        if (s.pos < mn) s.pos = mn;
        if (s.pos > mx) s.pos = mx;
        if (bar != 2) {
            u32 bit = bar ? WsV : WsH;
            bool has = w->style & bit;
            if (hide == has) {
                if (hide)
                    w->style &= ~bit;
                else
                    w->style |= bit;
                frameChanged(w);
                return;
            }
        }
    } else
        s.pos = std::clamp(pos, std::min(s.min, s.max), std::max(s.min, s.max));
    // While the user holds the thumb it stays where the mouse has it.
    if (redraw && s.track < 0) paintBar(w, bar, 0);
}

// Runs from a click on a bar until the button is released. x, y: the click on the screen. Sends WM_HSCROLL or
// WM_VSCROLL to the window, or to the parent of a control. The codes: 0, 1 a line, 2, 3 a page back or
// forward, 4 thumb released, 5 thumb moving, 8 end.
void trackScroll(Wnd *w, int bar, int x, int y) {
    bool ctl = bar == 2, v = ctl ? w->style & 1 : bar == 1;
    Rc r = ctl ? w->cr : scrollRect(w, bar);
    Scr &s = w->sb[ctl ? 0 : bar];
    if (s.max <= s.min) return;
    u16 h = w->h;
    Wnd *to = ctl ? w->parent : w;
    u16 ht = to->h, msg = v ? WM_VSCROLL : WM_HSCROLL;
    // lParam: the position in the low word, the handle of a scroll bar control in the high word.
    auto send = [&](int code, int pos) {
        sendH(ht, msg, code, (u32)(ctl ? h : 0) << 16 | (u16)pos);
    };
    // The part under a point: 0 outside, 1 and 2 the arrows, 3 and 4 the areas before and behind the thumb, 5
    // the thumb.
    auto part = [&](int px, int py) {
        if (!r.has(px, py)) return 0;
        int p = v ? py - r.t : px - r.l, L = v ? r.h() : r.w();
        if (p < 17) return 1;
        if (p >= L - 17) return 2;
        int t = thumbPos(r, v, s) - (v ? r.t : r.l);
        return p < t ? 3 : p >= t + 17 ? 4 : 5;
    };
    int k = part(x, y);
    if (!k) return;
    Wnd *oc = capture;
    capture = w;
    Msg m;
    // Dragging the thumb. t0: where it was, p0: where the mouse was, pos: the position before.
    if (k == 5) {
        int t0 = thumbPos(r, v, s) - (v ? r.t : r.l) - 16, p0 = v ? y : x, len = (v ? r.h() : r.w()) - 49,
            pos = s.pos;
        s.track = t0;
        while (waitHw(m)) {
            // 0xfffe: our own message, the Mac window lost the keyboard. Every loop with waitHw() has to end
            // then.
            if (m.msg == 0xfffe || m.msg == WM_LBUTTONUP) break;
            if (m.msg != WM_MOUSEMOVE) continue;
            // More than 100 pixels beside the bar, the thumb jumps back to where it began.
            bool far = v ? m.x < r.l - 100 || m.x > r.r + 100 : m.y < r.t - 100 || m.y > r.b + 100;
            int t = far ? t0 : std::clamp(t0 + (v ? m.y : m.x) - p0, 0, std::max(0, len));
            if (t == s.track) continue;
            s.track = t;
            int np = far ? pos : s.min + (len > 0 ? (int)(((s64)t * (s.max - s.min) + len / 2) / len) : 0);
            paintBar(w, bar, 0);
            send(5, np);
            if (!W(h)) return;
        }
        // Report the final position. The program itself has to call SetScrollPos, or the thumb jumps back.
        int np = s.min + (len > 0 ? (int)(((s64)s.track * (s.max - s.min) + len / 2) / len) : 0);
        bool moved = s.track != t0;
        s.track = -1;
        capture = oc;
        if (moved) {
            s.pos = s.pos;
        }
        send(4, moved ? np : pos);
        if (W(h)) send(8, 0);
        if (W(h)) paintBar(w, bar, 0);
        return;
    }
    // An arrow or a page area: once now, again after 350 ms and then every 60 ms while the button is down and
    // the pointer is still on the same part.
    int code = k == 1 ? 0 : k == 2 ? 1 : k == 3 ? 2 : 3;
    bool in = true;
    paintBar(w, bar, k <= 2 ? k : 0);
    send(code, 0);
    bool first = true;
    while (W(h)) {
        if (waitHw(m, first ? 350 : 60)) {
            if (m.msg == 0xfffe || m.msg == WM_LBUTTONUP) break;
            if (m.msg == WM_MOUSEMOVE) {
                int q = part(m.x, m.y);
                bool n = q == k;
                if (n != in) {
                    in = n;
                    paintBar(w, bar, in && k <= 2 ? k : 0);
                }
            }
            continue;
        }
        first = false;
        if (in && part(mouseX, mouseY) == k) send(code, 0);
    }
    if (!W(h)) return;
    capture = oc;
    send(8, 0);
    if (W(h)) paintBar(w, bar, 0);
}

// The scroll bar control. Styles: 1 vertical, 2 and 4 keep the standard width at one edge of the given
// rectangle (2 top or left, 4 bottom or right), 8 a size box.
PROC(ScrollWndProc) {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    switch (a[1]) {
    case WM_CREATE: {
        int st = w->style;
        if (st & 8) break;
        if (!(st & 1) && (st & 6)) {
            int h = 17;
            Rc r = w->wr;
            if (st & 4)
                r.t = r.b - h;
            else
                r.b = r.t + h;
            setPos(w, 0, r, 0x1c);
        }
        if ((st & 1) && (st & 6)) {
            Rc r = w->wr;
            if (st & 4)
                r.l = r.r - 17;
            else
                r.r = r.l + 17;
            setPos(w, 0, r, 0x1c);
        }
        w->sb[0].max = 0;
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    // 1: the control wants the arrow keys.
    case WM_GETDLGCODE: return 1;
    case WM_ENABLE: invalidate(w); return 0;
    case WM_PAINT: {
        Rc r;
        u16 h = beginPaint(w, r);
        if (DC *d = dcOf(h)) {
            if (w->style & 8)
                fillRect(d, {0, 0, w->cr.w(), w->cr.h()}, sysColor(15));
            else
                drawScroll(d, {0, 0, w->cr.w(), w->cr.h()}, w->style & 1, w->sb[0], w->enabled(), 0, true);
        }
        endPaint(w, h);
        return 0;
    }
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONDOWN: {
        // The size box draws nothing but the button face. A click goes to the top-level window as a system
        // command.
        if (w->style & 8) {
            Wnd *t = topOf(w);
            sendMsg(t, WM_SYSCOMMAND, 0xf008 + 9, (u32)(u16)mouseY << 16 | (u16)mouseX);
            return 0;
        }
        if (w->style & WsTab) setFocus(w);
        trackScroll(w, 2, w->cr.l + (s16)LO(a[3]), w->cr.t + (s16)HI(a[3]));
        return 0;
    }
    // Page Up, Page Down, End, Home and the arrow keys become scroll codes, 7 is the end and 6 the start.
    case WM_KEYDOWN: {
        int c0 = -1;
        switch (a[2]) {
        case 0x21: c0 = 2; break;
        case 0x22: c0 = 3; break;
        case 0x23: c0 = 7; break;
        case 0x24: c0 = 6; break;
        case 0x25:
        case 0x26: c0 = 0; break;
        case 0x27:
        case 0x28: c0 = 1; break;
        }
        if (c0 >= 0) {
            u16 m = w->style & 1 ? WM_VSCROLL : WM_HSCROLL;
            sendMsg(w->parent, m, c0, (u32)w->h << 16);
            if (W(a[0])) sendMsg(w->parent, m, 8, (u32)w->h << 16);
        }
        return 0;
    }
    }
    return defWindow(w, a[1], a[2], a[3]);
}

// The functions of the bars. A bar number of 2 (SB_CTL) means a control and uses the first Scr; ShowScrollBar
// and EnableScrollBar also take 3, both bars.
API(USER, SetScrollPos, "wwww") {
    Wnd *w = W(a[0]);
    if (!w || a[1] > 2) return 0;
    Scr &s = w->sb[a[1] == 2 ? 0 : a[1]];
    int o = s.pos;
    setScroll(w, a[1], 0, 0, a.s(2), a[3], false);
    return o;
}

API(USER, GetScrollPos, "ww") {
    Wnd *w = W(a[0]);
    return w && a[1] < 3 ? w->sb[a[1] == 2 ? 0 : a[1]].pos : 0;
}

API(USER, SetScrollRange, "wwwww") {
    Wnd *w = W(a[0]);
    if (!w || a[1] > 2) return 0;
    setScroll(w, a[1], a.s(2), a.s(3), 0, a[4], true);
    return 1;
}

API(USER, GetScrollRange, "wwpp") {
    Wnd *w = W(a[0]);
    Scr s;
    if (w && a[1] < 3) s = w->sb[a[1] == 2 ? 0 : a[1]];
    w16(a[2], s.min);
    w16(a[3], s.max);
    return 0;
}

API(USER, ShowScrollBar, "www") {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    if (a[1] == 2) {
        showWindow(w, a[2] ? 5 : 0);
        return 1;
    }
    u32 bit = a[1] == 3 ? WsV | WsH : a[1] ? WsV : WsH, o = w->style;
    w->style = a[2] ? o | bit : o & ~bit;
    if (o != w->style) frameChanged(w);
    return 1;
}

API(USER, EnableScrollBar, "www") {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    // a[2]: bit 0 disables the left or upper arrow, bit 1 the right or lower one.
    for (int b = 0; b < 2; b++)
        if (a[1] == 3 || (int)a[1] == b || (a[1] == 2 && !b)) {
            w->sb[b].off1 = a[2] & 1;
            w->sb[b].off2 = a[2] & 2;
        }
    paintBar(w, a[1] == 3 ? 1 : a[1], 0);
    return 1;
}

// ---- edit
//
// Edit controls, with one line or many (style 4, ES_MULTILINE). The whole text is one string; `ln` is the
// result of breaking it into lines and is made again by layoutEd() after every change of the text, the font
// or the size. Positions are byte offsets into that string. All drawing goes line by line.
//
// Styles used below: 1 centered, 2 right, 4 multi-line, 8 upper case, 0x10 lower case, 0x20 password,
// 0x80 scroll sideways (no line breaks), 0x100 show the selection without the focus, 0x800 read-only.
// Notifications: 0x100 and 0x200 focus gained and lost, 0x300 changed (after drawing), 0x400 update (before
// drawing), 0x501 text limit reached, 0x602 scrolled.

// One line on the screen: its first byte and its length without the line end. hard: it ends with a line break
// of the text, not because of the width.
struct Line {
    int at, len;
    bool hard;
};

// t             the text, with CR LF at the line ends
// undoT/A/N     how to undo: replace undoN bytes at undoA by undoT
// s, e          the selection, from where it began to where the caret is; e can be smaller than s
// mod           changed since the program last cleared the mark (EM_GETMODIFY)
// mem           local memory handle of the text, for programs that use EM_GETHANDLE
// top, xo       the first visible line; how many pixels the text is scrolled to the left
// pass          the character shown instead of the text, 0 for none
// fr, ownRc     the rectangle for the text if the program has set one (EM_SETRECT)
// tabs          distance of the tab stops in quarters of the average character width
// wantX         column in pixels that Up and Down try to keep, -1 for none
struct EditSt : State {
    string t, undoT;
    int undoA = 0, undoN = 0;
    bool canUndo = false;
    int s = 0, e = 0;
    bool foc = false, mod = false;
    u16 font = 0, mem = 0;
    vector<Line> ln;
    int top = 0, xo = 0, limit = 32000;
    u8 pass = 0;
    Rc fr;
    bool ownRc = false;
    int tabs = 32;
    int wantX = -1;
    bool drag = false, redraw = true;
    bool selAtS = false;
};

static bool multi(Wnd *w) {
    return w->style & 4;
}

// Lines break at the width unless the control can scroll sideways.
static bool wraps(Wnd *w) {
    return multi(w) && !(w->style & (WsH | 0x80));
}

// The rectangle for the text, in client coordinates. A border adds a small margin that depends on the font.
static Rc editRc(Wnd *w, EditSt *s, Font *f) {
    if (s->ownRc) return s->fr;
    int W0 = w->cr.w(), H0 = w->cr.h(), m = w->style & WsBorder ? std::max(1, f->m.avg / 2) : 0;
    if (!multi(w)) {
        int y = w->style & WsBorder ? std::max(0, std::min(3, (H0 - f->m.h) / 2)) : 0;
        return {m, y, W0 - m, std::min(H0, y + f->m.h)};
    }
    int y = w->style & WsBorder ? std::max(0, f->m.h / 4) : 0;
    return {m, y, W0 - m, H0};
}

// Width in pixels of n bytes from `at`, which must be the start of a line for the tabs to be right.
static int edW(Wnd *w, EditSt *s, Font *f, int at, int n) {
    int x = 0;
    for (int i = at; i < at + n; i++) {
        u8 k = s->t[i];
        if (k == '\t' && multi(w)) {
            int tw = std::max(1, s->tabs * f->m.avg / 4);
            x = (x / tw + 1) * tw;
        } else
            x += f->glyph(s->pass ? s->pass : k).adv;
    }
    return x;
}

// Breaks the text into lines, see Line.
static void layoutEd(Wnd *w, EditSt *s) {
    Draw q(w);
    if (!q.d) return;
    if (s->font) selectObj(q.h, s->font);
    Font *f = fontOf(q.d);
    Rc r = editRc(w, s, f);
    s->ln.clear();
    int n = s->t.size();
    if (!multi(w)) {
        s->ln.push_back({0, n, true});
        return;
    }
    bool wr = wraps(w);
    int i = 0;
    // One turn is one line. b: its start, x: width so far, sp: the last space or tab, where the line may
    // break.
    for (;;) {
        int b = i, x = 0, sp = -1;
        bool hard = false;
        while (i < n && s->t[i] != '\r' && s->t[i] != '\n') {
            u8 k = s->t[i];
            int nx;
            if (k == '\t') {
                int tw = std::max(1, s->tabs * f->m.avg / 4);
                nx = (x / tw + 1) * tw;
            } else
                nx = x + f->glyph(k).adv;
            // Too wide: go back to the last space, or cut the word if it is alone on the line. A space itself
            // may stick out, so that no line begins with it.
            if (wr && nx > r.w() && i > b && k != ' ') {
                if (sp >= 0) i = sp + 1;
                break;
            }
            if (k == ' ' || k == '\t') sp = i;
            x = nx;
            i++;
        }
        int e = i;
        if (i < n && (s->t[i] == '\r' || s->t[i] == '\n')) {
            hard = true;
            // Any number of CR and then an optional LF make one line end.
            while (i < n && s->t[i] == '\r') i++;
            if (i < n && s->t[i] == '\n') i++;
        }
        s->ln.push_back({b, e - b, hard});
        if (i >= n) {
            // Text that ends with a line break has an empty line after it, for the caret.
            if (hard) s->ln.push_back({n, 0, false});
            break;
        }
    }
}

// The index of the line that contains position `at`.
static int lineOf(EditSt *s, int at) {
    int i = 0, n = s->ln.size();
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (s->ln[m].at <= at) {
            i = m;
            lo = m + 1;
        } else
            hi = m - 1;
    }
    return i;
}

// Brings the range and position of the scroll bars up to date and draws only bars that changed.
static void edScrollbars(Wnd *w, EditSt *s, Font *f, Rc r) {
    if (!multi(w)) return;
    int vis = std::max(1, r.h() / f->m.h);
    if (w->style & WsV) {
        Scr &b = w->sb[1];
        int mx = std::max(0, (int)s->ln.size() - vis);
        mx = std::max(mx, s->top);
        if (b.min != 0 || b.max != mx || b.pos != s->top) {
            b.min = 0;
            b.max = mx;
            b.pos = s->top;
            if (b.track < 0) paintBar(w, 1, 0);
        }
    }
    if (w->style & WsH) {
        Scr &b = w->sb[0];
        // The widest line, estimated from the number of characters. For very long texts a fixed value will
        // do.
        int mx = 0;
        if (s->ln.size() < 3000)
            for (auto &l : s->ln) mx = std::max(mx, l.len * f->m.avg);
        else
            mx = 2000;
        mx = std::max(0, mx - r.w());
        mx = std::max(mx, s->xo);
        if (b.max != mx || b.pos != s->xo) {
            b.min = 0;
            b.max = mx;
            b.pos = s->xo;
            if (b.track < 0) paintBar(w, 0, 0);
        }
    }
}

// Where a line starts, in client coordinates. Only multi-line controls can be centered or right-aligned.
static int lineX(Wnd *w, EditSt *s, Font *f, Rc r, const Line &l) {
    int al = w->style & 3;
    if (al && multi(w)) {
        int lw = edW(w, s, f, l.at, l.len);
        return al == 1 ? r.l + (r.w() - lw) / 2 : r.r - lw;
    }
    return r.l - s->xo;
}

// Draws the lines `from` to `to`, by default everything including the margins. No erasing before, therefore
// no flicker: each line first fills its own background.
static void edPaint(Wnd *w, EditSt *s, u16 h, int from = 0, int to = 1 << 30) {
    DC *d = dcOf(h);
    if (!d) return;
    if (s->font) selectObj(h, s->font);
    // The program may set the colors (WM_CTLCOLOR, 1 is "edit"). Its code runs here, so get the DC again.
    u16 b = ctlColor(w, h, 1);
    d = dcOf(h);
    if (!d) return;
    OP br = obj(b, OBrush);
    Font *f = fontOf(d);
    Rc r = editRc(w, s, f), all{0, 0, w->cr.w(), w->cr.h()};
    u32 tc = d->text, bc = d->bk;
    if (!w->enabled()) tc = sysColor(17);
    int lh = f->m.h, y = r.t;
    d->bkmode = 1;
    int a = std::min(s->s, s->e), e = std::max(s->s, s->e);
    bool sel = (s->foc || (w->style & 0x100)) && a != e;
    if (br && from == 0 && to == 1 << 30) {
        fillBrush(d, {0, 0, all.r, r.t}, br);
        fillBrush(d, {0, r.t, r.l, all.b}, br);
        fillBrush(d, {r.r, r.t, all.r, all.b}, br);
    }
    // Below: characters must not be drawn over the margins.
    Rgn clip(isect(Rc{r.l, r.t, r.r, r.b}, all));
    for (int i = s->top; y < r.b; i++, y += lh) {
        if (i >= (int)s->ln.size()) {
            if (br) fillBrush(d, {r.l, y, r.r, all.b}, br);
            break;
        }
        if (i < from || i > to) continue;
        d->clip = clip;
        d->clipped = true;
        if (br) fillBrush(d, {r.l, y, r.r, y + lh}, br);
        Line &l = s->ln[i];
        int x = lineX(w, s, f, r, l), x0 = x;
        // Draws the bytes p to q of the line, highlighted or not, and moves x behind them.
        auto run = [&](int p, int q, bool hi) {
            if (q <= p) return;
            int xe = x0 + edW(w, s, f, l.at, q - l.at);
            if (hi) fillRect(d, {x, y, xe, y + lh}, sysColor(13));
            string t;
            int px = x;
            // Text up to the next tab is drawn in one go, because tabs only move the place.
            auto flush = [&] {
                if (!t.empty()) {
                    if (px < r.r) textAt(d, px, y, t, hi ? sysColor(14) : tc);
                    px += textWidth(d, t);
                    t.clear();
                }
            };
            for (int k = p; k < q; k++) {
                if (s->t[k] == '\t' && multi(w)) {
                    flush();
                    px = x0 + edW(w, s, f, l.at, k + 1 - l.at);
                } else
                    t += s->pass ? (char)s->pass : s->t[k];
            }
            flush();
            x = xe;
        };
        // A line with a part of the selection is drawn in three pieces.
        int le = l.at + l.len;
        if (sel && e > l.at && a < le) {
            int p = std::max(a, l.at), q = std::min(e, le);
            run(l.at, p, false);
            run(p, q, true);
            run(q, le, false);
        } else
            run(l.at, le, false);
        d->clipped = false;
    }
    (void)bc;
}

// Draws lines at once, with the caret taken away meanwhile.
static void edRedraw(Wnd *w, EditSt *s, int from = 0, int to = 1 << 30) {
    if (!reallyVisible(w) || !s->redraw) return;
    if (s->foc) showCaret(false);
    u16 h = getDC(w);
    edPaint(w, s, h, from, to);
    releaseDC(h);
    if (s->foc) showCaret(true);
}

// Puts the caret where s->e is. scroll: also move the text so that the caret becomes visible.
static void edCaret(Wnd *w, EditSt *s, bool scroll) {
    Draw q(w);
    if (!q.d || s->ln.empty()) return;
    if (s->font) selectObj(q.h, s->font);
    Font *f = fontOf(q.d);
    Rc r = editRc(w, s, f);
    int i = lineOf(s, s->e);
    Line &l = s->ln[i];
    int cx = edW(w, s, f, l.at, std::min(s->e - l.at, l.len));
    bool ch = false;
    if (scroll) {
        int vis = std::max(1, r.h() / f->m.h);
        if (multi(w)) {
            if (i < s->top) {
                s->top = i;
                ch = true;
            } else if (i >= s->top + vis) {
                s->top = i - vis + 1;
                ch = true;
            }
        }
        // Sideways the text moves by a third of the width at a time, so that typing does not scroll at every
        // letter.
        if (!wraps(w) && (!multi(w) || (w->style & 0x80) || (w->style & WsH))) {
            int X = cx - s->xo;
            if (X < 0) {
                s->xo = std::max(0, cx - r.w() / 3);
                ch = true;
            } else if (X >= r.w()) {
                s->xo = cx - r.w() + r.w() / 3;
                ch = true;
            }
            // A single line that fits completely always starts at the left.
            if (!multi(w)) {
                int tw = edW(w, s, f, 0, s->t.size());
                if (tw < r.w() && s->xo) {
                    s->xo = 0;
                    ch = true;
                }
            }
        }
    }
    edScrollbars(w, s, f, r);
    if (ch) edRedraw(w, s);
    if (s->foc) {
        int x = lineX(w, s, f, r, l) + cx, y = r.t + (i - s->top) * f->m.h;
        // Outside the text area: keep the caret, but where nobody sees it.
        if (y < r.t || y + 2 > r.b || x < r.l - 1 || x > r.r) y = -1000;
        caretFor(w, x, y, 1, f->m.h);
    }
}

// Replaces the selection by `n`. This is the only way the text changes, except for WM_SETTEXT and
// EM_SETHANDLE.
// undo: remember how to take it back. notify: tell the parent.
static void edReplace(Wnd *w, EditSt *s, const string &n, bool undo, bool notify) {
    int a = std::min(s->s, s->e), e = std::max(s->s, s->e);
    string x = n;
    // A single line takes the text up to the first line break.
    if (!multi(w)) {
        size_t k = x.find_first_of("\r\n");
        if (k != string::npos) x = x.substr(0, k);
    }
    if (w->style & 8)
        x = [&] {
            string q = x;
            for (char &z : q) z = toupper((u8)z);
            return q;
        }();
    else if (w->style & 16)
        for (char &z : x) z = tolower((u8)z);
    // Too long: insert as much as fits. If nothing fits, beep and send EN_MAXTEXT.
    if ((int)(s->t.size() - (e - a) + x.size()) > s->limit) {
        int room = s->limit - ((int)s->t.size() - (e - a));
        if (room <= 0 && !x.empty()) {
            beep();
            tell(w, 0x501);
            if (a == e) return;
            x = "";
        } else
            x = x.substr(0, std::max(0, room));
    }
    // Letters typed one after the other are undone together.
    if (undo) {
        if (x.size() == 1 && a == e && s->canUndo && s->undoT.empty() && s->undoA + s->undoN == a)
            s->undoN++;
        else {
            s->undoT = s->t.substr(a, e - a);
            s->undoA = a;
            s->undoN = x.size();
        }
        s->canUndo = true;
    }
    // The first line that may look different.
    int l0 = s->ln.empty() ? 0 : lineOf(s, a);
    size_t oldN = s->ln.size();
    int oldEnd = s->ln.empty() ? 0 : s->ln[l0].at;
    s->t.replace(a, e - a, x);
    s->s = s->e = a + x.size();
    s->mod = true;
    s->wantX = -1;
    layoutEd(w, s);
    (void)oldEnd;
    // EN_UPDATE comes before drawing and EN_CHANGE after it. The program may destroy the control in between.
    if (notify) tell(w, 0x400);
    if (W(w->h) != w) return;
    // If the number of lines is the same and nothing wraps, only this one line has changed. With wrapping, a
    // change can also move a word to the line before.
    bool one = oldN == s->ln.size() && !wraps(w) && x.find('\n') == string::npos;
    edRedraw(w, s, std::max(0, l0 - (wraps(w) ? 1 : 0)), one ? l0 : 1 << 30);
    edCaret(w, s, true);
    if (notify) tell(w, 0x300);
}

// Sets the selection, a to e with the caret at e, and draws only the lines it affects.
static void edSelect(Wnd *w, EditSt *s, int a, int e, bool scroll = true) {
    int n = s->t.size();
    a = std::clamp(a, 0, n);
    e = std::clamp(e, 0, n);
    // Never between CR and LF.
    if (multi(w))
        for (int *p : {&a, &e})
            if (*p > 0 && *p < n && s->t[*p] == '\n' && s->t[*p - 1] == '\r') --*p;
    bool ch = a != s->s || e != s->e, had = s->s != s->e;
    int lo = lineOf(s, std::min({a, e, s->s, s->e})), hi = lineOf(s, std::max({a, e, s->s, s->e}));
    s->s = a;
    s->e = e;
    if (ch && (had || a != e)) edRedraw(w, s, lo, hi);
    edCaret(w, s, scroll);
}

// The text position under a point in client coordinates: the nearest gap between two characters.
static int edHit(Wnd *w, EditSt *s, int x, int y) {
    Draw q(w);
    if (!q.d || s->ln.empty()) return 0;
    if (s->font) selectObj(q.h, s->font);
    Font *f = fontOf(q.d);
    Rc r = editRc(w, s, f);
    int i = multi(w) ? s->top + (y < r.t ? -1 : (y - r.t) / f->m.h) : 0;
    i = std::clamp(i, 0, (int)s->ln.size() - 1);
    Line &l = s->ln[i];
    int X = lineX(w, s, f, r, l), px = 0;
    for (int k = 0; k < l.len; k++) {
        int nx = edW(w, s, f, l.at, k + 1);
        // Long lines: add up the widths of single characters. A tab then counts as a character like any
        // other.
        if (l.len > 300) {
            nx = px + f->glyph(s->t[l.at + k]).adv;
        }
        if (x < X + (px + nx) / 2) return l.at + k;
        px = nx;
    }
    return l.at + l.len;
}

// The start of the previous (dir < 0) or next word.
static int edWord(EditSt *s, int p, int dir) {
    int n = s->t.size();
    auto sp = [&](int i) {
        return isspace((u8)s->t[i]);
    };
    if (dir < 0) {
        while (p > 0 && sp(p - 1)) p--;
        while (p > 0 && !sp(p - 1)) p--;
    } else {
        while (p < n && !sp(p)) p++;
        while (p < n && sp(p)) p++;
    }
    return p;
}

// Undo. The text it removes becomes the new undo text, so a second undo brings it back.
static void edUndo(Wnd *w, EditSt *s) {
    if (!s->canUndo) return;
    string cur0 = s->t.substr(s->undoA, s->undoN), back = s->undoT;
    int at = s->undoA;
    s->s = at;
    s->e = at + s->undoN;
    edReplace(w, s, back, false, true);
    s->undoT = cur0;
    s->undoN = back.size();
    s->undoA = at;
    s->canUndo = true;
    edSelect(w, s, at, at + back.size());
}

// Moves the caret; ext (Shift) leaves the other end of the selection where it is.
static void edMove(Wnd *w, EditSt *s, int to, bool ext) {
    edSelect(w, s, ext ? s->s : to, to);
}

// Scrolls to line `top` and `xo` pixels and sends EN_VSCROLL if that changes anything.
static void edScrollTo(Wnd *w, EditSt *s, int top, int xo) {
    Draw q(w);
    if (!q.d) return;
    if (s->font) selectObj(q.h, s->font);
    Font *f = fontOf(q.d);
    Rc r = editRc(w, s, f);
    top = std::clamp(top, 0, std::max(0, (int)s->ln.size() - (r.h() / f->m.h ? 1 : 1)));
    int vis = std::max(1, r.h() / f->m.h);
    top = std::min(top, std::max(0, (int)s->ln.size() - vis));
    xo = std::max(0, xo);
    if (top == s->top && xo == s->xo) return;
    s->top = top;
    s->xo = xo;
    edRedraw(w, s);
    edCaret(w, s, false);
    tell(w, 0x602);
}

PROC(EditWndProc) {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    EditSt *s = st<EditSt>(w);
    auto keep = w->st;
    u16 m = a[1];
    u32 wp = a[2], lp = a[3];
    // ro: read-only. sel(): the selected text.
    bool ro = w->style & 0x800;
    auto sel = [&] {
        int x = std::min(s->s, s->e), y = std::max(s->s, s->e);
        return s->t.substr(x, y - x);
    };
    switch (m) {
    case WM_NCCREATE:
        // From here on the text is in s->t. The text of the window stays empty.
        if (w->style & 0x20) s->pass = '*';
        s->t = w->text;
        w->text.clear();
        return 1;
    case WM_CREATE: layoutEd(w, s); return 0;
    case WM_SIZE:
        layoutEd(w, s);
        if (reallyVisible(w)) {
            edCaret(w, s, false);
        }
        return 0;
    case WM_ERASEBKGND: return 1;
    // DLGC_: 1 wants arrow keys, 8 its text can be selected, 0x80 wants characters; with several lines also
    // 4, all keys.
    case WM_GETDLGCODE: return 0x89 | (multi(w) ? 4 : 0);
    case WM_ENABLE: edRedraw(w, s); return 0;
    case WM_SETREDRAW: s->redraw = wp; return 0;
    case WM_SETFONT:
        s->font = wp;
        layoutEd(w, s);
        s->xo = 0;
        if (LO(lp)) invalidate(w);
        edCaret(w, s, false);
        return 0;
    case WM_GETFONT: return s->font;
    case WM_PAINT: {
        Rc r;
        u16 h = beginPaint(w, r);
        if (s->foc) showCaret(false);
        edPaint(w, s, h);
        if (s->foc) showCaret(true);
        endPaint(w, h);
        return 0;
    }
    case WM_SETTEXT: {
        string t = HI(lp) ? gstr(lp) : "";
        if (!multi(w)) t = t.substr(0, t.find_first_of("\r\n"));
        s->t = t;
        s->s = s->e = 0;
        s->top = s->xo = 0;
        s->canUndo = s->mod = false;
        layoutEd(w, s);
        edRedraw(w, s);
        edCaret(w, s, false);
        // The parent hears about a new text in any case.
        if (!multi(w) || true) {
            tell(w, 0x400);
            if (W(a[0])) tell(w, 0x300);
        }
        return 1;
    }
    case WM_GETTEXT: {
        if (!wp) return 0;
        string t = s->t;
        pstr(lp, t, wp);
        return std::min<int>(t.size(), wp - 1);
    }
    case WM_GETTEXTLENGTH: return s->t.size();
    case WM_SETFOCUS:
        s->foc = true;
        if (s->s != s->e && !(w->style & 0x100)) edRedraw(w, s);
        edCaret(w, s, false);
        tell(w, 0x100);
        return 0;
    case WM_KILLFOCUS:
        s->foc = false;
        caretFor(nullptr, 0, 0, 0, 0);
        if (s->s != s->e && !(w->style & 0x100)) edRedraw(w, s);
        tell(w, 0x200);
        return 0;
    case WM_LBUTTONDOWN:
        setFocus(w);
        {
            int p = edHit(w, s, (s16)LO(lp), (s16)HI(lp));
            s->wantX = -1;
            // wParam bit 2: Shift is down.
            edSelect(w, s, wp & 4 ? s->s : p, p);
            capture = w;
            s->drag = true;
        }
        return 0;
    case WM_MOUSEMOVE:
        if (s->drag && capture == w) {
            int p = edHit(w, s, (s16)LO(lp), (s16)HI(lp));
            if (p != s->e) edSelect(w, s, s->s, p);
        }
        return 0;
    case WM_LBUTTONUP:
        if (s->drag) {
            s->drag = false;
            if (capture == w) capture = nullptr;
        }
        return 0;
    // Select the word and the spaces behind it.
    case WM_LBUTTONDBLCLK: {
        int p = edHit(w, s, (s16)LO(lp), (s16)HI(lp)), x = p, n = s->t.size();
        while (x > 0 && !isspace((u8)s->t[x - 1])) x--;
        while (p < n && !isspace((u8)s->t[p])) p++;
        while (p < n && s->t[p] == ' ') p++;
        edSelect(w, s, x, p);
        return 0;
    }
    // The numbers are virtual key codes: 0x25 to 0x28 left, up, right, down; 0x21, 0x22 Page Up and Down;
    // 0x24 Home, 0x23 End, 0x2d Insert, 0x2e Delete. A plain arrow with a selection only removes the
    // selection.
    case WM_KEYDOWN: {
        bool sh = keys[0x10] & 0x80, ct = keys[0x11] & 0x80;
        if (s->ln.empty()) layoutEd(w, s);
        int li = lineOf(s, s->e);
        Line l = s->ln[li];
        int e = s->e, n = s->t.size();
        // Moves the caret to line `to`, as near as possible to the column where the walk up or down began.
        auto vert = [&](int to) {
            Draw q(w);
            if (!q.d) return;
            if (s->font) selectObj(q.h, s->font);
            Font *f = fontOf(q.d);
            if (s->wantX < 0) s->wantX = edW(w, s, f, l.at, e - l.at);
            to = std::clamp(to, 0, (int)s->ln.size() - 1);
            Line &t = s->ln[to];
            int k = 0;
            while (k < t.len && edW(w, s, f, t.at, k + 1) <= s->wantX + f->m.avg / 2) k++;
            int keepX = s->wantX;
            // The end of a wrapped line is the start of the next one, so stay one character before it.
            if (k == t.len && !t.hard && to + 1 < (int)s->ln.size() && k) k--;
            edMove(w, s, t.at + k, sh);
            s->wantX = keepX;
        };
        Draw q(w);
        if (q.d && s->font) selectObj(q.h, s->font);
        // vis: lines per page.
        int vis = q.d ? std::max(1, editRc(w, s, fontOf(q.d)).h() / fontOf(q.d)->m.h) : 1;
        switch (wp) {
        case 0x25:
            s->wantX = -1;
            if (!sh && !ct && s->s != s->e) {
                edMove(w, s, std::min(s->s, s->e), false);
                break;
            }
            if (ct)
                e = edWord(s, e, -1);
            else if (e > 0) {
                e--;
                if (e > 0 && s->t[e] == '\n' && s->t[e - 1] == '\r') e--;
            }
            edMove(w, s, e, sh);
            break;
        case 0x27:
            s->wantX = -1;
            if (!sh && !ct && s->s != s->e) {
                edMove(w, s, std::max(s->s, s->e), false);
                break;
            }
            if (ct)
                e = edWord(s, e, 1);
            else if (e < n) {
                e++;
                if (e < n && s->t[e] == '\n' && s->t[e - 1] == '\r') e++;
            }
            edMove(w, s, e, sh);
            break;
        case 0x26:
            if (multi(w)) {
                if (li) vert(li - 1);
            } else {
                edMove(w, s, std::max(0, e - 1), sh);
            }
            break;
        case 0x28:
            if (multi(w)) {
                if (li + 1 < (int)s->ln.size()) vert(li + 1);
            } else
                edMove(w, s, e + 1, sh);
            break;
        case 0x21:
            // Move `top` and the caret by the same number of lines, so that the caret keeps its height in the
            // window.
            if (multi(w)) {
                s->top = std::max(0, s->top - vis);
                vert(li - vis);
                edRedraw(w, s);
            }
            break;
        case 0x22:
            if (multi(w)) {
                s->top = std::min(std::max(0, (int)s->ln.size() - vis), s->top + vis);
                vert(li + vis);
                edRedraw(w, s);
            }
            break;
        case 0x24:
            s->wantX = -1;
            edMove(w, s, ct ? 0 : l.at, sh);
            break;
        case 0x23:
            s->wantX = -1;
            edMove(w, s, ct ? n : l.at + l.len, sh);
            break;
        case 0x2e:
            if (ro) break;
            // Shift+Delete cuts, Ctrl+Insert copies, Shift+Insert pastes.
            if (sh && s->s != s->e) {
                clipSetText(sel());
                edReplace(w, s, "", true, true);
                break;
            }
            if (s->s == s->e) {
                if (e >= n) break;
                s->s = e;
                // A line break is two characters and goes as one.
                s->e = e + (s->t[e] == '\r' && e + 1 < n ? 2 : 1);
            }
            edReplace(w, s, "", true, true);
            break;
        case 0x2d:
            if (ct)
                sendMsg(w, WM_COPY);
            else if (sh && !ro)
                sendMsg(w, WM_PASTE);
            break;
        }
        return 1;
    }
    // Control characters: 3 Ctrl+C, 22 Ctrl+V, 24 Ctrl+X, 26 Ctrl+Z, 8 Backspace, 13 Enter, 10 Ctrl+Enter, 9
    // Tab.
    case WM_CHAR: {
        if (wp == 3) {
            sendMsg(w, WM_COPY);
            return 1;
        }
        if (ro) return 1;
        if (wp == 22) {
            sendMsg(w, WM_PASTE);
            return 1;
        }
        if (wp == 24) {
            sendMsg(w, WM_CUT);
            return 1;
        }
        if (wp == 26) {
            edUndo(w, s);
            return 1;
        }
        if (wp == 8) {
            if (s->s == s->e) {
                if (!s->e) return 1;
                int n = s->e > 1 && s->t[s->e - 1] == '\n' && s->t[s->e - 2] == '\r' ? 2 : 1;
                s->s = s->e - n;
            }
            edReplace(w, s, "", true, true);
            return 1;
        }
        if (wp == 13 || wp == 10) {
            if (multi(w)) edReplace(w, s, "\r\n", true, true);
            // #32770 is the class of dialogs, where Enter does not beep.
            else if (!(topOf(w)->cls->name == "#32770"))
                beep();
            return 1;
        }
        if (wp == 9 && !multi(w)) return 1;
        if (wp < 32 && wp != 9) return 1;
        edReplace(w, s, string(1, (char)wp), true, true);
        return 1;
    }
    case WM_CUT:
        if (s->s != s->e && !ro) {
            clipSetText(sel());
            edReplace(w, s, "", true, true);
        }
        return 0;
    case WM_COPY:
        if (s->s != s->e) clipSetText(sel());
        return 0;
    case WM_PASTE:
        if (!ro) {
            string t = clipText();
            if (!t.empty()) edReplace(w, s, t, true, true);
        }
        return 0;
    case WM_CLEAR:
        if (s->s != s->e && !ro) edReplace(w, s, "", true, true);
        return 0;
    case WM_UNDO:
    // EM_UNDO
    case WM_USER + 23: {
        bool c0 = s->canUndo;
        edUndo(w, s);
        return c0 || !multi(w);
    }
    case WM_VSCROLL: {
        Draw q(w);
        if (!q.d) return 0;
        if (s->font) selectObj(q.h, s->font);
        int vis = std::max(1, editRc(w, s, fontOf(q.d)).h() / fontOf(q.d)->m.h);
        int t = s->top;
        // Scroll codes: 0, 1 a line, 2, 3 a page, 4, 5 the thumb, 6, 7 start and end.
        switch (wp) {
        case 0: t--; break;
        case 1: t++; break;
        case 2: t -= vis; break;
        case 3: t += vis; break;
        case 4:
        case 5: t = LO(lp); break;
        case 6: t = 0; break;
        case 7: t = s->ln.size(); break;
        default: return 0;
        }
        edScrollTo(w, s, t, s->xo);
        return 0;
    }
    case WM_HSCROLL: {
        int x = s->xo, p = w->cr.w();
        switch (wp) {
        case 0: x -= 16; break;
        case 1: x += 16; break;
        case 2: x -= p; break;
        case 3: x += p; break;
        case 4:
        case 5: x = LO(lp); break;
        default: return 0;
        }
        if (!wraps(w)) edScrollTo(w, s, s->top, x);
        return 0;
    }
    // From here the messages of the edit control (EM_). GETSEL: start in the low, end in the high word.
    case WM_USER: return (u32)std::max(s->s, s->e) << 16 | (u16)std::min(s->s, s->e);
    // SETSEL. A start of -1 removes the selection, an end of -1 or 0x7fff is the end of the text. wParam 1:
    // do not scroll.
    case WM_USER + 1: {
        int x = LO(lp), y = HI(lp);
        if (x == 0xffff) {
            x = y = std::max(s->s, s->e);
        } else if (y == 0xffff || y == 0x7fff)
            y = s->t.size();
        edSelect(w, s, x, y, !wp);
        return 1;
    }
    // GETRECT
    case WM_USER + 2: {
        Draw q(w);
        if (q.d && s->font) selectObj(q.h, s->font);
        if (q.d) putRc(lp, editRc(w, s, fontOf(q.d)));
        return 0;
    }
    // SETRECT and SETRECTNP; the second does not redraw. A null pointer brings our own rectangle back.
    case WM_USER + 3:
    case WM_USER + 4:
        s->ownRc = HI(lp);
        if (s->ownRc) s->fr = getRc(lp);
        layoutEd(w, s);
        if (m == WM_USER + 3) invalidate(w);
        edCaret(w, s, false);
        return 0;
    // SCROLL
    case WM_USER + 5: sendMsg(w, WM_VSCROLL, wp); return 1;
    // LINESCROLL: lines in the low word, characters in the high word, 8 pixels each.
    case WM_USER + 6: edScrollTo(w, s, s->top + (s16)LO(lp), s->xo + (s16)HI(lp) * 8); return 1;
    // GETMODIFY and SETMODIFY
    case WM_USER + 8: return s->mod;
    case WM_USER + 9: s->mod = wp; return 0;
    // GETLINECOUNT
    case WM_USER + 10:
        if (s->ln.empty()) layoutEd(w, s);
        return s->ln.size();
    // LINEINDEX: position of the first character of a line; -1 is the line with the caret.
    case WM_USER + 11: {
        int i = wp == 0xffff ? lineOf(s, s->e) : (int)wp;
        return i < (int)s->ln.size() ? s->ln[i].at : 0xffff;
    }
    // SETHANDLE and GETHANDLE. The program shares a block of its local heap with the control, as Notepad does
    // to load and save. We keep the text ourselves and copy it from or into that block at these two calls.
    // The segment is the program's data segment, whose selector is the instance handle with bit 0 set.
    case WM_USER + 12: {
        s->mem = wp;
        u16 ds = w->inst | 1;
        u16 p = llock(ds, wp);
        s->t = p ? gstr(mk(ds, p), lsize(ds, wp)) : "";
        if (p) lunlock(ds, wp);
        s->s = s->e = s->top = s->xo = 0;
        s->mod = s->canUndo = false;
        layoutEd(w, s);
        invalidate(w);
        edCaret(w, s, false);
        return 0;
    }
    case WM_USER + 13: {
        u16 ds = w->inst | 1;
        int n = s->t.size() + 1;
        // 2: movable. It grows with 32 bytes to spare.
        if (!s->mem)
            s->mem = lalloc(ds, 2, n);
        else if (lsize(ds, s->mem) < n)
            s->mem = lrealloc(ds, s->mem, n + 32, 2);
        if (!s->mem) return 0;
        u16 p = llock(ds, s->mem);
        if (p) {
            pstr(mk(ds, p), s->t);
            lunlock(ds, s->mem);
        }
        return s->mem;
    }
    // GETTHUMB
    case WM_USER + 14: return s->top;
    // LINELENGTH: wParam is a position in the line, not its number.
    case WM_USER + 17: {
        int p = wp == 0xffff ? s->e : (int)wp;
        if (s->ln.empty()) return 0;
        Line &l = s->ln[lineOf(s, p)];
        return l.len;
    }
    // REPLACESEL. It cannot be undone.
    case WM_USER + 18: {
        string t = gstr(lp);
        if (s->s != s->e && !t.empty()) {
            edReplace(w, s, "", true, true);
            if (W(a[0]) != w) return 0;
        }
        edReplace(w, s, t, true, true);
        s->canUndo = false;
        return 1;
    }
    // GETLINE: the first word of the buffer is its size. The text gets an end mark only if there is room.
    case WM_USER + 20: {
        if (wp >= s->ln.size()) return 0;
        int mx = r16(lp);
        Line &l = s->ln[wp];
        int n = std::min(mx, l.len);
        if (n) memcpy(gp(lp, n), s->t.data() + l.at, n);
        if (n && n < mx) w8(lp + n, 0);
        return n;
    }
    // LIMITTEXT. 0 stands for the maximum.
    case WM_USER + 21: s->limit = wp ? wp : multi(w) ? 65000 : 32767; return wp;
    // CANUNDO
    case WM_USER + 22: return s->canUndo;
    // FMTLINES: accepted, but GETHANDLE and WM_GETTEXT never contain the breaks of wrapped lines.
    case WM_USER + 24: return wp;
    // LINEFROMCHAR
    case WM_USER + 25: return lineOf(s, wp == 0xffff ? std::min(s->s, s->e) : (int)wp);
    // SETTABSTOPS: only the first stop is used, as the distance of all of them.
    case WM_USER + 27:
        s->tabs = wp && HI(lp) ? r16(lp) : 32;
        layoutEd(w, s);
        invalidate(w);
        return 1;
    // SETPASSWORDCHAR
    case WM_USER + 28:
        s->pass = wp;
        invalidate(w);
        return 0;
    // EMPTYUNDOBUFFER
    case WM_USER + 29: s->canUndo = false; return 0;
    // GETFIRSTVISIBLELINE
    case WM_USER + 30: return multi(w) ? s->top : 0;
    // SETREADONLY
    case WM_USER + 31: w->style = wp ? w->style | 0x800 : w->style & ~0x800; return 1;
    // GETPASSWORDCHAR
    case WM_USER + 34: return s->pass;
    }
    return defWindow(w, m, wp, lp);
}

// ---- list box
//
// List boxes, and the list part of a combo box ("ComboLBox"), which uses the same window procedure; then
// s->combo is the combo box. Such a list never notifies the program itself but reports to the combo box, see
// lbTell().
//
// Styles (LBS_) used below: 1 notify the parent, 2 sorted, 8 several items can be selected, 0x10 owner-draw,
// 0x20 owner-draw with a height for each item, 0x40 owner-draw with texts, 0x80 tab stops, 0x100 any height,
// 0x200 several columns, 0x400 the parent sees the keys first, 0x800 extended selection (Shift, Ctrl and
// dragging), 0x1000 keep the scroll bar when all items fit.
// Notifications: 1 selection changed, 2 double click, 3 canceled, 4 and 5 focus gained and lost.
//
// The structures for owner-draw items are built on the program's stack. Their first word is the kind of
// control: 2 list box, 3 combo box. The second is its id.

// One item. t: its text, data: the program's value (in an owner-draw list without texts this is the item
// itself), h: its height with style 0x20.
struct LI {
    string t;
    u32 data = 0;
    bool sel = false;
    int h = 0;
};

// top: the first visible item. cur: the selected item, with multiple selection the one with the focus frame.
// anchor: where a range selected with Shift begins. ih: height of an item, colW: width of a column (0: not
// set), ext: LB_SETHORIZONTALEXTENT, which is only stored. tabs, tabv: tab stops in quarters of the average
// character width, as one distance or as a list.
struct ListSt : State {
    vector<LI> it;
    int top = 0, cur = -1, anchor = -1, ih = 16, colW = 0, ext = 0, xo = 0;
    bool foc = false, redraw = true, drag = false;
    u16 font = 0;
    Wnd *combo = nullptr;
    int tabs = 32;
    vector<int> tabv;
};

// lbOd: owner-draw. lbStr: the items have texts. lbMulti: more than one can be selected. lbTo: who gets the
// messages about owner-draw items and keys.
static bool lbOd(Wnd *w) {
    return w->style & 0x30;
}

static bool lbStr(Wnd *w) {
    return !lbOd(w) || (w->style & 0x40);
}

static bool lbMulti(Wnd *w) {
    return w->style & 0x808;
}

static Wnd *lbTo(Wnd *w, ListSt *s) {
    return s->combo ? s->combo : w->parent == desk && w->owner ? w->owner : w->parent;
}

// Notifies the parent, if style 1 asks for it, or the combo box by a message of our own (WM_USER + 100).
static void lbTell(Wnd *w, ListSt *s, int code) {
    if (s->combo)
        sendMsg(s->combo, WM_USER + 100, code);
    else if (w->style & 1)
        tell(w, code);
}

static int itemH(Wnd *w, ListSt *s, int i) {
    return (w->style & 0x20) && i < (int)s->it.size() ? std::max(1, s->it[i].h) : std::max(1, s->ih);
}

// Rows that fit in the window, at least 1.
static int lbRows(Wnd *w, ListSt *s) {
    return std::max(1, w->cr.h() / std::max(1, s->ih));
}

static int lbColW(Wnd *w, ListSt *s) {
    return s->colW ? s->colW : 120;
}

// The rectangle of item i in client coordinates, also for items above or below the visible part.
static Rc itemRc(Wnd *w, ListSt *s, int i) {
    int W0 = w->cr.w();
    // Columns fill from top to bottom. k is negative for items left of the first visible column.
    if (w->style & 0x200) {
        int r = lbRows(w, s), k = i - s->top;
        if (k < 0) k -= r - 1;
        int c0 = k / r, row = ((i - s->top) % r + r) % r;
        return {c0 * lbColW(w, s), row * s->ih, (c0 + 1) * lbColW(w, s), (row + 1) * s->ih};
    }
    int y = 0;
    if (i >= s->top)
        for (int k = s->top; k < i; k++) y += itemH(w, s, k);
    else
        for (int k = i; k < s->top; k++) y -= itemH(w, s, k);
    return {0, y, W0, y + itemH(w, s, i)};
}

// How many items are completely visible.
static int lbVis(Wnd *w, ListSt *s) {
    if (w->style & 0x200) return lbRows(w, s) * std::max(1, w->cr.w() / lbColW(w, s));
    if (!(w->style & 0x20)) return lbRows(w, s);
    int y = 0, n = 0;
    for (int i = s->top; i < (int)s->it.size(); i++) {
        y += itemH(w, s, i);
        if (y > w->cr.h()) break;
        n++;
    }
    return std::max(1, n);
}

// Draws item i into DC `h`. act: why, as in drawItem().
static void lbItem(Wnd *w, ListSt *s, u16 h, int i, int act = 1) {
    DC *d = dcOf(h);
    if (!d || i < s->top || i >= (int)s->it.size()) return;
    Rc r = itemRc(w, s, i);
    if (r.t >= w->cr.h() || r.l >= w->cr.w()) return;
    LI &e = s->it[i];
    bool foc = s->foc && s->cur == i;
    if (lbOd(w)) {
        // DRAWITEMSTRUCT, see drawItem(). For a combo box the message names the combo box and goes to its
        // parent.
        Stack q(26);
        w16(q.p, s->combo ? 3 : 2);
        w16(q.p + 2, s->combo ? s->combo->id : w->id);
        w16(q.p + 4, i);
        w16(q.p + 6, act);
        w16(q.p + 8, (e.sel ? 1 : 0) | (foc ? 16 : 0) | (w->enabled() ? 0 : 4));
        w16(q.p + 10, s->combo ? s->combo->h : w->h);
        w16(q.p + 12, h);
        putRc(q.p + 14, r);
        w32(q.p + 22, e.data);
        Wnd *to = s->combo ? s->combo->parent : lbTo(w, s);
        if (trace) lg("item %d: %d,%d %d,%d style %x", i, r.l, r.t, r.r, r.b, w->style);
        sendMsg(to, WM_DRAWITEM, s->combo ? s->combo->id : w->id, q.p);
        return;
    }
    u32 tc = d->text, bc = d->bk;
    if (!w->enabled()) tc = sysColor(17);
    fillRect(d, r, e.sel ? sysColor(13) : bc);
    d->bkmode = 1;
    u32 cr = e.sel ? sysColor(14) : tc;
    string t = e.t;
    // Text with tabs: draw the pieces between them and go to the next stop after each.
    if (w->style & 0x80 && t.find('\t') != string::npos) {
        int x = r.l + 2 - s->xo, k = 0;
        string q;
        size_t p = 0;
        // The first tab stop to the right of px, by the list or, after its end, by the common distance.
        auto stop = [&](int px) {
            int un = fontOf(d)->m.avg;
            for (int v : s->tabv)
                if (v * un / 4 > px) return v * un / 4;
            int st = std::max(1, s->tabs * un / 4);
            return (px / st + 1) * st;
        };
        while (p <= t.size()) {
            size_t n = t.find('\t', p);
            q = t.substr(p, n == string::npos ? n : n - p);
            textAt(d, x, r.t, q, cr);
            x += textWidth(d, q);
            if (n == string::npos) break;
            x = r.l + 2 - s->xo + stop(x - r.l - 2 + s->xo);
            p = n + 1;
            k++;
        }
    } else
        textAt(d, r.l + 2 - s->xo, r.t + (r.h() - fontOf(d)->m.h) / 2, t, cr);
    if (foc) drawFocus(d, r);
}

// Prepares the DC: font, and the colors from WM_CTLCOLOR (2 is "list box"). br receives the background brush.
static void lbPrep(Wnd *w, ListSt *s, u16 h, OP *br) {
    if (s->font) selectObj(h, s->font);
    u16 b = ctlColor(s->combo ? s->combo : w, h, 2);
    if (br) *br = obj(b, OBrush);
}

// Draws one item at once. If a part of the window still waits for WM_PAINT, all of it does.
static void lbDraw1(Wnd *w, ListSt *s, int i, int act = 1) {
    if (i < 0 || !reallyVisible(w) || !s->redraw || !w->upd.empty()) {
        if (i >= 0 && reallyVisible(w) && s->redraw) invalidate(w);
        return;
    }
    u16 h = getDC(w);
    lbPrep(w, s, h, nullptr);
    lbItem(w, s, h, i, act);
    releaseDC(h);
}

// Brings the scroll bars up to date, and shows or hides the vertical one as needed.
static void lbBar(Wnd *w, ListSt *s) {
    int n = s->it.size(), vis = lbVis(w, s);
    // With columns the horizontal bar counts columns.
    if (w->style & 0x200) {
        if (w->style & WsH) {
            int r = lbRows(w, s), cols = (n + r - 1) / r, vc = std::max(1, w->cr.w() / lbColW(w, s));
            int mx = std::max(0, cols - vc);
            Scr &b = w->sb[0];
            b.min = 0;
            b.max = mx;
            b.pos = s->top / r;
            paintBar(w, 0, 0);
        }
        return;
    }
    // The mark "LBV" says that the list was created with WS_VSCROLL. The style bit itself comes and goes with
    // the bar.
    if (!(w->style & (WsV | 0x10000000u)) && !(w->props.count("LBV"))) return;
    if (!w->props.count("LBV")) {
        if (!(w->style & WsV)) return;
        w->props["LBV"] = 1;
    }
    int mx = std::max(0, n - vis);
    bool need = mx > 0 || s->top > 0 || (w->style & 0x1000), has = w->style & WsV;
    Scr &b = w->sb[1];
    b.min = 0;
    b.max = std::max(mx, 0);
    b.pos = s->top;
    if (need != has) {
        if (need)
            w->style |= WsV;
        else
            w->style &= ~WsV;
        frameChanged(w);
    } else if (has && b.track < 0)
        paintBar(w, 1, 0);
}

// Makes item t the first visible one, as far as possible: the list does not scroll past its end.
static void lbTop(Wnd *w, ListSt *s, int t) {
    int n = s->it.size();
    t = std::clamp(t, 0, std::max(0, n - 1));
    if (w->style & 0x200)
        t -= t % lbRows(w, s);
    else if (!(w->style & 0x20))
        t = std::min(t, std::max(0, n - lbVis(w, s)));
    if (t == s->top) return;
    s->top = t;
    invalidate(w);
    lbBar(w, s);
    if (s->redraw) updateWindow(w);
}

// Scrolls as little as needed to make item i visible.
static void lbShow(Wnd *w, ListSt *s, int i) {
    if (i < 0) return;
    if (i < s->top)
        lbTop(w, s, i);
    else {
        // Items of different heights: go on one by one until it fits.
        if (w->style & 0x20) {
            while (i > s->top && itemRc(w, s, i).b > w->cr.h()) {
                int o = s->top;
                lbTop(w, s, s->top + 1);
                if (o == s->top) break;
            }
            return;
        }
        int v = lbVis(w, s);
        if (i >= s->top + v) lbTop(w, s, w->style & 0x200 ? i - v + lbRows(w, s) : i - v + 1);
    }
}

// Selects item i alone (single selection), -1 for none.
static void lbSel(Wnd *w, ListSt *s, int i) {
    int o = s->cur;
    if (o >= 0 && o < (int)s->it.size() && o != i) {
        s->it[o].sel = false;
        s->cur = i;
        lbDraw1(w, s, o, 2);
    }
    s->cur = i;
    if (i >= 0) {
        s->it[i].sel = true;
        lbShow(w, s, i);
        lbDraw1(w, s, i, 2);
    }
}

// Compares two items for sorting: < 0, 0 or > 0. Without texts the program does it, by WM_COMPAREITEM with a
// COMPAREITEMSTRUCT of 18 bytes: kind, id, window, then number and value of both items.
static int lbCompare(Wnd *w, ListSt *s, const LI &x, const LI &y) {
    if (lbStr(w)) return cmpText(x.t, y.t, true);
    Stack q(18);
    Wnd *c0 = s->combo ? s->combo : w;
    w16(q.p, s->combo ? 3 : 2);
    w16(q.p + 2, c0->id);
    w16(q.p + 4, c0->h);
    w32(q.p + 8, x.data);
    w32(q.p + 14, y.data);
    w16(q.p + 6, 0);
    w16(q.p + 12, 0);
    return (s16)LO(sendMsg(c0->parent, WM_COMPAREITEM, c0->id, q.p));
}

// Inserts an item and returns its index. sort: at its place if the list is sorted, else at `at` (-1: the
// end).
static int lbAdd(Wnd *w, ListSt *s, LI e, int at, bool sort) {
    // Binary search. Stops at the first equal item it meets.
    if (sort && (w->style & 2)) {
        int lo = 0, hi = s->it.size();
        while (lo < hi) {
            int m = (lo + hi) / 2, q = lbCompare(w, s, s->it[m], e);
            if (!q) {
                lo = m;
                break;
            }
            if (q < 0)
                lo = m + 1;
            else
                hi = m;
        }
        at = lo;
    }
    if (at < 0 || at > (int)s->it.size()) at = s->it.size();
    // Ask for the height of this item: WM_MEASUREITEM with a MEASUREITEMSTRUCT of 14 bytes. Offset 8 is the
    // height, which we fill with the normal one before.
    if (w->style & 0x20) {
        Stack q(14);
        w16(q.p, s->combo ? 3 : 2);
        w16(q.p + 2, s->combo ? s->combo->id : w->id);
        w16(q.p + 4, at);
        w16(q.p + 8, s->ih);
        w32(q.p + 10, e.data);
        Wnd *to = s->combo ? s->combo->parent : lbTo(w, s);
        sendMsg(to, WM_MEASUREITEM, w->id, q.p);
        e.h = r16(q.p + 8);
    }
    s->it.insert(s->it.begin() + at, e);
    if (s->cur >= at && s->cur >= 0 && !lbMulti(w)) s->cur++;
    if (s->redraw && reallyVisible(w)) {
        invalidate(w);
        lbBar(w, s);
    }
    return at;
}

// Makes an item from the lParam of a message: a text, or the bare value.
static LI lbNew(Wnd *w, FP lp) {
    LI e;
    if (lbStr(w))
        e.t = gstr(lp);
    else
        e.data = lp;
    return e;
}

// Searches from the item after `from` to the end and on from the start, -1 if there is none. Compares the
// beginning of the texts without regard to capitals; exact: the whole text. raw: the value, for lists without
// texts.
static int lbFind(Wnd *w, ListSt *s, int from, const string &t, bool exact, FP raw) {
    int n = s->it.size();
    for (int k = 1; k <= n; k++) {
        int i = ((from < 0 ? -1 : from) + k) % n;
        if (!lbStr(w)) {
            if (s->it[i].data == raw) return i;
            continue;
        }
        if (startsWith(s->it[i].t, t) && (!exact || s->it[i].t.size() == t.size())) return i;
    }
    return -1;
}

// LB_DIR: adds the files that match `spec` (a DOS path with wildcards) and returns the index of the last one.
// attr: 0x10 also folders as "[name]", 0x4000 also drives, 0x8000 only those and no files.
static int lbDir(Wnd *w, ListSt *s, int attr, const string &spec) {
    string f = dosFull(spec);
    size_t k = f.rfind('\\');
    string dir = f.substr(0, k + 1), pat = upper(f.substr(k + 1)), h;
    vector<string> fs, ds;
    // DOS wildcards: name and extension are compared separately. "*" matches the rest, "?" any one character
    // or none.
    auto match = [&](string n) {
        auto split = [](const string &q, string &x, string &y) {
            size_t d = q.rfind('.');
            x = q.substr(0, d);
            y = d == string::npos ? "" : q.substr(d + 1);
        };
        string a1, a2, b1, b2;
        split(pat, a1, a2);
        split(n, b1, b2);
        std::function<bool(const char *, const char *)> m = [&](const char *p, const char *q) -> bool {
            for (; *p; p++, q++) {
                if (*p == '*') return true;
                if (*p == '?') {
                    if (!*q) q--;
                    continue;
                }
                if (*p != *q) return false;
            }
            return !*q;
        };
        return m(a1.c_str(), b1.c_str()) && m(a2.c_str(), b2.c_str());
    };
    if (hostPath(dir, h))
        if (DIR *d = opendir(h.c_str())) {
            while (dirent *e = readdir(d)) {
                string n = upper(e->d_name);
                // Leave out names that begin with a dot (hidden on the Mac) and names that are not 8.3.
                if (n[0] == '.' && n != "..") continue;
                size_t dt = n.find('.');
                if (n != ".." && ((dt == string::npos ? n.size() : dt) > 8 ||
                                     (dt != string::npos && n.size() - dt - 1 > 3)))
                    continue;
                struct stat q;
                if (stat((h + "/" + e->d_name).c_str(), &q)) continue;
                if (S_ISDIR(q.st_mode)) {
                    // The root folder of a drive has no "..".
                    if ((attr & 0x10) && match(n) && !(n == ".." && dir.size() <= 3))
                        ds.push_back("[" + n + "]");
                } else if (!(attr & 0x8000) && match(n))
                    fs.push_back(n);
            }
            closedir(d);
        }
    int r = -1;
    // Files first, then folders, all in lower case; a sorted list puts them in its own order. C: is the only
    // drive.
    for (auto &x : fs)
        r = lbAdd(w, s, {[&] {
            string q = x;
            for (char &z : q) z = tolower(z);
            return q;
        }()},
            -1, true);
    for (auto &x : ds)
        r = lbAdd(w, s, {[&] {
            string q = x;
            for (char &z : q) z = tolower(z);
            return q;
        }()},
            -1, true);
    if (attr & 0x4000) r = lbAdd(w, s, {"[-c-]"}, -1, false);
    return r;
}

// A click on item i, or the same from the keyboard.
static void lbClick(Wnd *w, ListSt *s, int i, bool shift, bool ctrl) {
    if (lbMulti(w)) {
        if (w->style & 0x800) {
            // Extended selection. Shift selects from the anchor to here, Ctrl keeps what was selected and
            // toggles this item, a plain click selects it alone.
            int an = s->anchor < 0 ? i : s->anchor;
            if (shift) {
                for (int k = 0; k < (int)s->it.size(); k++) {
                    bool on = k >= std::min(an, i) && k <= std::max(an, i);
                    if (on != s->it[k].sel && (on || !ctrl)) {
                        s->it[k].sel = on;
                        lbDraw1(w, s, k, 2);
                    }
                }
            } else {
                if (!ctrl)
                    for (int k = 0; k < (int)s->it.size(); k++)
                        if (s->it[k].sel && k != i) {
                            s->it[k].sel = false;
                            lbDraw1(w, s, k, 2);
                        }
                s->it[i].sel = ctrl ? !s->it[i].sel : true;
                s->anchor = i;
            }
        } else
            s->it[i].sel = !s->it[i].sel;
        int o = s->cur;
        s->cur = i;
        if (o != i) lbDraw1(w, s, o, 4);
        lbShow(w, s, i);
        lbDraw1(w, s, i, 2);
    } else
        lbSel(w, s, i);
}

// The item under a point, -1 for none. A point above the window gives the item before the first visible one,
// a point below the window the last item.
static int lbHit(Wnd *w, ListSt *s, int x, int y) {
    if (w->style & 0x200) {
        int r = lbRows(w, s);
        int i = s->top + x / lbColW(w, s) * r + std::clamp(y / s->ih, 0, r - 1);
        return i < (int)s->it.size() ? i : -1;
    }
    if (y < 0) return s->top - 1;
    for (int i = s->top, t = 0; i < (int)s->it.size(); i++) {
        t += itemH(w, s, i);
        if (y < t) return i;
    }
    return s->it.empty() ? -1 : y >= w->cr.h() ? (int)s->it.size() - 1 : -1;
}

// Shortens the list so that no item is cut off at the bottom. Not with own heights, columns or style 0x100,
// and not in a combo box, which does this itself.
static void lbFit(Wnd *w, ListSt *s) {
    if (w->style & 0x320 || s->combo || !s->ih) return;
    int e = w->cr.h() % s->ih;
    if (e && w->cr.h() > s->ih) {
        Rc r = w->wr;
        r.b -= e;
        setPos(w, 0, r, 0x16);
    }
}

PROC(ListboxWndProc) {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    ListSt *s = st<ListSt>(w);
    auto keep = w->st;
    u16 m = a[1];
    u32 wp = a[2], lp = a[3];
    int n = s->it.size();
    // ok(i): there is an item i. fontH(): the height of the font.
    auto ok = [&](int i) {
        return i >= 0 && i < n;
    };
    auto fontH = [&] {
        Draw q(w);
        if (!q.d) return 16;
        if (s->font) selectObj(q.h, s->font);
        return fontOf(q.d)->m.h;
    };
    bool cb = w->cls->name == "ComboLBox";
    switch (m) {
    case WM_CREATE: {
        FP cs = lp;
        // A combo box passes its window handle as the last parameter of CreateWindow, the first field of
        // CREATESTRUCT.
        if (cb) s->combo = W(LO(r32(cs)));
        if (lbMulti(w)) s->cur = 0;
        // The border goes around the given rectangle, not inside it.
        if ((w->style & WsBorder) && !s->combo) {
            Rc r = w->wr;
            setPos(w, 0, {r.l - 1, r.t - 1, r.r + 1, r.b + 1}, 0x1c);
        }
        // The bar appears when there is something to scroll, see lbBar().
        if (w->style & WsV) {
            w->props["LBV"] = 1;
            w->style &= ~WsV;
        }
        s->ih = fontH();
        // Style 0x10: one height for all items, asked for once and before there are any.
        if ((w->style & 0x10) && !s->combo) {
            Stack q(14);
            w16(q.p, 2);
            w16(q.p + 2, w->id);
            w16(q.p + 8, s->ih);
            sendMsg(lbTo(w, s), WM_MEASUREITEM, w->id, q.p);
            s->ih = std::max<int>(1, r16(q.p + 8));
            if (trace) lg("item height %d", s->ih);
        }
        frameChanged(w);
        lbFit(w, s);
        return 0;
    }
    case WM_SIZE:
        lbFit(w, s);
        if (n) {
            lbTop(w, s, s->top);
            lbBar(w, s);
        }
        return 0;
    case WM_ERASEBKGND: return 1;
    // DLGC_: 1 wants the arrow keys, 0x80 wants characters.
    case WM_GETDLGCODE: return 0x81;
    case WM_SETFONT:
        s->font = wp;
        if (!lbOd(w)) s->ih = fontH();
        lbFit(w, s);
        if (LO(lp)) invalidate(w);
        return 0;
    case WM_GETFONT: return s->font;
    case WM_SETREDRAW:
        s->redraw = wp;
        if (wp) {
            lbBar(w, s);
            invalidate(w);
        }
        return 0;
    case WM_ENABLE: invalidate(w); return 0;
    // 3 (MA_NOACTIVATE): a click on a dropped list must not take the activation from the program's window.
    case WM_MOUSEACTIVATE:
        if (cb && w->parent == desk) return 3;
        break;
    case WM_PAINT: {
        Rc r;
        u16 h = beginPaint(w, r);
        OP br;
        lbPrep(w, s, h, &br);
        DC *d = dcOf(h);
        if (d && br) fillBrush(d, {0, 0, w->cr.w(), w->cr.h()}, br);
        if (s->redraw)
            for (int i = s->top; i < (int)s->it.size(); i++) {
                // Draw only visible items that touch the damaged area.
                Rc q = itemRc(w, s, i);
                if (w->style & 0x200 ? q.l >= w->cr.w() : q.t >= w->cr.h()) break;
                if (!isect(q, r).empty()) lbItem(w, s, h, i);
            }
        endPaint(w, h);
        return 0;
    }
    case WM_SETFOCUS:
        s->foc = true;
        if (s->cur < 0 && n && lbMulti(w)) s->cur = s->top;
        lbDraw1(w, s, s->cur, 4);
        lbTell(w, s, 4);
        return 0;
    case WM_KILLFOCUS:
        s->foc = false;
        lbDraw1(w, s, s->cur, 4);
        lbTell(w, s, 5);
        return 0;
    case WM_LBUTTONDOWN: {
        if (!s->combo) setFocus(w);
        if (W(a[0]) != w) return 0;
        int x = (s16)LO(lp), y = (s16)HI(lp);
        // An open combo box list has captured the mouse and gets every click. One on its scroll bar scrolls,
        // one anywhere else closes the list without a choice.
        if (s->combo && !Rc{0, 0, w->cr.w(), w->cr.h()}.has(x, y)) {
            Rc q = scrollRect(w, 1);
            if (q.has(x + w->cr.l, y + w->cr.t)) {
                trackScroll(w, 1, x + w->cr.l, y + w->cr.t);
                if (W(a[0]) == w) capture = w;
                return 0;
            }
            lbTell(w, s, 3);
            return 0;
        }
        int i = lbHit(w, s, x, y);
        capture = w;
        s->drag = true;
        // wParam bits: 4 Shift, 8 Ctrl.
        if (ok(i)) lbClick(w, s, i, wp & 4, wp & 8);
        return 1;
    }
    case WM_MOUSEMOVE: {
        int x = (s16)LO(lp), y = (s16)HI(lp);
        bool in = Rc{0, 0, w->cr.w(), w->cr.h()}.has(x, y);
        // In a combo box the selection follows the pointer without a button, as in a menu.
        if (s->combo ? (in || s->drag) : s->drag) {
            int i = lbHit(w, s, x, y);
            if (ok(i) && i != s->cur && !(w->style & 8)) {
                if (w->style & 0x800)
                    lbClick(w, s, i, true, false);
                else
                    lbSel(w, s, i);
            }
        }
        return 0;
    }
    case WM_LBUTTONUP:
        // Releasing the button chooses the item only if it was pressed in the list as well. The release of
        // the click that opened the list does nothing.
        if (s->combo) {
            bool in = Rc{0, 0, w->cr.w(), w->cr.h()}.has((s16)LO(lp), (s16)HI(lp));
            if (s->drag && in) lbTell(w, s, 1);
            s->drag = false;
            return 0;
        }
        if (s->drag) {
            s->drag = false;
            if (capture == w) capture = nullptr;
            if (s->cur >= 0) lbTell(w, s, 1);
        }
        return 0;
    case WM_LBUTTONDBLCLK: {
        int i = lbHit(w, s, (s16)LO(lp), (s16)HI(lp));
        if (ok(i)) {
            if (!lbMulti(w)) lbSel(w, s, i);
            lbTell(w, s, 2);
        }
        return 0;
    }
    case WM_KEYDOWN: {
        // WM_VKEYTOITEM: the answer is -2 if the program did everything itself, an index to select, or -1 for
        // the normal effect of the key.
        if (w->style & 0x400) {
            int r = (s16)LO(sendMsg(lbTo(w, s), WM_VKEYTOITEM, wp, (u32)std::max(0, s->cur) << 16 | w->h));
            if (r == -2) return 0;
            if (r >= 0) {
                if (ok(r)) {
                    lbSel(w, s, r);
                    lbTell(w, s, 1);
                }
                return 0;
            }
        }
        // v: items per page, rw: how far Left and Right go (one column).
        int i = s->cur, v = lbVis(w, s), rw = w->style & 0x200 ? lbRows(w, s) : 1;
        switch (wp) {
        case 0x26: i--; break;
        case 0x28: i++; break;
        case 0x25: i -= rw; break;
        case 0x27: i += rw; break;
        case 0x21: i -= std::max(1, v - 1); break;
        case 0x22: i += std::max(1, v - 1); break;
        case 0x24: i = 0; break;
        case 0x23: i = n - 1; break;
        // The space bar toggles the item with multiple selection.
        case 0x20:
            if (lbMulti(w) && ok(i)) {
                lbClick(w, s, i, false, w->style & 0x800);
                lbTell(w, s, 1);
            }
            return 0;
        default: return 0;
        }
        i = std::clamp(i, 0, std::max(0, n - 1));
        if (!n) return 0;
        // Style 8: the arrow keys only move the focus frame.
        if (w->style & 8) {
            int o = s->cur;
            s->cur = i;
            lbDraw1(w, s, o, 4);
            lbShow(w, s, i);
            lbDraw1(w, s, i, 4);
            lbTell(w, s, 1);
            return 0;
        }
        if (i != s->cur || !s->it[i].sel) {
            lbClick(w, s, i, keys[0x10] & 0x80, false);
            lbTell(w, s, 1);
        }
        return 0;
    }
    case WM_CHAR: {
        // WM_CHARTOITEM: the same for characters.
        if (w->style & 0x400) {
            int r = (s16)LO(sendMsg(lbTo(w, s), WM_CHARTOITEM, wp, (u32)std::max(0, s->cur) << 16 | w->h));
            if (r == -2) return 0;
            if (r >= 0 && ok(r)) {
                lbSel(w, s, r);
                lbTell(w, s, 1);
                return 0;
            }
        }
        // A letter goes to the next item that begins with it, then also to folders, as in "[windows]".
        if (wp > 32 && lbStr(w) && n) {
            int i = lbFind(w, s, s->cur, string(1, (char)wp), false, 0);
            if (i < 0) i = lbFind(w, s, s->cur, "[" + string(1, (char)wp), false, 0);
            if (i >= 0) {
                lbClick(w, s, i, false, false);
                lbTell(w, s, 1);
            }
        }
        return 0;
    }
    // Scroll codes: 0, 1 one item, 2, 3 a page, 4, 5 the thumb.
    case WM_VSCROLL: {
        int t = s->top, v = lbVis(w, s);
        switch (wp) {
        case 0: t--; break;
        case 1: t++; break;
        case 2: t -= std::max(1, v - 1); break;
        case 3: t += std::max(1, v - 1); break;
        case 4:
        case 5: t = LO(lp); break;
        default: return 0;
        }
        lbTop(w, s, t);
        return 0;
    }
    case WM_HSCROLL: {
        int r = lbRows(w, s), v = std::max(1, w->cr.w() / lbColW(w, s)) * r;
        if (!(w->style & 0x200)) return 0;
        int t = s->top;
        switch (wp) {
        case 0: t -= r; break;
        case 1: t += r; break;
        case 2: t -= v; break;
        case 3: t += v; break;
        case 4:
        case 5: t = LO(lp) * r; break;
        default: return 0;
        }
        lbTop(w, s, t);
        return 0;
    }
    // Owner-draw: the program can free what belongs to each item. DELETEITEMSTRUCT is 12 bytes.
    case WM_DESTROY:
        if (lbOd(w))
            for (int i = 0; i < n; i++) {
                Stack q(12);
                w16(q.p, 2);
                w16(q.p + 2, w->id);
                w16(q.p + 4, i);
                w16(q.p + 6, w->h);
                w32(q.p + 8, s->it[i].data);
                sendMsg(lbTo(w, s), WM_DELETEITEM, w->id, q.p);
            }
        return 0;
    // From here the messages of the list box (LB_). ADDSTRING; the answer of all of them is -1 on an error.
    case WM_USER + 1: return lbAdd(w, s, lbNew(w, lp), -1, true);
    // INSERTSTRING: at the index in wParam, never sorted.
    case WM_USER + 2:
        if ((s16)wp > n) return -1;
        return lbAdd(w, s, lbNew(w, lp), (s16)wp, false);
    // DELETESTRING: returns how many are left.
    case WM_USER + 3:
        if (!ok(wp)) return -1;
        s->it.erase(s->it.begin() + wp);
        if (s->cur == (int)wp)
            s->cur = -1;
        else if (s->cur > (int)wp)
            s->cur--;
        if (s->top >= (int)s->it.size()) s->top = std::max(0, (int)s->it.size() - 1);
        invalidate(w);
        lbBar(w, s);
        return s->it.size();
    // RESETCONTENT
    case WM_USER + 5:
        s->it.clear();
        s->top = 0;
        s->cur = s->anchor = -1;
        if (lbMulti(w)) s->cur = 0;
        if (s->redraw) {
            invalidate(w);
            lbBar(w, s);
        }
        return 1;
    // SETSEL, for multiple selection. The item is in lParam, -1 means all.
    case WM_USER + 6: {
        if (!lbMulti(w)) return -1;
        int i = (s16)LO(lp);
        for (int k = i < 0 ? 0 : i; k < (i < 0 ? n : i + 1) && ok(k); k++)
            if (s->it[k].sel != (wp != 0)) {
                s->it[k].sel = wp;
                lbDraw1(w, s, k, 2);
            }
        if (ok(i)) {
            if (wp) s->anchor = i;
            s->cur = i;
            lbShow(w, s, i);
        }
        return 0;
    }
    // SETCURSEL, for single selection. -1 removes the selection, and then -1 is also the answer.
    case WM_USER + 7: {
        int i = (s16)wp;
        if (i >= n || lbMulti(w)) return -1;
        if (i < 0) {
            int o = s->cur;
            if (ok(o)) {
                s->it[o].sel = false;
                s->cur = -1;
                lbDraw1(w, s, o);
            }
            s->cur = -1;
            return -1;
        }
        lbSel(w, s, i);
        return i;
    }
    // GETSEL
    case WM_USER + 8: return ok(wp) ? s->it[wp].sel : -1;
    // GETCURSEL
    case WM_USER + 9: return s->cur >= 0 && (lbMulti(w) || ok(s->cur)) ? s->cur : -1;
    // GETTEXT: copies the text, or the value of 4 bytes, and returns the length.
    case WM_USER + 10:
        if (!ok(wp)) return -1;
        if (!lbStr(w)) {
            w32(lp, s->it[wp].data);
            return 4;
        }
        {
            string t = s->it[wp].t;
            pstr(lp, t);
            return t.size();
        }
    // GETTEXTLEN
    case WM_USER + 11: return ok(wp) ? (lbStr(w) ? s->it[wp].t.size() : 4) : -1;
    // GETCOUNT
    case WM_USER + 12: return n;
    // SELECTSTRING: finds an item and selects it.
    case WM_USER + 13: {
        int i = n && !lbMulti(w) ? lbFind(w, s, (s16)wp, lbStr(w) ? gstr(lp) : "", false, lp) : -1;
        if (i >= 0) lbSel(w, s, i);
        return i;
    }
    // DIR
    case WM_USER + 14: return lbDir(w, s, wp, gstr(lp));
    // GETTOPINDEX
    case WM_USER + 15: return s->top;
    // FINDSTRING, and below FINDSTRINGEXACT
    case WM_USER + 16: return n ? lbFind(w, s, (s16)wp, lbStr(w) ? gstr(lp) : "", false, lp) : -1;
    case WM_USER + 35: return n ? lbFind(w, s, (s16)wp, lbStr(w) ? gstr(lp) : "", true, lp) : -1;
    // GETSELCOUNT
    case WM_USER + 17: {
        if (!lbMulti(w)) return -1;
        int k = 0;
        for (auto &e : s->it) k += e.sel;
        return k;
    }
    // GETSELITEMS: the numbers of the selected items as words, at most wParam of them.
    case WM_USER + 18: {
        if (!lbMulti(w)) return -1;
        u32 k = 0;
        for (int i = 0; i < n && k < wp; i++)
            if (s->it[i].sel) w16(lp + 2 * k++, i);
        return k;
    }
    // SETTABSTOPS: one number is a distance, several are positions.
    case WM_USER + 19:
        s->tabv.clear();
        if (wp == 1)
            s->tabs = r16(lp);
        else
            for (u32 i = 0; i < wp; i++) s->tabv.push_back(r16(lp + i * 2));
        return 1;
    // GETHORIZONTALEXTENT, SETHORIZONTALEXTENT
    case WM_USER + 20: return s->ext;
    case WM_USER + 21: s->ext = wp; return 0;
    // SETCOLUMNWIDTH
    case WM_USER + 22:
        s->colW = wp;
        invalidate(w);
        return 0;
    // SETTOPINDEX
    case WM_USER + 24: lbTop(w, s, wp); return 0;
    // GETITEMRECT
    case WM_USER + 25: {
        if (!ok(wp)) return -1;
        putRc(lp, itemRc(w, s, wp));
        return 1;
    }
    // GETITEMDATA, SETITEMDATA
    case WM_USER + 26: return ok(wp) ? s->it[wp].data : -1;
    case WM_USER + 27:
        if (!ok(wp)) return -1;
        s->it[wp].data = lp;
        return 1;
    // SELITEMRANGE: first item in the low, last in the high word of lParam.
    case WM_USER + 28:
        if (!lbMulti(w)) return -1;
        for (int i = LO(lp); i <= HI(lp) && ok(i); i++)
            if (s->it[i].sel != (wp != 0)) {
                s->it[i].sel = wp;
                lbDraw1(w, s, i, 2);
            }
        return 0;
    // SETCARETINDEX, GETCARETINDEX
    case WM_USER + 31:
        s->cur = wp;
        lbShow(w, s, wp);
        return 0;
    case WM_USER + 32: return s->cur;
    // SETITEMHEIGHT, GETITEMHEIGHT
    case WM_USER + 33:
        if (!LO(lp) || LO(lp) > 255) return -1;
        if (w->style & 0x20) {
            if (ok(wp)) s->it[wp].h = LO(lp);
        } else
            s->ih = std::max<int>(1, LO(lp));
        invalidate(w);
        return 0;
    case WM_USER + 34: return itemH(w, s, wp);
    }
    return defWindow(w, m, wp, lp);
}

// ---- combo box
//
// A combo box is a parent for up to two controls: an edit (`ed`) and a list (`lb`, class ComboLBox).
//   kind 1 (CBS_SIMPLE)         edit, and the list always visible below it, as a child window
//   kind 2 (CBS_DROPDOWN)       edit, a gap of 8 pixels, a button; the list is a pop-up window
//   kind 3 (CBS_DROPDOWNLIST)   no edit; the combo box draws the selected item itself
//
// Styles (CBS_) besides the kind: 0x10 and 0x20 owner-draw as in a list box, 0x100 sorted, 0x200 owner-draw
// with texts, 0x400 any height of the list.
// Notifications: 1 selection changed, 2 double click, 3 and 4 focus gained and lost, 5 text changed, 6 text
// about to be drawn, 7 list opens, 8 list closed, 9 choice made, 10 choice canceled.
//
// The state. open: the list is down. down: the button is drawn pressed. dropH: height of the open list.
// saved: the selection when the list opened, for Escape. bh: height of the closed box. ih: height of an item
// (0: from the font). ext: the extended user interface (CB_SETEXTENDEDUI), where the down arrow opens the
// list and F4 does nothing.
struct ComboSt : State {
    Wnd *ed = nullptr, *lb = nullptr;
    u16 font = 0;
    bool open = false, foc = false, down = false;
    int dropH = 0, saved = -1, bh = 0, ih = 0;
    bool ext = false;
};

static int cbKind(Wnd *w) {
    return w->style & 3;
}

// The rectangle of the button, empty for kind 1.
static Rc cbBtn(Wnd *w, ComboSt *s) {
    int W0 = w->cr.w();
    return cbKind(w) == 1 ? Rc{} : Rc{W0 - 17, 0, W0, s->bh};
}

// Draws the box without its edit control. t: the frame around the text, b: the button.
static void cbPaint(Wnd *w, ComboSt *s, u16 h) {
    DC *d = dcOf(h);
    if (!d) return;
    if (s->font) selectObj(h, s->font);
    int W0 = w->cr.w();
    Rc b = cbBtn(w, s), t{0, 0, cbKind(w) == 1 ? W0 : cbKind(w) == 2 ? W0 - 17 - 8 : W0 - 16, s->bh};
    // The gap of 8 pixels shows the background of the dialog (WM_CTLCOLOR, 4 is "dialog").
    if (cbKind(w) == 2) {
        u16 q = ctlColor(w, h, 4);
        d = dcOf(h);
        if (OP o = obj(q, OBrush)) fillBrush(d, {t.r, 0, b.l, s->bh}, o);
    }
    frame(d, t, sysColor(6));
    if (!b.empty()) {
        frame(d, b, sysColor(6));
        bevel(d, {b.l + 1, b.t + 1, b.r - 1, b.b - 1}, s->down);
        // The arrow. A black and white picture takes the text and background colors of the DC; 0x8800c6
        // (SRCAND) leaves the button face around it.
        if (Surf *p = oem(32738)) {
            int x = (b.l + b.r - p->w) / 2 + s->down, y = (b.t + b.b - p->h) / 2 + s->down;
            u32 T = d->text, K = d->bk;
            d->text = sysColor(18);
            d->bk = sysColor(15);
            bool mo = p->mono;
            blit(d, {x, y, x + p->w, y + p->h}, p, {0, 0, p->w, p->h}, 0x8800c6);
            p->mono = mo;
            d->text = T;
            d->bk = K;
        }
    }
    // Without an edit control the selected item is drawn here, highlighted while the box has the focus.
    if (cbKind(w) == 3) {
        ListSt *l = st<ListSt>(s->lb);
        int i = l->cur;
        Rc r{1, 1, t.r - 1, s->bh - 1};
        bool hi = s->foc && !s->open;
        // Owner-draw: the program draws it, as item i of the combo box. 0x11: selected, with focus.
        if (lbOd(s->lb)) {
            fillRect(d, r, sysColor(5));
            if (i >= 0) {
                Stack q(26);
                w16(q.p, 3);
                w16(q.p + 2, w->id);
                w16(q.p + 4, i);
                w16(q.p + 6, 1);
                w16(q.p + 8, (hi ? 0x11 : 0));
                w16(q.p + 10, w->h);
                w16(q.p + 12, h);
                putRc(q.p + 14, {r.l + 2, r.t + 2, r.r - 2, r.b - 2});
                w32(q.p + 22, l->it[i].data);
                d->clip = Rgn(r);
                d->clipped = true;
                sendMsg(w->parent, WM_DRAWITEM, w->id, q.p);
                if ((d = dcOf(h))) d->clipped = false;
            }
            return;
        }
        u16 q = ctlColor(w, h, 1);
        d = dcOf(h);
        u32 tc = d->text;
        if (OP o = obj(q, OBrush)) fillBrush(d, r, o);
        Rc f{r.l + 2, r.t + 2, r.r - 2, r.b - 2};
        if (hi) fillRect(d, f, sysColor(13));
        d->clip = Rgn(f);
        d->clipped = true;
        if (i >= 0 && i < (int)l->it.size())
            textAt(d, f.l + 2, (s->bh - fontOf(d)->m.h) / 2, l->it[i].t,
                !w->enabled() ? sysColor(17)
                : hi          ? sysColor(14)
                              : tc);
        if (hi) drawFocus(d, f);
        d->clipped = false;
    }
}

static void cbDraw(Wnd *w, ComboSt *s) {
    if (!reallyVisible(w)) return;
    u16 h = getDC(w);
    cbPaint(w, s, h);
    releaseDC(h);
}

// Places the parts. The height a program gives to a drop-down box is that of the box with its list open: keep
// it as dropH and shrink the window to the box.
static void cbLayout(Wnd *w, ComboSt *s) {
    u16 h = getDC(w);
    if (s->font) selectObj(h, s->font);
    DC *d = dcOf(h);
    Font *f = d ? fontOf(d) : nullptr;
    int fh = f ? f->m.h : 16;
    releaseDC(h);
    if (!s->ih) s->ih = fh;
    s->bh = (lbOd(s->lb) && cbKind(w) == 3 ? s->ih : fh) + 8;
    int W0 = w->wr.w(), k = cbKind(w);
    if (k != 1) {
        if (w->wr.h() > s->bh + 4) s->dropH = w->wr.h() - s->bh;
        if (w->wr.h() != s->bh) setPos(w, 0, {w->wr.l, w->wr.t, w->wr.r, w->wr.t + s->bh}, 0x16);
    }
    if (s->ed) setPos(s->ed, 0, Rc{4, 4, (k == 1 ? W0 : W0 - 25) - 2, 4 + fh}.off(w->cr.l, w->cr.t), 0x14);
    if (k == 1)
        setPos(s->lb, 0, Rc{8, s->bh - 1, W0, std::max(s->bh, w->wr.h())}.off(w->cr.l, w->cr.t), 0x14);
}

// Shows the selected item in the edit control or the box.
static void cbText(Wnd *w, ComboSt *s) {
    ListSt *l = st<ListSt>(s->lb);
    if (s->ed && l->cur >= 0 && l->cur < (int)l->it.size()) {
        // While we set the text the edit has the id 0xfffe. WM_COMMAND below ignores its notifications then,
        // so the program does not take this for typing.
        auto kp = s->ed->st;
        ((EditSt *)kp.get())->mod = false;
        int id = s->ed->id;
        s->ed->id = 0xfffe;
        setText(s->ed, l->it[l->cur].t);
        s->ed->id = id;
        // EM_SETSEL: select all.
        if (focus == s->ed) sendMsg(s->ed, WM_USER + 1, 0, 0x7fff0000);
    } else if (s->ed && l->cur < 0) {
        int id = s->ed->id;
        s->ed->id = 0xfffe;
        setText(s->ed, "");
        s->ed->id = id;
    } else if (!s->ed)
        cbDraw(w, s);
}

// Opens or closes the list. keepSel = false: go back to the selection from before it was opened.
static void cbOpen(Wnd *w, ComboSt *s, bool on, bool keepSel = true) {
    if (cbKind(w) == 1 || on == s->open) return;
    u16 h = w->h;
    ListSt *l = st<ListSt>(s->lb);
    if (on) {
        s->open = true;
        s->saved = l->cur;
        // CBN_DROPDOWN. Many programs fill the list only now, so count the items after it.
        tell(w, 7);
        if (!W(h)) return;
        // hh: the height the program has asked for. fit: as many whole items as there are, but not more than
        // hh.
        int rows = std::max(1, (int)l->it.size()), hh = std::max(s->dropH ? s->dropH - 2 : 100, l->ih),
            fit = 0;
        if (s->lb->style & 0x20) {
            for (auto &e : l->it) fit += e.h;
            fit = std::min(hh, std::max(fit, 10));
        } else {
            fit = std::min(rows * l->ih, std::max(l->ih, hh / l->ih * l->ih));
        }
        int x = w->wr.l + (cbKind(w) == 2 ? 8 : 0), y = w->wr.t + s->bh - 1;
        Rc r{x, y, w->wr.r, y + fit + 2};
        // No room below: open above the box.
        if (r.b > scrH) r = r.off(0, w->wr.t - fit - 1 - y);
        // Make the selected item visible before the list is.
        if (l->cur >= 0) {
            int v = std::max(1, fit / l->ih);
            if (l->cur < l->top || l->cur >= l->top + v)
                l->top = std::max(0, std::min(l->cur, (int)l->it.size() - v));
        }
        // 8 is WS_EX_TOPMOST. 0x50: show it, but do not activate it.
        s->lb->ex |= 8;
        setPos(s->lb, 0, r, 0x50);
        lbBar(s->lb, l);
        // All clicks go to the list until it closes.
        capture = s->lb;
        l->drag = false;
        cbDraw(w, s);
        updateWindow(s->lb);
    } else {
        s->open = false;
        if (capture == s->lb) capture = nullptr;
        showWindow(s->lb, 0);
        if (!W(h)) return;
        if (!keepSel && s->saved != l->cur) {
            for (auto &e : l->it) e.sel = false;
            l->cur = s->saved;
            if (l->cur >= 0) l->it[l->cur].sel = true;
        }
        cbDraw(w, s);
        tell(w, 8);
    }
}

PROC(ComboWndProc) {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    ComboSt *s = st<ComboSt>(w);
    auto keep = w->st;
    u16 m = a[1], h = w->h;
    u32 wp = a[2], lp = a[3];
    int k = cbKind(w);
    // chosen(): the user has picked an item. h: our handle, to check that the box still exists.
    auto chosen = [&] {
        cbText(w, s);
        tell(w, 9);
        if (W(h)) tell(w, 1);
    };
    // Messages that arrive before WM_CREATE has made the list.
    if (!s->lb && m != WM_CREATE && m != WM_NCCREATE && m != WM_NCCALCSIZE && m != WM_NCDESTROY)
        return m == WM_WINDOWPOSCHANGED || m == WM_SIZE ? 0 : defWindow(w, m, wp, lp);
    switch (m) {
    // The program's scroll bar and border are meant for the list. The mark "V" remembers the scroll bar.
    case WM_NCCREATE:
        w->style &= ~(WsBorder);
        if (w->style & WsV) w->props["V"] = 1;
        w->style &= ~(WsV | WsH);
        return 1;
    case WM_CREATE: {
        // st0: the style as given. Kind 0 is treated as 1. ls: the same wishes as LBS_ styles.
        u32 st0 = w->style;
        if (k == 0) w->style |= 1, k = 1;
        u32 ls = WsBorder | 1 | (st0 & 0x100 ? 2 : 0) | (st0 & 0x30) | (st0 & 0x200 ? 0x40 : 0) |
                 (w->props.count("V") ? WsV : 0) | (st0 & 0x400 ? 0x100 : 0);
        // 1000 and 1001 are the ids of the list and the edit. The last parameter tells the list who we are.
        if (k == 1)
            s->lb = createWindow(
                "ComboLBox", "", ls | WsChild | WsVisible, 0, 0, 0, 10, 10, w, 1000, w->inst, w->h);
        else
            s->lb = createWindow(
                "ComboLBox", "", ls | WsPopup, 8, 0, 0, w->wr.w(), 100, topOf(w), 0, w->inst, w->h);
        s->lb->id = 1000;
        if (k != 3) {
            s->ed = createWindow("Edit", w->text, WsChild | WsVisible | 0x80 | 0x100 * 0, 0, 0, 0, 10, 10, w,
                1001, w->inst, 0);
            w->text.clear();
        }
        // Owner-draw: ask for the height of an item. The number 0xffff stands for the item in the box itself.
        if (st0 & 0x30) {
            Stack q(14);
            w16(q.p, 3);
            w16(q.p + 2, w->id);
            w16(q.p + 4, 0xffff);
            w16(q.p + 8, 16);
            sendMsg(w->parent, WM_MEASUREITEM, w->id, q.p);
            s->ih = std::max<int>(1, r16(q.p + 8));
            st<ListSt>(s->lb)->ih = s->ih;
        }
        cbLayout(w, s);
        return 0;
    }
    // A list of kind 1 is a child and goes with us.
    case WM_DESTROY:
        if (k != 1 && s->lb && W(s->lb->h) == s->lb) destroyWindow(s->lb);
        return 0;
    case WM_SIZE:
        if (s->lb) cbLayout(w, s);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_GETDLGCODE: return 0x81;
    case WM_SETFONT:
        s->font = wp;
        if (!(w->style & 0x30)) s->ih = 0;
        if (s->ed) sendMsg(s->ed, WM_SETFONT, wp, lp);
        sendMsg(s->lb, WM_SETFONT, wp, 0);
        cbLayout(w, s);
        if (LO(lp)) invalidate(w);
        return 0;
    case WM_GETFONT: return s->font;
    case WM_ENABLE:
        if (s->ed) {
            s->ed->style = wp ? s->ed->style & ~WsDisabled : s->ed->style | WsDisabled;
            invalidate(s->ed);
        }
        invalidate(w);
        return 0;
    case WM_SETREDRAW: sendMsg(s->lb, m, wp, lp); return 0;
    case WM_PAINT: {
        Rc r;
        u16 dc = beginPaint(w, r);
        cbPaint(w, s, dc);
        endPaint(w, dc);
        return 0;
    }
    // Quietly, see cbText().
    case WM_SETTEXT:
        if (s->ed) {
            int id = s->ed->id;
            s->ed->id = 0xfffe;
            u32 r = sendMsg(s->ed, m, wp, lp);
            s->ed->id = id;
            return r;
        }
        return -1;
    // Without an edit control the text is that of the selected item.
    case WM_GETTEXT:
    case WM_GETTEXTLENGTH:
        if (s->ed) return sendMsg(s->ed, m, wp, lp);
        {
            ListSt *l = st<ListSt>(s->lb);
            string t = l->cur >= 0 && l->cur < (int)l->it.size() ? l->it[l->cur].t : "";
            if (m == WM_GETTEXT) pstr(lp, t, wp);
            return t.size();
        }
    // The edit control gets the focus instead of us and reports it by WM_COMMAND.
    case WM_SETFOCUS:
        if (s->ed) {
            setFocus(s->ed);
            return 0;
        }
        s->foc = true;
        cbDraw(w, s);
        tell(w, 3);
        return 0;
    case WM_KILLFOCUS:
        if (!s->ed) {
            s->foc = false;
            cbOpen(w, s, false);
            if (W(h)) {
                cbDraw(w, s);
                tell(w, 4);
            }
        }
        return 0;
    // Kind 3 opens at a click anywhere, the others only at the button.
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        int x = (s16)LO(lp), y = (s16)HI(lp);
        bool on = k == 3 || cbBtn(w, s).has(x, y);
        setFocus(s->ed ? s->ed : w);
        if (W(h) != w) return 0;
        if (on) {
            if (s->open)
                cbOpen(w, s, false);
            else
                cbOpen(w, s, true);
        }
        return 0;
    }
    // Kind 3, where the box itself has the focus. Keys typed in the edit control go to that control.
    // 0x28 down arrow, 0x73 F4, 13 Enter, 27 Escape.
    case WM_KEYDOWN: {
        if (s->ext && !s->open && k != 1 && (wp == 0x28 || wp == 0x73)) {
            if (wp == 0x28) cbOpen(w, s, true);
            return 0;
        }
        if (wp == 0x73) {
            cbOpen(w, s, !s->open);
            return 0;
        }
        if (s->open && (wp == 13 || wp == 27)) {
            cbOpen(w, s, false, wp == 13);
            return 0;
        }
        ListSt *l = st<ListSt>(s->lb);
        int o = l->cur;
        u16 id = s->lb->style;
        (void)id;
        // 0x21 to 0x28: Page Up, Page Down, End, Home, arrows.
        if ((wp >= 0x21 && wp <= 0x28)) {
            l->foc = false;
            int n = l->it.size(), i = o;
            if (!n) return 0;
            switch (wp) {
            case 0x26:
            case 0x25: i--; break;
            case 0x28:
            case 0x27: i++; break;
            case 0x21: i -= 5; break;
            case 0x22: i += 5; break;
            case 0x24: i = 0; break;
            case 0x23: i = n - 1; break;
            }
            i = std::clamp(i, 0, n - 1);
            if (i != o) {
                lbSel(s->lb, l, i);
                chosen();
            }
        }
        return 0;
    }
    case WM_CHAR: {
        ListSt *l = st<ListSt>(s->lb);
        if (l->it.empty() || wp <= 32) return 0;
        int i = lbFind(s->lb, l, l->cur, string(1, (char)wp), false, 0);
        if (i >= 0 && i != l->cur) {
            lbSel(s->lb, l, i);
            chosen();
        }
        return 0;
    }
    // Alt with the up or down arrow.
    case WM_SYSKEYDOWN:
        if (wp == 0x28 || wp == 0x26) {
            cbOpen(w, s, !s->open);
            return 0;
        }
        break;
    // The notifications of our edit control, passed on as those of a combo box.
    case WM_COMMAND:
        if (s->ed && LO(lp) == s->ed->h && wp != 0xfffe) {
            int c0 = HI(lp);
            if (c0 == 0x100) {
                s->foc = true;
                tell(w, 3);
            } else if (c0 == 0x200) {
                s->foc = false;
                cbOpen(w, s, false);
                if (W(h)) tell(w, 4);
            } else if (c0 == 0x300)
                tell(w, 5);
            else if (c0 == 0x400)
                tell(w, 6);
        }
        return 0;
    // From the list, see lbTell(): 1 chosen, 2 double click, 3 clicked elsewhere.
    case WM_USER + 100:
        if (wp == 1) {
            if (k != 1) {
                cbOpen(w, s, false);
                if (W(h) != w) return 0;
                if (st<ListSt>(s->lb)->cur != s->saved || true) chosen();
            } else
                chosen();
        } else if (wp == 2)
            tell(w, 2);
        else if (wp == 3) {
            cbOpen(w, s, false, false);
            if (W(h) == w) {
                tell(w, 10);
            }
        }
        return 0;
    case WM_CUT:
    case WM_COPY:
    case WM_PASTE:
    case WM_CLEAR: return s->ed ? sendMsg(s->ed, m, wp, lp) : 0;
    // From here the messages of the combo box (CB_). Most go to the edit or the list as their own message for
    // the same.
    // GETEDITSEL
    case WM_USER: return s->ed ? sendMsg(s->ed, WM_USER) : -1;
    // LIMITTEXT
    case WM_USER + 1: return s->ed ? sendMsg(s->ed, WM_USER + 21, wp) : 0;
    // SETEDITSEL
    case WM_USER + 2: return s->ed ? sendMsg(s->ed, WM_USER + 1, 0, lp) : -1;
    // ADDSTRING, DELETESTRING, DIR, GETCOUNT, GETCURSEL, GETLBTEXT, GETLBTEXTLEN, INSERTSTRING
    case WM_USER + 3: return sendMsg(s->lb, WM_USER + 1, 0, lp);
    case WM_USER + 4: return sendMsg(s->lb, WM_USER + 3, wp, lp);
    case WM_USER + 5: return sendMsg(s->lb, WM_USER + 14, wp, lp);
    case WM_USER + 6: return sendMsg(s->lb, WM_USER + 12);
    case WM_USER + 7: return sendMsg(s->lb, WM_USER + 9);
    case WM_USER + 8: return sendMsg(s->lb, WM_USER + 10, wp, lp);
    case WM_USER + 9: return sendMsg(s->lb, WM_USER + 11, wp);
    case WM_USER + 10: return sendMsg(s->lb, WM_USER + 2, wp, lp);
    // RESETCONTENT
    case WM_USER + 11:
        sendMsg(s->lb, WM_USER + 5);
        if (s->ed) {
            int id = s->ed->id;
            s->ed->id = 0xfffe;
            setText(s->ed, "");
            s->ed->id = id;
        } else
            cbDraw(w, s);
        return 1;
    // FINDSTRING, FINDSTRINGEXACT
    case WM_USER + 12: return sendMsg(s->lb, WM_USER + 16, wp, lp);
    case WM_USER + 24: return sendMsg(s->lb, WM_USER + 35, wp, lp);
    // SELECTSTRING and SETCURSEL also change the text of the box. The program gets no notification.
    case WM_USER + 13: {
        u32 r = sendMsg(s->lb, WM_USER + 13, wp, lp);
        if ((s16)LO(r) >= 0) cbText(w, s);
        return r;
    }
    case WM_USER + 14: {
        u32 r = sendMsg(s->lb, WM_USER + 7, wp, lp);
        cbText(w, s);
        return r;
    }
    // SHOWDROPDOWN
    case WM_USER + 15:
        if (!wp && (s->open || k == 1)) {
            tell(w, 10);
            if (W(h) != w) return 1;
        }
        cbOpen(w, s, wp);
        return 1;
    // GETITEMDATA, SETITEMDATA
    case WM_USER + 16: return sendMsg(s->lb, WM_USER + 26, wp);
    case WM_USER + 17: return sendMsg(s->lb, WM_USER + 27, wp, lp);
    // GETDROPPEDCONTROLRECT: the box together with its open list, on the screen.
    case WM_USER + 18:
        putRc(lp, k == 1 ? w->wr : Rc{w->wr.l, w->wr.t, w->wr.r, w->wr.t + s->bh + s->dropH});
        return 1;
    // SETITEMHEIGHT and GETITEMHEIGHT. Item -1 is the box itself.
    case WM_USER + 19:
        if (wp == 0xffff) {
            s->ih = LO(lp);
            cbLayout(w, s);
        } else
            sendMsg(s->lb, WM_USER + 33, wp, lp);
        return 0;
    case WM_USER + 20: return wp == 0xffff ? s->bh - 8 : sendMsg(s->lb, WM_USER + 34, wp);
    // SETEXTENDEDUI, GETEXTENDEDUI
    case WM_USER + 21:
        if (k == 1) return -1;
        s->ext = wp;
        return 0;
    case WM_USER + 22: return s->ext;
    // GETDROPPEDSTATE
    case WM_USER + 23: return s->open || k == 1;
    }
    return defWindow(w, m, wp, lp);
}

// Fills list box a[2] with the files and folders that match a[1], writes the folder into the static text a[3]
// and makes it the current folder. a[4]: which files, see lbDir(). On return a[1] holds only the pattern,
// such as "*.*".
API(USER, DlgDirList, "wpwww") {
    Wnd *d = W(a[0]);
    if (!d) return 0;
    string sp = gstr(a[1]);
    string f = dosFull(sp.empty() ? "*.*" : sp);
    string h;
    size_t k = f.rfind('\\');
    string pat = f.substr(k + 1);
    // The path of a folder alone means everything in it.
    if (pat.find_first_of("*?") == string::npos) {
        struct stat q;
        if (hostPath(f, h) && !stat(h.c_str(), &q) && S_ISDIR(q.st_mode)) {
            f += f.back() == '\\' ? "*.*" : "\\*.*";
            k = f.rfind('\\');
            pat = "*.*";
        }
    }
    // "C:" needs its backslash to mean the root folder.
    string dir = f.substr(0, k);
    if (!hostPath(dir + (dir.size() < 3 ? "\\" : ""), h)) return 0;
    extern bool dosChdir(const string &);
    dosChdir(dir.size() < 3 ? dir + "\\" : dir);
    for (Wnd *c0 : d->kids) {
        if (a[2] && c0->id == a[2]) {
            // LB_RESETCONTENT, then LB_DIR.
            sendMsg(c0, WM_USER + 5);
            Stack q(pat.size() + 1);
            pstr(q.p, pat);
            // Drives alone: no files, although the message itself would add them. Civilization II finds its CD
            // this way and has room for 26 names.
            sendMsg(c0, WM_USER + 14, a[4] == 0x4000 ? 0xc000 : a[4], q.p);
        }
        if (a[3] && c0->id == a[3]) {
            string t = dir.size() < 3 ? dir + "\\" : dir;
            for (char &x : t) x = tolower(x);
            setText(c0, t);
        }
    }
    if (HI(a[1])) pstr(a[1], pat);
    return 1;
}

// Reads the selection of such a list box: "[-c-]" becomes "c:" and "[windows]" becomes "windows\" with the
// answer 1. A file gives 0, and a name without extension gets a point at the end.
API(USER, DlgDirSelect, "wpw") {
    Wnd *d = W(a[0]);
    if (!d) return 0;
    for (Wnd *k : d->kids)
        if (k->id == a[2]) {
            ListSt *l = st<ListSt>(k);
            if (l->cur < 0) return 0;
            string t = l->it[l->cur].t;
            if (t[0] == '[') {
                if (t[1] == '-')
                    t = string(1, t[2]) + ":";
                else
                    t = t.substr(1, t.size() - 2) + "\\";
                pstr(a[1], t);
                return 1;
            }
            if (t.find('.') == string::npos) t += ".";
            pstr(a[1], t);
            return 0;
        }
    return 0;
}

// ---- MDI
//
// The multiple document interface: a frame window (the program's main window), in it the client window of
// class MDICLIENT, and in that the document windows, called children or `k` here. `c0` is the client window
// everywhere. The frame and the children belong to the program, which passes their messages on to
// DefFrameProc and DefMDIChildProc.
//
// While a child is maximized its caption is gone: the frame's title becomes "Program - [Document]", and the
// menu bar gets the child's system menu at the left and a restore button at the right (mdiBar).

// winMenu   the "Window" menu of the program, which gets the list of the children
// first     id of the first child; the others get the next free numbers, which are also the ids of the menu
//           items
// count     how many children were ever made, for their positions
// act       the active child
// maxi      the child shown in the frame's title, so the maximized one
// listed    how many items at the end of winMenu are ours
// title     the frame's title without the child
struct MdiSt : State {
    u16 winMenu = 0;
    int first = 0, count = 0;
    Wnd *act = nullptr;
    Wnd *maxi = nullptr;
    int listed = 0;
    string title;
};

static Wnd *mdiFrame(Wnd *c0) {
    return topOf(c0);
}

static MdiSt *mdi(Wnd *c0) {
    return st<MdiSt>(c0);
}

// Makes the list of children at the end of the "Window" menu again: a line, up to nine windows "&1 Name" with
// a check mark at the active one, and "More Windows..." if there are more.
static void mdiMenu(Wnd *c0, MdiSt *s) {
    Menu *m = M(s->winMenu);
    if (!m) return;
    while (s->listed && !m->it.empty()) {
        m->it.pop_back();
        s->listed--;
    }
    s->listed = 0;
    vector<Wnd *> v = c0->kids;
    v.erase(
        std::remove_if(v.begin(), v.end(), [](Wnd *k) { return k->dead || k->owner || !k->vis(); }), v.end());
    std::sort(v.begin(), v.end(), [](Wnd *x, Wnd *y) { return x->id < y->id; });
    if (v.empty()) return;
    Item sp;
    // MF_SEPARATOR, and below 8 is MF_CHECKED.
    sp.flags = 0x800;
    m->it.push_back(sp);
    s->listed++;
    int n = 0;
    for (Wnd *k : v) {
        if (n == 9) {
            Item i;
            i.id = s->first + 9;
            i.text = "&More Windows...";
            m->it.push_back(i);
            s->listed++;
            break;
        }
        Item i;
        i.id = k->id;
        i.text = "&" + std::to_string(++n) + " " + k->text;
        if (k == s->act) i.flags |= 8;
        m->it.push_back(i);
        s->listed++;
    }
}

// Brings the frame's menu bar and title in line with the active child: maximized or not.
static void mdiBar(Wnd *c0, MdiSt *s) {
    Wnd *f = mdiFrame(c0);
    Menu *m = M(f->menu);
    Wnd *mx = s->act && (s->act->style & WsMax) ? s->act : nullptr;
    if (m) {
        // Remove our two items, then add them again if needed. They are bitmap items (4) with the invented
        // bitmap numbers 0xfff0, system menu, and 0xfff1, restore button, which menu.cpp draws. 0xf120 is
        // SC_RESTORE.
        for (size_t i = m->it.size(); i--;)
            if ((m->it[i].flags & 4) && m->it[i].bmp >= 0xfff0) m->it.erase(m->it.begin() + i);
        if (mx) {
            Item a, b;
            a.flags = 4 | 0x10;
            a.bmp = 0xfff0;
            a.sub = sysMenuOf(mx);
            b.flags = 4;
            b.bmp = 0xfff1;
            b.id = 0xf120;
            m->it.insert(m->it.begin(), a);
            m->it.push_back(b);
        }
    }
    // Note the plain title only while no child is part of it.
    if (s->title.empty() || (!mx && !s->maxi)) s->title = f->text;
    if (mx) {
        if (!s->maxi) s->title = f->text;
        f->text = s->title + " - [" + mx->text + "]";
    } else
        f->text = s->title;
    s->maxi = mx;
    // The bar may need another number of rows now.
    if (m) {
        Rc c1 = clientOf(f, f->wr);
        if (!(c1 == f->cr)) frameChanged(f);
    }
    ncPaint(f);
}

// Scroll bars of the client window: they appear when a child sticks out. Only if the program created the
// client window with scroll bars (the mark "SB"). `busy`: frameChanged below leads back here.
static void mdiScroll(Wnd *c0) {
    static bool busy;
    if (busy || c0->dead || c0->iconic() || !c0->props.count("SB")) return;
    busy = true;
    // b: the rectangle around all visible children, in client coordinates.
    Rc b{0, 0, 0, 0};
    bool any = false, mx = false;
    for (Wnd *k : c0->kids)
        if (k->vis() && !k->dead) {
            if (k->style & WsMax) mx = true;
            Rc r = k->wr.off(-c0->cr.l, -c0->cr.t);
            if (!any)
                b = r;
            else
                b = {std::min(b.l, r.l), std::min(b.t, r.t), std::max(b.r, r.r), std::max(b.b, r.b)};
            any = true;
        }
    // W0, H0: the client area without scroll bars. One bar takes 16 pixels, which can make the other one
    // necessary.
    Rc full = clientOf(c0, c0->wr);
    int W0 = full.w() + (c0->style & WsV ? 16 : 0), H0 = full.h() + (c0->style & WsH ? 16 : 0);
    bool h = any && !mx && (b.l < 0 || b.r > W0), v = any && !mx && (b.t < 0 || b.b > H0 - (h ? 16 : 0));
    if (v && !h) h = b.r > W0 - 16;
    u32 st0 = c0->style, n = (st0 & ~(WsV | WsH)) | (h ? WsH : 0) | (v ? WsV : 0);
    // The position is how far the children stick out at the left or top.
    auto set = [&](Scr &s, int lo, int hi, int size) {
        s.min = 0;
        s.pos = std::max(0, -lo);
        s.max = std::max(s.pos, std::max(hi, size) - std::min(lo, 0) - size);
    };
    set(c0->sb[0], b.l, b.r, W0 - (v ? 16 : 0));
    set(c0->sb[1], b.t, b.b, H0 - (h ? 16 : 0));
    if (n != st0) {
        c0->style = n;
        frameChanged(c0);
    } else if (n & (WsV | WsH)) {
        if (h) paintBar(c0, 0, 0);
        if (v) paintBar(c0, 1, 0);
    }
    busy = false;
}

// Handles a scroll message of the client window by moving all children. 24 pixels are a "line".
static void mdiShift(Wnd *c0, bool v, int code, int pos) {
    Scr &s = c0->sb[v];
    int page = v ? c0->cr.h() : c0->cr.w(), p = s.pos;
    switch (code) {
    case 0: p -= 24; break;
    case 1: p += 24; break;
    case 2: p -= page; break;
    case 3: p += page; break;
    case 4: p = pos; break;
    default: return;
    }
    p = std::clamp(p, s.min, s.max);
    int d = s.pos - p;
    if (!d) return;
    for (Wnd *k : vector<Wnd *>(c0->kids)) setPos(k, 0, k->wr.off(v ? 0 : d, v ? d : 0), 0x15);
    mdiScroll(c0);
}

// Makes child k the active one, or none (k = nullptr).
static void mdiActivate(Wnd *c0, MdiSt *s, Wnd *k) {
    if (k == s->act) return;
    Wnd *o = s->act;
    bool mx = o && !o->dead && (o->style & WsMax);
    if (k && !k->enabled()) return;
    s->act = k;
    Wnd *f = mdiFrame(c0);
    // Tell the old child first. WM_MDIACTIVATE: wParam 0 for leaving and 1 for becoming active, lParam the
    // new child in the low and the old one in the high word.
    if (o && !o->dead) {
        sendMsg(o, WM_NCACTIVATE, 0);
        sendMsg(o, WM_MDIACTIVATE, 0, (u32)o->h << 16 | (k ? k->h : 0));
        // If the old child was maximized, the new one is maximized in its place. 9 is SW_RESTORE, 3
        // SW_SHOWMAXIMIZED.
        if (mx && k && (k->style & WsMaxBox || true)) {
            showWindow(o, 9);
            setPos(o, 0, o->wr, 0x17);
        }
    }
    if (k && !k->dead) {
        // 0x13: only the order changes, k comes to the front.
        setPos(k, 0, k->wr, 0x13);
        if (mx && !k->iconic()) showWindow(k, 3);
        if (f == active || true) sendMsg(k, WM_NCACTIVATE, f == active);
        sendMsg(k, WM_MDIACTIVATE, 1, (u32)(o && !o->dead ? o->h : 0) << 16 | k->h);
        if (f == active && s->act == k && W(k->h)) {
            if (k->iconic())
                setFocus(c0);
            else if (!focus || !isDesc(focus, k))
                setFocus(k);
        }
    }
    mdiMenu(c0, s);
    mdiBar(c0, s);
}

// Arranges the children that are not icons. how: 0 tile in columns, 1 tile in rows, 2 cascade.
static void mdiTile(Wnd *c0, int how) {
    vector<Wnd *> v;
    for (Wnd *k : c0->kids) {
        if (k->owner || !k->vis() || k->iconic()) continue;
        if (k->style & WsMax) showWindow(k, 9);
        v.push_back(k);
    }
    int n = v.size();
    if (!n) return;
    // Leave room at the bottom if there are icons.
    int ic = 0;
    for (Wnd *k : c0->kids)
        if (k->vis() && k->iconic()) ic = 66;
    int W0 = c0->cr.w(), H0 = std::max(50, c0->cr.h() - ic);
    // Cascade from back to front, 24 pixels further each time and back at the corner after six.
    if (how == 2) {
        std::reverse(v.begin(), v.end());
        int step = 24, i = 0;
        for (Wnd *k : v) {
            int o = (i++ % 6) * step;
            setPos(k, 0, Rc{o, o, o + W0 * 3 / 4, o + H0 * 3 / 4}.off(c0->cr.l, c0->cr.t), 0x14);
        }
        return;
    }
    // cols: the largest number whose square is not more than n. If the windows do not divide evenly the last
    // columns or rows get one more.
    int cols = 1;
    while (cols * cols <= n) cols++;
    cols--;
    if (how == 1) {
        int rows = cols, i = 0;
        for (int r = 0; r < rows; r++) {
            int cc = n / rows + (r >= rows - n % rows ? 1 : 0);
            for (int k = 0; k < cc && i < n; k++, i++)
                setPos(v[i], 0,
                    Rc{k * W0 / cc, r * H0 / rows, (k + 1) * W0 / cc, (r + 1) * H0 / rows}.off(
                        c0->cr.l, c0->cr.t),
                    0x14);
        }
        return;
    }
    int i = 0;
    for (int q = 0; q < cols; q++) {
        int rr = n / cols + (q >= cols - n % cols ? 1 : 0);
        for (int k = 0; k < rr && i < n; k++, i++)
            setPos(v[i], 0,
                Rc{q * W0 / cols, k * H0 / rr, (q + 1) * W0 / cols, (k + 1) * H0 / rr}.off(
                    c0->cr.l, c0->cr.t),
                0x14);
    }
}

PROC(MDIClientWndProc) {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    MdiSt *s = mdi(w);
    auto keep = w->st;
    u32 wp = a[2], lp = a[3];
    switch (a[1]) {
    // CLIENTCREATESTRUCT: the "Window" menu and the id of the first child.
    case WM_CREATE: {
        FP p = r32(lp);
        if (HI(p)) {
            s->winMenu = r16(p);
            s->first = r16(p + 2);
        }
        w->style |= WsClipKids;
        // See mdiScroll(): the bars are not there until they are needed.
        if (w->style & (WsV | WsH)) {
            w->props["SB"] = 1;
            w->style &= ~(WsV | WsH);
            frameChanged(w);
        }
        return 0;
    }
    case WM_HSCROLL:
    case WM_VSCROLL: mdiShift(w, a[1] == WM_VSCROLL, wp, (s16)LO(lp)); return 0;
    // MDICREATESTRUCT: class 0, title 4, instance 8, x 10, y 12, width 14, height 16, style 18, parameter 22.
    case WM_MDICREATE: {
        FP p = lp;
        string cls = HI(r32(p)) ? gstr(r32(p)) : atomName(0, LO(r32(p))),
               t = HI(r32(p + 4)) ? gstr(r32(p + 4)) : "";
        int x = (s16)r16(p + 10), y = (s16)r16(p + 12), cx = (s16)r16(p + 14), cy = (s16)r16(p + 16);
        u32 st0 = r32(p + 18);
        // -32768 is CW_USEDEFAULT: cascaded, three quarters of the client window.
        int o = s->count % 6 * 24;
        if (x == -32768) {
            x = y = o;
        }
        if (cx == -32768 || !cx) cx = std::max(100, w->cr.w() * 3 / 4);
        if (cy == -32768 || !cy) cy = std::max(60, w->cr.h() * 3 / 4);
        // The lowest free id.
        int id = s->first;
        for (bool again = true; again;) {
            again = false;
            for (Wnd *k : w->kids)
                if (k->id == id) {
                    id++;
                    again = true;
                }
        }
        s->count++;
        // Create it in its normal size, and minimize or maximize it when it exists. A child that is created
        // while the active one is maximized is maximized as well.
        u32 big = st0 & (WsMin | WsMax);
        bool mx = s->act && (s->act->style & WsMax);
        Wnd *k = createWindow(cls, t,
            (st0 & ~(WsMin | WsMax | WsPopup)) | WsChild | WsCaption | WsSys | WsThick | WsMinBox | WsMaxBox |
                WsClipSib | WsVisible * 0,
            0, x, y, cx, cy, w, id, r16(p + 8), p);
        if (!k) return 0;
        u16 h = k->h;
        if (big & WsMin)
            showWindow(k, 7);
        else {
            if (!k->vis()) showWindow(k, 5);
            if (W(h)) {
                mdiActivate(w, s, k);
                if (W(h) && ((big & WsMax) || mx) && !(k->style & WsMax)) showWindow(k, 3);
            }
        }
        if (W(h)) {
            mdiMenu(w, s);
            mdiBar(w, s);
        }
        return W(h) ? h : 0;
    }
    case WM_MDIDESTROY: {
        Wnd *k = W(wp);
        if (!k) return 0;
        // Activate the next one first, maximized if this one was.
        if (s->act == k) {
            Wnd *n = nullptr;
            for (Wnd *q : w->kids)
                if (q != k && q->vis() && q->enabled()) {
                    n = q;
                    break;
                }
            bool mx = k->style & WsMax;
            if (n) {
                mdiActivate(w, s, n);
                if (mx && W(n->h) && !n->iconic()) showWindow(n, 3);
            } else {
                s->act = nullptr;
                sendMsg(k, WM_MDIACTIVATE, 0, (u32)k->h << 16);
            }
        }
        destroyWindow(k);
        mdiScroll(w);
        mdiMenu(w, s);
        mdiBar(w, s);
        if (!s->act && mdiFrame(w) == active) setFocus(w);
        return 0;
    }
    case WM_MDIACTIVATE:
        if (Wnd *k = W(wp)) mdiActivate(w, s, k);
        return 0;
    // The handle, and 1 in the high word if it is maximized.
    case WM_MDIGETACTIVE: return s->act ? s->act->h | (u32)(s->act->style & WsMax ? 1 : 0) << 16 : 0;
    case WM_MDIMAXIMIZE:
        if (Wnd *k = W(wp)) showWindow(k, 3);
        return 0;
    case WM_MDIRESTORE:
        if (Wnd *k = W(wp)) showWindow(k, 9);
        return 0;
    // The next child is the one at the back, the previous one (lParam 1) the first behind the active one.
    case WM_MDINEXT: {
        if (w->kids.size() < 2) return 0;
        Wnd *n = nullptr;
        if (LO(lp) & 1) {
            for (Wnd *k : w->kids)
                if (k != s->act && k->vis()) {
                    n = k;
                    break;
                }
        } else
            for (size_t i = w->kids.size(); i--;)
                if (w->kids[i] != s->act && w->kids[i]->vis()) {
                    n = w->kids[i];
                    break;
                }
        if (n) mdiActivate(w, s, n);
        return 0;
    }
    case WM_MDITILE: mdiTile(w, wp & 1); return 0;
    case WM_MDICASCADE: mdiTile(w, 2); return 0;
    case WM_MDIICONARRANGE: {
        static Args b;
        b.v[0] = w->h;
        b.n = 1;
        callProc(thunkOf("USER", "ArrangeIconicWindows"), {w->h}, cur->inst);
        return 0;
    }
    // Changes the frame's menu (low word) and the "Window" menu (high word); wParam 1 only refreshes. Our own
    // items are taken out of the old menus first. Returns the old menu of the frame.
    case WM_MDISETMENU: {
        Wnd *f = mdiFrame(w);
        u16 o = f->menu;
        Menu *om = M(o);
        if (om)
            for (size_t i = om->it.size(); i--;)
                if ((om->it[i].flags & 4) && om->it[i].bmp >= 0xfff0) om->it.erase(om->it.begin() + i);
        if (Menu *wm = M(s->winMenu))
            while (s->listed && !wm->it.empty()) {
                wm->it.pop_back();
                s->listed--;
            }
        s->listed = 0;
        if (!wp) {
            if (LO(lp)) f->menu = LO(lp);
            if (HI(lp)) s->winMenu = HI(lp);
        }
        mdiMenu(w, s);
        mdiBar(w, s);
        return o;
    }
    case WM_SETFOCUS:
        if (s->act && !s->act->dead && !s->act->iconic()) setFocus(s->act);
        return 0;
    // Keep a maximized child filling the client area: frame (4) and caption (19) lie outside it.
    case WM_SIZE:
        if (s->act && (s->act->style & WsMax)) {
            int f = 4;
            setPos(s->act, 0, {w->cr.l - f, w->cr.t - f - 19, w->cr.r + f, w->cr.b + f}, 0x14);
        }
        mdiScroll(w);
        return 0;
    case WM_PARENTNOTIFY: return 0;
    }
    return defWindow(w, a[1], a[2], a[3]);
}

// Default handling for the frame window. a[1] is the client window.
API(USER, DefFrameProc, "wwwwl") {
    Wnd *w = W(a[0]), *k = W(a[1]);
    if (!w) return 0;
    u32 wp = a[3], lp = a[4];
    if (k) {
        MdiSt *s = mdi(k);
        switch (a[2]) {
        case WM_COMMAND:
            // The list in the "Window" menu: the id of the item is the id of the child.
            if ((int)wp >= s->first && s->first && (int)wp < s->first + 9 + 200) {
                for (Wnd *q : k->kids)
                    if (q->id == wp) {
                        if (q->iconic() && 0) showWindow(q, 9);
                        mdiActivate(k, s, q);
                        return 0;
                    }
            }
            // System commands from the menu bar of the frame are for the maximized child whose items they
            // are.
            if (wp == 0xf120 || wp == 0xf060 || wp == 0xf040 || (wp >= 0xf000 && wp < 0xf200))
                if (s->act && (s->act->style & WsMax)) {
                    sendMsg(s->act, WM_SYSCOMMAND, wp, lp);
                    return 0;
                }
            break;
        case WM_NCACTIVATE:
            if (s->act && !s->act->dead) sendMsg(s->act, WM_NCACTIVATE, wp);
            break;
        // The keyboard goes to the client window, which passes it on to the active child.
        case WM_SETFOCUS: setFocus(k); return 0;
        // The program sets the title without the child's name.
        case WM_SETTEXT: {
            s->title = gstr(lp);
            w->text = s->title;
            if (s->maxi) w->text += " - [" + s->maxi->text + "]";
            ncPaint(w);
            return 1;
        }
        // 1: minimized. Otherwise the client window fills the frame.
        case WM_SIZE:
            if (wp != 1) setPos(k, 0, w->cr, 0x14);
            return 0;
        case WM_MENUCHAR: break;
        }
    }
    return defWindow(w, a[2], wp, lp);
}

// Default handling for the document windows.
API(USER, DefMDIChildProc, "wwwl") {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    Wnd *c0 = w->parent;
    u32 wp = a[2], lp = a[3];
    if (c0 && c0 != desk && c0->cls->name == "MDICLIENT") {
        MdiSt *s = mdi(c0);
        switch (a[1]) {
        case WM_CLOSE: sendMsg(c0, WM_MDIDESTROY, w->h); return 0;
        case WM_MOUSEACTIVATE: {
            u32 r = defWindow(w, a[1], wp, lp);
            if (s->act != w) mdiActivate(c0, s, w);
            return r;
        }
        case WM_SETFOCUS:
            if (s->act != w && !w->iconic()) mdiActivate(c0, s, w);
            return 0;
        case WM_CHILDACTIVATE: mdiActivate(c0, s, w); return 0;
        case WM_SETTEXT: {
            u32 r = defWindow(w, a[1], wp, lp);
            mdiMenu(c0, s);
            if (w == s->maxi) mdiBar(c0, s);
            return r;
        }
        // 2: maximized. Update the frame if this child has just been maximized or is no longer.
        case WM_SIZE:
            if (s->act == w && !w->dead) {
                bool mx = wp == 2;
                if (mx != (s->maxi == w)) mdiBar(c0, s);
            }
            mdiScroll(c0);
            return 0;
        case WM_MOVE: mdiScroll(c0); return 0;
        // 0xf040 next window, 0xf050 previous window. 0xf010 move: not while maximized. 0xf020 minimize: the
        // next child that is not an icon becomes active.
        case WM_SYSCOMMAND:
            if ((wp & 0xfff0) == 0xf040 || (wp & 0xfff0) == 0xf050) {
                sendMsg(c0, WM_MDINEXT, w->h, (wp & 0xfff0) == 0xf050);
                return 0;
            }
            if ((wp & 0xfff0) == 0xf010 && (w->style & WsMax)) return 0;
            if ((wp & 0xfff0) == 0xf020) {
                Wnd *n = nullptr;
                showWindow(w, 7);
                if (s->act == w)
                    for (Wnd *q : c0->kids)
                        if (q != w && q->vis() && !q->iconic()) {
                            n = q;
                            break;
                        }
                if (n)
                    mdiActivate(c0, s, n);
                else
                    mdiBar(c0, s);
                return 0;
            }
            break;
        // MINMAXINFO: size and position when maximized, and the largest size by dragging (offset 16). The
        // frame and the caption lie outside the client window, so only the client area of the child is
        // visible.
        case WM_GETMINMAXINFO: {
            int f = 4;
            w16(lp + 4, c0->cr.w() + 2 * f);
            w16(lp + 6, c0->cr.h() + 2 * f + 19);
            w16(lp + 8, -f);
            w16(lp + 10, -f - 19);
            w16(lp + 16, c0->cr.w() + 2 * f);
            w16(lp + 18, std::max(c0->cr.h() + 2 * f + 19, 200));
            return 0;
        }
        case WM_MENUCHAR: return 0;
        }
    }
    return defWindow(w, a[1], a[2], a[3]);
}

// The keys of MDI programs, called for each message from the message loop: Ctrl+F4 closes the active child,
// Ctrl+F6 or Ctrl+Tab goes to the next one, with Shift to the previous. Returns 1 if the message was one of
// these.
API(USER, TranslateMDISysAccel, "wp") {
    Wnd *k = W(a[0]);
    if (!k) return 0;
    MdiSt *s = mdi(k);
    FP p = a[1];
    if (r16(p + 2) != WM_KEYDOWN || !(keys[0x11] & 0x80) || !s->act) return 0;
    int vk = r16(p + 4), cmd = vk == 0x73              ? 0xf060
                               : vk == 0x75 || vk == 9 ? (keys[0x10] & 0x80 ? 0xf050 : 0xf040)
                                                       : 0;
    if (!cmd) return 0;
    sendMsg(s->act, WM_SYSCOMMAND, cmd);
    return 1;
}

API(USER, TileChildWindows, "ww") {
    Wnd *w = W(a[0]);
    if (w) mdiTile(w, a[1] & 1);
    return 0;
}

API(USER, CascadeChildWindows, "ww") {
    Wnd *w = W(a[0]);
    if (w) mdiTile(w, 2);
    return 0;
}

API(USER, CalcChildScroll, "ww") {
    if (Wnd *w = W(a[0])) mdiScroll(w);
    return 0;
}

API(USER, ScrollChildren, "wwwl") {
    return 0;
}

// DlgDirList for a combo box. It fills the list, and leaves the current folder and the pattern as they are.
static u32 dirCombo(Args &a) {
    Wnd *d = W(a[0]);
    if (!d) return 0;
    string sp = gstr(a[1]), f = dosFull(sp.empty() ? "*.*" : sp), h;
    size_t k = f.rfind('\\');
    string pat = f.substr(k + 1), dir = f.substr(0, k);
    for (Wnd *q : d->kids) {
        if (a[2] && q->id == a[2]) {
            sendMsg(q, WM_USER + 11);
            Stack s(f.size() + 1);
            pstr(s.p, f);
            sendMsg(q, WM_USER + 5, a[4], s.p);
        }
        if (a[3] && q->id == a[3]) {
            string t = dir.size() < 3 ? dir + "\\" : dir;
            for (char &x : t) x = tolower(x);
            setText(q, t);
        }
    }
    return 1;
}

API(USER, DlgDirListComboBox, "wpwww") {
    return dirCombo(a);
}

// DlgDirSelect for a combo box. A name without extension stays as it is.
API(USER, DlgDirSelectComboBox, "wpw") {
    Wnd *d = W(a[0]);
    if (!d) return 0;
    for (Wnd *k : d->kids)
        if (k->id == a[2]) {
            ComboSt *s = st<ComboSt>(k);
            if (!s->lb) return 0;
            ListSt *l = st<ListSt>(s->lb);
            if (l->cur < 0) return 0;
            string t = l->it[l->cur].t;
            if (t[0] == '[') {
                if (t[1] == '-')
                    t = string(1, t[2]) + ":";
                else
                    t = t.substr(1, t.size() - 2) + "\\";
                pstr(a[1], t);
                return 1;
            }
            pstr(a[1], t);
            return 0;
        }
    return 0;
}

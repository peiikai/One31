// user.cpp: the window manager of our core. Windows, messages, painting, input, icons, clipboard.
//
// Controls, menus and dialogs are in controls.cpp and menu.cpp, shared declarations in user.h, the Mac's side
// in mac.mm. The file has two halves:
//
//   1. The window manager itself, as C++ functions (setPos, sendMsg, getMsg, ...).
//   2. "==== the functions": what programs call. API(USER, Name, "wwl") defines one of them; the letters are
//      the types of the arguments (w word, l long, p pointer), a[0], a[1], ... their values and a.s(i) the
//      value with its sign.
//
// How the parts work together:
//   - The Mac posts raw events. pumpInput gives them to the queue of a program (TaskUser::hw), and hwMsg
//     turns them into messages when that program asks for one.
//   - Programs take turns, as in Windows 3.1: another one runs only while this one waits or yields
//     (switchTasks).
//   - A window on the desktop owns a picture (Wnd::surf), and children draw into the picture of the window
//     they are in. present() hands the pictures to the Mac. So a window that is uncovered needs no WM_PAINT.
//   - The regions of a DC are worked out again when `layout` has changed.
//
// Before changing anything: each message may run the program's code, which may destroy the window. After a
// sendMsg use the Wnd only if W(handle) still finds it. The order of the messages matters to programs.
//
// Colors are 00BBGGRR where Windows passes them and 00RRGGBB in a picture.

#include "user.h"
#include <cmath>
#include <functional>
Task *idleTaskOf();
void appError(const string &title, const string &text);

// ---- State
Wnd *desk, *active, *focus, *capture;
u32 layout = 1;
int mouseX, mouseY, scrW = 1024, scrH = 768;
u8 keys[256];

// The keys as they are now, for GetAsyncKeyState. `keys` follows more slowly, with the messages a program
// takes.
static u8 async[256];
static std::map<u16, Wnd *> wnds;
static vector<Cls *> classes;

// Handles grow in steps of 4; 100h is the desktop.
u16 hwndNext = 0x400;

// A message sent to a window of another program. It lies on the sender's stack until `done`; r is the answer.
struct Sent {
    u16 h, msg, wp;
    u32 lp, r = 0;
    bool done = false, taken = false;
    Task *from;
};

// ms: the interval. next: when it is due, in msNow() time. sys: made by SetSystemTimer.
struct Timer {
    u16 h, id;
    int ms;
    FP proc;
    Task *t;
    u32 next;
    bool sys;
};

// type is the WH_ number, t the program it belongs to (nullptr: all), h our handle for the newer functions.
struct Hook {
    int type;
    FP proc;
    Task *t;
    u16 h;
};

// The queues of one program: posted messages, raw input, messages sent by others. `doing` are the sent
// messages it is working on right now. quit and code come from PostQuitMessage. last: for GetMessagePos and
// GetMessageTime.
struct TaskUser {
    std::deque<Msg> posted, hw;
    std::deque<Sent *> sent;
    vector<Sent *> doing;
    bool quit = false;
    int code = 0;
    Msg last{};
    u32 extra = 0;
};

static vector<Timer> timers;
static vector<Hook> hooks;
static vector<u16> clipChain;
static Wnd *sysModal;
static u16 curCursor;
static int cursorShow = 0;

// ---- Windows and their handles
Wnd *W(u16 h) {
    auto it = wnds.find(h);
    return it == wnds.end() ? nullptr : it->second;
}

static u16 userSeg;

void Owner::init() {
    userSeg = galloc(0x40, 0x10000, 0xffff);
}

void Owner::at(u16 hwnd) {
    h = hwnd;
    w16(mk(userSeg, h + 6), 0);
}

Owner::operator Wnd *() const {
    return h ? W(r16(mk(userSeg, h + 6))) : nullptr;
}

Owner &Owner::operator=(Wnd *w) {
    if (h) w16(mk(userSeg, h + 6), w ? w->h : 0);
    return *this;
}

Wnd *topOf(Wnd *w) {
    while (w->parent && w->parent != desk) w = w->parent;
    return w;
}

// The window and all its parents are shown and no parent is an icon.
bool reallyVisible(Wnd *w) {
    for (; w && w != desk; w = w->parent) {
        if (!w->vis()) return false;
        if (w->parent && w->parent != desk && w->parent->iconic()) return false;
    }
    return true;
}

bool isDesc(Wnd *w, Wnd *p) {
    for (; w; w = w->parent)
        if (w == p) return true;
    return false;
}

// Room on the program's stack, for structures passed to it. The stack pointer stays even.
Stack::Stack(int n) {
    old = c.w(SP);
    c.w(SP) = (old - n) & ~1;
    p = mk(c.s[SS].sel, c.w(SP));
    memset(gp(p, n), 0, n);
}

Stack::~Stack() {
    c.w(SP) = old;
}

// ---- Colors, sizes, pictures of the system
//
// The 21 colors of GetSysColor (COLOR_SCROLLBAR is 0) as 00BBGGRR. userInit reads the user's own from
// WIN.INI.
static u32 cols[21] = {0xc0c0c0, 0xc0c0c0, 0x800000, 0xffffff, 0xffffff, 0xffffff, 0, 0, 0, 0xffffff,
    0xc0c0c0, 0xc0c0c0, 0xffffff, 0x800000, 0xffffff, 0xc0c0c0, 0x808080, 0x808080, 0, 0, 0xffffff};

// Their brushes, made when first needed. They count as stock objects, so no program can delete them.
static u16 colBr[21];

u32 sysColor(int i) {
    return i >= 0 && i < 21 ? cols[i] : 0;
}

u16 sysBrush(int i) {
    if (i < 0 || i > 20) return stockObj(0);
    if (!colBr[i]) {
        colBr[i] = makeBrush(cols[i]);
        obj(colBr[i])->stock = true;
    }
    return colBr[i];
}

// GetSystemMetrics. Some of the numbers: 0, 1 screen; 2, 3 scroll bars; 4 caption with its line; 11, 12
// icons; 15 menu bar; 16, 17 client area of a full size window; 28, 29 smallest window; 32, 33 frame; 38, 39
// icon grid.
int metric(int i) {
    static const int v[43] = {0, 0, 17, 17, 20, 1, 1, 4, 4, 17, 17, 32, 32, 32, 32, 18, 0, 0, 0, 1, 17, 17, 0,
        0, 0, 0, 0, 0, 102, 26, 18, 18, 4, 4, 102, 26, 4, 4, 75, 72, 0, 0, 0};
    if (i == 0) return scrW;
    if (i == 1) return scrH;
    if (i == 16) return scrW;
    if (i == 17) return scrH - 20;
    return i >= 0 && i < 43 ? v[i] : 0;
}

// A bitmap resource (type 2) of the display driver.
Surf *oem(int id) {
    static std::map<int, std::shared_ptr<Surf>> m;
    auto it = m.find(id);
    if (it != m.end()) return it->second.get();
    Module *d = findModule("DISPLAY");
    const u8 *p = resData(d, findRes(d, rid(2), rid(id)));
    return (m[id] = p ? dibSurf(p, p + dibColors(p), nullptr, 0) : nullptr).get();
}

void rest(int ms);
bool sysSound(const char *name, bool wait);

// kind as in MessageBeep: 10h hand, 20h question, 30h exclamation, 40h asterisk. The sounds are in [sounds]
// of WIN.INI; without one the Mac beeps.
void beep(int kind) {
    static const char *n[] = {
        "SystemDefault", "SystemHand", "SystemQuestion", "SystemExclamation", "SystemAsterisk"};
    int k = kind < 0 ? 0 : kind >> 4 & 7;
    if (!sysSound(n[k > 4 ? 0 : k], false)) hostBeep();
}

// The dotted frame of the control with the focus. It is drawn with XOR (5Ah is PATINVERT), so drawing it
// twice removes it. The brush is a checkerboard of 8 x 8 pixels.
void drawFocus(DC *d, Rc r) {
    static OP b;
    if (!b) {
        b = std::make_shared<Obj>(OBrush);
        b->style = 3;
        b->bmp = std::make_shared<Surf>(8, 8, true);
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++) b->bmp->row(y)[x] = (x + y) & 1 ? 0 : 0xffffff;
    }
    u32 t = d->text, k = d->bk;
    d->text = 0;
    d->bk = 0xffffff;
    fillBrush(d, {r.l, r.t, r.r, r.t + 1}, b, 0x5a);
    fillBrush(d, {r.l, r.b - 1, r.r, r.b}, b, 0x5a);
    fillBrush(d, {r.l, r.t, r.l + 1, r.b}, b, 0x5a);
    fillBrush(d, {r.r - 1, r.t, r.r, r.b}, b, 0x5a);
    d->text = t;
    d->bk = k;
}

// ---- Visible regions and DCs
//
// The part of a window that can be seen, on the screen. kind: 1 client area, 2 whole window, +4 without the
// children even if the style does not ask for it, +8 with the children even if the style takes them out.
// Windows on the desktop do not hide each other here, because each has its own picture.
Rgn visRgn(Wnd *w, int kind) {
    if (!reallyVisible(w)) return {};
    if (w == desk) return Rgn(w->wr);
    bool nc = (kind & 3) == 2;
    Rgn r(nc || w->iconic() ? w->wr : isect(w->cr, w->wr));
    // Cut at the client area of each parent and, with WS_CLIPSIBLINGS, by the windows in front.
    for (Wnd *p = w; p->parent && p->parent != desk; p = p->parent) {
        r = combine(r, Rgn(p->parent->cr), 1);
        if (p->style & WsClipSib)
            for (Wnd *s : p->parent->kids) {
                if (s == p) break;
                if (s->vis()) r = combine(r, Rgn(s->wr), 4);
            }
    }
    if (!nc && !(kind & 8) && !w->iconic() && ((w->style & WsClipKids) || (kind & 4)))
        for (Wnd *k : w->kids)
            if (k->vis()) r = combine(r, Rgn(k->wr), 4);
    return r;
}

// Brings a DC of a window up to date. GDI calls it before each use. ox, oy: the DC's point 0,0 in the
// picture of the top window; vis: the visible region there.
void userDc(DC *d) {
    if (d->ver == layout) return;
    Wnd *w = W(d->hwnd);
    if (!w) {
        // The window is gone: the DC draws nowhere.
        d->vis = {};
        return;
    }
    d->ver = layout;
    Wnd *t = w == desk ? desk : topOf(w);
    d->s = w == desk ? screenSurf : t->surf;
    bool nc = (d->kind & 3) == 2 || w->iconic();
    d->ox = (nc ? w->wr.l : w->cr.l) - t->wr.l;
    d->oy = (nc ? w->wr.t : w->cr.t) - t->wr.t;
    d->vis = visRgn(w, d->kind);
    // Between BeginPaint and EndPaint only the update region can be drawn.
    if (d->limited) d->vis = combine(d->vis, d->lim, 1);
    d->vis.move(-t->wr.l, -t->wr.t);
}

// The DC's origin on the screen instead of in the picture.
void userOrg(DC *d, int &x, int &y) {
    Wnd *w = W(d->hwnd);
    if (w && w != desk) {
        Wnd *t = topOf(w);
        x = d->ox + t->wr.l;
        y = d->oy + t->wr.t;
    }
}

// CS_OWNDC (20h) and CS_CLASSDC (40h) both keep one DC for each window.
u16 getDC(Wnd *w, int kind) {
    if (!w) w = desk;
    if (kind == 1 && w->ownDC) return w->ownDC;
    u16 h = newDC();
    DC *d = nullptr;
    extern DC *rawDc(u16);
    d = rawDc(h);
    d->hwnd = w->h;
    d->kind = kind;
    if (kind == 1 && w->cls && (w->cls->style & 0x60)) w->ownDC = h;
    return h;
}

void releaseDC(u16 h) {
    DC *d = dcOf(h);
    if (!d) return;
    Wnd *w = W(d->hwnd);
    if (w && w->ownDC == h) return;
    freeDC(h);
}

// ---- Sending and posting

// The thunk of DefWindowProc, which takes over the windows of a program that has ended.
static FP nativeDef;

// Calls a window procedure. The words are in the order in which they are pushed.
static u32 callWnd(FP proc, Wnd *w, u16 msg, u16 wp, u32 lp) {
    return callProc(proc, {w->h, msg, wp, HI(lp), LO(lp)}, w->inst ? w->inst : cur->inst, true);
}

static void pumpInput();
static int nextTimer();

// Works on the messages that other programs have sent to this one.
static void answerSent() {
    TaskUser *u = cur->u;
    while (!u->sent.empty()) {
        Sent *s = u->sent.front();
        u->sent.pop_front();
        u->doing.push_back(s);
        Wnd *w = W(s->h);
        s->r = w ? callWnd(w->proc, w, s->msg, s->wp, s->lp) : 0;
        u->doing.pop_back();
        s->done = true;
        s->from->ready = true;
    }
}

// The same for Yield and the like in kernel.cpp.
void pumpSent() {
    if (cur->u) answerSent();
}

// The newest hook of this type for the running program, or 0. Types: -1 dialogs and menus, 2 keyboard,
// 3 GetMessage, 4 SendMessage, 5 CBT, 6 dialogs and menus of all programs.
static FP hookOf(int type) {
    for (size_t i = hooks.size(); i--;)
        if (hooks[i].type == type && (!hooks[i].t || hooks[i].t == cur)) return hooks[i].proc;
    return 0;
}

// The CBT hook (CTL3D uses it to find new dialogs). code: 3 a window is made, 4 destroyed, 5 activated, 9
// gets the focus. true: the hook says no.
static bool cbt(int code, u16 wp, u32 lp) {
    FP hk = hookOf(5);
    return hk && LO(callProc(hk, {(u16)code, wp, HI(lp), LO(lp)}, cur->inst));
}

u32 sendMsg(Wnd *w, u16 msg, u16 wp, u32 lp) {
    if (!w || w->dead) return 0;
    if (trace > 2) lg("send %04x %04x %04x %08x", w->h, msg, wp, lp);
    // Our own window: call the procedure at once. A WH_CALLWNDPROC hook sees the message first and may
    // change it. Its structure is lParam, wParam, message, window.
    if (w->task == cur || !w->task || w->task->dead) {
        if (FP hk = hookOf(4)) {
            Stack s(10);
            w32(s.p, lp);
            w16(s.p + 4, wp);
            w16(s.p + 6, msg);
            w16(s.p + 8, w->h);
            callProc(hk, {0, 1, HI(s.p), LO(s.p)}, cur->inst);
            if (!W(w->h)) return 0;
            msg = r16(s.p + 6);
            wp = r16(s.p + 4);
            lp = r32(s.p);
        }
        return callWnd(w->proc, w, msg, wp, lp);
    }
    if (!w->task->u) return 0;
    // Another program's window: queue the message and let the others run until the answer is there.
    Sent s{w->h, msg, wp, lp};
    s.from = cur;
    Task *t = w->task;
    t->u->sent.push_back(&s);
    u32 t0 = msNow();
    while (!s.done) {
        if (t->dead || std::find(allTasks().begin(), allTasks().end(), t) == allTasks().end()) return 0;
        cur->ready = false;
        if (!switchTasks() && !s.done) {
            // Nobody has work. The other program may be waiting for us, so answer what it sent.
            answerSent();
            auto &wq = t->u->sent;
            if (std::find(wq.begin(), wq.end(), &s) == wq.end()) {
                pumpInput();
                if (switchTasks() || s.done) continue;
                present(true);
                rest(10);
                continue;
            } /* it is at work on it, maybe asking the user: input goes on */
            // Not even started after 5 seconds: give up.
            if (msNow() - t0 > 5000) {
                lg("message %04x to another program: no answer", msg);
                auto &q = t->u->sent;
                q.erase(std::remove(q.begin(), q.end(), &s), q.end());
                return 0;
            }
            rest(5);
        }
        answerSent();
    }
    cur->ready = true;
    return s.r;
}

u32 sendH(u16 h, u16 msg, u16 wp, u32 lp) {
    Wnd *w = W(h);
    return w ? sendMsg(w, msg, wp, lp) : 0;
}

void postMsg(u16 h, u16 msg, u16 wp, u32 lp) {
    auto put = [&](Task *t, u16 hw) {
        if (t && t->u) t->u->posted.push_back({hw, msg, wp, lp, msNow(), (s16)mouseX, (s16)mouseY});
    };
    // HWND_BROADCAST goes to the top windows.
    if (h == 0xffff) {
        for (Wnd *w : vector<Wnd *>(desk->kids))
            if (!(w->style & WsChild)) put(w->task, w->h);
        return;
    }
    if (!h) {
        put(cur, 0);
        return;
    }
    if (Wnd *w = W(h)) put(w->task, h);
}

// ---- Painting
//
// Adds to the update region. v is the part that belongs to the window, `all` the same with the parts that its
// children cover: that goes on to the children.
void invalidate(Wnd *w, const Rgn *r, bool erase, bool kids) {
    if (!reallyVisible(w) || w == desk) return;
    Rgn v = visRgn(w, 1), all = visRgn(w, 1 | 8);
    if (w->iconic()) v = all = Rgn(w->wr);
    if (r) {
        v = combine(v, *r, 1);
        all = combine(all, *r, 1);
    }
    if (!v.empty()) {
        w->upd = combine(w->upd, v, 2);
        w->erase |= erase;
    }
    if (kids && !w->iconic() && !all.empty())
        for (Wnd *k : w->kids)
            if (k->vis() && all.hits(k->wr)) {
                Rgn q = combine(all, Rgn(k->wr), 1);
                // Part of the child's frame is hit too.
                if (!(q.box() == isect(q.box(), k->cr))) k->ncp = true;
                invalidate(k, r ? &q : nullptr, true, true);
            }
}

// The frame of a child, after its parent has painted.
static void ncNow(Wnd *w) {
    if (w->ncp) {
        w->ncp = false;
        if (!w->iconic()) sendMsg(w, WM_NCPAINT, 1);
    }
}

static void validate(Wnd *w, const Rgn *r) {
    if (!r)
        w->upd = {};
    else
        w->upd = combine(w->upd, *r, 4);
    if (w->upd.empty()) w->erase = false;
}

// The next window of program t with something to paint, parents before their children. act: paint due frames
// on the way; without it such a window counts as one with work.
static Wnd *paintNext(Wnd *w, Task *t, bool act = false) {
    if (!w->vis()) return nullptr;
    if (w->task == t) {
        if (act)
            ncNow(w);
        else if (w->ncp)
            return w;
        if (!w->upd.empty()) return w;
    }
    if (!w->iconic() || w == desk)
        for (Wnd *k : vector<Wnd *>(w->kids))
            if (Wnd *p = paintNext(k, t, act)) return p;
    return nullptr;
}

// A window that does not erase its background stays marked, and BeginPaint tells it so (fErase).
static void sendErase(Wnd *w, u16 hdc) {
    w->erase = false;
    if (w->iconic() && w->cls->icon)
        sendMsg(w, WM_ICONERASEBKGND, hdc);
    else if (!sendMsg(w, WM_ERASEBKGND, hdc))
        w->erase = true;
}

// ---- The caret: there is one for all programs. It is drawn by inverting, or with a bitmap by XOR.
static Wnd *caretWnd;
static int caretX, caretY, caretW, caretH, caretHide = 0;
static bool caretOn = false;
static u16 caretBmp;
static u32 caretNext;

static void caretDraw(bool on) {
    if (on == caretOn || !caretWnd) return;
    caretOn = on;
    u16 h = getDC(caretWnd);
    DC *d = dcOf(h);
    DcState s;
    if (d) {
        // It must show whatever clip region the program has set.
        bool cl = d->clipped;
        d->clipped = false;
        Rc r{caretX, caretY, caretX + caretW, caretY + caretH};
        OP b = obj(caretBmp, OBitmap);
        if (b)
            blit(d, r, b->bmp.get(), {0, 0, caretW, caretH}, 0x660046);
        else
            invert(d, r);
        d->clipped = cl;
    }
    releaseDC(h);
}

void showCaret(bool on) {
    if (on) {
        if (caretHide) caretHide--;
        if (!caretHide) {
            // The blink rate: 530 ms on, 530 ms off.
            caretNext = msNow() + 530;
            caretDraw(true);
        }
    } else {
        caretDraw(false);
        caretHide++;
    }
}

// BeginPaint: r becomes the rectangle to paint, in client coordinates.
u16 beginPaint(Wnd *w, Rc &r) {
    ncNow(w);
    if (caretWnd == w) showCaret(false);
    u16 h = getDC(w);
    if (h == w->ownDC && false) {}
    extern DC *rawDc(u16);
    DC *d = rawDc(h);
    // Drawing is limited to the update region, which is empty from here on. ver = 0 makes userDc run again.
    d->lim = w->upd;
    d->limited = true;
    d->ver = 0;
    bool er = w->erase;
    Rgn u = w->upd;
    w->upd = {};
    w->erase = false;
    if (er) {
        sendErase(w, h);
        // The background went over the children too, so they must paint again.
        if (!(w->style & WsClipKids) && !w->iconic())
            for (Wnd *k : w->kids)
                if (k->vis() && u.hits(k->wr)) {
                    Rgn q = combine(u, Rgn(k->wr), 1);
                    if (!(q.box() == isect(q.box(), k->cr))) k->ncp = true;
                    invalidate(k, &q);
                }
    }
    d = dcOf(h);
    Rc b = d ? d->vis.box() : Rc{};
    r = b.empty() ? Rc{} : b.off(-d->ox, -d->oy);
    return h;
}

void endPaint(Wnd *w, u16 h) {
    extern DC *rawDc(u16);
    if (DC *d = rawDc(h)) {
        d->limited = false;
        d->ver = 0;
    }
    releaseDC(h);
    if (caretWnd == w) showCaret(true);
}

// Paints at once, with all children. The list of children is copied, because painting may change it.
void updateWindow(Wnd *w) {
    if (!w || !reallyVisible(w)) return;
    u16 h = w->h;
    ncNow(w);
    if (!w->upd.empty()) {
        if (w->iconic() && w->cls->icon)
            sendMsg(w, WM_PAINTICON, 1);
        else
            sendMsg(w, WM_PAINT);
    }
    if (!W(h) || w->iconic()) return;
    for (Wnd *k : vector<Wnd *>(w->kids))
        if (std::find(w->kids.begin(), w->kids.end(), k) != w->kids.end()) updateWindow(k);
}

// 37h: no size, no move, no order, no activation, but a new frame.
void frameChanged(Wnd *w) {
    setPos(w, 0, w->wr, 0x37);
}

// ---- Frames
//
// The width of the frame: 4 can be sized, 5 dialog (blue band), 1 thin line, 0 none. An icon has none.
static int frameW(Wnd *w) {
    if (w->iconic()) return 0;
    if ((w->style & WsThick) &&
        !((w->style & (WsChild | WsPopup)) == WsChild && !(w->style & WsCaption) && 0))
        return 4;
    if ((w->ex & 1) || (w->style & WsCaption) == WsDlgFrame) return 5;
    return w->style & WsBorder ? 1 : 0;
}

static bool caption(Wnd *w) {
    return (w->style & WsCaption) == WsCaption;
}

static bool hasMenu(Wnd *w) {
    return !w->child() && w->menu && M(w->menu);
}

// Caption 18 pixels and a line; scroll bars 17, of which 1 lies on the frame if there is one.
Rc clientOf(Wnd *w, Rc r) {
    if (w->iconic()) return r;
    int f = frameW(w);
    r = {r.l + f, r.t + f, r.r - f, r.b - f};
    if (caption(w)) r.t += 19;
    if (hasMenu(w)) r.t += menuBarHeight(w, r.w());
    if (w->style & WsV) r.r -= 16 + (f ? 0 : 1);
    if (w->style & WsH) r.b -= 16 + (f ? 0 : 1);
    if (r.r < r.l) r.r = r.l;
    if (r.b < r.t) r.b = r.t;
    return r;
}

Rc scrollRect(Wnd *w, int bar) {
    Rc q = w->cr;
    int f = frameW(w) ? 1 : 0;
    if (bar == 1) return w->style & WsV ? Rc{q.r, q.t - f, q.r + 17, q.b + f} : Rc{};
    return w->style & WsH ? Rc{q.l - f, q.b, q.r + f, q.b + 17} : Rc{};
}

// The caption on the screen, without the black line below it.
static Rc captionRc(Wnd *w) {
    int f = frameW(w);
    Rc r{w->wr.l + f, w->wr.t + f, w->wr.r - f, w->wr.t + f + 18};
    return r;
}

static bool isMdiKid(Wnd *w) {
    return w->child() && w->parent && w->parent->cls && w->parent->cls->name == "MDICLIENT";
}

// Copies a part of a picture; CC0020h is SRCCOPY.
static void put(DC *d, int x, int y, Surf *s, Rc from) {
    if (s) blit(d, {x, y, x + from.w(), y + from.h()}, s, from, 0xcc0020);
}

// Paints everything outside the client area: frame, caption with its buttons, menu bar, scroll bars.
// sysColor numbers here: 2, 3 caption active and not; 10, 11 frame active and not; 9, 19 text in the caption;
// 6 the black lines; 15 button face; 0 scroll bar.
void ncPaint(Wnd *w) {
    if (!reallyVisible(w) || w->iconic()) return;
    u16 h = getDC(w, 2);
    DC *d = dcOf(h);
    if (!d) return;
    int W0 = w->wr.w(), H0 = w->wr.h(), f = frameW(w);
    u32 blk = sysColor(6);
    bool on = w->act || w->flash;
    auto R = [&](Rc r) {
        return r.off(-w->wr.l, -w->wr.t);
    };
    if (f == 1)
        frame(d, {0, 0, W0, H0}, blk);
    else if (f == 4) {
        frame(d, {0, 0, W0, H0}, blk);
        u32 b = sysColor(on ? 10 : 11);
        for (int i = 1; i < 3; i++) frame(d, {i, i, W0 - i, H0 - i}, b);
        frame(d, {3, 3, W0 - 3, H0 - 3}, blk);
        // The notches that mark the corners.
        int k = 22;
        for (int s : {k, W0 - k - 1}) {
            fillRect(d, {s, 1, s + 1, 3}, blk);
            fillRect(d, {s, H0 - 3, s + 1, H0 - 1}, blk);
        }
        for (int s : {k, H0 - k - 1}) {
            fillRect(d, {1, s, 3, s + 1}, blk);
            fillRect(d, {W0 - 3, s, W0 - 1, s + 1}, blk);
        }
    } else if (f == 5) {
        frame(d, {0, 0, W0, H0}, blk);
        u32 b = sysColor(on ? 2 : 3);
        for (int i = 1; i < 4; i++) frame(d, {i, i, W0 - i, H0 - i}, b);
        frame(d, {4, 4, W0 - 4, H0 - 4}, blk);
    }
    if (caption(w)) {
        Rc r = R(captionRc(w));
        fillRect(d, r, sysColor(on ? 2 : 3));
        fillRect(d, {r.l, r.b, r.r, r.b + 1}, blk);
        int l = r.l, rr = r.r;
        if (w->style & WsSys) {
            // The picture holds two boxes side by side: for a normal window and for an MDI child.
            Surf *s = oem(32754);
            int sw = s ? s->w / 2 : 18;
            put(d, r.l, r.t, s, {isMdiKid(w) ? sw : 0, 0, (isMdiKid(w) ? sw : 0) + sw, 18});
            fillRect(d, {r.l + 18, r.t, r.l + 19, r.b}, blk);
            l = r.l + 19;
        }
        // Right side, from the edge: maximize or restore, then minimize. Each has a second picture for
        // "pressed".
        if (w->style & WsMaxBox) {
            put(d, rr - 17, r.t,
                oem(w->style & WsMax ? (w->hot == 9 ? 32744 : 32747) : (w->hot == 9 ? 32745 : 32748)),
                {0, 0, 17, 18});
            fillRect(d, {rr - 18, r.t, rr - 17, r.b}, blk);
            rr -= 18;
        }
        if (w->style & WsMinBox) {
            put(d, rr - 17, r.t, oem(w->hot == 8 ? 32746 : 32749), {0, 0, 17, 18});
            fillRect(d, {rr - 18, r.t, rr - 17, r.b}, blk);
            rr -= 18;
        }
        // The title is centered in the whole caption, but moves aside for the buttons.
        int tw = textWidth(d, w->text), x = std::max(l + 2, std::min((r.l + r.r - tw) / 2, rr - tw - 2));
        d->clip = Rgn(Rc{l, r.t, rr, r.b});
        d->clipped = true;
        textAt(d, x, r.t + 1, w->text, sysColor(on ? 9 : 19));
        d->clipped = false;
    }
    if (hasMenu(w)) drawMenuBar(w, d);
    for (int b = 0; b < 2; b++) {
        Rc r = scrollRect(w, b);
        if (!r.empty()) {
            r = R(r);
            if (f == 1) r = isect(r, {0, 0, W0, H0});
            drawScroll(d, r, b, w->sb[b], true, 0, w->cls->name == "ScrollBar");
        }
    }
    // The corner between two scroll bars.
    if ((w->style & WsV) && (w->style & WsH)) {
        Rc q = R(w->cr);
        fillRect(d, {q.r + 1, q.b + 1, q.r + 16, q.b + 16}, sysColor(f == 4 ? 15 : 0));
    }
    releaseDC(h);
}

// An icon on the desktop or in an MDI window: 32 x 32 picture on top, below it the title in up to several
// lines. 411h: measure, break lines, center. 11h: draw the same way.
static void drawIconWnd(Wnd *w, u16 hdc) {
    u16 h = hdc ? hdc : getDC(w, 2);
    if (DC *d = dcOf(h)) {
        int x = (w->wr.w() - 32) / 2;
        bool on = w->act;
        if (w->cls->icon) drawIcon(d, x, 2, w->cls->icon);
        selectObj(h, stockObj(12));
        Rc r{0, 38, w->wr.w(), w->wr.h()}, m = r;
        drawText(d, w->text, m, 0x411);
        int tw = m.w() + 4, X = std::max(0, (w->wr.w() - tw) / 2);
        Rc b{X, 37, std::min(w->wr.w(), X + tw), std::min(w->wr.h(), 38 + m.h())};
        if (on || w->parent == desk) fillRect(d, b, sysColor(on ? 2 : 3));
        d->text = sysColor(on ? 9 : w->parent == desk ? 19 : 8);
        d->bkmode = 1;
        drawText(d, w->text, r, 0x11);
    }
    if (!hdc) releaseDC(h);
}

// WM_NCHITTEST. x, y on the screen. The numbers are used in the whole file:
//   0 nowhere         4 corner of the scroll bars   8 minimize
//   1 client area     5 menu bar                    9 maximize or restore
//   2 caption         6 horizontal scroll bar       10 left, 11 right, 12 top, 15 bottom edge
//   3 system menu     7 vertical scroll bar         13, 14, 16, 17 corners: top left, top right, bottom left,
//                                                   bottom right; 18 a border that cannot be sized
int ncHit(Wnd *w, int x, int y) {
    if (w->iconic()) return 2;
    if (w->cr.has(x, y)) return 1;
    Rc r = w->wr;
    if (!r.has(x, y)) return 0;
    int f = frameW(w);
    if (f == 4) {
        bool l = x < r.l + 4, R = x >= r.r - 4, t = y < r.t + 4, b = y >= r.b - 4;
        if (l || R || t || b) {
            if (w->style & WsMax) return 18;
            // Within 22 pixels of a corner an edge sizes in both directions.
            int k = 22;
            bool nl = x < r.l + k, nr = x >= r.r - k, nt = y < r.t + k, nb = y >= r.b - k;
            if ((t && nl) || (l && nt)) return 13;
            if ((t && nr) || (R && nt)) return 14;
            if ((b && nl) || (l && nb)) return 16;
            if ((b && nr) || (R && nb)) return 17;
            return l ? 10 : R ? 11 : t ? 12 : 15;
        }
    } else if (f && !Rc{r.l + f, r.t + f, r.r - f, r.b - f}.has(x, y) && !scrollRect(w, 0).has(x, y) &&
               !scrollRect(w, 1).has(x, y))
        return 18;
    if (caption(w)) {
        Rc q = captionRc(w);
        if (y <= q.b) {
            if ((w->style & WsSys) && x < q.l + 19) return 3;
            int k = q.r;
            if (w->style & WsMaxBox) {
                if (x >= k - 18) return 9;
                k -= 18;
            }
            if ((w->style & WsMinBox) && x >= k - 18) return 8;
            return 2;
        }
    }
    if (scrollRect(w, 1).has(x, y)) return 7;
    if (scrollRect(w, 0).has(x, y)) return 6;
    if (hasMenu(w) && y < w->cr.t) return 5;
    if ((w->style & WsV) && (w->style & WsH) && x >= w->cr.r && y >= w->cr.b) return 4;
    return 18;
}

// ---- Place and size
//
// Puts a window in front of its siblings, but behind those that are always on top (ex 8, WS_EX_TOPMOST), and
// then the windows it owns in front of it.
static void raise(Wnd *w) {
    auto &k = w->parent->kids;
    auto it = std::find(k.begin(), k.end(), w);
    if (it == k.end()) return;
    k.erase(it);
    size_t at = 0;
    if (!(w->ex & 8))
        while (at < k.size() && (k[at]->ex & 8)) at++;
    k.insert(k.begin() + at, w);
    if (w->parent == desk)
        for (Wnd *o : vector<Wnd *>(k))
            if (o->owner && topOf(o->owner) == w) raise(o);
}

// The same together with the window that owns it, and that one's owner, and so on.
static void raiseGroup(Wnd *w) {
    Wnd *r = w;
    while (r->owner) r = topOf(r->owner);
    if (r != w) raise(r);
    raise(w);
}

// Moves a window with everything in it. Nothing is drawn.
static void shift(Wnd *w, int x, int y) {
    w->wr = w->wr.off(x, y);
    w->cr = w->cr.off(x, y);
    w->upd.move(x, y);
    for (Wnd *k : w->kids) shift(k, x, y);
}

// mw, mh: size when maximized; mx, my: its place; tw, th: smallest size; Tw, Th: largest size.
struct MinMax {
    int mw, mh, mx, my, tw, th, Tw, Th;
};

static MinMax minMax(Wnd *w);

// All changes of place, size, order and visibility end up here. r is on the screen. The flags fl are those of
// SetWindowPos:
//   1 keep size    4 keep order   10h do not activate   40h show
//   2 keep place   8 no redraw    20h new frame         80h hide
// after: 0 in front, 1 behind all, FFFFh always on top, FFFEh no longer always on top, or a window to go
// behind.
//
// Messages: WM_WINDOWPOSCHANGING, WM_NCCALCSIZE, (activation), WM_NCPAINT, WM_WINDOWPOSCHANGED. DefWindowProc
// makes WM_MOVE and WM_SIZE out of the last one.
void setPos(Wnd *w, u16 after, Rc r, u16 fl) {
    if (!w || w == desk) return;
    int px = w->parent == desk ? 0 : w->parent->cr.l, py = w->parent == desk ? 0 : w->parent->cr.t;
    u16 hw = w->h;
    int oldW = w->wr.w(), oldH = w->wr.h();
    // Ask first. WINDOWPOS: window, after, x, y, width, height, flags; seven words, place relative to the
    // parent.
    {
        Stack s(14);
        w16(s.p, w->h);
        w16(s.p + 2, after);
        w16(s.p + 4, r.l - px);
        w16(s.p + 6, r.t - py);
        w16(s.p + 8, r.w());
        w16(s.p + 10, r.h());
        w16(s.p + 12, fl);
        sendMsg(w, WM_WINDOWPOSCHANGING, 0, s.p);
        if (!W(hw)) return;
        after = r16(s.p + 2);
        fl = r16(s.p + 12);
        int x = (s16)r16(s.p + 4) + px, y = (s16)r16(s.p + 6) + py;
        r = {x, y, x + std::max<int>(0, (s16)r16(s.p + 8)), y + std::max<int>(0, (s16)r16(s.p + 10))};
    }
    if (fl & 1) {
        r.r = r.l + oldW;
        r.b = r.t + oldH;
    }
    if (fl & 2) r = r.off(w->wr.l - r.l, w->wr.t - r.t);
    bool move = r.l != w->wr.l || r.t != w->wr.t, size = r.w() != oldW || r.h() != oldH,
         was = reallyVisible(w);
    Rc old = w->wr, oldC = w->cr;
    bool kid = w->parent != desk, order = false;
    if (move) shift(w, r.l - w->wr.l, r.t - w->wr.t);
    if (size || (fl & 0x20)) {
        // WM_NCCALCSIZE gets the new window, the old window and the old client area; the first comes back as
        // the new client area.
        w->wr = r;
        Rc cr;
        {
            Stack s(8 * 3 + 4);
            putRc(s.p, r);
            putRc(s.p + 8, old);
            putRc(s.p + 16, oldC);
            w32(s.p + 24, 0);
            sendMsg(w, WM_NCCALCSIZE, 1, s.p);
            if (!W(hw)) return;
            cr = getRc(s.p);
            // A window near 32767 has edges beyond 16 bits: take the value that is nearest to the window.
            auto near = [](int v, int to) {
                return to + (s16)(v - to);
            };
            cr = {near(cr.l, r.l), near(cr.t, r.t), near(cr.r, r.r), near(cr.b, r.b)};
        }
        int dx = cr.l - w->cr.l, dy = cr.t - w->cr.t;
        w->cr = cr;
        if (dx || dy)
            for (Wnd *k : w->kids) shift(k, dx, dy);
        // A new picture for the new size. The old contents stay in the top left corner.
        if (!kid && (!w->surf || w->surf->w != r.w() || w->surf->h != r.h())) {
            auto s = std::make_shared<Surf>(std::max(1, r.w()), std::max(1, r.h()));
            std::fill(s->px.begin(), s->px.end(), 0xffffff);
            if (w->surf)
                for (int y = 0; y < std::min(s->h, w->surf->h); y++)
                    memcpy(s->row(y), w->surf->row(y), std::min(s->w, w->surf->w) * 4);
            w->surf = s;
        }
    }
    // The place among its siblings.
    if (!(fl & 4)) {
        auto &k = w->parent->kids;
        vector<Wnd *> before = k;
        if (after == 0xffff) {
            w->ex |= 8;
            raiseGroup(w);
        } else if (after == 0xfffe) {
            w->ex &= ~8;
            raiseGroup(w);
        } else if (after == 0) {
            if (kid)
                raise(w);
            else
                raiseGroup(w);
        } else if (after == 1) {
            k.erase(std::find(k.begin(), k.end(), w));
            k.push_back(w);
        } else if (Wnd *a = W(after))
            if (a != w && a->parent == w->parent) {
                k.erase(std::find(k.begin(), k.end(), w));
                k.insert(std::find(k.begin(), k.end(), a) + 1, w);
            }
        order = k != before;
    }
    if (fl & 0x40) w->style |= WsVisible;
    if (fl & 0x80) {
        w->style &= ~WsVisible;
        w->upd = {};
    }
    // From here on regions are worked out anew. Then activate, redraw, tell.
    layout++;
    bool now = reallyVisible(w);
    if (!(fl & 0x10) && !(fl & 0x80) && !kid && w->vis()) {
        setActive(w);
        if (!W(hw)) return;
    }
    if (!(fl & 8)) {
        // The parent paints what a child has uncovered.
        if (kid && was && (!now || move || size)) {
            Rgn q(old);
            if (now && !move) q = combine(q, Rgn(w->wr), 4);
            invalidate(w->parent, &q, true, true);
        }
        if (now) {
            bool cl = !(w->cr == oldC), show = !was;
            if (show || size || (fl & 0x20) || (kid && (move || order))) {
                if (w->iconic())
                    invalidate(w);
                else if (kid)
                    w->ncp = true;
                else
                    sendMsg(w, WM_NCPAINT, 1);
                if (!W(hw)) return;
                // Everything again if the window appears, a child moved, or the class wants it (CS_HREDRAW
                // and CS_VREDRAW, together 3); otherwise only the part that is new.
                if (show || (kid && (move || order)) || (w->cls->style & 3) || (fl & 0x20 && cl) ||
                    w->iconic())
                    invalidate(w);
                else if (cl) {
                    Rgn q = combine(
                        Rgn(w->cr), Rgn(Rc{w->cr.l, w->cr.t, w->cr.l + oldC.w(), w->cr.t + oldC.h()}), 4);
                    if (w->cr.l - w->wr.l != oldC.l - old.l || w->cr.t - w->wr.t != oldC.t - old.t)
                        invalidate(w);
                    else if (!q.empty())
                        invalidate(w, &q);
                }
            }
        }
    }
    if (!move && !size && !order && !(fl & 0xe0) && w->cr == oldC) return; // nothing changed, nothing to tell
    {
        Stack s(14);
        // The program learns what really changed, whatever flags came in.
        u16 f2 = fl | (move ? 0 : 2) | (size || !(w->cr.w() == oldC.w() && w->cr.h() == oldC.h()) ? 0 : 1);
        if (size || w->cr.w() != oldC.w() || w->cr.h() != oldC.h()) f2 &= ~1;
        w16(s.p, w->h);
        w16(s.p + 2, after);
        w16(s.p + 4, w->wr.l - px);
        w16(s.p + 6, w->wr.t - py);
        w16(s.p + 8, w->wr.w());
        w16(s.p + 10, w->wr.h());
        w16(s.p + 12, f2);
        sendMsg(w, WM_WINDOWPOSCHANGED, 0, s.p);
    }
}

// WM_SIZE: wParam 0 normal, 1 icon, 2 maximized.
static void sendSize(Wnd *w) {
    sendMsg(w, WM_SIZE,
        w->iconic()        ? 1
        : w->style & WsMax ? 2
                           : 0,
        (u32)(u16)w->cr.h() << 16 | (u16)w->cr.w());
}

static void sendMove(Wnd *w) {
    int px = w->parent == desk ? 0 : w->parent->cr.l, py = w->parent == desk ? 0 : w->parent->cr.t;
    sendMsg(w, WM_MOVE, 0, (u32)(u16)(w->cr.t - py) << 16 | (u16)(w->cr.l - px));
}

// Asks the program with WM_GETMINMAXINFO. Five points: reserved, size when maximized, its place, smallest and
// largest size while sizing. A maximized window is larger than the screen by its frame, which lies outside.
static MinMax minMax(Wnd *w) {
    Rc p = w->parent == desk ? desk->wr : w->parent->cr;
    int f = frameW(w);
    MinMax m{p.w() + 2 * f, p.h() + 2 * f, -f, -f, caption(w) ? 102 : 2 * f, caption(w) ? 26 : 2 * f,
        scrW + 2 * f, scrH + 2 * f};
    Stack s(20);
    auto P = [&](int i, int x, int y) {
        w16(s.p + i * 4, x);
        w16(s.p + i * 4 + 2, y);
    };
    P(1, m.mw, m.mh);
    P(2, m.mx, m.my);
    P(3, m.tw, m.th);
    P(4, m.Tw, m.Th);
    sendMsg(w, WM_GETMINMAXINFO, 0, s.p);
    auto G = [&](int i) {
        return (s16)r16(s.p + i * 2);
    };
    return {G(2), G(3), G(4), G(5), G(6), G(7), G(8), G(9)};
}

// A free place for an icon: the one it had, or the first free cell of a grid of 75 x 66 pixels, from the
// bottom left to the right and then up.
static Rc iconPlace(Wnd *w) {
    int iw = 74, ih = 64;
    bool kid = w->parent != desk;
    Rc p = kid ? w->parent->cr : desk->wr;
    if (w->minX >= 0) return Rc{p.l + w->minX, p.t + w->minY, p.l + w->minX + iw, p.t + w->minY + ih};
    int per = std::max(1, p.w() / 75);
    for (int i = 0; i < 400; i++) {
        Rc r{p.l + i % per * 75 + 1, p.b - 66 - i / per * 66, 0, 0};
        r.r = r.l + iw;
        r.b = r.t + ih;
        bool used = false;
        for (Wnd *k : w->parent->kids)
            if (k != w && k->vis() && k->iconic() && !isect(k->wr, r).empty()) used = true;
        if (!used) return r;
    }
    return {p.l, p.b - 66, p.l + iw, p.b};
}

// Hides the windows that w owns, or shows those that were hidden this way.
static void ownedPopups(Wnd *w, bool on) {
    vector<u16> v;
    for (Wnd *k : desk->kids)
        if (k->owner == w && (on ? k->popHid && !k->vis() : k->vis())) v.push_back(k->h);
    for (size_t i = v.size(); i--;)
        if (Wnd *k = W(v[i])) {
            k->popHid = !on;
            // lParam: 3 the owner opens, 1 the owner closes.
            sendMsg(k, WM_SHOWWINDOW, on, on ? 3 : 1);
            if ((k = W(v[i]))) setPos(k, 0, k->wr, on ? 0x57 : 0x97);
        }
}

// cmd is a number of ShowWindow (SW_...):
//   0 hide      2 as icon, active   4 show, not active   6 as icon           8 show as it is, not active
//   1 normal    3 maximize          5 show as it is      7 icon, not active  9 restore
// -1 is our own: hide without WM_SHOWWINDOW, for a window that is destroyed.
void showWindow(Wnd *w, int cmd) {
    u16 h = w->h;
    bool was = w->vis();
    // Activates another window when this one goes: its owner, otherwise the next one in the order.
    auto next = [&] {
        if (active == w || (active && active->owner == w)) {
            Wnd *n = nullptr;
            if (w->owner && w->owner->vis() && w->owner->enabled()) n = topOf(w->owner);
            if (!n)
                for (Wnd *k : desk->kids)
                    if (k != w && k->vis() && k->enabled() && !k->iconic()) {
                        n = k;
                        break;
                    }
            setActive(n);
        }
    };
    // Already on the screen as wanted: at most activate it.
    if (was && !(w->style & (WsMin | WsMax)) && (cmd == 1 || cmd == 5 || cmd == 9) && !w->needSize) {
        if (w->parent == desk && cmd != 9) setActive(w);
        return;
    }
    // An icon may refuse to open.
    if (w->iconic() && was && (cmd == 1 || cmd == 9 || cmd == 3)) {
        if (!sendMsg(w, WM_QUERYOPEN) || !W(h)) return;
    }
    if (cmd <= 0) {
        if (!was) return;
        if (!cmd) sendMsg(w, WM_SHOWWINDOW, 0);
        if (!W(h)) return;
        setPos(w, 0, w->wr, 0x97);
        if (W(h)) {
            if (focus && isDesc(focus, w)) setFocus(w->parent == desk ? nullptr : w->parent);
            if (w->parent == desk) next();
        }
        return;
    }
    if (!was) sendMsg(w, WM_SHOWWINDOW, 1);
    if (!W(h)) return;
    // `old`: what it was before. fl is for setPos: show; a child is not activated and keeps its order.
    u32 old = w->style & (WsMin | WsMax);
    int fl = w->parent != desk ? 0x54 : 0x40;
    Rc r = w->wr;
    if (cmd == 2 || cmd == 6 || cmd == 7) {
        if (!w->iconic()) {
            if (!(w->style & WsMax)) w->normal = w->wr;
            w->wasMax = w->style & WsMax;
            if (w->parent == desk) {
                ownedPopups(w, false);
                if (!W(h)) return;
                next();
            }
            if (!W(h)) return;
            w->style = (w->style & ~WsMax) | WsMin;
            layout++;
            r = iconPlace(w);
        }
        if (cmd != 2) fl |= 0x10;
        setPos(w, 0, r, fl | 0x20 | (w->parent != desk ? 0x10 : 0));
    } else if (cmd == 3) {
        if (!(w->style & WsMax)) {
            if (!w->iconic()) w->normal = w->wr;
            w->style = (w->style & ~WsMin) | WsMax;
            layout++;
            MinMax m = minMax(w);
            int px = w->parent == desk ? 0 : w->parent->cr.l, py = w->parent == desk ? 0 : w->parent->cr.t;
            r = {px + m.mx, py + m.my, px + m.mx + m.mw, py + m.my + m.mh};
        }
        setPos(w, 0, r, fl | (old != (w->style & (WsMin | WsMax)) ? 0x20 : 0));
    } else if (cmd == 1 || cmd == 9 || cmd == 4) {
        if (old) {
            // Restoring an icon that was maximized before makes it maximized again.
            bool back = (old & WsMin) && w->wasMax && cmd == 9;
            w->style &= ~(WsMin | WsMax);
            w->minX = -1;
            layout++;
            if (back) {
                showWindow(w, 3);
                return;
            }
            r = w->normal;
        }
        setPos(w, 0, r, fl | (old ? 0x20 : 3) | (cmd == 4 ? 0x10 : 0));
    } else
        setPos(w, 0, r, fl | 3 | (cmd == 8 ? 0x14 : 0));
    if (!W(h)) return;
    if ((old & WsMin) && !w->iconic() && w->parent == desk) {
        ownedPopups(w, true);
        if (!W(h)) return;
    }
    // A top window gets its first WM_SIZE and WM_MOVE here and not when it is made.
    if (w->needSize) {
        w->needSize = false;
        sendSize(w);
        if (!W(h)) return;
        sendMove(w);
    }
    if (!W(h)) return;
    if (w->parent == desk && !(fl & 0x10) && cmd != 4 && cmd != 8) setActive(w);
}

// ---- Focus and activation
//
// `active` is the top window with the lit caption, `focus` the window with the keyboard.

void setFocus(Wnd *w) {
    if (w == focus) return;
    if (w && w != desk) {
        // Not for a disabled window; an icon can have it.
        if (!w->enabled() || w->iconic()) {
            if (!w->iconic()) return;
        }
        Wnd *t = topOf(w);
        if (t != active && t != desk) {
            setActive(t);
            if (!W(w->h) || focus == w) return;
        }
    }
    if (w && hookOf(5)) {
        u16 h = w->h;
        if (cbt(9, h, focus ? focus->h : 0) || W(h) != w || focus == w) return;
    }
    Wnd *o = focus;
    focus = w;
    if (o) sendMsg(o, WM_KILLFOCUS, w ? w->h : 0);
    if (w && focus == w) sendMsg(w, WM_SETFOCUS, o && !o->dead ? o->h : 0);
}

// Order: WM_NCACTIVATE and WM_ACTIVATE to the old window, WM_ACTIVATEAPP to both programs if they differ,
// then the same two to the new window, and the focus. nullptr: no window is active.
void setActive(Wnd *w) {
    if (w == active || (w && (w->dead || w->child()))) return;
    // The hook gets a structure: by mouse or not, and the window active so far.
    if (w && w->task == cur && hookOf(5)) {
        u16 h = w->h;
        Stack q(4);
        w16(q.p, 0);
        w16(q.p + 2, active ? active->h : 0);
        if (cbt(5, h, q.p) || W(h) != w || active == w) return;
    }
    Wnd *o = active;
    if (o && !o->dead) {
        active = nullptr;
        sendMsg(o, WM_NCACTIVATE, 0, w && w->task == o->task ? w->h : 0);
        if (!o->dead) sendMsg(o, WM_ACTIVATE, 0, (u32)(o->iconic() ? 1 : 0) << 16 | (w ? w->h : 0));
    }
    Task *ot = o ? o->task : nullptr, *nt = w ? w->task : nullptr;
    if (w && w->dead) return;
    active = w;
    auto app = [&](Task *t, int on, Task *other) {
        // Not to the idle task, which belongs to no program.
        if (t && t != idleTaskOf())
            for (Wnd *k : vector<Wnd *>(desk->kids))
                if (W(k->h) == k && k->task == t) sendMsg(k, WM_ACTIVATEAPP, on, other ? taskH(other) : 0);
    };
    if (ot != nt) {
        app(ot, 0, nt);
        app(nt, 1, ot);
    }
    if (!w) {
        if (focus) setFocus(nullptr);
        return;
    }
    if (w->dead) return;
    raiseGroup(w);
    layout++;
    // Note it with the window at the end of the chain of owners, for GetLastActivePopup.
    Wnd *r = w;
    while (r->owner) {
        r = topOf(r->owner);
    }
    r->lastPopup = w->h;
    sendMsg(w, WM_NCACTIVATE, 1, o && !o->dead && o->task == w->task ? o->h : 0);
    if (!w->dead && active == w)
        sendMsg(w, WM_ACTIVATE, 1, (u32)(w->iconic() ? 1 : 0) << 16 | (o && !o->dead ? o->h : 0));
    if (active == w && (!focus || topOf(focus) != w)) setFocus(w->iconic() ? nullptr : w);
}

// ---- Creation and end
//
// Windows looks for a class in this order: the module's own, those for all programs (CS_GLOBALCLASS, 4000h),
// then the built-in ones.
static Cls *findCls(const string &n, u16 inst) {
    Module *m = modOf(inst);
    for (Cls *k : classes)
        if (!k->sys && k->mod == m && same(k->name, n)) return k;
    for (Cls *k : classes)
        if (!k->sys && (k->style & 0x4000) && same(k->name, n)) return k;
    for (Cls *k : classes)
        if (k->sys && same(k->name, n)) return k;
    return nullptr;
}

Wnd *createWindow(const string &cn, const string &text, u32 style, u32 ex, int x, int y, int cw, int ch,
    Wnd *parent, u16 menu, u16 inst, u32 param) {
    Cls *k = findCls(cn, inst);
    if (!k) {
        lg("CreateWindow: no class %s", cn.c_str());
        return nullptr;
    }
    Wnd *w = new Wnd;
    do hwndNext += 4;
    while (hwndNext < 0x400 || hwndNext > 0xfff0 || wnds.count(hwndNext));
    w->h = hwndNext;
    w->owner.at(w->h);
    wnds[w->h] = w;
    w->cls = k;
    w->proc = k->proc;
    w->inst = inst;
    w->task = cur;
    w->ex = ex;
    w->text = text;
    w->extra.resize(k->wndX);
    bool kid = (style & (WsChild | WsPopup)) == WsChild;
    if (kid && parent)
        w->parent = parent;
    else {
        w->parent = desk;
        w->owner = parent && parent != desk ? topOf(parent) : nullptr;
    }
    // Neither child nor popup: an overlapped window, which always has a caption.
    if (!(style & (WsChild | WsPopup))) style |= WsCaption | WsClipSib;
    if (style & WsPopup) style |= WsClipSib;
    w->style = style & ~WsVisible;
    int cmd = 5;
    // CW_USEDEFAULT is 8000h, as a signed number -32768. Then y holds the command for ShowWindow, and each
    // new window opens a little further down and to the right.
    static int casc = 0;
    if (!(style & (WsChild | WsPopup))) {
        if (x == -32768) {
            if (y != -32768 && y) cmd = y;
            x = 60 + casc * 24;
            y = 50 + casc * 22;
            casc = (casc + 1) % 8;
        }
        if (cw == -32768) {
            cw = std::min(scrW * 3 / 4, 600);
            ch = std::min(scrH * 3 / 4, 420);
        }
    } else {
        if (x == -32768) x = y = 0;
        if (cw == -32768) cw = ch = 0;
    }
    if (kid)
        w->id = menu;
    else {
        w->menu = menu;
        // Without a menu of its own the window gets that of its class: a name far away, a saved name, or a
        // number.
        if (!menu && HI(k->menu))
            w->menu = loadMenu(k->mod, rname(k->menu));
        else if (!menu && !k->menuName.empty())
            w->menu = loadMenu(k->mod, {true, 0, upper(k->menuName)});
        else if (!menu && LO(k->menu))
            w->menu = loadMenu(k->mod, rid(k->menu));
        if (Menu *m = M(w->menu)) m->bar = true;
    }
    // A new child goes behind its siblings, a new top window in front.
    if (kid)
        w->parent->kids.push_back(w);
    else
        w->parent->kids.insert(w->parent->kids.begin(), w);
    if (kid && k->name == "MDICLIENT") {}
    int px = kid && parent ? parent->cr.l : 0, py = kid && parent ? parent->cr.t : 0;
    w->wr = {px + x, py + y, px + x + std::max(0, cw), py + y + std::max(0, ch)};
    w->normal = w->wr;
    w->cr = w->wr;
    layout++;
    u16 h = w->h;
    // The smallest and largest size hold from the start.
    if ((style & WsThick) || !(style & (WsPopup | WsChild))) {
        MinMax m = minMax(w);
        {
            cw = std::min(std::max(cw, m.tw), std::max(m.Tw, m.tw));
            ch = std::min(std::max(ch, m.th), std::max(m.Th, m.th));
            w->wr.r = w->wr.l + cw;
            w->wr.b = w->wr.t + ch;
        }
        w->normal = w->wr;
    }
    // CREATESTRUCT, 34 bytes, with its fields from last to first of CreateWindowEx. Text and class name
    // follow it on the stack.
    Stack s(34 + 8 + (int)std::min<size_t>(text.size(), 2000) + 1 + cn.size() + 1);
    FP cs = s.p, tp = s.p + 42, cp = tp + std::min<size_t>(text.size(), 2000) + 1;
    pstr(tp, text, 2001);
    pstr(cp, cn);
    w32(cs, param);
    w16(cs + 4, inst);
    w16(cs + 6, menu);
    w16(cs + 8, parent ? parent->h : 0);
    w16(cs + 10, ch);
    w16(cs + 12, cw);
    w16(cs + 14, y);
    w16(cs + 16, x);
    w32(cs + 18, style);
    w32(cs + 22, tp);
    w32(cs + 26, cn[0] == '#' ? (u16)atoi(cn.c_str() + 1) : cp);
    w32(cs + 30, ex);
    // The CBT hook may forbid the window.
    if (hookOf(5)) {
        Stack q(6);
        w32(q.p, cs);
        w16(q.p + 4, 0);
        bool no = cbt(3, h, q.p);
        if (!W(h)) return nullptr;
        if (no) {
            destroyWindow(w);
            return nullptr;
        }
    }
    // 0 from WM_NCCREATE or -1 from WM_CREATE: the program does not want the window.
    if (!sendMsg(w, WM_NCCREATE, 0, cs)) {
        if (W(h)) destroyWindow(w);
        return nullptr;
    }
    if (!W(h)) return nullptr;
    {
        Stack q(28);
        putRc(q.p, w->wr);
        sendMsg(w, WM_NCCALCSIZE, 0, q.p);
        if (!W(h)) return nullptr;
        w->cr = getRc(q.p);
    }
    if (!kid) {
        w->surf = std::make_shared<Surf>(std::max(1, w->wr.w()), std::max(1, w->wr.h()));
        std::fill(w->surf->px.begin(), w->surf->px.end(), 0xffffff);
    }
    if (LO(sendMsg(w, WM_CREATE, 0, cs)) == 0xffff) {
        if (W(h)) destroyWindow(w);
        return nullptr;
    }
    if (!W(h)) return nullptr;
    if (kid) {
        sendSize(w);
        if (!W(h)) return nullptr;
        sendMove(w);
        if (!W(h)) return nullptr;
    } else
        // A top window learns its size when it is first shown.
        w->needSize = true;
    // Unless WS_EX_NOPARENTNOTIFY (4).
    if (kid && !(ex & 4) && w->parent != desk) {
        sendMsg(w->parent, WM_PARENTNOTIFY, WM_CREATE, (u32)w->id << 16 | w->h);
        if (!W(h)) return nullptr;
    }
    // To be born as an icon or in full size: showWindow does that.
    if (style & (WsMin | WsMax)) {
        u32 st = style & (WsMin | WsMax);
        w->style &= ~st;
        if (style & WsVisible)
            cmd = st & WsMin ? 7 : 3;
        else {
            w->style |= 0;
        }
    }
    if (style & WsVisible) showWindow(w, cmd);
    return W(h);
}

// WM_DESTROY goes to parents before their children, WM_NCDESTROY the other way round.
static void destroyTree(Wnd *w) {
    if (w->dead) return;
    sendMsg(w, WM_DESTROY);
    for (Wnd *k : vector<Wnd *>(w->kids))
        if (std::find(w->kids.begin(), w->kids.end(), k) != w->kids.end()) destroyTree(k);
}

// Takes a window out of everything that may point to it. The Wnd object itself stays, marked dead: native
// code higher up may still hold it.
static void freeTree(Wnd *w) {
    for (Wnd *k : vector<Wnd *>(w->kids)) freeTree(k);
    if (!w->dead) sendMsg(w, WM_NCDESTROY);
    w->dead = true;
    if (focus == w) focus = nullptr;
    if (active == w) active = nullptr;
    if (capture == w) capture = nullptr;
    if (caretWnd == w) caretWnd = nullptr;
    if (sysModal == w) sysModal = nullptr;
    timers.erase(
        std::remove_if(timers.begin(), timers.end(), [&](Timer &t) { return t.h == w->h; }), timers.end());
    if (w->task && w->task->u) {
        auto &q = w->task->u->posted;
        q.erase(std::remove_if(q.begin(), q.end(), [&](Msg &m) { return m.hwnd == w->h; }), q.end());
    }
    if (w->ownDC) freeDC(w->ownDC);
    if (!w->child() && w->menu) freeMenu(w->menu);
    if (w->sysmenu) freeMenu(w->sysmenu);
    if (w->host) hostGone(w->h);
    if (w->parent) {
        auto &k = w->parent->kids;
        k.erase(std::remove(k.begin(), k.end(), w), k.end());
    }
    wnds.erase(w->h);
    layout++;
}

void destroyWindow(Wnd *w) {
    if (!w || w == desk || w->dead) return;
    u16 h = w->h;
    if (w->task == cur) {
        cbt(4, h, 0);
        if (W(h) != w) return;
    }
    if (w->child() && !(w->ex & 4) && w->parent != desk)
        sendMsg(w->parent, WM_PARENTNOTIFY, WM_DESTROY, (u32)w->id << 16 | w->h);
    if (!W(h)) return;
    if (w->vis()) showWindow(w, -1);
    if (!W(h)) return;
    // First the windows it owns, then activate its owner or the next one.
    if (!w->child()) {
        for (Wnd *k : vector<Wnd *>(desk->kids))
            if (W(k->h) == k && k->owner == w) destroyWindow(k);
        if (active == w) {
            Wnd *n = nullptr;
            if (w->owner && w->owner->vis()) n = w->owner;
            if (!n)
                for (Wnd *k : desk->kids)
                    if (k != w && k->vis() && k->enabled() && !k->iconic()) {
                        n = k;
                        break;
                    }
            setActive(n);
        }
    }
    if (!W(h)) return;
    destroyTree(w);
    if (W(h)) freeTree(w);
}

void setText(Wnd *w, const string &s) {
    Stack k(s.size() + 2);
    pstr(k.p, s);
    sendMsg(w, WM_SETTEXT, 0, k.p);
}

// A window of another program is not asked: like Windows, we give its title.
string getText(Wnd *w) {
    if (w->task != cur) return w->text;
    int n = LO(sendMsg(w, WM_GETTEXTLENGTH));
    Stack k(std::min(n, 30000) + 2);
    sendMsg(w, WM_GETTEXT, std::min(n, 30000) + 1, k.p);
    return gstr(k.p);
}

// ---- Input
//
// The top window at a point of the screen, or nullptr for the bare desktop.
static Wnd *topAt(int x, int y) {
    for (Wnd *k : desk->kids)
        if (k->vis() && k->wr.has(x, y)) return k;
    return nullptr;
}

// The innermost child at the point. Disabled children let the mouse through to their parent.
static Wnd *childAt(Wnd *w, int x, int y) {
    if (w->iconic() || !w->cr.has(x, y)) return w;
    for (Wnd *k : w->kids)
        if (k->vis() && k->enabled() && k->wr.has(x, y)) {
            if (k->proc == k->cls->proc && k->cls->sys && k->cls->name == "Static" && !k->enabled()) continue;
            return childAt(k, x, y);
        }
    return w;
}

// The close button of a Mac window or quitting the app: SC_CLOSE, as from the system menu.
static void closeAsk(Wnd *w) {
    if (w->enabled())
        postMsg(w->h, WM_SYSCOMMAND, 0xf060, 0);
    else
        beep();
}

// ---- Requests from the Mac for the idle task: start a program, quit, change the mode
static string runText;
static bool wantQuit = false;
static u8 tapped[256]; // keys pressed since a program last asked
static bool wantMode;
static Input modeIn;

// The last click on the bare desktop.
static u32 deskClick;
static int deskX, deskY;
bool classic = false; // classic: one Mac window shows the whole desktop

// When a window opens, moves or goes under the resting pointer, the one that is now below it gets a mouse
// move, as in Windows.
static void pointerRests() {
    static u32 seen;
    static u16 last;
    if (seen == layout) return;
    seen = layout;
    if (capture || !desk) return;
    Wnd *t = topAt(mouseX, mouseY);
    if (!t || t == desk || !t->task || !t->task->u) {
        last = 0;
        return;
    }
    u16 h = childAt(t, mouseX, mouseY)->h;
    if (h == last) return;
    last = h;
    // Raw input carries the top window; hwMsg finds the child later.
    auto &q = t->task->u->hw;
    if (q.empty() || q.back().msg != WM_MOUSEMOVE)
        q.push_back({t->h, WM_MOUSEMOVE, 0, 0, msNow(), (s16)mouseX, (s16)mouseY});
}

// Takes the events of the Mac and gives each to the program it concerns. Runs in whichever program is
// waiting. Meaning of the fields of Input for each kind: x, y the pointer on the screen; a the button (1 is
// the right one) or, for keys, the virtual key + 100h if down; then x is the scan code and y the character.
static void pumpInput() {
    pointerRests();
    Input i;
    while (takeInput(i)) {
        switch (i.kind) {
        case InMove:
        case InDown:
        case InUp: {
            mouseX = i.x;
            mouseY = i.y;
            Wnd *w = capture ? capture : i.hwnd ? W(i.hwnd) : topAt(i.x, i.y);
            if (i.kind != InMove) {
                int vk = i.a == 1 ? 2 : 1;
                async[vk] = i.kind == InDown ? 0x80 : 0;
                if (i.kind == InDown) tapped[vk] = 1;
            }
            if (!w && classic) { // the bare desktop: arrow, and a double click opens the Task List
                if (i.kind == InMove) setCursor(loadIcon(nullptr, rid(32512), true));
                if (i.kind == InDown && i.a != 1) {
                    if (i.time - deskClick < 500 && abs(i.x - deskX) < 5 && abs(i.y - deskY) < 5) {
                        deskClick = 0;
                        runText = "TASKMAN.EXE";
                    } else {
                        deskClick = i.time;
                        deskX = i.x;
                        deskY = i.y;
                    }
                }
                break;
            }
            if (!w || !w->task || !w->task->u) break;
            // An up message has the number after the down message.
            u16 m = i.kind == InMove ? WM_MOUSEMOVE
                                     : (i.a == 1 ? WM_RBUTTONDOWN : WM_LBUTTONDOWN) + (i.kind == InUp);
            auto &q = w->task->u->hw;
            // Several moves in a row become one.
            if (m == WM_MOUSEMOVE && !q.empty() && q.back().msg == WM_MOUSEMOVE &&
                q.back().hwnd == topOf(w)->h) {
                q.back().x = i.x;
                q.back().y = i.y;
            } else
                q.push_back({topOf(w)->h, m, 0, 0, i.time, (s16)i.x, (s16)i.y});
            break;
        }
        case InKey: {
            u8 vk = i.a & 255;
            bool down = i.a & 0x100;
            bool was = async[vk];
            async[vk] = down ? 0x80 : 0;
            if (down) tapped[vk] = 1;
            Wnd *w = focus ? focus : active;
            if (!w || !w->task || !w->task->u) break;
            // lParam while in the queue: character in the low byte, scan code above bit 16, bit 30 "was
            // down".
            w->task->u->hw.push_back({w->h, (u16)(down ? WM_KEYDOWN : WM_KEYUP), vk,
                (u32)(i.x & 0x1ff) << 16 | (was ? 1u << 30 : 0) | (u32)(i.y & 255), i.time, (s16)mouseX,
                (s16)mouseY});
            break;
        }
        case InClose:
            if (Wnd *w = W(i.hwnd)) closeAsk(w);
            break;
        case InActivate:
            if (Wnd *w = W(i.hwnd))
                // FFFFh in the queue of posted messages is our own: "activate this window", done by getMsg in
                // the program the window belongs to.
                if (w != active && !(w->cls->sys && w->cls->name != "#32770") && w->task && w->task->u &&
                    w->enabled())
                    postMsg(w->h, 0xffff, 0, 0);
            break;
        case InDeactivate:
            // The app lost the keyboard: release all keys but the mouse buttons (1, 2). FFFEh in the raw
            // queue ends menus and dragging in every program.
            for (int k = 0; k < 256; k++)
                if (async[k] && k > 2) {
                    async[k] = keys[k] = 0;
                }
            for (Task *t : allTasks())
                if (t->u) t->u->hw.push_back({0, 0xfffe, 0, 0, i.time, 0, 0});
            break;
        case InMode:
            modeIn = i;
            wantMode = true;
            break;
        case InRun: runText = takeRunText(); break;
        case InQuit:
            wantQuit = true;
            for (Wnd *w : vector<Wnd *>(desk->kids))
                if (!w->owner && w->vis()) {
                    closeAsk(w);
                }
            break;
        case InWheel: {
            Wnd *t = W(i.hwnd);
            if (!t) t = topAt(i.x, i.y);
            if (!t) break;
            // The nearest window with a vertical scroll bar scrolls one line for each step.
            Wnd *w = childAt(t, i.x, i.y);
            while (w != desk && !(w->style & WsV)) w = w->parent;
            if (w && w != desk)
                for (int n = 0; n < abs(i.a); n++) postMsg(w->h, WM_VSCROLL, i.a > 0 ? 0 : 1, 0);
            break;
        }
        }
    }
}

// The character of each key that is down, for translateMsg: the Mac has worked it out from the keyboard
// layout.
static u8 chars[256];

// The last click, to recognize a double click.
static u32 clickTime;
static u16 clickWnd;
static int clickX, clickY, clickMsg;

// Turns a raw event into the message for a window, in the program that asked for it: finds the child, asks
// for the hit code, activates, sets the pointer. false: the event is dropped.
static bool hwMsg(Msg &m) {
    if (m.msg == 0xfffe) return false;
    if (m.msg == WM_KEYDOWN || m.msg == WM_KEYUP) {
        u8 vk = m.wp;
        bool down = m.msg == WM_KEYDOWN;
        if (down && (m.lp & 255))
            chars[vk] = m.lp;
        else if (down)
            chars[vk] = 0;
        // Bit 0 of the state changes with each press: Caps Lock and the like.
        keys[vk] = down ? 0x80 | ((keys[vk] ^ 1) & 1) : keys[vk] & 1;
        Wnd *w = focus ? focus : active;
        if (!w) return false;
        // A system key: with Alt but not Ctrl, Alt itself (12h), F10 (79h), or if no window has the focus.
        bool alt = keys[0x12] & 0x80,
             sys = !focus || (alt && !(keys[0x11] & 0x80)) || vk == 0x12 || vk == 0x79;
        m.hwnd = w->h;
        // lParam: repeat count 1, scan code, bit 29 Alt is down, bit 30 was down before, bit 31 released.
        u32 lp = (m.lp & 0x41ff0000) | 1;
        if (alt && vk != 0x12) lp |= 0x20000000;
        if (vk == 0x12 && down) lp |= 0x20000000;
        if (!down) lp |= 0xc0000000;
        m.lp = lp;
        // WM_KEYDOWN becomes WM_SYSKEYDOWN.
        if (sys) m.msg += 4;
        // A WH_KEYBOARD hook that returns nonzero swallows the key.
        if (FP hk = hookOf(2))
            if (LO(callProc(hk, {0, m.wp, HI(m.lp), LO(m.lp)}, cur->inst))) return false;
        return w->task == cur;
    }
    bool dn = m.msg == WM_LBUTTONDOWN || m.msg == WM_RBUTTONDOWN;
    if (m.msg != WM_MOUSEMOVE) keys[m.msg >= WM_RBUTTONDOWN ? 2 : 1] = dn ? 0x80 : 0;
    int x = m.x, y = m.y;
    // wParam of mouse messages: 1 left, 2 right button, 4 Shift, 8 Ctrl.
    u16 wp = (keys[1] & 0x80 ? 1 : 0) | (keys[2] & 0x80 ? 2 : 0) | (keys[0x10] & 0x80 ? 4 : 0) |
             (keys[0x11] & 0x80 ? 8 : 0);
    Wnd *w = capture;
    int ht = 1;
    Wnd *t = W(m.hwnd);
    if (!w) {
        if (!t) return false;
        // A disabled window beeps, and the dialog that disabled it comes to the front.
        if (!t->enabled() || (sysModal && t != sysModal && topOf(t) != sysModal)) {
            if (dn) {
                beep();
                Wnd *p = nullptr;
                for (Wnd *k : desk->kids)
                    if (k->vis() && k->enabled() && k->owner && (k->owner == t || topOf(k->owner) == t)) {
                        p = k;
                        break;
                    }
                if (p) setActive(p);
            }
            return false;
        }
        w = childAt(t, x, y);
        if (w->task != cur) return false;
        ht = (s16)sendMsg(w, WM_NCHITTEST, 0, (u32)(u16)y << 16 | (u16)x);
        // -1 (HTTRANSPARENT) passes the mouse on to the parent.
        while (ht == -1 && w->parent && w->parent != desk) {
            w = w->parent;
            ht = (s16)sendMsg(w, WM_NCHITTEST, 0, (u32)(u16)y << 16 | (u16)x);
        }
        if (dn) {
            // A click in a child is reported to all its parents.
            if (w->child())
                for (Wnd *p = w; p->child() && !(p->ex & 4) && p->parent != desk; p = p->parent)
                    sendMsg(p->parent, WM_PARENTNOTIFY, m.msg,
                        (u32)(u16)(y - p->parent->cr.t) << 16 | (u16)(x - p->parent->cr.l));
            Wnd *tp = topOf(w);
            // WM_MOUSEACTIVATE answers: 1 activate, 2 activate but drop the click, 3 no, 4 no and drop it.
            if (tp != active || w->child()) {
                u16 h = w->h;
                int r = LO(sendMsg(w, WM_MOUSEACTIVATE, tp->h, (u32)m.msg << 16 | (u16)ht));
                if (!W(h)) return false;
                if ((r == 1 || r == 2) && tp != active) setActive(tp);
                if (r == 2 || r == 4) return false;
                if (!W(h)) return false;
            }
        }
        u16 h = w->h;
        sendMsg(w, WM_SETCURSOR, w->h, (u32)m.msg << 16 | (u16)ht);
        if (!W(h)) return false;
    }
    // Double click: the same button, window and place (4 pixels) within half a second. Inside the client area
    // only for classes with CS_DBLCLKS (8).
    if (dn) {
        bool dbl = m.time - clickTime < 500 && clickWnd == w->h && abs(x - clickX) < 5 &&
                   abs(y - clickY) < 5 && clickMsg == m.msg;
        clickTime = dbl ? 0 : m.time;
        clickWnd = w->h;
        clickX = x;
        clickY = y;
        clickMsg = m.msg;
        if (dbl && (ht != 1 || (w->cls->style & 8))) m.msg += 2;
    }
    m.hwnd = w->h;
    // Outside the client area the messages are the WM_NC ones, with the hit code and screen coordinates.
    if (ht != 1) {
        m.msg -= WM_MOUSEMOVE - WM_NCMOUSEMOVE;
        m.wp = ht;
        m.lp = (u32)(u16)y << 16 | (u16)x;
    } else {
        Rc o = w->iconic() ? w->wr : w->cr;
        m.wp = wp;
        m.lp = (u32)(u16)(y - o.t) << 16 | (u16)(x - o.l);
    }
    return true;
}

// The first timer of t that is due. take: start its next interval. lParam is the procedure, if there is one.
static bool timerDue(Task *t, Msg &m, bool take) {
    u32 now = msNow();
    for (auto &k : timers)
        if (k.t == t && (s32)(now - k.next) >= 0) {
            if (take) {
                k.next = now + std::max(k.ms, 10);
                m = {k.h, (u16)(k.sys ? WM_SYSTIMER : WM_TIMER), k.id, k.proc, now, (s16)mouseX, (s16)mouseY};
            }
            return true;
        }
    return false;
}

// Is there anything to do for t? The idle task is the first in the list and has work of its own.
bool taskWants(Task *t) {
    TaskUser *u = t->u;
    if (!u) return false;
    Msg m;
    if (t == allTasks()[0])
        return !u->sent.empty() || !u->posted.empty() || timerDue(t, m, false) || wantMode ||
               !runText.empty() || (wantQuit && allTasks().size() == 1);
    return !u->sent.empty() || !u->posted.empty() || !u->hw.empty() || u->quit || timerDue(t, m, false) ||
           paintNext(desk, t);
}

void setTimer(u16 h, u16 id, int ms, FP proc, bool sys) {
    killTimer(h, id, sys);
    Wnd *w = W(h);
    timers.push_back({h, id, std::max(ms, 10), proc, w ? w->task : cur, msNow() + std::max(ms, 10), sys});
}

void killTimer(u16 h, u16 id, bool sys) {
    timers.erase(std::remove_if(timers.begin(), timers.end(),
                     [&](Timer &t) { return t.h == h && t.id == id && t.sys == sys && (h || t.t == cur); }),
        timers.end());
}

// Milliseconds until the next timer or the next blink, at most 1000.
static int nextTimer() {
    int d = 1000;
    u32 now = msNow();
    for (auto &k : timers) d = std::min<int>(d, std::max<s32>(0, (s32)(k.next - now)));
    if (caretWnd && !caretHide) d = std::min<int>(d, std::max<s32>(0, (s32)(caretNext - now)));
    return d;
}

static void blink() {
    if (caretWnd && !caretHide && (s32)(msNow() - caretNext) >= 0) {
        caretNext = msNow() + 530;
        caretDraw(!caretOn);
    }
}

// The order in which Windows gives out messages: posted, WM_QUIT, input, WM_PAINT, timers. Sent messages are
// answered in between. If there is nothing, other programs run, and only when they have nothing either
// the screen is brought up to date and we sleep.
bool getMsg(Msg &m, u16 h, u16 lo, u16 hi, bool remove, bool wait) {
    TaskUser *u = cur->u;
    auto fits = [&](const Msg &q) {
        if (h && h != 0xffff) {
            Wnd *w = W(q.hwnd), *p = W(h);
            if (!w || !p || !isDesc(w, p)) return false;
        }
        return (!lo && !hi) || (q.msg >= lo && q.msg <= hi);
    };
    // Peeking: one more look after the others ran, then give up. What waits may be outside the range asked
    // for.
    bool looked = false;
    for (;;) {
        pumpInput();
        answerSent();
        blink();
        for (size_t i = 0; i < u->posted.size(); i++) {
            // Our own "activate this window", see pumpInput.
            if (u->posted[i].msg == 0xffff) {
                Wnd *w = W(u->posted[i].hwnd);
                u->posted.erase(u->posted.begin() + i);
                if (w && w->enabled()) setActive(w);
                i = -1;
                continue;
            }
            if (fits(u->posted[i])) {
                m = u->posted[i];
                if (remove) u->posted.erase(u->posted.begin() + i);
                u->last = m;
                return true;
            }
        }
        if (u->quit && u->posted.empty()) {
            m = {0, WM_QUIT, (u16)u->code, 0, msNow(), 0, 0};
            if (remove) u->quit = false;
            return true;
        }
        // Raw input is looked at only if the range includes mouse, keyboard or WM_NC mouse messages (A0h to
        // A9h).
        bool wantHw = (!lo && !hi) || (lo <= WM_RBUTTONDBLCLK && hi >= WM_MOUSEMOVE) ||
                      (lo <= WM_SYSCHAR && hi >= WM_KEYDOWN) || (lo <= 0xa9 && hi >= 0xa0);
        while (wantHw && !u->hw.empty()) {
            Msg q = u->hw.front();
            u->hw.pop_front();
            if (!hwMsg(q)) continue;
            if (!fits(q)) {
                if (lo || hi) continue;
                continue;
            }
            m = q;
            u->last = m;
            // Only peeking: keep it with the posted ones, since it is a finished message now.
            if (!remove) u->posted.push_front(m);
            return true;
        }
        if ((!lo && !hi) || (lo <= WM_PAINT && hi >= WM_PAINT))
            if (Wnd *w = paintNext(desk, cur, true))
                if (!h || isDesc(w, W(h) ? W(h) : w)) {
                    m = {w->h, (u16)(w->iconic() && w->cls->icon ? WM_PAINTICON : WM_PAINT),
                        (u16)(w->iconic() && w->cls->icon ? 1 : 0), 0, msNow(), (s16)mouseX, (s16)mouseY};
                    u->last = m;
                    return true;
                }
        if ((!lo && !hi) || (lo <= WM_SYSTIMER && hi >= WM_TIMER))
            if (timerDue(cur, m, false)) {
                Msg q;
                timerDue(cur, q, remove);
                if (!remove) {
                    u32 now = msNow();
                    for (auto &k : timers)
                        if (k.t == cur && (s32)(now - k.next) >= 0) {
                            q = {k.h, (u16)(k.sys ? WM_SYSTIMER : WM_TIMER), k.id, k.proc, now, (s16)mouseX,
                                (s16)mouseY};
                            break;
                        }
                }
                m = q;
                u->last = m;
                return true;
            }
        cur->ready = !wait;
        bool sw = switchTasks();
        cur->ready = true;
        if (sw) {
            if (!wait) {
                pumpInput();
                if (looked || !taskWants(cur)) return false;
                looked = true;
            }
            continue;
        }
        if (!wait) {
            present();
            if (headless) hostScript();
            // A program that peeks without end gets 1 ms of sleep after 200 looks within the same
            // millisecond.
            static u32 lastT = 0, spins = 0;
            if (msNow() == lastT) {
                if (++spins > 200) {
                    rest(1);
                    spins = 0;
                }
            } else {
                lastT = msNow();
                spins = 0;
            }
            return false;
        }
        present(true);
        rest(nextTimer());
    }
}

// A timer with a procedure calls that one, with the time in place of lParam.
u32 dispatchMsg(const Msg &m) {
    if ((m.msg == WM_TIMER || m.msg == WM_SYSTIMER) && HI(m.lp))
        return callProc(m.lp, {m.hwnd, m.msg, m.wp, HI(m.time), LO(m.time)}, cur->inst);
    Wnd *w = W(m.hwnd);
    if (!w) return 0;
    u32 r = sendMsg(w, m.msg, m.wp, m.lp);
    // A window that does not call BeginPaint would get WM_PAINT for ever. After 20 in a row we call it
    // painted.
    if (m.msg == WM_PAINT && W(m.hwnd) && !w->upd.empty() && w->task == cur) {
        static u16 lastW;
        static int n;
        if (lastW == m.hwnd ? ++n > 20 : (lastW = m.hwnd, n = 0, false)) {
            w->upd = {};
            w->erase = false;
        }
    }
    return r;
}

// Makes WM_CHAR (WM_SYSCHAR) and puts it first in the queue.
void translateMsg(const Msg &m) {
    if (m.msg != WM_KEYDOWN && m.msg != WM_SYSKEYDOWN) return;
    u8 ch = chars[m.wp & 255];
    // With Ctrl: letters give 1 to 26, Enter 10, Backspace 127, [ \ ] give 27 to 29.
    if (keys[0x11] & 0x80 && !(keys[0x12] & 0x80)) {
        if (m.wp >= 'A' && m.wp <= 'Z')
            ch = m.wp - 64;
        else if (m.wp == 13)
            ch = 10;
        else if (m.wp == 8)
            ch = 127;
        else if (m.wp == 0xdb)
            ch = 27;
        else if (m.wp == 0xdc)
            ch = 28;
        else if (m.wp == 0xdd)
            ch = 29;
        else
            ch = 0;
    }
    if (!ch) return;
    cur->u->posted.push_front({m.hwnd, (u16)(m.msg + 2), ch, m.lp, m.time, m.x, m.y});
}

// The next raw event for our own loops: menus, scroll bars, dragging. It does not go through hwMsg, so m.hwnd
// is the top window and x, y are on the screen; FFFEh means stop. ms: how long to wait, -1 without end;
// false: the time is over or a timer has run. Painting and timers go on meanwhile.
bool waitHw(Msg &m, int ms) {
    TaskUser *u = cur->u;
    u32 t0 = msNow();
    for (;;) {
        pumpInput();
        answerSent();
        blink();
        if (!u->hw.empty()) {
            m = u->hw.front();
            u->hw.pop_front();
            if (m.msg == WM_KEYDOWN || m.msg == WM_KEYUP) {
                u8 vk = m.wp;
                bool d = m.msg == WM_KEYDOWN;
                keys[vk] = d ? 0x80 | ((keys[vk] ^ 1) & 1) : keys[vk] & 1;
                m.lp &= 255;
            } else if (m.msg != WM_MOUSEMOVE && m.msg < 0xfffe)
                keys[m.msg >= WM_RBUTTONDOWN ? 2 : 1] =
                    m.msg == WM_LBUTTONDOWN || m.msg == WM_RBUTTONDOWN ? 0x80 : 0;
            return true;
        }
        if (Wnd *w = paintNext(desk, cur, true)) {
            dispatchMsg(
                {w->h, (u16)(w->iconic() && w->cls->icon ? WM_PAINTICON : WM_PAINT), 0, 0, msNow(), 0, 0});
            // As in dispatchMsg: do not paint the same window for ever.
            if (!w->dead) {
                static int guard;
                if (!w->upd.empty() && ++guard > 50) {
                    w->upd = {};
                    guard = 0;
                }
            }
            continue;
        }
        Msg q;
        if (timerDue(cur, q, true)) {
            dispatchMsg(q);
            if (ms >= 0) return false;
            continue;
        }
        if (ms >= 0 && msNow() - t0 >= (u32)ms) return false;
        cur->ready = false;
        bool s = switchTasks();
        cur->ready = true;
        if (s) continue;
        present(true);
        rest(ms >= 0 ? std::min(nextTimer(), std::max(1, ms - (int)(msNow() - t0))) : nextTimer());
    }
}

// ---- Moving and sizing with the mouse, buttons of the caption
//
// Moves (ht 2) or sizes (ht 10 to 17) a window until the button is released. x0, y0: where it was pressed.
// Esc puts it back. It has a message loop of its own, and the program sees each step.
static void dragWindow(Wnd *w, int ht, int x0, int y0) {
    u16 h = w->h;
    Rc r0 = w->wr;
    MinMax mm = minMax(w);
    int px = w->parent == desk ? 0 : w->parent->cr.l, py = w->parent == desk ? 0 : w->parent->cr.t;
    (void)px;
    (void)py;
    Msg m;
    capture = w;
    bool moved = false;
    bool host = false;
    while (W(h) && waitHw(m)) {
        if (m.msg == 0xfffe) break;
        if (m.msg == WM_KEYDOWN && m.wp == 27) {
            setPos(w, 0, r0, 0x14);
            break;
        }
        if (m.msg == WM_LBUTTONUP) break;
        if (m.msg != WM_MOUSEMOVE) continue;
        // A child stays inside its parent: the pointer counts only there.
        if (w->parent && w->parent != desk) {
            Rc c = w->parent->cr;
            m.x = std::max(c.l, std::min<int>(m.x, c.r - 1));
            m.y = std::max(c.t, std::min<int>(m.y, c.b - 1));
        }
        int dx = m.x - x0, dy = m.y - y0;
        // The first 2 pixels do not count, so that a click is not a move.
        if (!moved && abs(dx) < 3 && abs(dy) < 3 && ht == 2) continue;
        moved = true;
        // From now on the Mac moves the picture itself, straight with the mouse; we follow.
        if (ht == 2 && w->parent == desk && !host) {
            host = true;
            hostDrag(h, x0 - r0.l, y0 - r0.t);
        }
        Rc r = r0;
        if (ht == 2)
            r = r.off(dx, dy);
        else {
            bool L = ht == 10 || ht == 13 || ht == 16, R = ht == 11 || ht == 14 || ht == 17,
                 T = ht == 12 || ht == 13 || ht == 14, B = ht == 15 || ht == 16 || ht == 17;
            if (L) r.l = std::min(r.l + dx, r.r - mm.tw);
            if (R) r.r = std::max(r.r + dx, r.l + mm.tw);
            if (T) r.t = std::min(r.t + dy, r.b - mm.th);
            if (B) r.b = std::max(r.b + dy, r.t + mm.th);
        }
        if (!(r == w->wr)) {
            setPos(w, 0, r, 0x14);
            if (!W(h)) break;
            // Remember where the user has put the icon.
            if (w->iconic()) {
                w->minX = r.l - px;
                w->minY = r.t - py;
            }
            updateWindow(w);
            if (w->parent != desk) updateWindow(w->parent);
        }
    }
    if (host) {
        hostDrag(0, 0, 0);
        extern void presentAgain();
        presentAgain();
    }
    if (capture == w) capture = nullptr;
    if (W(h) && !moved && w->iconic()) { // one click opens the menu of an icon, two restore it
        bool two = false;
        u32 t0 = msNow();
        int left;
        while ((left = 400 - (int)(msNow() - t0)) > 0 && waitHw(m, left)) {
            if (m.msg == WM_LBUTTONDOWN || m.msg == WM_LBUTTONDBLCLK) two = true;
            if (two && m.msg == WM_LBUTTONUP) break;
            if (m.msg == 0xfffe || m.msg == WM_KEYDOWN) return;
        }
        if (!W(h)) return;
        if (two)
            sendMsg(w, WM_SYSCOMMAND, 0xf120);
        else
            trackMenu(w, sysMenuOf(w), w->wr.l, w->wr.t, 3);
    }
}

// The button went down outside the client area. Most of it becomes a WM_SYSCOMMAND, so that programs can
// catch it. true: something was done.
bool ncDown(Wnd *w, int ht, int x, int y, bool dbl) {
    u16 h = w->h;
    // Double click: the system menu box closes, the caption restores or maximizes.
    if (dbl && (ht == 2 || ht == 3)) {
        sendMsg(w, WM_SYSCOMMAND,
            ht == 3 && !w->iconic()      ? 0xf060
            : w->style & (WsMin | WsMax) ? 0xf120
            : w->style & WsMaxBox        ? 0xf030
                                         : 0xf000,
            (u32)(u16)y << 16 | (u16)x);
        return true;
    }
    switch (ht) {
    case 2:
        if (w->style & WsMax) return true;
        sendMsg(w, WM_SYSCOMMAND, 0xf012, (u32)(u16)y << 16 | (u16)x);
        return true;
    case 3: sendMsg(w, WM_SYSCOMMAND, 0xf093, (u32)(u16)y << 16 | (u16)x); return true;
    case 5: sendMsg(w, WM_SYSCOMMAND, 0xf095, (u32)(u16)y << 16 | (u16)x); return true;
    case 6:
    case 7: trackScroll(w, ht - 6, x, y); return true;
    // Minimize and maximize work when the button is released over them. `in`: the pointer is over it now.
    case 8:
    case 9: {
        capture = w;
        w->hot = ht;
        ncPaint(w);
        Msg m;
        bool in = true;
        while (waitHw(m)) {
            if (m.msg == 0xfffe || m.msg == WM_LBUTTONUP) break;
            if (m.msg == WM_MOUSEMOVE) {
                bool n = ncHit(w, m.x, m.y) == ht;
                if (n != in) {
                    in = n;
                    w->hot = in ? ht : 0;
                    ncPaint(w);
                }
            }
        }
        capture = nullptr;
        if (!W(h)) return true;
        w->hot = 0;
        ncPaint(w);
        if (in)
            sendMsg(w, WM_SYSCOMMAND,
                ht == 8            ? 0xf020
                : w->style & WsMax ? 0xf120
                                   : 0xf030,
                (u32)(u16)y << 16 | (u16)x);
        return true;
    }
    default:
        if (ht >= 10 && ht <= 17) {
            sendMsg(w, WM_SYSCOMMAND, 0xf000 + ht - 9, (u32)(u16)y << 16 | (u16)x);
            return true;
        }
    }
    return false;
}

// The commands of the system menu. The low four bits are extra information: for sizing the edge (hit code
// minus 9), so the test ignores them.
//   F000h size       F030h maximize          F080h horizontal bar   F120h restore
//   F010h move       F060h close             F090h menu by mouse    F130h Task List
//   F020h minimize   F070h vertical bar      F100h menu by key
// With the mouse: F012h move, F093h system menu box, F095h menu bar.
void sysCommand(Wnd *w, u16 cmd, u32 lp) {
    int x = (s16)LO(lp), y = (s16)HI(lp);
    switch (cmd & 0xfff0) {
    case 0xf000:
        if (cmd & 15) dragWindow(w, (cmd & 15) + 9, x, y);
        break;
    case 0xf010:
        // Chosen in the menu: put the pointer on the caption, from where the user can drag.
        if (cmd == 0xf010 || cmd == 0xf011) {
            hostWarp((w->wr.l + w->wr.r) / 2, w->wr.t + 10);
            break;
        }
        dragWindow(w, cmd & 0xf ? 2 : 2, x, y);
        break;
    case 0xf020: showWindow(w, 6); break;
    case 0xf030: showWindow(w, 3); break;
    case 0xf120: showWindow(w, 9); break;
    case 0xf060: sendMsg(w, WM_CLOSE); break;
    case 0xf070:
    case 0xf080: trackScroll(w, (cmd & 0xfff0) == 0xf070, x, y); break;
    case 0xf090:
        if (w->iconic())
            trackMenu(w, sysMenuOf(w), w->wr.l, w->wr.t, 3);
        else
            trackMenu(w, w->menu, x, y, cmd == 0xf093 ? 1 : 0);
        break;
    case 0xf100: trackMenu(w, w->menu, 0, 0, 2, LO(lp)); break;
    case 0xf130: {
        int e = 0;
        (void)e;
        if (!findModule("TASKMAN")) winExec("taskman.exe", 1);
        break;
    }
    }
}

// ---- DefWindowProc
//
// What Windows does with a message that the program does not handle.
u32 defWindow(Wnd *w, u16 msg, u16 wp, u32 lp) {
    switch (msg) {
    case WM_NCCREATE: return 1;
    case WM_NCCALCSIZE: {
        Rc q = getRc(lp);
        // The right or lower edge has gone beyond 32767 and came back negative.
        if (q.r < q.l) q.r += 65536;
        if (q.b < q.t) q.b += 65536;
        putRc(lp, clientOf(w, q));
        return 0;
    }
    case WM_NCHITTEST: return ncHit(w, (s16)LO(lp), (s16)HI(lp));
    case WM_NCPAINT: ncPaint(w); return 0;
    // 1: go on. The caption changes its color.
    case WM_NCACTIVATE:
        w->act = wp;
        if (w->iconic())
            invalidate(w);
        else
            ncPaint(w);
        return 1;
    case WM_SETTEXT:
        w->text = gstr(lp);
        if (w->iconic())
            invalidate(w);
        else if (caption(w))
            ncPaint(w);
        return 1;
    case WM_GETTEXT: {
        string s = w->text;
        pstr(lp, s, wp);
        return wp ? std::min<int>(s.size(), wp - 1) : 0;
    }
    case WM_GETTEXTLENGTH: return w->text.size();
    case WM_PAINT: {
        Rc r;
        u16 h = beginPaint(w, r);
        endPaint(w, h);
        return 0;
    }
    case WM_PAINTICON: {
        Rc r;
        u16 h = beginPaint(w, r);
        drawIconWnd(w, h);
        endPaint(w, h);
        return 0;
    }
    case WM_ERASEBKGND:
    case WM_ICONERASEBKGND: {
        DC *d = dcOf(wp);
        if (!d) return 0;
        // On the desktop an icon has no background: FF00FEh (here 00BBGGRR) is made see-through later.
        if (w->iconic()) {
            if (w->parent == desk)
                fillRect(d, {0, 0, 4000, 4000}, 0xfe00ff);
            else
                fillRect(d, {0, 0, 4000, 4000}, sysColor(12));
            return 1;
        }
        u16 b = w->cls->brush;
        // A brush up to 21 is a system color plus 1.
        if (!b) return 0;
        OP br = obj(b <= 21 ? sysBrush(b - 1) : b, OBrush);
        if (!br) return 0;
        Rc r = w->cr.off(-w->cr.l, -w->cr.t);
        int x0 = d->vox, bx = d->bx, by = d->by;
        (void)x0;
        fillBrush(d, r, br);
        d->bx = bx;
        d->by = by;
        return 1;
    }
    // Keep the size within the limits of WM_GETMINMAXINFO. Offsets 8, 10, 12: width, height, flags.
    case WM_WINDOWPOSCHANGING:
        if (!(r16(lp + 12) & 1) && ((w->style & WsThick) || !(w->style & (WsPopup | WsChild)))) {
            u16 h = w->h;
            MinMax m = minMax(w);
            if (W(h) == w && !w->iconic() && !(w->style & WsMax)) {
                w16(lp + 8, std::max(std::min<int>((s16)r16(lp + 8), m.Tw), m.tw));
                w16(lp + 10, std::max(std::min<int>((s16)r16(lp + 10), m.Th), m.th));
            }
        }
        return 0;
    // The older messages come from here: a program that handles this one gets no WM_MOVE and WM_SIZE.
    case WM_WINDOWPOSCHANGED: {
        u16 f = r16(lp + 12);
        u16 h = w->h;
        if (!(f & 2)) sendMove(w);
        if (W(h) && !(f & 1)) sendSize(w);
        return 0;
    }
    case WM_CLOSE: destroyWindow(w); return 0;
    case WM_QUERYOPEN:
    case WM_QUERYENDSESSION: return 1;
    case WM_SHOWWINDOW: return 0;
    case WM_ACTIVATE:
        if (wp && !w->iconic()) setFocus(w);
        return 0;
    // The parent decides first. 1: activate.
    case WM_MOUSEACTIVATE:
        if (w->child() && w->parent != desk) {
            int r = LO(sendMsg(w->parent, msg, wp, lp));
            if (r) return r;
        }
        return 1;
    // The parent may set the pointer first. For the edges k has the arrows by hit code: 32644 left and right,
    // 32645 up and down, 32642 and 32643 the two diagonals; 32512 is the normal arrow.
    case WM_SETCURSOR: {
        if (w->child() && w->parent != desk)
            if (LO(sendMsg(w->parent, msg, wp, lp))) return 1;
        int ht = (s16)LO(lp);
        static const u16 k[9] = {32512, 32644, 32644, 32645, 32642, 32643, 32645, 32643, 32642};
        if (ht == 1) {
            if (w->cls && W(wp)) setCursor(W(wp)->cls->cursor);
            return 0;
        }
        setCursor(
            loadIcon(nullptr, rid(ht >= 10 && ht <= 17 && !(w->style & WsMax) ? k[ht - 9] : 32512), true));
        return 1;
    }
    case WM_NCLBUTTONDOWN: ncDown(w, wp, (s16)LO(lp), (s16)HI(lp), false); return 0;
    case WM_NCLBUTTONDBLCLK: ncDown(w, wp, (s16)LO(lp), (s16)HI(lp), wp == 2 || wp == 3); return 0;
    case WM_SYSCOMMAND: sysCommand(w, wp, lp); return 0;
    // Off: nothing is drawn, the old picture stays. On: visible again.
    case WM_SETREDRAW:
        if (!wp) {
            if (w->parent != desk) w->style &= ~WsVisible;
        } else if (!w->vis()) {
            w->style |= WsVisible;
            layout++;
        }
        return 0;
    case WM_CANCELMODE:
        if (capture == w) capture = nullptr;
        return 0;
    case WM_CTLCOLOR: {
        DC *d = dcOf(wp);
        if (!d) return 0;
        // Scroll bars (5) have the color of the bar, everything else that of a window.
        if (HI(lp) == 5) return sysBrush(0);
        d->text = sysColor(8);
        d->bk = sysColor(5);
        return sysBrush(5);
    }
    case WM_SYSKEYDOWN: {
        // Alt alone opens the menu when it is released; -1 remembers that. F10 (79h) opens it at once.
        if (wp == 0x12 || wp == 0x79) {
            w->hot = -1;
            if (wp == 0x79) {
                w->hot = 0;
                postMsg(topOf(w)->h, WM_SYSCOMMAND, 0xf100, 0);
            }
            return 0;
        }
        w->hot = 0;
        topOf(w)->hot = 0;
        // Alt+F4 (73h), unless the class has CS_NOCLOSE (200h).
        if (wp == 0x73 && (lp & 0x20000000)) {
            if (!(topOf(w)->cls->style & 0x200)) postMsg(topOf(w)->h, WM_SYSCOMMAND, 0xf060, 0);
        }
        // Alt+Tab: the program window furthest back comes to the front, with the popup it had active.
        if (wp == 9 && (lp & 0x20000000)) {
            vector<Wnd *> v;
            for (Wnd *k : desk->kids)
                if (k->vis() && !k->owner && k->task != allTasks()[0]) v.push_back(k);
            Wnd *t = topOf(w);
            while (t->owner) t = topOf(t->owner);
            size_t i = std::find(v.begin(), v.end(), t) - v.begin();
            if (v.size() > 1) {
                Wnd *n = v.back();
                (void)i;
                Wnd *p = n->lastPopup ? W(n->lastPopup) : n;
                if (n->iconic()) postMsg(n->h, WM_SYSCOMMAND, 0xf120, 0);
                setActive(p && p->enabled() ? p : n);
            }
        }
        return 0;
    }
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (wp == 0x12 && w->hot == -1) {
            w->hot = 0;
            Wnd *t = topOf(w);
            postMsg(t->h, WM_SYSCOMMAND, 0xf100, 0);
        }
        return 0;
    case WM_SYSCHAR:
        w->hot = 0;
        if (wp == 13 && w->iconic()) {
            postMsg(w->h, WM_SYSCOMMAND, 0xf120, 0);
            return 0;
        }
        // Tab, Enter and Esc are no menu letters.
        if (wp == 9 || wp == 13 || wp == 27) return 0;
        if (wp == ' ' && w->child()) {
            sendMsg(w->parent, msg, wp, lp);
            return 0;
        }
        // Alt with a letter: SC_KEYMENU, the letter goes along.
        postMsg(topOf(w)->h, WM_SYSCOMMAND, 0xf100, wp);
        return 0;
    case WM_VKEYTOITEM:
    case WM_CHARTOITEM: return (u32)-1;
    case WM_GETDLGCODE: return 0;
    case WM_QUERYDRAGICON: return w->cls->icon;
    case WM_COMPAREITEM: return 0;
    }
    return 0;
}

API(USER, DefWindowProc, "wwwl") {
    Wnd *w = W(a[0]);
    return w ? defWindow(w, a[1], a[2], a[3]) : 0;
}

// ---- Cursors and icons
//
// Both are a block of global memory, laid out as in Windows because programs read it:
//   0 hot spot x, y   4 width, height   8 bytes per row of the AND picture   10 planes   11 bits per pixel
//   12 AND picture (1 bit per pixel), then XOR picture
// A pixel becomes (screen AND a) XOR x. Rows are padded to 16 bits.

// `an`, `xo`: the two pictures. The XOR picture has 1 or 24 bits, blue first. Returns the handle.
static u16 makeIcon(const Surf &an, const Surf &xo, int hx, int hy, u16 owner) {
    int w = an.w, h = an.h, p1 = (w + 15) / 16 * 2, p2 = xo.mono ? p1 : (w * 3 + 1) & ~1;
    u16 g = galloc(2, 12 + (p1 + p2) * h, owner);
    u8 *q = gp(glock(g), 0);
    s16 v[5] = {(s16)hx, (s16)hy, (s16)w, (s16)h, (s16)p1};
    memcpy(q, v, 10);
    q[10] = 1;
    q[11] = xo.mono ? 1 : 24;
    q += 12;
    for (int y = 0; y < h; y++, q += p1)
        for (int x = 0; x < w; x++)
            if (const_cast<Surf &>(an).row(y)[x]) q[x >> 3] |= 128 >> (x & 7);
    for (int y = 0; y < h; y++, q += p2)
        for (int x = 0; x < w; x++) {
            u32 c0 = const_cast<Surf &>(xo).row(y)[x];
            if (xo.mono) {
                if (c0) q[x >> 3] |= 128 >> (x & 7);
            } else {
                q[x * 3] = c0;
                q[x * 3 + 1] = c0 >> 8;
                q[x * 3 + 2] = c0 >> 16;
            }
        }
    return g;
}

// The other way: reads such a block into two pictures. They belong to `hold`, not to the caller. false: not
// an icon, or a size that cannot be right.
static bool iconBits(u16 h, Surf *&an, Surf *&xo, int &hx, int &hy) {
    static std::map<u16, std::array<std::shared_ptr<Surf>, 2>> hold;
    FP p = glock(h);
    if (!p || gsize(h) < 12) return false;
    u8 *q = gp(p, 0);
    s16 v[5];
    memcpy(v, q, 10);
    int w = v[2], ht = v[3], p1 = v[4], bpp = q[11] * q[10];
    hx = v[0];
    hy = v[1];
    if (w <= 0 || ht <= 0 || w > 256 || ht > 256 || p1 < w / 8) return false;
    int p2 = ((w * q[11] + 15) / 16 * 2) * q[10];
    if (gsize(h) < (u32)(12 + (p1 + p2) * ht)) return false;
    auto A = std::make_shared<Surf>(w, ht, true), X = std::make_shared<Surf>(w, ht, bpp == 1);
    q += 12;
    for (int y = 0; y < ht; y++, q += p1)
        for (int x = 0; x < w; x++) A->row(y)[x] = q[x >> 3] >> (7 - (x & 7)) & 1 ? 0xffffff : 0;
    for (int y = 0; y < ht; y++, q += p2)
        for (int x = 0; x < w; x++) {
            u32 c0 = 0;
            if (bpp == 1)
                c0 = q[x >> 3] >> (7 - (x & 7)) & 1 ? 0xffffff : 0;
            else if (bpp == 24)
                c0 = q[x * 3 + 2] << 16 | q[x * 3 + 1] << 8 | q[x * 3];
            X->row(y)[x] = c0;
        }
    if (hold.size() > 200) hold.clear();
    hold[h] = {A, X};
    an = A.get();
    xo = X.get();
    return true;
}

// Makes the block from a resource: a DIB that is twice as high as the icon, first the XOR picture with
// colors, then the AND picture with 1 bit. A cursor has its hot spot in front, two words.
static u16 iconFrom(const u8 *d, bool cursor, u16 owner) {
    int hx = 0, hy = 0;
    if (cursor) {
        hx = d[0] | d[1] << 8;
        hy = d[2] | d[3] << 8;
        d += 4;
    }
    u32 n;
    memcpy(&n, d, 4);
    vector<u8> hd(d, d + dibColors(d));
    bool mono = false;
    int w, h, bpp;
    const u8 *bits = d + hd.size();
    // The header of OS/2 has 12 bytes with 16-bit sizes. Correct the height in the copy hd.
    if (n == 12) {
        w = d[4] | d[5] << 8;
        h = (d[6] | d[7] << 8) / 2;
        bpp = d[10];
        hd[6] = h;
        hd[7] = h >> 8;
    } else {
        memcpy(&w, d + 4, 4);
        memcpy(&h, d + 8, 4);
        h /= 2;
        bpp = d[14];
        memcpy(&hd[8], &h, 4);
    }
    auto x = dibSurf(hd.data(), bits, nullptr, 0, &mono);
    if (!x) return 0;
    x->mono = bpp == 1;
    // A header for the AND picture: 40 bytes, 1 bit per pixel, colors black and white.
    u8 mh[48] = {40};
    memcpy(mh + 4, &w, 4);
    memcpy(mh + 8, &h, 4);
    mh[12] = 1;
    mh[14] = 1;
    memset(mh + 44, 255, 3);
    auto m = dibSurf(mh, bits + ((w * bpp + 31) / 32) * 4 * h, nullptr, 0);
    m->mono = true;
    // An icon has its hot spot in the middle.
    if (!cursor) {
        hx = w / 2;
        hy = h / 2;
    }
    return makeIcon(*m, *x, hx, hy, owner);
}

// Chooses from a group of icons the picture nearest to 32 pixels and 16 colors; of a group of cursors the
// first. A group is 6 bytes with the count at the end, then 14 bytes for each picture: width, height, number
// of colors, ..., and the resource number at offset 12, which is returned.
static int bestIcon(const u8 *g, bool cursor) {
    int cnt = g[4] | g[5] << 8, best = 0, sc = 1 << 30;
    for (int i = 0; i < cnt; i++) {
        const u8 *e = g + 6 + i * 14;
        int s = 0;
        if (!cursor) {
            int w = e[0], colors = e[2] ? e[2] : 256;
            s = abs(w - 32) * 100 + abs(colors - 16);
        }
        if (s < sc) {
            sc = s;
            best = i;
        }
    }
    return (g + 6 + best * 14)[12] | (g + 6 + best * 14)[13] << 8;
}

// Resource types: 12, 14 group of cursors and icons; 1, 3 the pictures. The same resource always gives the
// same handle, as long as its memory exists.
u16 loadIcon(Module *m, const RName &n, bool cursor) {
    static std::map<std::pair<Module *, string>, u16> cache;
    if (!m) m = findModule("DISPLAY");
    string key = (cursor ? "c" : "i") + (n.named ? n.s : "#" + std::to_string(n.id));
    auto it = cache.find({m, key});
    if (it != cache.end() && gsize(it->second)) return it->second;
    const u8 *g = resData(m, findRes(m, rid(cursor ? 12 : 14), n));
    if (!g) return 0;
    int id = bestIcon(g, cursor);
    const u8 *d = resData(m, findRes(m, rid(cursor ? 1 : 3), rid(id)));
    if (!d) return 0;
    return cache[{m, key}] = iconFrom(d, cursor, m->h);
}

void drawIcon(DC *d, int x, int y, u16 h) {
    Surf *a, *b;
    int hx, hy;
    if (iconBits(h, a, b, hx, hy)) maskDraw(d, x, y, a, b);
}

void setCursor(u16 h) {
    if (h == curCursor) return;
    curCursor = h;
    if (!h) return;
    Surf *a, *b;
    int hx, hy;
    if (!iconBits(h, a, b, hx, hy)) return;
    auto p = std::make_shared<vector<u32>>(32 * 32, 0);
    for (int y = 0; y < std::min(32, a->h); y++)
        for (int x = 0; x < std::min(32, a->w); x++) {
            u32 A = a->row(y)[x], X = b->row(y)[x];
            // Black on white, see-through (AND 1, XOR 0) or inverted. The Mac's pointer cannot invert: use
            // black.
            (*p)[y * 32 + x] = A ? (X ? 0xff000000 : 0) : 0xff000000 | X;
        }
    hostCursor(p, hx, hy);
}

// ---- Showing the windows on the Mac
//
// Fills the desktop picture: background color and wallpaper from [desktop] in WIN.INI. "(None)" means none.
void drawDesktop() {
    if (screenSurf->w != scrW || screenSurf->h != scrH) screenSurf = std::make_shared<Surf>(scrW, scrH);
    Surf &s = *screenSurf;
    std::fill(s.px.begin(), s.px.end(), swapRB(cols[1]));
    s.dirty = true;
    string f = iniGet("WIN.INI", "desktop", "Wallpaper", ""), p;
    if (f.empty() || f[0] == '(') return;
    if (f.find('\\') == string::npos) f = "C:\\WINDOWS\\" + f;
    if (!hostPath(f, p)) return;
    FILE *q = fopen(p.c_str(), "rb");
    if (!q) return;
    vector<u8> b;
    u8 t[65536];
    size_t n;
    while ((n = fread(t, 1, sizeof t, q))) b.insert(b.end(), t, t + n);
    fclose(q);

    // A .BMP: "BM", at 10 where the pixels start, at 14 the DIB header: size, width, height, planes, bits (at
    // 28), compression.
    if (b.size() < 54 || b[0] != 'B' || b[1] != 'M') return;
    u32 off;
    memcpy(&off, &b[10], 4);
    u32 hs;
    memcpy(&hs, &b[14], 4);
    if (off >= b.size() || hs < 40) return;
    int bw, bh;
    u32 comp;
    memcpy(&bw, &b[18], 4);
    memcpy(&bh, &b[22], 4);
    memcpy(&comp, &b[30], 4);
    int bpp = b[28];
    if (bw <= 0 || bh <= 0 || bw > 16384 || bh > 16384) return;
    // The size can be checked only without compression; some spare bytes are behind the data for the rest.
    if (!comp && off + (size_t)((bw * bpp + 31) / 32) * 4 * bh > b.size()) return;
    b.resize(b.size() + 65536);
    auto m = dibSurf(&b[14], &b[off], nullptr, 0);
    if (!m || !m->w || !m->h) return;
    bool tile = atoi(iniGet("WIN.INI", "desktop", "TileWallPaper", "0").c_str());
    int ox = tile ? 0 : (scrW - m->w) / 2, oy = tile ? 0 : (scrH - m->h) / 2;
    for (int y = 0; y < scrH; y++)
        for (int x = 0; x < scrW; x++) {
            int X = x - ox, Y = y - oy;
            if (tile) {
                X %= m->w;
                Y %= m->h;
            }
            if (X >= 0 && Y >= 0 && X < m->w && Y < m->h) s.row(y)[x] = m->row(Y)[X];
        }
}

// sceneReset: send the Mac all pictures again. sceneAgain: send all places again.
static bool sceneReset = true, sceneAgain;

// Carries out InMode: changes between seamless and classic, or changes the size of the desktop. Windows that
// no longer fit are moved back onto it.
static void switchMode() {
    wantMode = false;
    bool to = !modeIn.hwnd;
    if (to != classic) {
        sceneReset = true;
        if (classic) hostGone(0);
        for (Wnd *w : desk->kids)
            if (w->host) {
                hostGone(w->h);
                w->host = false;
            }
        classic = to;
    }
    int ow = scrW, oh = scrH;
    scrW = modeIn.x;
    scrH = modeIn.y;
    desk->wr = desk->cr = {0, 0, scrW, scrH};
    layout++;
    drawDesktop();
    if (ow == scrW && oh == scrH) return;
    vector<u16> hs;
    for (Wnd *w : desk->kids)
        if (w->surf || w->vis()) hs.push_back(w->h);
    for (u16 h : hs) {
        Wnd *w = W(h);
        if (!w || w->parent != desk) continue;
        auto inside = [&](Rc r) {
            int dx = 0, dy = 0;
            if (r.r > scrW) dx = std::max(scrW - r.r, -r.l);
            if (r.b > scrH) dy = std::max(scrH - r.b, -r.t);
            if (dx > 0) dx = 0;
            if (dy > 0) dy = 0;
            return r.off(dx, dy);
        };
        // The place to return to must fit as well.
        if (w->style & (WsMin | WsMax)) w->normal = inside(w->normal);
        Rc r = w->wr;
        if (w->iconic()) {
            w->minX = -1;
            r = iconPlace(w);
        } else if (w->style & WsMax) {
            // Maximized windows and icons get the place they would have on a new screen.
            MinMax m = minMax(w);
            if (!W(h)) continue;
            r = {m.mx, m.my, m.mx + m.mw, m.my + m.mh};
        } else
            r = inside(r);
        if (!(r == w->wr)) setPos(w, 0, r, 0x14);
    }
}

// The classic desktop goes to the Mac as separate pictures, one for each window: a window that only moved
// needs no new picture. `shown` is what was sent last (size, then handle and place of each window), `sent`
// whose picture.
static void presentDesk() {
    static vector<int> shown;
    static std::map<u16, std::shared_ptr<Surf>> sent;
    if (sceneReset) sent.clear();
    if (sceneReset || sceneAgain) shown.clear();
    sceneAgain = false;
    vector<int> now{scrW, scrH};
    bool bg = screenSurf->dirty || sceneReset, dirty = bg;
    sceneReset = screenSurf->dirty = false;
    vector<SceneWin> v;
    for (Wnd *w : desk->kids)
        if (w->vis() && w->surf) {
            now.insert(now.end(), {w->h, w->wr.l, w->wr.t, w->wr.r, w->wr.b});
            auto &old = sent[w->h];
            bool px = w->surf->dirty || old != w->surf;
            w->surf->dirty = false;
            old = w->surf;
            dirty |= px;
            v.push_back({w->h, w->wr.l, w->wr.t, w->surf->w, w->iconic(),
                px ? std::make_shared<vector<u32>>(w->surf->px) : nullptr});
        }
    if (!dirty && now == shown) return;
    shown = now;
    for (auto it = sent.begin(); it != sent.end();)
        if (std::none_of(v.begin(), v.end(), [&](SceneWin &q) { return q.h == it->first; }))
            it = sent.erase(it);
        else
            ++it;
    hostScene(std::move(v), bg ? std::make_shared<vector<u32>>(screenSurf->px) : nullptr, scrW, scrH);
}

// Seamless mode sends each window that changed, then the order.
void present(bool force) {
    static u32 last;
    static u32 lastLayout;
    // A program that is still being loaded is not ready to show anything.
    if (cur && cur->started == false) return;
    u32 now = msNow();
    if (!force && now - last < 12) return;
    last = now;
    if (!desk) return;
    if (classic) {
        presentDesk();
        return;
    }
    vector<u16> order;
    for (Wnd *w : desk->kids) {
        if (!w->vis() || !w->surf || w->wr.empty()) {
            if (w->host) {
                hostGone(w->h);
                w->host = false;
            }
            continue;
        }
        order.push_back(w->h);
        if (w->host && !w->surf->dirty && w->shown == w->wr && w->shownText == w->text) continue;
        bool px = !w->host || w->surf->dirty || w->shown.w() != w->wr.w() || w->shown.h() != w->wr.h();
        w->surf->dirty = false;
        w->host = true;
        w->shown = w->wr;
        w->shownText = w->text;
        hostWindow(w->h, w->wr, w->text, px ? std::make_shared<vector<u32>>(w->surf->px) : nullptr, w->ex & 8,
            w->iconic());
    }
    if (lastLayout != layout) {
        lastLayout = layout;
        hostOrder(order, active ? active->h : 0);
    }
}

// The Mac moved a window by itself (hostDrag): tell it all places again.
void presentAgain() {
    sceneAgain = true;
    for (Wnd *w : desk->kids) w->shown = {};
}

// The whole desktop in one picture, for screenshots of the tests: from the last window to the first.
void compose(vector<u32> &o) {
    o = screenSurf->px;
    for (size_t i = desk->kids.size(); i--;) {
        Wnd *w = desk->kids[i];
        if (!w->vis() || !w->surf) continue;
        for (int y = 0; y < w->surf->h; y++) {
            int Y = y + w->wr.t;
            if (Y < 0 || Y >= scrH) continue;
            if (!w->iconic()) {
                int a = std::max(0, -w->wr.l), b = std::min(w->surf->w, scrW - w->wr.l);
                if (a < b) memcpy(&o[(size_t)Y * scrW + w->wr.l + a], w->surf->row(y) + a, (b - a) * 4);
                continue;
            }
            for (int x = 0; x < w->surf->w; x++) {
                int X = x + w->wr.l;
                if (X < 0 || X >= scrW) continue;
                u32 p = w->surf->row(y)[x];
                if (w->iconic() && p == 0xff00fe) continue;
                o[(size_t)Y * scrW + X] = p;
            }
        }
    }
}

// Prints the tree of windows, for the script command "windows".
void dumpTree(Wnd *w, int depth) {
    fprintf(stderr, "%*s%04x %s \"%s\" %d,%d %dx%d client %d,%d %dx%d style %08x id %d%s\n", depth * 2, "",
        w->h, w->cls ? w->cls->name.c_str() : "desktop", w->text.substr(0, 40).c_str(), w->wr.l, w->wr.t,
        w->wr.w(), w->wr.h(), w->cr.l, w->cr.t, w->cr.w(), w->cr.h(), w->style, w->id,
        w == focus ? " focus" : "");
    for (Wnd *k : w->kids) dumpTree(k, depth + 1);
}

// The idle task is no program. It runs when no other has work, and belongs to the desktop and to MMSYSTEM's
// window.
Task *idleTaskOf() {
    return allTasks()[0];
}

// Its loop: input, posted messages, timers, then the requests from the Mac. Returns when Windows ends.
void idleLoop() {
    for (;;) {
        pumpInput();
        answerSent();
        blink();
        if (!cur->u->posted.empty()) {
            Msg m = cur->u->posted.front();
            cur->u->posted.pop_front();
            if (m.msg != 0xffff) dispatchMsg(m);
            continue;
        }
        if (Msg m; timerDue(cur, m, true)) {
            dispatchMsg(m);
            continue;
        } // MMSYSTEM's window belongs to this task
        if (wantMode) switchMode();
        if (!runText.empty()) {
            string s = runText;
            runText.clear();
            string why, path = upper(s.substr(0, s.find(' ')));
            size_t k = path.rfind('\\');
            // Like Program Manager: the program starts in its own folder.
            string dir = swapDir(
                path.compare(0, 3, "C:\\") || k == string::npos || k < 3 ? "WINDOWS" : path.substr(3, k - 3));
            u32 ok = winExec(s, 1, &why);
            swapDir(dir);
            if (ok < 32) appError("Windows", "Cannot start " + s);
            continue;
        }
        // Quit: every window was asked to close. Done when only this task is left.
        if (wantQuit && allTasks().size() == 1) return;
        cur->ready = false;
        if (switchTasks()) continue;
        // Without windows on the Mac the test script goes on, and its end is the end of Windows.
        if (headless && allTasks().size() == 1) {
            present(true);
            if (!hostScript()) return;
        }
        present(true);
        rest(nextTimer());
    }
}

// Shows an error, in the log and as a message box if that is possible already.
void appError(const string &title, const string &text) {
    fprintf(stderr, "%s: %s\n", title.c_str(), text.c_str());
    if (cur->u && desk) messageBox(nullptr, text, title, 0x10);
}

// ---- Tasks and start
void userTaskNew(Task *t) {
    t->u = new TaskUser;
}

// A module leaves memory: forget its classes. The Cls objects stay, because windows may still point to them.
void userModuleEnd(Module *m) {
    classes.erase(
        std::remove_if(classes.begin(), classes.end(), [&](Cls *k) { return !k->sys && k->mod == m; }),
        classes.end());
}

// A program has ended: remove its windows, timers and hooks. Its code must not run any more, so its windows
// get our DefWindowProc first. The search starts again after each window, because others may go with it.
void userTaskEnd(Task *t) {
    for (bool again = true; again;) {
        again = false;
        for (auto &e : wnds)
            if (e.second->task == t && e.second != desk) {
                Wnd *w = e.second;
                std::function<void(Wnd *)> mute = [&](Wnd *q) {
                    if (q->task == t) {
                        q->proc = nativeDef;
                        q->st = nullptr;
                    }
                    for (Wnd *k : q->kids) mute(k);
                };
                mute(w);
                destroyWindow(w);
                again = true;
                break;
            }
    }
    timers.erase(
        std::remove_if(timers.begin(), timers.end(), [&](Timer &k) { return k.t == t; }), timers.end());
    hooks.erase(std::remove_if(hooks.begin(), hooks.end(), [&](Hook &k) { return k.t == t; }), hooks.end());
}

// Colors, the desktop and the built-in classes.
void userInit() {
    // The names in [colors] of WIN.INI, in the order of the color numbers; the value is "red green blue".
    static const char *cn[] = {"Scrollbar", "Background", "ActiveTitle", "InactiveTitle", "Menu", "Window",
        "WindowFrame", "MenuText", "WindowText", "TitleText", "ActiveBorder", "InactiveBorder",
        "AppWorkspace", "Hilight", "HilightText", "ButtonFace", "ButtonShadow", "GrayText", "ButtonText",
        "InactiveTitleText", "ButtonHilight"};
    for (int i = 0; i < 21; i++) {
        string s = iniGet("WIN.INI", "colors", cn[i], "");
        int r, g, b;
        if (sscanf(s.c_str(), "%d %d %d", &r, &g, &b) == 3) cols[i] = r | g << 8 | b << 16;
    }
    nativeDef = thunkOf("USER", "DefWindowProc");
    desk = new Wnd;
    desk->h = 0x100;
    Owner::init();
    desk->owner.at(desk->h);
    desk->inst = userSeg;
    desk->wr = desk->cr = {0, 0, scrW, scrH};
    desk->style = WsVisible;
    desk->task = cur;
    desk->proc = nativeDef;
    wnds[0x100] = desk;
    drawDesktop();

    // Name, procedure, style, extra bytes, cursor (32512 arrow, 32513 text), background as a color plus 1.
    // #32770 is a dialog, #32768 a menu, #32769 the desktop.
    struct K {
        const char *n, *p;
        int style, x;
        u16 cur;
        int brush;
    };

    for (K k :
        {K{"Button", "ButtonWndProc", 0x8b, 4, 32512, 0}, {"Static", "StaticWndProc", 0x80, 6, 32512, 0},
            {"Edit", "EditWndProc", 0x88, 6, 32513, 0}, {"ListBox", "ListboxWndProc", 0x88, 2, 32512, 0},
            {"ComboLBox", "ListboxWndProc", 0x888, 2, 32512, 0},
            {"ComboBox", "ComboWndProc", 0x8b, 6, 32512, 0},
            {"ScrollBar", "ScrollWndProc", 0x8b, 4, 32512, 0},
            {"MDICLIENT", "MDIClientWndProc", 0, 8, 32512, 13}, {"#32770", "DefDlgProc", 0x808, 30, 32512, 6},
            {"#32768", "DefWindowProc", 0x800, 2, 32512, 5}, {"#32769", "DefWindowProc", 0, 0, 32512, 0}}) {
        Cls *q = new Cls;
        q->name = k.n;
        q->style = k.style;
        q->wndX = k.x;
        q->proc = thunkOf("USER", k.p);
        q->sys = true;
        q->cursor = loadIcon(nullptr, rid(k.cur), true);
        q->brush = k.brush;
        q->atom = 0x8000 + classes.size();
        classes.push_back(q);
        if (!q->proc) lg("no procedure %s", k.p);
    }
}

// ==== the functions that programs call

// Declares w, the window whose handle is argument i. Without such a window the function returns 0.
#define WA(i)                                                                                                \
    Wnd *w = W(a[i]);                                                                                        \
    if (!w) return 0

// A class name, or an atom if the pointer has no selector.
static string clsName(FP p) {
    return HI(p) ? gstr(p) : atomName(0, LO(p));
}

// WNDCLASS: 0 style, 2 procedure, 6 class extra, 8 window extra, 10 instance, 12 icon, 14 cursor, 16 brush,
// 18 menu name, 22 class name. A name that exists already in the module is refused.
static u32 regClass(FP p) {
    string n = clsName(r32(p + 22));
    if (n.empty()) return 0;
    u16 inst = r16(p + 10);
    Module *m = modOf(inst);
    for (Cls *k : classes)
        if (!k->sys && k->mod == m && same(k->name, n)) return 0;
    Cls *k = new Cls;
    k->name = n;
    k->style = r16(p);
    k->proc = r32(p + 2);
    k->clsX = r16(p + 6);
    k->wndX = r16(p + 8);
    k->inst = inst;
    k->icon = r16(p + 12);
    k->cursor = r16(p + 14);
    k->brush = r16(p + 16);
    k->menu = r32(p + 18);
    if (HI(k->menu)) {
        k->menuName = gstr(k->menu);
        k->menu = 0;
    }
    k->mod = m;
    k->extra.resize(k->clsX);
    k->atom = atomAdd(0, n);
    classes.push_back(k);
    return k->atom;
}

API(USER, RegisterClass, "p") {
    return regClass(a[0]);
}

API(USER, UnregisterClass, "pw") {
    string n = clsName(a[0]);
    Module *m = modOf(a[1]);
    for (size_t i = 0; i < classes.size(); i++)
        if (!classes[i]->sys && classes[i]->mod == m && same(classes[i]->name, n)) {
            classes.erase(classes.begin() + i);
            return 1;
        }
    return 0;
}

API(USER, GetClassInfo, "wpp") {
    Cls *k = findCls(clsName(a[1]), a[0] ? a[0] : cur->inst);
    if (!k || (a[0] == 0 && !k->sys)) return 0;
    FP p = a[2];
    w16(p, k->style);
    w32(p + 2, k->proc);
    w16(p + 6, k->clsX);
    w16(p + 8, k->wndX);
    w16(p + 10, k->sys ? 0 : k->inst);
    w16(p + 12, k->icon);
    w16(p + 14, k->cursor);
    w16(p + 16, k->brush);
    w32(p + 18, k->menu);
    w32(p + 22, a[1]);
    return 1;
}

API(USER, GetClassName, "wpw") {
    WA(0);
    string n = w->cls ? w->cls->name : "#32769";
    pstr(a[1], n, a[2]);
    return a[2] ? std::min<int>(n.size(), a[2] - 1) : 0;
}

// For the four functions below. i from 0: the extra bytes; below 0: a GCW_ or GCL_ number. n: 2 or 4 bytes.
// Returns the old value. -8 menu, -10 brush, -12 cursor, -14 icon, -16 module, -18 and -20 extra sizes, -24
// procedure, -26 style, -32 atom.
static u32 clsWord(Wnd *w, int i, bool set, u32 v, int n) {
    Cls *k = w->cls;
    if (!k) return 0;
    if (i >= 0) {
        if (i + n > (int)k->extra.size()) return 0;
        u32 o = 0;
        memcpy(&o, &k->extra[i], n);
        if (set) memcpy(&k->extra[i], &v, n);
        return o;
    }
    u32 o = 0;
    switch (i) {
    case -8:
        o = k->menu;
        if (set) k->menu = v;
        break;
    case -10:
        o = k->brush;
        if (set) k->brush = v;
        break;
    case -12:
        o = k->cursor;
        if (set) k->cursor = v;
        break;
    case -14:
        o = k->icon;
        if (set) {
            k->icon = v;
            if (w->iconic()) invalidate(w);
        }
        break;
    case -16: o = k->inst; break;
    case -18: o = k->wndX; break;
    case -20: o = k->clsX; break;
    case -24:
        o = k->proc;
        if (set) k->proc = v;
        break;
    case -26:
        o = k->style;
        if (set) k->style = v;
        break;
    case -32: o = k->atom; break;
    }
    return o;
}

API(USER, GetClassWord, "ww") {
    WA(0);
    return clsWord(w, a.s(1), false, 0, 2);
}

API(USER, SetClassWord, "www") {
    WA(0);
    return clsWord(w, a.s(1), true, a[2], 2);
}

API(USER, GetClassLong, "ww") {
    WA(0);
    return clsWord(w, a.s(1), false, 0, 4);
}

API(USER, SetClassLong, "wwl") {
    WA(0);
    return clsWord(w, a.s(1), true, a[2], 4);
}

// A title without a selector is a number and is kept as text, for example "#5".
API(USER, CreateWindow, "pplwwwwwwwp") {
    Wnd *w = createWindow(clsName(a[0]),
        HI(a[1])   ? gstr(a[1])
        : LO(a[1]) ? "#" + std::to_string(LO(a[1]))
                   : "",
        a[2], 0, a.s(3), a.s(4), a.s(5), a.s(6), W(a[7]), a[8], a[9], a[10]);
    return w ? w->h : 0;
}

API(USER, CreateWindowEx, "lpplwwwwwwwp") {
    Wnd *w = createWindow(clsName(a[1]),
        HI(a[2])   ? gstr(a[2])
        : LO(a[2]) ? "#" + std::to_string(LO(a[2]))
                   : "",
        a[3], a[0], a.s(4), a.s(5), a.s(6), a.s(7), W(a[8]), a[9], a[10], a[11]);
    return w ? w->h : 0;
}

API(USER, ShowOwnedPopups, "ww") {
    WA(0);
    ownedPopups(w, a[1]);
    return 1;
}

API(USER, DestroyWindow, "w") {
    WA(0);
    destroyWindow(w);
    return 1;
}

API(USER, ShowWindow, "ww") {
    WA(0);
    bool v = w->vis();
    showWindow(w, a[1]);
    return v;
}

API(USER, UpdateWindow, "w") {
    WA(0);
    updateWindow(w);
    return 1;
}

// x, y relative to the parent, as programs give them, become a rectangle on the screen.
static Rc fromParent(Wnd *w, int x, int y, int cx, int cy) {
    int px = w->parent == desk || !w->parent ? 0 : w->parent->cr.l,
        py = w->parent == desk || !w->parent ? 0 : w->parent->cr.t;
    return {px + x, py + y, px + x + cx, py + y + cy};
}

API(USER, MoveWindow, "wwwwww") {
    WA(0);
    setPos(
        w, 0, fromParent(w, a.s(1), a.s(2), std::max(0, a.s(3)), std::max(0, a.s(4))), 0x14 | (a[5] ? 0 : 8));
    return 1;
}

API(USER, SetWindowPos, "wwwwwww") {
    WA(0);
    setPos(w, a[1], fromParent(w, a.s(2), a.s(3), std::max(0, a.s(4)), std::max(0, a.s(5))), a[6]);
    return 1;
}

// Several SetWindowPos in one go. We keep the calls and do them one after the other at the end.
static std::map<u16, vector<std::array<int, 7>>> defers;
static u16 deferNext = 1;

API(USER, BeginDeferWindowPos, "w") {
    u16 h = deferNext++;
    defers[h];
    return h;
}

API(USER, DeferWindowPos, "wwwwwwww") {
    if (!defers.count(a[0])) return 0;
    defers[a[0]].push_back({(int)a[1], (int)a[2], a.s(3), a.s(4), a.s(5), a.s(6), (int)a[7]});
    return a[0];
}

API(USER, EndDeferWindowPos, "w") {
    auto v = defers[a[0]];
    defers.erase(a[0]);
    for (auto &d : v)
        if (Wnd *w = W(d[0]))
            setPos(w, d[1], fromParent(w, d[2], d[3], std::max(0, d[4]), std::max(0, d[5])), d[6]);
    return 1;
}

API(USER, BringWindowToTop, "w") {
    WA(0);
    setPos(w, 0, w->wr, 3 | (w->parent == desk ? 0 : 0x10));
    return 1;
}

API(USER, CloseWindow, "w") {
    WA(0);
    showWindow(w, 6);
    return 1;
}

API(USER, OpenIcon, "w") {
    WA(0);
    showWindow(w, 9);
    return 1;
}

API(USER, GetWindowRect, "wp") {
    WA(0);
    putRc(a[1], w->wr);
    return 1;
}

API(USER, GetClientRect, "wp") {
    WA(0);
    putRc(a[1], w->iconic() ? Rc{0, 0, 36, 36} : Rc{0, 0, w->cr.w(), w->cr.h()});
    return 1;
}

API(USER, ClientToScreen, "wp") {
    WA(0);
    w16(a[1], r16(a[1]) + w->cr.l);
    w16(a[1] + 2, r16(a[1] + 2) + w->cr.t);
    return 0;
}

API(USER, ScreenToClient, "wp") {
    WA(0);
    w16(a[1], r16(a[1]) - w->cr.l);
    w16(a[1] + 2, r16(a[1] + 2) - w->cr.t);
    return 0;
}

API(USER, MapWindowPoints, "wwpw") {
    Wnd *f = W(a[0]), *t = W(a[1]);
    int dx = (f ? f->cr.l : 0) - (t ? t->cr.l : 0), dy = (f ? f->cr.t : 0) - (t ? t->cr.t : 0);
    for (u32 i = 0; i < a[3]; i++) {
        w16(a[2] + i * 4, r16(a[2] + i * 4) + dx);
        w16(a[2] + i * 4 + 2, r16(a[2] + i * 4 + 2) + dy);
    }
    return 0;
}

// The outside of a window for a given client area. It does not know how many rows the menu
// needs and takes one, 18 pixels.
static Rc adjust(Rc r, u32 st, bool menu, u32 ex) {
    Wnd t;
    t.style = st;
    t.ex = ex;
    int f = frameW(&t);
    r = {r.l - f, r.t - f, r.r + f, r.b + f};
    if (caption(&t)) r.t -= 19;
    if (menu) r.t -= 18;
    return r;
}

API(USER, AdjustWindowRect, "plw") {
    putRc(a[0], adjust(getRc(a[0]), a[1], a[2], 0));
    return 0;
}

API(USER, AdjustWindowRectEx, "plwl") {
    putRc(a[0], adjust(getRc(a[0]), a[1], a[2], a[3]));
    return 0;
}

API(USER, IsWindow, "w") {
    return W(a[0]) != nullptr;
}

API(USER, IsWindowVisible, "w") {
    WA(0);
    return reallyVisible(w);
}

API(USER, IsWindowEnabled, "w") {
    WA(0);
    return w->enabled();
}

API(USER, IsIconic, "w") {
    WA(0);
    return w->iconic();
}

API(USER, IsZoomed, "w") {
    WA(0);
    return !!(w->style & WsMax);
}

API(USER, IsChild, "ww") {
    Wnd *p = W(a[0]), *w = W(a[1]);
    return p && w && w != p && isDesc(w, p);
}

// Returns whether the window was disabled before.
API(USER, EnableWindow, "ww") {
    WA(0);
    bool was = !w->enabled(), on = a[1];
    if (on == was) {
        if (on)
            w->style &= ~WsDisabled;
        else {
            disableWnd(w);
            if (focus && isDesc(focus, w)) setFocus(nullptr);
        }
        sendMsg(w, WM_CANCELMODE);
        if (W(a[0]) == w) sendMsg(w, WM_ENABLE, on);
    }
    return was;
}

API(USER, GetParent, "w") {
    WA(0);
    return w->child()                         ? (w->parent == desk ? 0 : w->parent->h)
           : w->owner && (w->style & WsPopup) ? w->owner->h
                                              : 0;
}

// The place relative to the parent stays the same.
API(USER, SetParent, "ww") {
    WA(0);
    Wnd *p = W(a[1]);
    if (!p) p = desk;
    Wnd *o = w->parent;
    bool v = w->vis();
    if (v) showWindow(w, 0);
    auto &k = o->kids;
    k.erase(std::remove(k.begin(), k.end(), w), k.end());
    int x = w->wr.l - (o == desk ? 0 : o->cr.l), y = w->wr.t - (o == desk ? 0 : o->cr.t);
    w->parent = p;
    p->kids.insert(p->kids.begin(), w);
    shift(w, x + (p == desk ? 0 : p->cr.l) - w->wr.l, y + (p == desk ? 0 : p->cr.t) - w->wr.t);
    // Now on the desktop: it needs a picture of its own.
    if (p == desk && !w->surf)
        w->surf = std::make_shared<Surf>(std::max(1, w->wr.w()), std::max(1, w->wr.h()));
    layout++;
    if (v) showWindow(w, 5);
    return o->h;
}

API(USER, GetDesktopWindow, "") {
    return desk->h;
}

API(USER, GetDesktopHwnd, "") {
    return desk->h;
}

API(USER, GetTopWindow, "w") {
    Wnd *w = a[0] ? W(a[0]) : desk;
    return w && !w->kids.empty() ? w->kids[0]->h : 0;
}

// k: 0 first, 1 last, 2 next, 3 previous of the siblings, 4 owner, 5 first child.
static u32 getWindow(Wnd *w, int k) {
    if (!w) return 0;
    if (k == 5) return w->kids.empty() ? 0 : w->kids[0]->h;
    if (k == 4) return w->owner ? w->owner->h : 0;
    if (!w->parent) return 0;
    auto &v = w->parent->kids;
    size_t i = std::find(v.begin(), v.end(), w) - v.begin();
    switch (k) {
    case 0: return v[0]->h;
    case 1: return v.back()->h;
    case 2: return i + 1 < v.size() ? v[i + 1]->h : 0;
    case 3: return i ? v[i - 1]->h : 0;
    }
    return 0;
}

API(USER, GetWindow, "ww") {
    return getWindow(W(a[0]), a[1]);
}

API(USER, GetNextWindow, "ww") {
    return getWindow(W(a[0]), a[1]);
}

API(USER, GetLastActivePopup, "w") {
    WA(0);
    Wnd *p = W(w->lastPopup);
    return p && p->vis() ? p->h : w->h;
}

API(USER, AnyPopup, "") {
    for (Wnd *k : desk->kids)
        if (k->vis() && k->owner) return 1;
    return 0;
}

API(USER, WindowFromPoint, "l") {
    int x = (s16)LO(a[0]), y = (s16)HI(a[0]);
    Wnd *t = topAt(x, y);
    return t ? childAt(t, x, y)->h : desk->h;
}

API(USER, ChildWindowFromPoint, "wl") {
    WA(0);
    int x = (s16)LO(a[1]) + w->cr.l, y = (s16)HI(a[1]) + w->cr.t;
    if (!w->cr.has(x, y)) return 0;
    for (Wnd *k : w->kids)
        if (k->wr.has(x, y)) return k->h;
    return w->h;
}

API(USER, FindWindow, "pp") {
    string k = HI(a[0]) || LO(a[0]) ? clsName(a[0]) : "", t = HI(a[1]) ? gstr(a[1]) : "";
    for (Wnd *w : desk->kids)
        if ((k.empty() || same(w->cls->name, k)) && (!HI(a[1]) || same(w->text, t))) return w->h;
    return 0;
}

// Calls the program for each handle until it returns 0. The list is made before, since windows may go
// meanwhile.
static u32 enumW(const vector<u16> &v, FP proc, u32 lp) {
    for (u16 h : v)
        if (W(h) && !LO(callProc(proc, {h, HI(lp), LO(lp)}, cur->inst))) return 0;
    return 1;
}

API(USER, EnumWindows, "pl") {
    vector<u16> v;
    for (Wnd *w : desk->kids) v.push_back(w->h);
    return enumW(v, a[0], a[1]);
}

API(USER, EnumTaskWindows, "wpl") {
    vector<u16> v;
    Task *t = taskByH(a[0]);
    for (Wnd *w : desk->kids)
        if (w->task == t) v.push_back(w->h);
    return enumW(v, a[1], a[2]);
}

API(USER, EnumChildWindows, "wpl") {
    WA(0);
    vector<u16> v;
    std::function<void(Wnd *)> f = [&](Wnd *q) {
        for (Wnd *k : q->kids) {
            v.push_back(k->h);
            f(k);
        }
    };
    f(w);
    return enumW(v, a[1], a[2]);
}

API(USER, GetWindowTask, "w") {
    WA(0);
    return taskH(w->task);
}

API(USER, SetWindowText, "wp") {
    WA(0);
    if (w->task == cur) sendMsg(w, WM_SETTEXT, 0, a[1]);
    return 1;
}

API(USER, GetWindowText, "wpw") {
    // Windows empties the buffer first, also when there is no such window.
    if (a[1] && a.s(2) > 0) *(char *)gp(a[1], 1) = 0;
    WA(0);
    // Another program is not asked; we give the title.
    if (w->task != cur) {
        pstr(a[1], w->text, a[2]);
        return std::min<int>(w->text.size(), a[2]);
    }
    return sendMsg(w, WM_GETTEXT, a[2], a[1]);
}

API(USER, GetWindowTextLength, "w") {
    WA(0);
    return sendMsg(w, WM_GETTEXTLENGTH);
}

// As clsWord, for a window: -4 procedure, -6 instance, -8 parent or owner, -12 id, -16 style, -20 extended
// style.
static u32 wndLong(Wnd *w, int i, bool set, u32 v, int n) {
    if (i >= 0) {
        if (i + n > (int)w->extra.size()) {
            if (trace) lg("window data %d is outside %zu", i, w->extra.size());
            return 0;
        }
        u32 o = 0;
        memcpy(&o, &w->extra[i], n);
        if (set) memcpy(&w->extra[i], &v, n);
        return o;
    }
    u32 o = 0;
    switch (i) {
    case -4:
        o = w->proc;
        if (set) w->proc = v;
        break;
    case -6:
        o = w->inst;
        if (set) w->inst = v;
        break;
    case -8:
        o = w->child() ? w->parent->h : w->owner ? w->owner->h : 0;
        if (set && !w->child()) w->owner = W(v);
        break;
    case -12:
        o = w->id;
        if (set) w->id = v;
        break;
    case -16:
        o = w->style;
        if (set) {
            // Visible or not is changed by ShowWindow alone.
            w->style = (v & ~WsVisible) | (w->style & WsVisible);
            layout++;
        }
        break;
    case -20:
        o = w->ex;
        if (set) w->ex = v;
        break;
    }
    return o;
}

API(USER, GetWindowWord, "ww") {
    WA(0);
    return LO(wndLong(w, a.s(1), false, 0, 2));
}

API(USER, SetWindowWord, "www") {
    WA(0);
    return LO(wndLong(w, a.s(1), true, a[2], 2));
}

API(USER, GetWindowLong, "ww") {
    WA(0);
    return wndLong(w, a.s(1), false, 0, 4);
}

API(USER, SetWindowLong, "wwl") {
    WA(0);
    return wndLong(w, a.s(1), true, a[2], 4);
}

// Properties are kept under their name in capitals.
static string pkey(FP p) {
    return upper(HI(p) ? gstr(p) : atomName(0, LO(p)));
}

API(USER, SetProp, "wpw") {
    WA(0);
    w->props[pkey(a[1])] = a[2];
    return 1;
}

API(USER, GetProp, "wp") {
    WA(0);
    auto it = w->props.find(pkey(a[1]));
    return it == w->props.end() ? 0 : it->second;
}

API(USER, RemoveProp, "wp") {
    WA(0);
    auto it = w->props.find(pkey(a[1]));
    if (it == w->props.end()) return 0;
    u16 v = it->second;
    w->props.erase(it);
    return v;
}

API(USER, EnumProps, "wp") {
    WA(0);
    auto m = w->props;
    for (auto &p : m) {
        Stack s(p.first.size() + 2);
        pstr(s.p, p.first);
        if (!LO(callProc(a[1], {w->h, HI(s.p), LO(s.p), p.second}, cur->inst))) return 0;
    }
    return 1;
}

// WINDOWPLACEMENT: 0 length, 2 flags (1 icon place is set, 2 restore to full size), 4 show command, 6 icon
// place, 10 place when maximized, 14 normal place. Relative to the parent.
API(USER, GetWindowPlacement, "wp") {
    WA(0);
    FP p = a[1];
    w16(p, 22);
    w16(p + 2, w->style & WsMax || (w->iconic() && w->wasMax) ? 2 : 0);
    w16(p + 4, w->iconic() ? 2 : w->style & WsMax ? 3 : 1);
    w16(p + 6, w->minX);
    w16(p + 8, w->minY);
    {
        int m = w->style & WsMax ? -frameW(w) : -1;
        w16(p + 10, m);
        w16(p + 12, m);
    }
    int px = w->parent == desk ? 0 : w->parent->cr.l, py = w->parent == desk ? 0 : w->parent->cr.t;
    putRc(p + 14, (w->style & (WsMin | WsMax) ? w->normal : w->wr).off(-px, -py));
    return 1;
}

API(USER, SetWindowPlacement, "wp") {
    WA(0);
    FP p = a[1];
    int px = w->parent == desk ? 0 : w->parent->cr.l, py = w->parent == desk ? 0 : w->parent->cr.t;
    Rc r = getRc(p + 14).off(px, py);
    if (r16(p + 2) & 1) {
        w->minX = (s16)r16(p + 6);
        w->minY = (s16)r16(p + 8);
    }
    w->normal = r;
    if (!(w->style & (WsMin | WsMax))) setPos(w, 0, r, 0x14);
    showWindow(w, r16(p + 4));
    return 1;
}

// The undocumented older pair of the same: rectangle and icon place. Returns the show command.
API(USER, GetInternalWindowPos, "wpp") {
    WA(0);
    int px = w->parent == desk ? 0 : w->parent->cr.l, py = w->parent == desk ? 0 : w->parent->cr.t;
    if (HI(a[1])) putRc(a[1], (w->style & (WsMin | WsMax) ? w->normal : w->wr).off(-px, -py));
    if (HI(a[2])) {
        w16(a[2], w->minX);
        w16(a[2] + 2, w->minY);
    }
    return w->iconic() ? 2 : w->style & WsMax ? 3 : 1;
}

API(USER, SetInternalWindowPos, "wwpp") {
    WA(0);
    int px = w->parent == desk ? 0 : w->parent->cr.l, py = w->parent == desk ? 0 : w->parent->cr.t;
    if (HI(a[2])) {
        w->normal = getRc(a[2]).off(px, py);
        if (!(w->style & (WsMin | WsMax))) setPos(w, 0, w->normal, 0x14);
    }
    if (HI(a[3])) {
        w->minX = (s16)r16(a[3]);
        w->minY = (s16)r16(a[3] + 2);
    }
    showWindow(w, a[1]);
    return 1;
}

API(USER, FlashWindow, "ww") {
    WA(0);
    bool o = w->act;
    sendMsg(w, WM_NCACTIVATE, a[1] ? !w->act : w == active);
    return o;
}

// Icons side by side from the bottom left, 75 x 66 pixels each, as in iconPlace. The one furthest back
// comes first.
API(USER, ArrangeIconicWindows, "w") {
    WA(0);
    Rc p = w->cr;
    int per = std::max(1, p.w() / 75), i = 0;
    vector<Wnd *> v = w->kids;
    std::reverse(v.begin(), v.end());
    for (Wnd *k : v)
        if (k->vis() && k->iconic()) {
            int x = i % per * 75 + 1, y = p.h() - 66 - i / per * 66;
            i++;
            k->minX = x;
            k->minY = y;
            setPos(k, 0, Rc{p.l + x, p.t + y, p.l + x + 74, p.t + y + 64}, 0x14);
        }
    return 66;
}

// ---- Messages
//
// MSG in the program's memory, 18 bytes: window, message, wParam, lParam (6), time (10), pointer x, y (14).
static void putMsg(FP p, const Msg &m) {
    w16(p, m.hwnd);
    w16(p + 2, m.msg);
    w16(p + 4, m.wp);
    w32(p + 6, m.lp);
    w32(p + 10, m.time);
    w16(p + 14, m.x);
    w16(p + 16, m.y);
}

static Msg takeMsg(FP p) {
    return {r16(p), r16(p + 2), r16(p + 4), r32(p + 6), r32(p + 10), (s16)r16(p + 14), (s16)r16(p + 16)};
}

// The WH_GETMESSAGE hook may look at a message and change it, just before the program gets it.
static void getHook(FP p) {
    if (FP hk = hookOf(3)) callProc(hk, {0, 0, HI(p), LO(p)}, cur->inst);
}

API(USER, GetMessage, "pwww") {
    Msg m;
    getMsg(m, a[1], a[2], a[3], true, true);
    putMsg(a[0], m);
    getHook(a[0]);
    return m.msg != WM_QUIT;
}

// The last argument: bit 0 is PM_REMOVE.
API(USER, PeekMessage, "pwwww") {
    Msg m;
    if (!getMsg(m, a[1], a[2], a[3], a[4] & 1, false)) return 0;
    putMsg(a[0], m);
    if (a[4] & 1) getHook(a[0]);
    return 1;
}

API(USER, WaitMessage, "") {
    Msg m;
    if (!taskWants(cur)) {
        for (;;) {
            pumpInput();
            if (taskWants(cur)) break;
            blink();
            cur->ready = false;
            bool s = switchTasks();
            cur->ready = true;
            if (!s) {
                present(true);
                rest(nextTimer());
            }
        }
    }
    return 1;
}

API(USER, TranslateMessage, "p") {
    Msg m = takeMsg(a[0]);
    translateMsg(m);
    return m.msg == WM_KEYDOWN || m.msg == WM_SYSKEYDOWN;
}

API(USER, DispatchMessage, "p") {
    return dispatchMsg(takeMsg(a[0]));
}

API(USER, PostQuitMessage, "w") {
    cur->u->quit = true;
    cur->u->code = a[0];
    return 0;
}

API(USER, SendMessage, "wwwl") {
    if (a[0] == 0xffff) {
        vector<u16> v;
        for (Wnd *w : desk->kids) v.push_back(w->h);
        for (u16 h : v) sendH(h, a[1], a[2], a[3]);
        return 1;
    }
    return sendH(a[0], a[1], a[2], a[3]);
}

API(USER, PostMessage, "wwwl") {
    if (a[0] && a[0] != 0xffff && !W(a[0])) return 0;
    postMsg(a[0], a[1], a[2], a[3]);
    return 1;
}

API(USER, PostAppMessage, "wwwl") {
    Task *t = taskByH(a[0]);
    if (!t || !t->u) return 0;
    t->u->posted.push_back({0, (u16)a[1], (u16)a[2], a[3], msNow(), 0, 0});
    return 1;
}

API(USER, CallWindowProc, "pwwwl") {
    Wnd *w = W(a[1]);
    if (!HI(a[0])) return 0;
    return callProc(a[0], {(u16)a[1], (u16)a[2], (u16)a[3], HI(a[4]), LO(a[4])},
        w && w->inst ? w->inst : cur->inst, true);
}

// Is this program working on a message from another one? ReplyMessage lets the sender go on before it is
// done.
API(USER, InSendMessage, "") {
    return !cur->u->doing.empty();
}

API(USER, ReplyMessage, "l") {
    if (!cur->u->doing.empty()) {
        Sent *s = cur->u->doing.back();
        if (!s->done) {
            s->r = a[0];
            s->done = true;
            s->from->ready = true;
        }
    }
    return 1;
}

API(USER, SetMessageQueue, "w") {
    return 1;
}

API(USER, GetMessagePos, "") {
    Msg &m = cur->u->last;
    return (u32)(u16)m.y << 16 | (u16)m.x;
}

API(USER, GetMessageTime, "") {
    return cur->u->last.time;
}

API(USER, GetMessageExtraInfo, "") {
    return 0;
}

// The same text gives every program the same number, C000h and up.
API(USER, RegisterWindowMessage, "p") {
    return atomAdd(0, gstr(a[0]));
}

API(USER, InitApp, "w") {
    return 1;
}

// Bits: 1 key, 2 mouse moved, 4 button, 8 posted, 16 timer, 32 paint. The upper word is what waits now.
API(USER, GetQueueStatus, "w") {
    pumpInput();
    TaskUser *u = cur->u;
    Msg m;
    u32 r = 0;
    for (auto &q : u->hw) r |= q.msg < 0x200 ? 1 : q.msg == 0x200 ? 2 : 4;
    if (!u->posted.empty()) r |= 8;
    if (timerDue(cur, m, false)) r |= 16;
    if (paintNext(desk, cur)) r |= 32;
    r &= a[0];
    return r | r << 16;
}

API(USER, GetInputState, "") {
    pumpInput();
    for (auto &q : cur->u->hw)
        if (q.msg != 0x200) return 1;
    return 0;
}

// Without a window we choose the number.
API(USER, SetTimer, "wwwp") {
    u16 id = a[1];
    if (!a[0]) {
        static u16 n = 0x7000;
        id = ++n;
    }
    setTimer(a[0], id, a[2], a[3]);
    return id ? id : 1;
}

API(USER, KillTimer, "ww") {
    size_t n = timers.size();
    killTimer(a[0], a[1]);
    return timers.size() < n;
}

// Timers that send WM_SYSTIMER.
API(USER, SetSystemTimer, "wwwp") {
    setTimer(a[0], a[1], a[2], a[3], true);
    return a[1];
}

API(USER, KillSystemTimer, "ww") {
    killTimer(a[0], a[1], true);
    return 1;
}

API(USER, GetTickCount, "") {
    return msNow();
}

API(USER, GetCurrentTime, "") {
    return msNow();
}

API(USER, GetTimerResolution, "") {
    return 1000;
}

// ---- Hooks
//
// The older functions name a hook by its procedure, the newer ones (3.1) by a handle. Several hooks of a type
// form a chain: the newest is called, and it calls the one before it.
API(USER, SetWindowsHook, "wp") {
    static u16 n = 0x3000;
    FP o = hookOf(a.s(0));
    // Hooks for one program only: dialogs and menus, keyboard, GetMessage, SendMessage. The others are for
    // all.
    hooks.push_back({a.s(0), a[1], a.s(0) >= 5 || a.s(0) == 0 || a.s(0) == 1 ? nullptr : cur, ++n});
    return o;
}

API(USER, UnhookWindowsHook, "wp") {
    for (size_t i = hooks.size(); i--;)
        if (hooks[i].type == a.s(0) && hooks[i].proc == a[1]) {
            hooks.erase(hooks.begin() + i);
            return 1;
        }
    return 0;
}

API(USER, SetWindowsHookEx, "wpww") {
    static u16 n = 0x4000;
    hooks.push_back({a.s(0), a[1], a[3] ? taskByH(a[3]) : nullptr, ++n});
    return (u32)n << 16 | n;
}

API(USER, UnhookWindowsHookEx, "l") {
    for (size_t i = 0; i < hooks.size(); i++)
        if (hooks[i].h == LO(a[0])) {
            hooks.erase(hooks.begin() + i);
            return 1;
        }
    return 0;
}

// The program keeps the address of the next procedure and passes a pointer to it.
API(USER, DefHookProc, "wwlp") {
    FP p = HI(a[3]) ? r32(a[3]) : 0;
    return HI(p) ? callProc(p, {(u16)a[0], (u16)a[1], HI(a[2]), LO(a[2])}, cur->inst) : 0;
}

API(USER, CallNextHookEx, "lwwl") {
    for (size_t i = 0; i < hooks.size(); i++)
        if (hooks[i].h == LO(a[0])) {
            int type = hooks[i].type;
            while (i--)
                if (hooks[i].type == type && (!hooks[i].t || hooks[i].t == cur))
                    return callProc(hooks[i].proc, {(u16)a[1], (u16)a[2], HI(a[3]), LO(a[3])}, cur->inst);
            break;
        }
    return 0;
}

// Hook -1 is for dialogs and menus of this program, 6 for those of all.
bool callFilter(int code, const Msg &m) {
    FP hk = hookOf(-1);
    if (!hk) hk = hookOf(6);
    if (!hk) return false;
    Stack s(18);
    putMsg(s.p, m);
    return LO(callProc(hk, {(u16)code, 0, HI(s.p), LO(s.p)}, cur->inst));
}

API(USER, CallMsgFilter, "pw") {
    return callFilter(a[1], takeMsg(a[0]));
}

// ---- Focus, capture, keys
API(USER, SetFocus, "w") {
    u16 o = focus ? focus->h : 0;
    Wnd *w = W(a[0]);
    if (!a[0] || w) setFocus(w);
    return o;
}

API(USER, GetFocus, "") {
    return focus && focus->task == cur ? focus->h : 0;
}

API(USER, SetActiveWindow, "w") {
    u16 o = active ? active->h : 0;
    if (Wnd *w = W(a[0])) setActive(topOf(w));
    return o;
}

API(USER, GetActiveWindow, "") {
    return active ? active->h : 0;
}

API(USER, SetCapture, "w") {
    u16 o = capture ? capture->h : 0;
    capture = W(a[0]);
    return o;
}

API(USER, ReleaseCapture, "") {
    capture = nullptr;
    return 1;
}

API(USER, GetCapture, "") {
    return capture ? capture->h : 0;
}

API(USER, SetSysModalWindow, "w") {
    Wnd *o = sysModal;
    sysModal = W(a[0]);
    return o ? o->h : 0;
}

API(USER, GetSysModalWindow, "") {
    return sysModal ? sysModal->h : 0;
}

API(USER, SwitchToThisWindow, "ww") {
    WA(0);
    if (w->iconic() && a[1]) showWindow(w, 9);
    setActive(topOf(w));
    return 0;
}

// Bit 15 the key is down (the byte below it follows), bit 0 its toggle state.
API(USER, GetKeyState, "w") {
    u8 k = keys[a[0] & 255];
    return (k & 0x80 ? 0xff80 : 0) | (k & 1);
}

// Bit 15 down now, bit 0 pressed since the last call.
API(USER, GetAsyncKeyState, "w") {
    pumpInput();
    u8 &t = tapped[a[0] & 255];
    u32 v = (async[a[0] & 255] ? 0x8000 : 0) | t;
    t = 0;
    return v;
}

API(USER, GetKeyboardState, "p") {
    memcpy(gp(a[0], 256), keys, 256);
    return 0;
}

API(USER, SetKeyboardState, "p") {
    memcpy(keys, gp(a[0], 256), 256);
    return 0;
}

API(USER, GetCursorPos, "p") {
    pumpInput();
    w16(a[0], mouseX);
    w16(a[0] + 2, mouseY);
    return 0;
}

API(USER, SetCursorPos, "ww") {
    mouseX = a.s(0);
    mouseY = a.s(1);
    hostWarp(mouseX, mouseY);
    return 0;
}

// The pointer is never confined.
API(USER, ClipCursor, "p") {
    return 0;
}

API(USER, GetClipCursor, "p") {
    putRc(a[0], desk->wr);
    return 0;
}

API(USER, SetCursor, "w") {
    u16 o = curCursor;
    setCursor(a[0]);
    return o;
}

API(USER, GetCursor, "") {
    return curCursor;
}

API(USER, ShowCursor, "w") {
    return cursorShow += a[0] ? 1 : -1;
}

API(USER, GetDoubleClickTime, "") {
    return 452;
}

API(USER, SetDoubleClickTime, "w") {
    return 0;
}

API(USER, SwapMouseButton, "w") {
    return 0;
}

// ---- Painting
API(USER, GetDC, "w") {
    Wnd *w = a[0] ? W(a[0]) : desk;
    return w ? getDC(w) : 0;
}

API(USER, GetWindowDC, "w") {
    Wnd *w = a[0] ? W(a[0]) : desk;
    return w ? getDC(w, 2) : 0;
}

// Of the flags only 1 (DCX_WINDOW) matters here.
API(USER, GetDCEx, "wwl") {
    Wnd *w = a[0] ? W(a[0]) : desk;
    return w ? getDC(w, a[2] & 1 ? 2 : 1) : 0;
}

API(USER, ReleaseDC, "ww") {
    releaseDC(a[1]);
    return 1;
}

API(USER, WindowFromDC, "w") {
    DC *d = dcOf(a[0]);
    return d ? d->hwnd : 0;
}

// PAINTSTRUCT, 32 bytes: 0 the DC, 2 the background still has to be erased, 4 the rectangle to paint.
API(USER, BeginPaint, "wp") {
    WA(0);
    Rc r;
    u16 h = beginPaint(w, r);
    FP p = a[1];
    memset(gp(p, 32), 0, 32);
    w16(p, h);
    w16(p + 2, w->erase); /* not erased: the window stays marked, as in Windows */
    putRc(p + 4, r);
    return h;
}

API(USER, EndPaint, "wp") {
    WA(0);
    endPaint(w, r16(a[1]));
    return 1;
}

// Client coordinates to the screen, where update regions are kept.
static Rgn toScreen(Wnd *w, Rgn r) {
    r.move(w->cr.l, w->cr.t);
    return r;
}

API(USER, InvalidateRect, "wpw") {
    Wnd *w = W(a[0]);
    if (!w) {
        if (!a[0])
            for (Wnd *k : vector<Wnd *>(desk->kids)) invalidate(k);
        return 0;
    }
    if (HI(a[1])) {
        Rgn r = toScreen(w, Rgn(getRc(a[1])));
        invalidate(w, &r, a[2], !(w->style & WsClipKids));
    } else
        invalidate(w, nullptr, a[2], !(w->style & WsClipKids));
    return 0;
}

API(USER, InvalidateRgn, "www") {
    WA(0);
    if (OP o = obj(a[1], ORgn)) {
        Rgn r = toScreen(w, o->rgn);
        invalidate(w, &r, a[2], !(w->style & WsClipKids));
    } else
        invalidate(w, nullptr, a[2], !(w->style & WsClipKids));
    return 0;
}

API(USER, ValidateRect, "wp") {
    WA(0);
    if (HI(a[1])) {
        Rgn r = toScreen(w, Rgn(getRc(a[1])));
        validate(w, &r);
    } else
        validate(w, nullptr);
    return 0;
}

API(USER, ValidateRgn, "ww") {
    WA(0);
    if (OP o = obj(a[1], ORgn)) {
        Rgn r = toScreen(w, o->rgn);
        validate(w, &r);
    } else
        validate(w, nullptr);
    return 0;
}

// With the last argument the background is erased as well.
API(USER, GetUpdateRect, "wpw") {
    WA(0);
    if (HI(a[1])) putRc(a[1], w->upd.empty() ? Rc{} : w->upd.box().off(-w->cr.l, -w->cr.t));
    bool has = !w->upd.empty();
    if (has && a[2] && w->erase) {
        u16 h = getDC(w);
        sendErase(w, h);
        releaseDC(h);
    }
    return has;
}

API(USER, GetUpdateRgn, "www") {
    WA(0);
    if (OP o = obj(a[1], ORgn)) {
        o->rgn = w->upd;
        o->rgn.move(-w->cr.l, -w->cr.t);
    }
    return w->upd.empty() ? 1 : 2;
}

API(USER, ExcludeUpdateRgn, "ww") {
    return 1;
}

// Flags: 1 invalidate, 4 erase, 8 validate, 40h not the children, 100h paint now.
API(USER, RedrawWindow, "wpww") {
    Wnd *w = a[0] ? W(a[0]) : desk;
    if (!w) return 0;
    u32 f = a[3];
    Rgn r;
    bool has = false;
    if (OP o = obj(a[2], ORgn)) {
        r = toScreen(w, o->rgn);
        has = true;
    } else if (HI(a[1])) {
        r = toScreen(w, Rgn(getRc(a[1])));
        has = true;
    }
    if (f & 1) invalidate(w, has ? &r : nullptr, f & 4, !(f & 0x40));
    if (f & 8) validate(w, has ? &r : nullptr);
    if (f & 0x100) updateWindow(w);
    return 1;
}

API(USER, LockWindowUpdate, "w") {
    return 1;
}

// Moves a part of the picture by dx, dy. area, clip: device units. upd: receives what is uncovered and must
// be painted. The copy is needed because source and target overlap.
static void scrollBits(DC *d, Rc area, const Rc *clip, int dx, int dy, Rgn *upd) {
    if (!d->s) return;
    Rc r = clip ? isect(area, *clip) : area;
    Rgn v = d->vis;
    v.move(-d->ox, -d->oy);
    if (d->clipped) v = combine(v, d->clip, 1);
    v = combine(v, Rgn(clip ? *clip : area), 1);
    // Only pixels that are visible can be moved, and only to where drawing is allowed (ok).
    Rgn src = combine(v, Rgn(area), 1), dst = src;
    dst.move(dx, dy);
    Rgn ok = combine(dst, v, 1);
    auto copy = std::make_shared<Surf>(*d->s);
    bool cl = d->clipped;
    Rgn oc = d->clip;
    d->clip = ok;
    d->clipped = true;
    u32 t = d->text;
    blit(d, area.off(dx, dy), copy.get(), area.off(d->ox, d->oy), 0xcc0020);
    d->text = t;
    d->clip = oc;
    d->clipped = cl;
    if (upd) *upd = combine(src, ok, 4);
    (void)r;
}

API(USER, ScrollDC, "wwwppwp") {
    DC *d = dcOf(a[0]);
    if (!d) return 0;
    Rc b = d->vis.box().off(-d->ox, -d->oy), s = HI(a[3]) ? getRc(a[3]) : b, k;
    if (HI(a[4])) k = getRc(a[4]);
    Rgn u;
    scrollBits(d, s, HI(a[4]) ? &k : nullptr, a.s(1), a.s(2), &u);
    if (OP o = obj(a[5], ORgn)) o->rgn = u;
    if (HI(a[6])) putRc(a[6], u.box());
    return 1;
}

// Scrolls a window. kids: move the children too. out: the uncovered part. inval: add it to the update region.
// Returns 1 nothing uncovered, 2 one rectangle, 3 more.
static u32 scrollWnd(
    Wnd *w, int dx, int dy, const Rc *area, const Rc *clip, bool kids, Rgn *out, bool inval, bool erase) {
    if (caretWnd == w) showCaret(false);
    u16 h = getDC(w);
    DC *d = dcOf(h);
    Rgn u;
    Rc a = area ? *area : w->cr.off(-w->cr.l, -w->cr.t);
    DcState keep = *d;
    d->clipped = false;
    scrollBits(d, a, clip, dx, dy, &u);
    (DcState &)*d = keep;
    releaseDC(h);
    // What was waiting to be painted moves along.
    Rgn pend = w->upd;
    if (!pend.empty()) {
        Rgn q = combine(pend, Rgn(a.off(w->cr.l, w->cr.t)), 1);
        w->upd = combine(pend, q, 4);
        q.move(dx, dy);
        q = combine(q, Rgn(clip ? clip->off(w->cr.l, w->cr.t) : a.off(w->cr.l, w->cr.t)), 1);
        w->upd = combine(w->upd, q, 2);
    }
    if (kids) {
        for (Wnd *k : w->kids)
            if (!area || !isect(k->wr, a.off(w->cr.l, w->cr.t)).empty()) shift(k, dx, dy);
        if (!w->kids.empty()) layout++;
    }
    if (out) *out = u;
    if (inval) {
        Rgn q = toScreen(w, u);
        invalidate(w, &q, erase, true);
    }
    if (caretWnd == w) {
        if (!area) {
            caretX += dx;
            caretY += dy;
        }
        showCaret(true);
    }
    return u.empty() ? 1 : u.v.size() == 1 ? 2 : 3;
}

API(USER, ScrollWindow, "wwwpp") {
    WA(0);
    Rc r, k;
    if (HI(a[3])) r = getRc(a[3]);
    if (HI(a[4])) k = getRc(a[4]);
    scrollWnd(
        w, a.s(1), a.s(2), HI(a[3]) ? &r : nullptr, HI(a[4]) ? &k : nullptr, !HI(a[3]), nullptr, true, true);
    return 0;
}

API(USER, ScrollWindowEx, "wwwppwpw") {
    WA(0);
    Rc r, k;
    if (HI(a[3])) r = getRc(a[3]);
    if (HI(a[4])) k = getRc(a[4]);
    Rgn u;
    u32 v = scrollWnd(w, a.s(1), a.s(2), HI(a[3]) ? &r : nullptr, HI(a[4]) ? &k : nullptr, a[7] & 1, &u,
        a[7] & 2, a[7] & 4);
    if (OP o = obj(a[5], ORgn)) o->rgn = u;
    if (HI(a[6])) putRc(a[6], u.box());
    return v;
}

// For metafile.h: a brush as in FillRect.
u16 sysBrushOf(u16 h) {
    return h && h <= 21 ? sysBrush(h - 1) : h;
}

// Rectangles come in logical units, lp2dp makes them pixels. A brush up to 21 is a system color plus 1.
API(USER, FillRect, "wpw") {
    DC *d = dcOf(a[0]);
    if (!d) return 0;
    Rc r = getRc(a[1]);
    lp2dp(d, r.l, r.t);
    lp2dp(d, r.r, r.b);
    if (r.l > r.r) std::swap(r.l, r.r);
    if (r.t > r.b) std::swap(r.t, r.b);
    fillBrush(d, r, obj(a[2] && a[2] <= 21 ? sysBrush(a[2] - 1) : a[2], OBrush));
    return 1;
}

// Always one pixel wide.
API(USER, FrameRect, "wpw") {
    DC *d = dcOf(a[0]);
    if (!d) return 0;
    Rc r = getRc(a[1]);
    lp2dp(d, r.l, r.t);
    lp2dp(d, r.r, r.b);
    OP b = obj(a[2], OBrush);
    if (!b || r.empty()) return 0;
    fillBrush(d, {r.l, r.t, r.r, r.t + 1}, b);
    fillBrush(d, {r.l, r.b - 1, r.r, r.b}, b);
    fillBrush(d, {r.l, r.t, r.l + 1, r.b}, b);
    fillBrush(d, {r.r - 1, r.t, r.r, r.b}, b);
    return 1;
}

API(USER, InvertRect, "wp") {
    DC *d = dcOf(a[0]);
    if (!d) return 0;
    Rc r = getRc(a[1]);
    lp2dp(d, r.l, r.t);
    lp2dp(d, r.r, r.b);
    invert(d, r);
    return 1;
}

API(USER, DrawFocusRect, "wp") {
    DC *d = dcOf(a[0]);
    if (!d) return 0;
    Rc r = getRc(a[1]);
    lp2dp(d, r.l, r.t);
    lp2dp(d, r.r, r.b);
    drawFocus(d, r);
    return 1;
}

// The caret starts hidden. a[1]: 0 solid, 1 gray (drawn solid too), or a bitmap.
API(USER, CreateCaret, "wwww") {
    WA(0);
    caretDraw(false);
    caretWnd = w;
    caretBmp = a[1] > 1 ? a[1] : 0;
    caretW = a[2] ? a[2] : 1;
    caretH = a[3] ? a[3] : 1;
    if (OP b = obj(caretBmp, OBitmap)) {
        caretW = b->bmp->w;
        caretH = b->bmp->h;
    }
    caretHide = 1;
    caretOn = false;
    return 1;
}

API(USER, DestroyCaret, "") {
    caretDraw(false);
    caretWnd = nullptr;
    return 1;
}

API(USER, SetCaretPos, "ww") {
    if (!caretWnd) return 0;
    caretDraw(false);
    caretX = a.s(0);
    caretY = a.s(1);
    if (!caretHide) {
        caretNext = msNow() + 530;
        caretDraw(true);
    }
    return 1;
}

API(USER, GetCaretPos, "p") {
    w16(a[0], caretX);
    w16(a[0] + 2, caretY);
    return 1;
}

API(USER, ShowCaret, "w") {
    if (caretWnd && (!a[0] || caretWnd->h == a[0])) showCaret(true);
    return 1;
}

API(USER, HideCaret, "w") {
    if (caretWnd && (!a[0] || caretWnd->h == a[0])) showCaret(false);
    return 1;
}

API(USER, GetCaretBlinkTime, "") {
    return 530;
}

API(USER, SetCaretBlinkTime, "w") {
    return 0;
}

// For our edit control: the caret of window w at x, y; nullptr takes it away.
void caretFor(Wnd *w, int x, int y, int cw, int h) {
    if (!w) {
        caretDraw(false);
        caretWnd = nullptr;
        return;
    }
    if (caretWnd != w) {
        caretDraw(false);
        caretWnd = w;
        caretOn = false;
        caretHide = 0;
    } else
        caretDraw(false);
    caretBmp = 0;
    caretX = x;
    caretY = y;
    caretW = cw;
    caretH = h;
    caretNext = msNow() + 530;
    if (!caretHide) caretDraw(true);
}

API(USER, GetSysColor, "w") {
    return sysColor(a[0]);
}

// Changes the brushes in place, so handles that programs hold show the new colors.
API(USER, SetSysColors, "wpp") {
    for (u32 i = 0; i < a[0]; i++) {
        u16 k = r16(a[1] + i * 2);
        if (k < 21) {
            cols[k] = r32(a[2] + i * 4);
            if (colBr[k]) obj(colBr[k])->color = cols[k];
        }
    }
    for (Wnd *w : vector<Wnd *>(desk->kids)) {
        sendMsg(w, WM_SYSCOLORCHANGE);
        if (w->vis()) {
            ncPaint(w);
            invalidate(w);
        }
    }
    return 1;
}

API(USER, GetSystemMetrics, "w") {
    return metric(a[0]);
}

API(USER, LoadCursor, "wp") {
    return loadIcon(a[0] ? modOf(a[0]) : nullptr, rname(a[1]), true);
}

API(USER, LoadIcon, "wp") {
    return loadIcon(a[0] ? modOf(a[0]) : nullptr, rname(a[1]), false);
}

API(USER, LoadIconHandler, "ww") {
    FP p = glock(a[0]);
    return p ? iconFrom(gp(p, 0), false, cur->tdb) : 0;
}

API(USER, DrawIcon, "wwww") {
    DC *d = dcOf(a[0]);
    if (!d) return 0;
    int x = a.s(1), y = a.s(2);
    lp2dp(d, x, y);
    drawIcon(d, x, y, a[3]);
    return 1;
}

// Arguments: instance, width, height, planes, bits, AND picture, XOR picture. Pictures with 1 or 24 bits;
// with others the XOR picture stays black.
API(USER, CreateIcon, "wwwwwpp") {
    int w = a[1], h = a[2], bpp = a[4], pl = a[3], p1 = (w + 15) / 16 * 2;
    Surf an(w, h, true), xo(w, h, bpp * pl == 1);
    u8 *q = gp(a[5], p1 * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) an.row(y)[x] = q[y * p1 + (x >> 3)] >> (7 - (x & 7)) & 1 ? 0xffffff : 0;
    if (xo.mono) {
        q = gp(a[6], p1 * h);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                xo.row(y)[x] = q[y * p1 + (x >> 3)] >> (7 - (x & 7)) & 1 ? 0xffffff : 0;
    } else if (bpp == 24) {
        int p2 = (w * 3 + 1) & ~1;
        q = gp(a[6], p2 * h);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                xo.row(y)[x] = q[y * p2 + x * 3 + 2] << 16 | q[y * p2 + x * 3 + 1] << 8 | q[y * p2 + x * 3];
    }
    return makeIcon(an, xo, w / 2, h / 2, cur->tdb);
}

// Arguments: instance, hot spot x, y, width, height, AND picture, XOR picture.
API(USER, CreateCursor, "wwwwwpp") {
    int w = a[3], h = a[4], p1 = (w + 15) / 16 * 2;
    Surf an(w, h, true), xo(w, h, true);
    u8 *q = gp(a[5], p1 * h), *z = gp(a[6], p1 * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            an.row(y)[x] = q[y * p1 + (x >> 3)] >> (7 - (x & 7)) & 1 ? 0xffffff : 0;
            xo.row(y)[x] = z[y * p1 + (x >> 3)] >> (7 - (x & 7)) & 1 ? 0xffffff : 0;
        }
    return makeIcon(an, xo, a[1], a[2], cur->tdb);
}

// Icons and cursors stay until their owner is gone.
API(USER, DestroyIcon, "w") {
    return 1;
}

API(USER, DestroyCursor, "w") {
    return 1;
}

API(USER, CopyIcon, "ww") {
    FP p = glock(a[1]);
    if (!p) return 0;
    u32 n = gsize(a[1]);
    u16 h = galloc(2, n, modOf(a[0]) ? modOf(a[0])->h : 0);
    memcpy(gp(glock(h), 0), gp(p, 0), n);
    return h;
}

API(USER, CopyCursor, "ww") {
    return USER_CopyIcon(a);
}

API(USER, GetIconID, "wl") {
    FP p = glock(a[0]);
    return p ? bestIcon(gp(p, 6), LO(a[1]) == 1 || LO(a[1]) == 12) : 0;
}

API(USER, GetInternalIconHeader, "pp") {
    memcpy(gp(a[1], 12), gp(a[0], 12), 12);
    return 1;
}

// Gives the sizes and the addresses of the parts: header, AND picture, XOR picture.
API(USER, DumpIcon, "pppp") {
    FP p = a[0];
    int h = r16(p + 6), p1 = r16(p + 8), p2 = (r16(p + 4) * r8(p + 11) + 15) / 16 * 2 * r8(p + 10);
    w16(a[1], 12);
    w32(a[2], p + 12);
    w32(a[3], p + 12 + p1 * h);
    return p1 * h | p2 * h << 16;
}

// The resource is a DIB with a header of 40 or 12 bytes; the one of Windows 2 is not supported.
API(USER, LoadBitmap, "wp") {
    Module *m = a[0] ? modOf(a[0]) : findModule("DISPLAY");
    const u8 *p = resData(m, findRes(m, rid(2), rname(a[1])));
    if (!p) return 0;
    bool mono = false;
    u32 n;
    memcpy(&n, p, 4);
    if (n != 40 && n != 12) {
        lg("LoadBitmap: old format");
        return 0;
    }
    auto s = dibSurf(p, p + dibColors(p), nullptr, 0, &mono);
    if (!s) return 0;
    s->mono = mono;
    return bitmapFrom(s);
}

// ---- Clipboard
//
// Formats: 1 text, 2 bitmap, 7 text in the DOS character set, 9 palette, C000h and up registered by name.
// Handle 0 means that the owner makes the data when someone asks (WM_RENDERFORMAT). Text is shared with the
// Mac.

// clips: format to handle. clipOrder: the formats in the order they were set. clipView: the first viewer.
static Wnd *clipOpen, *clipOwner;
static std::map<u16, u16> clips;
static vector<u16> clipOrder;
static u16 clipView;

// Takes over new text from the Mac, with CR LF as line ends. It replaces everything.
static void clipSync() {
    string s;
    if (hostText(s)) {
        for (auto &e : clips)
            if (e.second) gfree(e.second);
        clips.clear();
        clipOrder.clear();
        clipOwner = nullptr;
        string t;
        for (size_t i = 0; i < s.size(); i++) {
            if (s[i] == '\n' && (!i || s[i - 1] != '\r')) t += '\r';
            t += s[i];
        }
        u16 h = galloc(0x2002, t.size() + 1, 0xffff);
        pstr(glock(h), t.substr(0, 65000));
        clips[1] = h;
        clipOrder.push_back(1);
    }
}

API(USER, OpenClipboard, "w") {
    if (clipOpen && W(clipOpen->h) && clipOpen != W(a[0]) && clipOpen->task != cur) return 0;
    clipOpen = W(a[0]);
    if (!clipOpen) clipOpen = desk;
    clipSync();
    return 1;
}

API(USER, CloseClipboard, "") {
    clipOpen = nullptr;
    if (clipView && W(clipView)) sendH(clipView, WM_DRAWCLIPBOARD);
    return 1;
}

API(USER, EmptyClipboard, "") {
    if (clipOwner && W(clipOwner->h)) sendMsg(clipOwner, WM_DESTROYCLIPBOARD);
    for (auto &e : clips) {
        // Bitmaps and palettes are GDI objects, not memory.
        if (e.second && e.first != 2 && e.first != 9) gfree(e.second);
    }
    clips.clear();
    clipOrder.clear();
    clipOwner = clipOpen;
    return 1;
}

API(USER, SetClipboardData, "ww") {
    if (!clips.count(a[0])) clipOrder.push_back(a[0]);
    clips[a[0]] = a[1];
    if (a[1] && a[0] != 2 && a[0] != 9) {
        // The data must outlive the program that put it there.
        gsetowner(a[1], 0xffff);
    }
    if ((a[0] == 1 || a[0] == 7) && a[1]) {
        string s = gstr(glock(a[1])), t;
        for (char x : s)
            if (x != '\r') t += x;
        hostSetText(t);
    }
    return a[1];
}

static u16 clipGet(u16 f) {
    auto it = clips.find(f);
    if (it == clips.end()) {
        // The two kinds of text stand in for each other.
        if (f == 1 && clips.count(7)) return clipGet(7);
        if (f == 7 && clips.count(1)) return clipGet(1);
        return 0;
    }
    if (!it->second && clipOwner && W(clipOwner->h)) {
        sendMsg(clipOwner, WM_RENDERFORMAT, f);
        it = clips.find(f);
        return it == clips.end() ? 0 : it->second;
    }
    return it->second;
}

API(USER, GetClipboardData, "w") {
    return clipGet(a[0]);
}

API(USER, IsClipboardFormatAvailable, "w") {
    clipSync();
    return clips.count(a[0]) || (a[0] == 7 && clips.count(1)) || (a[0] == 1 && clips.count(7));
}

API(USER, EnumClipboardFormats, "w") {
    if (!a[0]) return clipOrder.empty() ? 0 : clipOrder[0];
    for (size_t i = 0; i + 1 < clipOrder.size(); i++)
        if (clipOrder[i] == a[0]) return clipOrder[i + 1];
    return 0;
}

API(USER, CountClipboardFormats, "") {
    clipSync();
    return clips.size();
}

API(USER, RegisterClipboardFormat, "p") {
    return atomAdd(0, gstr(a[0]));
}

API(USER, GetClipboardFormatName, "wpw") {
    string s = a[0] >= 0xc000 ? atomName(0, a[0]) : "";
    pstr(a[1], s, a[2]);
    return s.size();
}

API(USER, GetClipboardOwner, "") {
    return clipOwner && W(clipOwner->h) ? clipOwner->h : 0;
}

API(USER, GetClipboardViewer, "") {
    return clipView;
}

API(USER, SetClipboardViewer, "w") {
    u16 o = clipView;
    clipView = a[0];
    sendH(clipView, WM_DRAWCLIPBOARD);
    return o;
}

API(USER, ChangeClipboardChain, "ww") {
    if (clipView == a[0])
        clipView = a[1];
    else
        sendH(clipView, WM_CHANGECBCHAIN, a[0], a[1]);
    return 1;
}

API(USER, GetOpenClipboardWindow, "") {
    return clipOpen ? clipOpen->h : 0;
}

API(USER, GetPriorityClipboardFormat, "pw") {
    clipSync();
    for (u32 i = 0; i < a[1]; i++) {
        u16 f = r16(a[0] + i * 2);
        if (clips.count(f)) return f;
    }
    return clips.empty() ? 0 : -1;
}

// For our edit control.
string clipText() {
    clipSync();
    u16 h = clipGet(1);
    return h ? gstr(glock(h)) : "";
}

void clipSetText(const string &s) {
    for (auto &e : clips)
        if (e.second && e.first != 2 && e.first != 9) gfree(e.second);
    clips.clear();
    clipOrder.clear();
    clipOwner = nullptr;
    u16 h = galloc(0x2002, s.size() + 1, 0xffff);
    pstr(glock(h), s);
    clips[1] = h;
    clipOrder.push_back(1);
    string t;
    for (char x : s)
        if (x != '\r') t += x;
    hostSetText(t);
    if (clipView) sendH(clipView, WM_DRAWCLIPBOARD);
}

// ---- Rectangles and small things
API(USER, SetRect, "pwwww") {
    putRc(a[0], {a.s(1), a.s(2), a.s(3), a.s(4)});
    return 0;
}

API(USER, SetRectEmpty, "p") {
    putRc(a[0], {});
    return 0;
}

API(USER, CopyRect, "pp") {
    putRc(a[0], getRc(a[1]));
    return 0;
}

API(USER, InflateRect, "pww") {
    Rc r = getRc(a[0]);
    putRc(a[0], {r.l - a.s(1), r.t - a.s(2), r.r + a.s(1), r.b + a.s(2)});
    return 0;
}

API(USER, OffsetRect, "pww") {
    putRc(a[0], getRc(a[0]).off(a.s(1), a.s(2)));
    return 0;
}

API(USER, IntersectRect, "ppp") {
    Rc r = isect(getRc(a[1]), getRc(a[2]));
    putRc(a[0], r);
    return !r.empty();
}

API(USER, UnionRect, "ppp") {
    Rc r = join(getRc(a[1]), getRc(a[2]));
    putRc(a[0], r);
    return !r.empty();
}

// a without b, but only if the rest is a rectangle again. Otherwise a stays as it is.
API(USER, SubtractRect, "ppp") {
    Rc x = getRc(a[1]), y = isect(x, getRc(a[2]));
    if (!y.empty()) {
        if (y.t == x.t && y.b == x.b) {
            if (y.l == x.l)
                x.l = y.r;
            else if (y.r == x.r)
                x.r = y.l;
        } else if (y.l == x.l && y.r == x.r) {
            if (y.t == x.t)
                x.t = y.b;
            else if (y.b == x.b)
                x.b = y.t;
        }
    }
    if (x.empty()) x = {0, 0, 0, 0};
    putRc(a[0], x);
    return !x.empty();
}

API(USER, PtInRect, "pl") {
    return getRc(a[0]).has((s16)LO(a[1]), (s16)HI(a[1]));
}

API(USER, IsRectEmpty, "p") {
    return getRc(a[0]).empty();
}

API(USER, EqualRect, "pp") {
    return getRc(a[0]) == getRc(a[1]);
}

API(USER, MessageBeep, "w") {
    beep((s16)a[0]);
    return 1;
}

// Always 90 percent free.
API(USER, GetFreeSystemResources, "w") {
    return 90;
}

// Asks all other programs; one that answers 0 stops it. Then the app ends, it does not return.
API(USER, ExitWindows, "lw") {
    vector<u16> l;
    for (Wnd *w : desk->kids)
        if (!w->owner && w->task != cur) l.push_back(w->h);
    for (u16 h : l)
        if (Wnd *w = W(h))
            if (!LO(sendMsg(w, WM_QUERYENDSESSION))) return 0;
    for (u16 h : l)
        if (Wnd *w = W(h)) sendMsg(w, WM_ENDSESSION, 1);
    present(true);
    fprintf(stderr, "Windows ends\n");
    if (!headless) sysSound("SystemExit", true);
    extern void audioEnd();
    extern void hostEnd(int);
    audioEnd();
    hostEnd(0);
    return 0;
}

// Would end Windows, run a DOS program and start Windows again. There is no DOS here, so it fails; setup
// programs only use it to replace files that are in use.
API(USER, ExitWindowsExec, "pp") {
    return 0;
}

// 1 beep, 5 border, 10 key speed, 13 and 24 icon spacing, 14 and 16 screen saver, 22 key delay, 25 wrap icon
// titles, 27 menus to the left, 31 font of icon titles, 35 fast Alt+Tab. Setting (the other numbers) has no
// effect.
API(USER, SystemParametersInfo, "wwpw") {
    switch (a[0]) {
    case 1: w16(a[2], 1); return 1;
    case 5: w16(a[2], 1); return 1;
    case 10: w16(a[2], 31); return 1;
    case 13:
        if (HI(a[2])) w16(a[2], 75);
        return 1;
    case 14: w16(a[2], 120); return 1;
    case 16: w16(a[2], 0); return 1;
    case 22: w16(a[2], 2); return 1;
    case 24:
        if (HI(a[2])) w16(a[2], 75);
        return 1;
    case 25: w16(a[2], 1); return 1;
    case 27: w16(a[2], 0); return 1;
    // LOGFONT, 50 bytes: 0 height, 8 weight, 17 pitch and family, 18 name.
    case 31: {
        FP p = a[2];
        memset(gp(p, 50), 0, 50);
        w16(p, -11);
        w16(p + 8, 400);
        w8(p + 17, 0x22);
        pstr(p + 18, "MS Sans Serif");
        return 1;
    }
    case 35: w16(a[2], 0); return 1;
    }
    return 1;
}

// Starts WINHELP.EXE if it does not run yet and sends it the request in shared memory.
API(USER, WinHelp, "wpwl") {
    string f = gstr(a[1]);
    u16 cmd = a[2];
    FP dt = a[3];
    Wnd *hw = nullptr;
    for (Wnd *k : desk->kids)
        if (same(k->cls->name, "MS_WINHELP")) hw = k;
    if (!hw) {
        // HELP_QUIT: nothing to do.
        if (cmd == 2) return 1;
        winExec("winhelp.exe -x", 1);
        // Let it run until its window is there.
        for (int i = 0; i < 20 && !hw; i++) {
            for (Wnd *k : desk->kids)
                if (same(k->cls->name, "MS_WINHELP")) hw = k;
            if (!hw) switchTasks();
        }
        if (!hw) return 0;
    }
    string key;
    // The block: 0 length, 2 command, 4 number, 12 offset of the file name, 14 offset of a keyword, then the
    // texts. Commands with a text: 101h keyword, 105h part of a keyword, 102h macro.
    if (cmd == 0x101 || cmd == 0x105 || cmd == 0x102) key = gstr(dt);
    int n = 16 + f.size() + 1 + key.size() + 1;
    u16 g = galloc(0x2002, n, 0xffff);
    FP p = glock(g);
    w16(p, n);
    w16(p + 2, cmd);
    w32(p + 4, dt);
    w16(p + 12, 16);
    pstr(p + 16, f);
    if (!key.empty()) {
        w16(p + 14, 16 + f.size() + 1);
        pstr(p + 16 + f.size() + 1, key);
    }
    u32 r = sendMsg(hw, atomAdd(0, "WM_WINHELP"), a[0], g);
    gfree(g);
    return r ? 1 : 1;
}

// ---- Text
//
// Finds the end of the line that starts at i. brk: break at a width of `width` pixels. pre: "&" is a mark and
// takes no room. next: where the next line starts. A word that is too long for a line is not cut.
static int wrap(DC *d, const string &s, size_t i, int width, size_t &next, bool brk, bool pre) {
    size_t e = i, sp = 0;
    int w = 0;
    bool has = false;
    Font *f = fontOf(d);
    while (e < s.size() && s[e] != '\r' && s[e] != '\n') {
        int g = pre && s[e] == '&' ? 0 : f->glyph(s[e]).adv;
        if (brk && w + g > width && e > i) {
            // Back to the last space; more spaces are skipped.
            if (has) {
                next = sp + 1;
                while (next < s.size() && s[next] == ' ') next++;
                return sp;
            }
            if (s[e] == ' ') {
                next = e + 1;
                return e;
            }
            // No space so far: take the word to its end.
            size_t q = e;
            while (q < s.size() && s[q] != ' ' && s[q] != '\r' && s[q] != '\n') q++;
            next = q + (q < s.size() && s[q] == ' ');
            e = q;
            if (e < s.size() && (s[e] == '\r' || s[e] == '\n')) break;
            return e;
        }
        if (s[e] == ' ') {
            sp = e;
            has = true;
        }
        w += g;
        e++;
    }
    next = e;
    if (next < s.size() && s[next] == '\r') next++;
    if (next < s.size() && s[next] == '\n') next++;
    return e;
}

// The average width of a letter, the unit of tab stops.
static int aveWidth(DC *d) {
    static const string all = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    return std::max(1, (textWidth(d, all) + 26) / 52);
}

// fmt, the DT_ flags: 1 center, 2 right, 4 middle, 8 bottom, 10h break lines, 20h single line, 40h tabs, 80h
// tab width in the second byte, 100h no clipping, 200h with external leading, 400h only measure, 800h "&" is
// a letter. Units are pixels.
void drawText(DC *d, const string &s0, Rc &r, u32 fmt) {
    string s = s0;
    // ul: the letter with the line under it, or -1. lh: line height. tabs: letters for each tab.
    int ul = -1;
    Font *f = fontOf(d);
    int lh = f->m.h + (fmt & 0x200 ? f->m.el : 0), tabs = (fmt & 0x80) ? (fmt >> 8) & 255 : 8;
    // With 80h the second byte is a number, so the flags in it do not exist.
    if (fmt & 0x80) fmt &= 0xff;
    bool single = fmt & 0x20, brk = (fmt & 0x10) && !single, pre = !(fmt & 0x800);

    struct L {
        string t;
        int ul;
        int w;
    };

    // Draws or measures one line: the runs between tabs, which reach to the next multiple of the tab width.
    vector<L> ls;
    auto wid = [&](const string &t, bool draw, int x, int y, u32 cr) {
        int w = 0;
        string run;
        auto flush = [&] {
            if (draw && !run.empty()) {
                if (d->bkmode == 2) {
                    int rw = textWidth(d, run);
                    fillRect(d, {x + w, y, x + w + rw, y + f->m.h}, d->bk);
                }
                textAt(d, x + w, y, run, cr);
            }
            w += textWidth(d, run);
            run.clear();
        };
        for (char k : t) {
            if (k == '\t' && (fmt & 0x40)) {
                flush();
                int tw = tabs * aveWidth(d);
                w = (w / tw + 1) * tw;
            } else
                run += k;
        }
        flush();
        return w;
    };
    // Cut the text into lines and take out the "&" marks; "&&" is one "&".
    size_t i = 0;
    do {
        size_t next;
        size_t e = single ? s.size() : wrap(d, s, i, r.w(), next, brk, pre);
        string t = s.substr(i, e - i);
        ul = -1;
        if (pre) {
            string q;
            for (size_t k = 0; k < t.size(); k++) {
                if (t[k] == '&') {
                    if (k + 1 < t.size() && t[k + 1] == '&') {
                        q += '&';
                        k++;
                    } else if (k + 1 < t.size())
                        ul = q.size();
                    continue;
                }
                q += t[k];
            }
            t = q;
        }
        if (single) {
            for (char &x : t)
                if (x == '\r' || x == '\n') x = ' ';
            next = s.size();
        }
        ls.push_back({t, ul, 0});
        // Always go on by at least one letter.
        if (next <= i && next < s.size()) next = i + 1;
        i = next;
    } while (i < s.size());
    int mw = 0;
    for (auto &l : ls) {
        l.w = wid(l.t, false, 0, 0, 0);
        mw = std::max(mw, l.w);
    }
    int H = ls.size() * lh;
    // Only measure: middle and bottom move the rectangle, for a single line.
    if (fmt & 0x400) {
        if (single && (fmt & 0xc)) {
            int y = fmt & 4 ? (r.t + r.b - H) / 2 : r.b - H;
            r.b = y + H;
        } else
            r.b = r.t + H;
        if (!brk || mw > r.w() || true) r.r = r.l + mw;
        return;
    }
    int y = r.t;
    if (single) {
        if (fmt & 4)
            y = r.t + (r.h() - H) / 2;
        else if (fmt & 8)
            y = r.b - H;
    }
    bool cl = d->clipped;
    Rgn oc = d->clip;
    if (!(fmt & 0x100)) {
        d->clip = cl ? combine(d->clip, Rgn(r), 1) : Rgn(r);
        d->clipped = true;
    }
    // Draw, and put the line under the letter one pixel below the base line.
    for (auto &l : ls) {
        int x = fmt & 1 ? r.l + (r.w() - l.w) / 2 : fmt & 2 ? r.r - l.w : r.l;
        wid(l.t, true, x, y, d->text);
        if (l.ul >= 0 && l.ul < (int)l.t.size()) {
            int ux = x + textWidth(d, l.t.substr(0, l.ul)), uw = textWidth(d, l.t.substr(l.ul, 1));
            fillRect(d, {ux, y + f->m.asc + 1, ux + uw, y + f->m.asc + 2}, d->text);
        }
        y += lh;
    }
    d->clip = oc;
    d->clipped = cl;
}

// Works in pixels: the rectangle goes there and back. The result is the height of the text.
API(USER, DrawText, "wpwpw") {
    DC *d = dcOf(a[0]);
    if (!d) return 0;
    string s = a.s(2) < 0 ? gstr(a[1]) : a[2] ? string((char *)gp(a[1], a[2]), a[2]) : "";
    Rc r = getRc(a[3]), q = r;
    lp2dp(d, q.l, q.t);
    lp2dp(d, q.r, q.b);
    // y grows upward in some mapping modes.
    bool flip = q.b < q.t && r.b >= r.t;
    if (flip) std::swap(q.t, q.b);
    Rc z = q;
    drawText(d, s, z, a[4]);
    Rc m = q;
    if (a[4] & 0x400) {
        dp2lp(d, z.l, z.t);
        dp2lp(d, z.r, z.b);
        if (flip) std::swap(z.t, z.b);
        putRc(a[3], z);
        return abs(z.h());
    }
    drawText(d, s, m, a[4] | 0x400);
    return m.h();
}

// n tab stops at `tabs`, words, counted from org. One stop alone is the width of all; without any it is 8
// letters. Returns height and width.
static u32 tabbed(DC *d, int x, int y, const string &s, int n, FP tabs, int org, bool draw) {
    int w = 0;
    string run;
    Font *f = fontOf(d);
    int def = 8 * aveWidth(d);
    if (n == 1) {
        def = (s16)r16(tabs);
        n = 0;
    }
    auto flush = [&] {
        if (draw && !run.empty()) textOut(d, x + w, y, run, 0, nullptr, nullptr);
        w += textWidth(d, run);
        run.clear();
    };
    for (char k : s) {
        if (k != '\t') {
            run += k;
            continue;
        }
        flush();
        int pos = x + w - org, t = 0;
        bool ok = false;
        for (int i = 0; i < n; i++) {
            t = (s16)r16(tabs + i * 2);
            if (t > pos) {
                ok = true;
                break;
            }
        }
        if (!ok) t = def ? (pos / def + 1) * def : pos;
        int nx = t + org;
        if (draw && d->bkmode == 2) fillRect(d, {x + w, y, nx, y + f->m.h}, d->bk);
        w = nx - x;
    }
    flush();
    return (u32)f->m.h << 16 | (u16)w;
}

API(USER, TabbedTextOut, "wwwpwwpw") {
    DC *d = dcOf(a[0]);
    return d ? tabbed(d, a.s(1), a.s(2), string((char *)gp(a[3], std::max<int>(1, a[4])), a[4]), a[5], a[6],
                   a.s(7), true)
             : 0;
}

API(USER, GetTabbedTextExtent, "wpwwp") {
    DC *d = dcOf(a[0]);
    return d ? tabbed(d, 0, 0, string((char *)gp(a[1], std::max<int>(1, a[2])), a[2]), a[3], a[4], 0, false)
             : 0;
}

// Arguments: DC, brush, procedure, data, length, x, y, width, height. Without a procedure data is a text,
// which we draw in the color for gray. Otherwise the procedure draws into a DC of 1 bit, and its black pixels
// are taken.
API(USER, GrayString, "wwplwwwww") {
    DC *d = dcOf(a[0]);
    if (!d) return 0;
    int n = a[4], cw = a[7], ch = a[8];
    if (!HI(a[2])) {
        string s = n ? string((char *)gp(a[3], n), n) : gstr(a[3]);
        u32 t = d->text;
        int m = d->bkmode;
        d->bkmode = 1;
        d->text = sysColor(17);
        textOut(d, a.s(5), a.s(6), s, 0, nullptr, nullptr);
        d->text = t;
        d->bkmode = m;
        return 1;
    }
    if (!n) n = gstr(a[3]).size();
    if (!cw || !ch) {
        string s = gstr(a[3], n);
        cw = cw ? cw : textWidth(d, s);
        ch = ch ? ch : fontOf(d)->m.h;
    }
    extern DC *rawDc(u16);
    u16 mh = newDC();
    DC *m = rawDc(mh);
    m->mem = true;
    m->s = std::make_shared<Surf>(cw, ch, true);
    std::fill(m->s->px.begin(), m->s->px.end(), 0xffffff);
    m->vis = Rgn(Rc{0, 0, cw, ch});
    m->font = d->font;
    m->hfont = d->hfont;
    callProc(a[2], {mh, HI(a[3]), LO(a[3]), (u16)n}, cur->inst);
    auto s = m->s;
    freeDC(mh);
    int x = a.s(5), y = a.s(6);
    lp2dp(d, x, y);
    for (int j = 0; j < ch; j++)
        for (int i = 0; i < cw; i++)
            if (!s->row(j)[i]) fillRect(d, {x + i, y + j, x + i + 1, y + j + 1}, sysColor(17));
    return 1;
}

// Puts back a WM_QUIT that the loop of a dialog has taken (menu.cpp), for the loop outside it.
void requit(int code) {
    cur->u->quit = true;
    cur->u->code = code;
}

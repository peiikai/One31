// USER: windows, messages, menus, dialogs, controls
#pragma once
#include "gdi.h"
#include <deque>

enum {
    WM_CREATE = 1,
    WM_DESTROY,
    WM_MOVE,
    WM_SIZE = 5,
    WM_ACTIVATE,
    WM_SETFOCUS,
    WM_KILLFOCUS,
    WM_ENABLE = 10,
    WM_SETREDRAW,
    WM_SETTEXT,
    WM_GETTEXT,
    WM_GETTEXTLENGTH,
    WM_PAINT,
    WM_CLOSE,
    WM_QUERYENDSESSION,
    WM_QUIT,
    WM_QUERYOPEN,
    WM_ERASEBKGND,
    WM_SYSCOLORCHANGE,
    WM_ENDSESSION,
    WM_SHOWWINDOW = 0x18,
    WM_CTLCOLOR,
    WM_WININICHANGE,
    WM_ACTIVATEAPP = 0x1c,
    WM_CANCELMODE = 0x1f,
    WM_SETCURSOR,
    WM_MOUSEACTIVATE,
    WM_CHILDACTIVATE,
    WM_GETMINMAXINFO = 0x24,
    WM_PAINTICON = 0x26,
    WM_ICONERASEBKGND,
    WM_NEXTDLGCTL,
    WM_DRAWITEM = 0x2b,
    WM_MEASUREITEM,
    WM_DELETEITEM,
    WM_VKEYTOITEM,
    WM_CHARTOITEM,
    WM_SETFONT,
    WM_GETFONT,
    WM_QUERYDRAGICON = 0x37,
    WM_COMPAREITEM = 0x39,
    WM_WINDOWPOSCHANGING = 0x46,
    WM_WINDOWPOSCHANGED,
    WM_NCCREATE = 0x81,
    WM_NCDESTROY,
    WM_NCCALCSIZE,
    WM_NCHITTEST,
    WM_NCPAINT,
    WM_NCACTIVATE,
    WM_GETDLGCODE,
    WM_NCMOUSEMOVE = 0xa0,
    WM_NCLBUTTONDOWN,
    WM_NCLBUTTONUP,
    WM_NCLBUTTONDBLCLK,
    WM_NCRBUTTONDOWN,
    WM_KEYDOWN = 0x100,
    WM_KEYUP,
    WM_CHAR,
    WM_DEADCHAR,
    WM_SYSKEYDOWN,
    WM_SYSKEYUP,
    WM_SYSCHAR,
    WM_INITDIALOG = 0x110,
    WM_COMMAND,
    WM_SYSCOMMAND,
    WM_TIMER,
    WM_HSCROLL,
    WM_VSCROLL,
    WM_INITMENU,
    WM_INITMENUPOPUP,
    WM_SYSTIMER,
    WM_MENUSELECT = 0x11f,
    WM_MENUCHAR,
    WM_ENTERIDLE,
    WM_MOUSEMOVE = 0x200,
    WM_LBUTTONDOWN,
    WM_LBUTTONUP,
    WM_LBUTTONDBLCLK,
    WM_RBUTTONDOWN,
    WM_RBUTTONUP,
    WM_RBUTTONDBLCLK,
    WM_PARENTNOTIFY = 0x210,
    WM_MDICREATE = 0x220,
    WM_MDIDESTROY,
    WM_MDIACTIVATE,
    WM_MDIRESTORE,
    WM_MDINEXT,
    WM_MDIMAXIMIZE,
    WM_MDITILE,
    WM_MDICASCADE,
    WM_MDIICONARRANGE,
    WM_MDIGETACTIVE,
    WM_MDISETMENU = 0x230,
    WM_DROPFILES = 0x233,
    WM_CUT = 0x300,
    WM_COPY,
    WM_PASTE,
    WM_CLEAR,
    WM_UNDO,
    WM_DESTROYCLIPBOARD = 0x307,
    WM_DRAWCLIPBOARD,
    WM_CHANGECBCHAIN = 0x30d,
    WM_RENDERFORMAT = 0x305,
    WM_USER = 0x400
};

constexpr u32 WsPopup = 0x80000000, WsChild = 0x40000000, WsMin = 0x20000000, WsVisible = 0x10000000,
              WsDisabled = 0x08000000, WsClipSib = 0x04000000, WsClipKids = 0x02000000, WsMax = 0x01000000,
              WsCaption = 0x00c00000, WsBorder = 0x00800000, WsDlgFrame = 0x00400000, WsV = 0x00200000,
              WsH = 0x00100000, WsSys = 0x00080000, WsThick = 0x00040000, WsMinBox = 0x00020000,
              WsMaxBox = 0x00010000, WsGroup = 0x20000, WsTab = 0x10000;

struct Cls {
    string name;
    u16 style = 0;
    FP proc = 0;
    int clsX = 0, wndX = 0;
    u16 inst = 0, icon = 0, cursor = 0, brush = 0;
    FP menu = 0;
    string menuName;
    Module *mod = nullptr;
    vector<u8> extra;
    bool sys = false;
    u16 atom = 0;
};

struct Scr {
    int min = 0, max = 0, pos = 0;
    bool off1 = false, off2 = false;
    int track = -1;
};

struct State {
    virtual ~State() {}
};

struct Wnd {
    u16 h = 0;
    Wnd *parent = nullptr, *owner = nullptr;
    vector<Wnd *> kids;
    Cls *cls = nullptr;
    u32 style = 0, ex = 0;
    Rc wr, cr, normal;
    FP proc = 0;
    u16 inst = 0, menu = 0, sysmenu = 0, id = 0;
    string text;
    vector<u8> extra;
    std::map<string, u16> props;
    Scr sb[2];
    Rgn upd;
    bool erase = false, act = false, dead = false, flash = false;
    Task *task = nullptr;
    std::shared_ptr<Surf> surf;
    u16 ownDC = 0;
    std::shared_ptr<State> st;
    bool wasMax = false, popHid = false;
    u16 lastPopup = 0;
    int hot = 0;
    Rc shown;
    string shownText;
    bool host = false, needSize = false, ncp = false;
    int minX = -1, minY = -1;

    bool vis() const { return style & WsVisible; }

    bool child() const { return (style & (WsChild | WsPopup)) == WsChild; }

    bool iconic() const { return style & WsMin; }

    bool enabled() const { return !(style & WsDisabled); }
};

extern Wnd *desk, *active, *focus, *capture;

inline void disableWnd(Wnd *w) {
    w->style |= WsDisabled;
    if (capture == w) capture = nullptr;
}

extern u32 layout;
extern int mouseX, mouseY;
extern u8 keys[256];
Wnd *W(u16 h);
Wnd *topOf(Wnd *w);
bool reallyVisible(Wnd *w);
bool isDesc(Wnd *w, Wnd *p);
u32 sendMsg(Wnd *w, u16 msg, u16 wp = 0, u32 lp = 0);
u32 sendH(u16 h, u16 msg, u16 wp = 0, u32 lp = 0);
void postMsg(u16 h, u16 msg, u16 wp, u32 lp);
u32 defWindow(Wnd *w, u16 msg, u16 wp, u32 lp);
bool getMsg(Msg &m, u16 h, u16 lo, u16 hi, bool remove, bool wait);
u32 dispatchMsg(const Msg &m);
void translateMsg(const Msg &m);
bool waitHw(Msg &m,
    int ms =
        -1); // waitHw: the next mouse or key event in a loop of our own; hwnd is the window under the mouse
Wnd *createWindow(const string &cls, const string &text, u32 style, u32 ex, int x, int y, int w, int h,
    Wnd *parent, u16 menu, u16 inst, u32 param);
void destroyWindow(Wnd *w);
void showWindow(Wnd *w, int cmd);
void setPos(Wnd *w, u16 after, Rc r, u16 flags);
void setActive(Wnd *w);
void setFocus(Wnd *w);
void setText(Wnd *w, const string &s);
string getText(Wnd *w);
void invalidate(Wnd *w, const Rgn *r = nullptr, bool erase = true, bool kids = true);
void updateWindow(Wnd *w);
void frameChanged(Wnd *w);
void ncPaint(Wnd *w);
Rc clientOf(Wnd *w, Rc r);
u16 getDC(Wnd *w, int kind = 1);
void releaseDC(u16 h);
int ncHit(Wnd *w, int x, int y);
bool ncDown(Wnd *w, int ht, int x, int y, bool dbl);
void sysCommand(Wnd *w, u16 cmd, u32 lp);
u16 beginPaint(Wnd *w, Rc &r);
void endPaint(Wnd *w, u16 hdc);
Rgn visRgn(Wnd *w, int kind);
u32 sysColor(int i);
u16 sysBrush(int i);
int metric(int i);
Surf *oem(int id);
u16 loadIcon(Module *m, const RName &n, bool cursor);
void drawIcon(DC *d, int x, int y, u16 icon);
void drawText(DC *d, const string &s, Rc &r, u32 fmt);
void drawFocus(DC *d, Rc r);
void beep(int kind = 0);

struct Item {
    u16 flags = 0;
    u16 id = 0;
    u16 sub = 0;
    string text;
    u32 data = 0;
    u16 bmp = 0;
    Rc r;
}; // flags: MF_

struct Menu {
    u16 h = 0;
    vector<Item> it;
    bool bar = false;
    u16 owner = 0;
    int w = 0, hh = 0;
    int tabX = 0;
};

Menu *M(u16 h);
u16 loadMenu(Module *m, const RName &n);
int menuBarHeight(Wnd *w, int width);
void drawMenuBar(Wnd *w, DC *d, int hot = -1);
void freeMenu(u16 h);
u16 sysMenuOf(Wnd *w);
Item *menuItem(u16 h, u16 id, u16 flags, Menu **owner = nullptr);
int trackMenu(Wnd *w, u16 menu, int x, int y, int how, int key = 0, bool ret = false);
int menuBarHit(Wnd *w, int x, int y);
void drawScroll(DC *d, Rc r, bool vert, Scr &s, bool enabled, int pressed, bool ctl = false);
void trackScroll(Wnd *w, int bar, int x, int y);
Rc scrollRect(Wnd *w, int bar);
void setScroll(Wnd *w, int bar, int mn, int mx, int pos, bool redraw, bool range);
u32 ctlColor(Wnd *ctl, u16 hdc, int type);
bool isDialogMsg(Wnd *dlg, const Msg &m);
bool callFilter(int code, const Msg &m);
int messageBox(Wnd *owner, const string &text, const string &title, u16 flags);
u32 dialogBox(Module *m, const u8 *tmpl, Wnd *owner, FP proc, u32 param, u16 inst, bool modal);
void pushButton(DC *d, Rc r, bool down, bool def);
extern u32 mnemoOf(const string &s);
void setCursor(u16 h);
void setTimer(u16 h, u16 id, int ms, FP proc, bool sys = false);
void killTimer(u16 h, u16 id, bool sys = false);
void showCaret(bool on);

struct Stack {
    u16 old;
    FP p;
    Stack(int n);
    ~Stack();
}; // room on the program's stack

void present(bool force = false);
// mac.mm
void hostWindow(u16 h, Rc r, const string &title, std::shared_ptr<vector<u32>> px, bool top, bool shaped);
void hostGone(u16 h);

struct SceneWin {
    u16 h;
    int l, t, w;
    bool icon;
    std::shared_ptr<vector<u32>> px;
};

void hostScene(vector<SceneWin> v, std::shared_ptr<vector<u32>> bg, int w, int h);
void hostDrag(u16 h, int dx, int dy); // the Mac moves this window with the mouse; dx, dy: the mouse in it
extern bool classic;
void hostOrder(const vector<u16> &front, u16 active);
void hostCursor(std::shared_ptr<vector<u32>> px, int hx, int hy);
void hostBeep();
void hostSetText(const string &s);
bool hostText(string &s);
void hostWarp(int x, int y);
void hostPlay(const string &file);
bool hostScript();
void savePng(const string &f, const vector<u32> &px, int w, int h);
extern u16 hwndNext;

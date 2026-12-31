// user.h: what the files of our USER share: windows, messages, menus, dialogs, controls.
//
// USER is spread over four files:
//   user.cpp       windows, the message loop, input, painting, icons, clipboard, DrawText
//   controls.cpp   the standard controls (button, edit, list box, ...) and scroll bars
//   menu.cpp       menus, accelerators, dialogs, message boxes
//   misc.cpp       KEYBOARD, SOUND, TOOLHELP and the small remains of USER
// The Mac side (windows, pasteboard, pointer, test scripts) is in mac.mm; its functions begin with "host".
//
// Rules for code that uses this:
//   - A window has a 16-bit handle for programs (u16) and an object for us (Wnd *). W() finds the object.
//   - sendMsg() may run code of the program, and that may destroy any window. Keep the handle and ask W(h)
//     again after each call that can send a message.
//   - All positions in Wnd are pixels on the screen, also those of child windows.
//   - Whatever changes place, order or visibility of a window must do layout++ (setPos does it).

#pragma once
#include "gdi.h"
#include <deque>

// The messages of Windows 3.1 by their real numbers. An entry without a value is the one before plus 1.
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
    // Not in the documented API: a timer of USER's own, see SetSystemTimer.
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

// The window styles (WS_...), upper half of the 32 bits. WsV and WsH are the scroll bars, WsSys the system
// menu box, WsThick the frame that can be sized. WsCaption is WsBorder and WsDlgFrame together, so test it
// with (style & WsCaption) == WsCaption. WsGroup and WsTab share their bits with WsMinBox and WsMaxBox: child
// windows use the first meaning, the others the second.
constexpr u32 WsPopup = 0x80000000, WsChild = 0x40000000, WsMin = 0x20000000, WsVisible = 0x10000000,
              WsDisabled = 0x08000000, WsClipSib = 0x04000000, WsClipKids = 0x02000000, WsMax = 0x01000000,
              WsCaption = 0x00c00000, WsBorder = 0x00800000, WsDlgFrame = 0x00400000, WsV = 0x00200000,
              WsH = 0x00100000, WsSys = 0x00080000, WsThick = 0x00040000, WsMinBox = 0x00020000,
              WsMaxBox = 0x00010000, WsGroup = 0x20000, WsTab = 0x10000;

// A window class, registered by a program or built in (`sys`). clsX and wndX are the bytes of extra data for
// the class and for each of its windows. The menu is a number in `menu` or a name in `menuName`. brush is a
// handle or, up to 21, a system color plus 1.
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

// One scroll bar. off1, off2: the first and the last arrow are switched off. track: the place of the thumb in
// pixels while the mouse drags it, otherwise -1.
struct Scr {
    int min = 0, max = 0, pos = 0;
    bool off1 = false, off2 = false;
    int track = -1;
};

// Base of what our own controls and menus remember for each window (Wnd::st).
struct State {
    virtual ~State() {}
};

struct Wnd;

// The owner of a window, kept as a handle where programs can see it: Windows has it 6 bytes into the data of a
// window, at the offset that is the handle, in the segment that is the instance of the desktop. Civilization II's
// encyclopedia changes it there. An owner that is gone reads as none.
class Owner {
    u16 h = 0;

public:
    static void init(); // makes the segment
    void at(u16 hwnd); // for this window from now on, without an owner
    operator Wnd *() const;

    Wnd *operator->() const { return *this; }

    Owner &operator=(Wnd *w);
    Owner() = default;
    Owner(const Owner &) = delete;

    Owner &operator=(const Owner &w) { return *this = (Wnd *)w; }
};

// A window. All windows form a tree under `desk`; kids are in Z order, the topmost first.
struct Wnd {
    // The handle. The desktop's is 100h.
    u16 h = 0;
    // parent is the desktop for every window that is not a child. owner: the window that a popup belongs to.
    Wnd *parent = nullptr;
    Owner owner;
    vector<Wnd *> kids;
    Cls *cls = nullptr;
    u32 style = 0, ex = 0;
    // The whole window, its client area, and the place to return to from an icon or full size. On the screen.
    Rc wr, cr, normal;
    // The window procedure, a far pointer into the program or to a thunk of ours.
    FP proc = 0;
    u16 inst = 0, menu = 0, sysmenu = 0, id = 0;
    string text;
    // The cbWndExtra bytes that GetWindowWord and GetWindowLong read.
    vector<u8> extra;
    std::map<string, u16> props;
    // Scroll bars: 0 horizontal, 1 vertical. A scroll bar control uses 0 for both directions.
    Scr sb[2];
    // The part that must be painted again, on the screen.
    Rgn upd;
    // erase: the background is due as well. act: the caption is shown as active. dead: destroyed, but
    // the object remains.
    bool erase = false, act = false, dead = false, flash = false;
    Task *task = nullptr;
    // The picture of the whole window with frame and children. Only windows directly on the desktop have one.
    std::shared_ptr<Surf> surf;
    // The DC that stays with the window (CS_OWNDC, CS_CLASSDC).
    u16 ownDC = 0;
    std::shared_ptr<State> st;
    // wasMax: it was maximized before it became an icon. popHid: hidden together with its owner.
    bool wasMax = false, popHid = false;
    // The popup of this window that was active last (GetLastActivePopup).
    u16 lastPopup = 0;
    // The caption button held down (8 minimize, 9 maximize), or -1 after Alt was pressed alone.
    int hot = 0;
    // Place and title as the Mac last got them, for seamless windows.
    Rc shown;
    string shownText;
    // host: there is a Mac window for it. needSize: WM_SIZE and WM_MOVE wait for the first show.
    // ncp: the frame must be painted before the client area.
    bool host = false, needSize = false, ncp = false;
    // The place of its icon, relative to the parent's client area; -1 if it has none yet.
    int minX = -1, minY = -1;

    bool vis() const { return style & WsVisible; }

    bool child() const { return (style & (WsChild | WsPopup)) == WsChild; }

    bool iconic() const { return style & WsMin; }

    bool enabled() const { return !(style & WsDisabled); }
};

// The desktop, the active top window, and the windows with the keyboard and the mouse, for all programs.
extern Wnd *desk, *active, *focus, *capture;

inline void disableWnd(Wnd *w) {
    w->style |= WsDisabled;
    if (capture == w) capture = nullptr;
}

// Counts the changes of place, order and visibility. A DC then works out its visible region again.
extern u32 layout;

// The pointer on the screen, and the keys as the messages taken so far tell it: 80h down, 1 toggled.
extern int mouseX, mouseY;
extern u8 keys[256];

// The window with handle h, or nullptr.
Wnd *W(u16 h);

// The ancestor directly on the desktop.
Wnd *topOf(Wnd *w);
bool reallyVisible(Wnd *w);

// w is p or lies somewhere below it.
bool isDesc(Wnd *w, Wnd *p);

// Sending waits for the answer, also from another program. sendH takes a handle. Posting puts the message in
// the queue of the window's program; window 0 is our own program, FFFFh all top windows.
u32 sendMsg(Wnd *w, u16 msg, u16 wp = 0, u32 lp = 0);
u32 sendH(u16 h, u16 msg, u16 wp = 0, u32 lp = 0);
void postMsg(u16 h, u16 msg, u16 wp, u32 lp);
u32 defWindow(Wnd *w, u16 msg, u16 wp, u32 lp);

// The heart of GetMessage and PeekMessage. h, lo, hi: only this window and these message numbers (0 for all).
// remove: take it out. wait: do not return without one.
bool getMsg(Msg &m, u16 h, u16 lo, u16 hi, bool remove, bool wait);
u32 dispatchMsg(const Msg &m);
void translateMsg(const Msg &m);

// The next raw mouse or key event, for a loop of our own (menus, dragging). ms: how long to wait, -1 without
// end. hwnd is the top window under the mouse, or that of the window that has captured it.
bool waitHw(Msg &m, int ms = -1);

// style and ex as in CreateWindowEx, place relative to the parent. menu is the id for a child window.
// param reaches WM_CREATE. nullptr if there is no such class or the program refused.
Wnd *createWindow(const string &cls, const string &text, u32 style, u32 ex, int x, int y, int w, int h,
    Wnd *parent, u16 menu, u16 inst, u32 param);
void destroyWindow(Wnd *w);

// cmd is one of the SW_ numbers, see user.cpp. So are the flags of setPos.
void showWindow(Wnd *w, int cmd);
void setPos(Wnd *w, u16 after, Rc r, u16 flags);
void setActive(Wnd *w);
void setFocus(Wnd *w);
void setText(Wnd *w, const string &s);
string getText(Wnd *w);

// r: a region on the screen, or everything.
void invalidate(Wnd *w, const Rgn *r = nullptr, bool erase = true, bool kids = true);
void updateWindow(Wnd *w);

// Work out the client area again and paint the frame, after a change of style or menu.
void frameChanged(Wnd *w);
void ncPaint(Wnd *w);

// The client area of a window whose outside is r.
Rc clientOf(Wnd *w, Rc r);

// kind: 1 client area, 2 whole window; for +4 and +8 see visRgn in user.cpp.
u16 getDC(Wnd *w, int kind = 1);
void releaseDC(u16 h);

// The part of the window at x, y: one of the HT numbers, see user.cpp.
int ncHit(Wnd *w, int x, int y);
bool ncDown(Wnd *w, int ht, int x, int y, bool dbl);
void sysCommand(Wnd *w, u16 cmd, u32 lp);
u16 beginPaint(Wnd *w, Rc &r);
void endPaint(Wnd *w, u16 hdc);
Rgn visRgn(Wnd *w, int kind);

// Colors, brushes and sizes by the numbers of GetSysColor and GetSystemMetrics.
u32 sysColor(int i);
u16 sysBrush(int i);
int metric(int i);

// A picture of the display driver by its OBM_ number, for example 32754 for the system menu box.
Surf *oem(int id);

// An icon or cursor from a module's resources; nullptr is the display driver, where the standard ones are.
u16 loadIcon(Module *m, const RName &n, bool cursor);
void drawIcon(DC *d, int x, int y, u16 icon);

// fmt: the DT_ flags. With 400h (DT_CALCRECT) it draws nothing and makes r fit the text.
void drawText(DC *d, const string &s, Rc &r, u32 fmt);
void drawFocus(DC *d, Rc r);
void beep(int kind = 0);

// One line of a menu. flags are the MF_ ones. id is the command, sub the handle of a submenu, data what the
// program gave for an item it draws itself, r the place inside the menu.
struct Item {
    u16 flags = 0;
    u16 id = 0;
    u16 sub = 0;
    string text;
    u32 data = 0;
    u16 bmp = 0;
    Rc r;
};

// bar: it is the bar of a window. w, hh: the size of a pop-up. tabX: where the text after a tab starts.
struct Menu {
    u16 h = 0;
    vector<Item> it;
    bool bar = false;
    u16 owner = 0;
    int w = 0, hh = 0;
    int tabX = 0;
};

// The menu with handle h, or nullptr.
Menu *M(u16 h);
u16 loadMenu(Module *m, const RName &n);
int menuBarHeight(Wnd *w, int width);
void drawMenuBar(Wnd *w, DC *d, int hot = -1);
void freeMenu(u16 h);

// The system menu, made when it is first asked for.
u16 sysMenuOf(Wnd *w);

// flags with 400h (MF_BYPOSITION): id is a position. owner: receives the menu that holds the item.
Item *menuItem(u16 h, u16 id, u16 flags, Menu **owner = nullptr);

// Runs a menu until something is chosen or it is closed. how: 0 bar with the mouse, 1 system menu with the
// mouse, 2 keyboard, 3 system menu of an icon, 4 TrackPopupMenu.
int trackMenu(Wnd *w, u16 menu, int x, int y, int how, int key = 0, bool ret = false);

// The item of the menu bar at x, y or -1.
int menuBarHit(Wnd *w, int x, int y);

// pressed: 0 none, 1 the first arrow, 2 the last. ctl: it is a control and not on a window's frame.
void drawScroll(DC *d, Rc r, bool vert, Scr &s, bool enabled, int pressed, bool ctl = false);

// bar: 0 horizontal, 1 vertical; for trackScroll and setScroll also 2, a scroll bar control.
void trackScroll(Wnd *w, int bar, int x, int y);
Rc scrollRect(Wnd *w, int bar);

// range: set mn and mx. Otherwise set pos.
void setScroll(Wnd *w, int bar, int mn, int mx, int pos, bool redraw, bool range);

// Asks the parent for the colors of a control (WM_CTLCOLOR); returns the brush. type: the CTLCOLOR_ number.
u32 ctlColor(Wnd *ctl, u16 hdc, int type);

// The keys of a dialog: Tab, arrows, Enter, Esc, Alt with a letter. true: the message is dealt with.
bool isDialogMsg(Wnd *dlg, const Msg &m);

// Offers a message to the WH_MSGFILTER hook. true: the hook took it.
bool callFilter(int code, const Msg &m);
int messageBox(Wnd *owner, const string &text, const string &title, u16 flags);

// tmpl is a dialog template. modal: returns the result of EndDialog, or -1. Otherwise the window
// handle, or 0.
u32 dialogBox(Module *m, const u8 *tmpl, Wnd *owner, FP proc, u32 param, u16 inst, bool modal);
void pushButton(DC *d, Rc r, bool down, bool def);

// The letter after "&", as a capital, or 0.
extern u32 mnemoOf(const string &s);

// h 0 only notes that there is none; the Mac keeps the pointer it has.
void setCursor(u16 h);

// sys: WM_SYSTIMER instead of WM_TIMER. proc: called in place of the window procedure, if not 0.
void setTimer(u16 h, u16 id, int ms, FP proc, bool sys = false);
void killTimer(u16 h, u16 id, bool sys = false);

// Calls nest: after two calls with false the caret needs two with true.
void showCaret(bool on);

// n zeroed bytes on the stack of the running program, for structures we pass to it. p is their address.
// They are gone when the object goes out of scope, so objects must end in the opposite order.
struct Stack {
    u16 old;
    FP p;
    Stack(int n);
    ~Stack();
};

// Shows all changes on the Mac. Without force at most once every 12 ms.
void present(bool force = false);

// ---- The Mac side (mac.mm)
// Pictures are rows of 32 bit pixels, 00RRGGBB unless noted.

// Seamless: makes or changes the Mac window for window h. px: a new picture or nullptr. top: always on top.
// shaped: an icon, where the color FF00FE is see-through.
void hostWindow(u16 h, Rc r, const string &title, std::shared_ptr<vector<u32>> px, bool top, bool shaped);
void hostGone(u16 h);

// Classic: one window on the desktop picture. px is nullptr if the picture is the same as last time.
struct SceneWin {
    u16 h;
    int l, t, w;
    bool icon;
    std::shared_ptr<vector<u32>> px;
};

// All windows of the classic desktop, topmost first. bg: a new desktop picture or nullptr.
void hostScene(vector<SceneWin> v, std::shared_ptr<vector<u32>> bg, int w, int h);

// While h is dragged the Mac moves it with the mouse by itself. dx, dy: the mouse inside it. h 0 ends it.
void hostDrag(u16 h, int dx, int dy);

// true: one Mac window shows the whole desktop. false: seamless, each window is a Mac window.
extern bool classic;

// Seamless: the order, topmost first, and the active window.
void hostOrder(const vector<u16> &front, u16 active);

// 32 x 32 pixels with alpha in the top 8 bits. hx, hy: the hot spot.
void hostCursor(std::shared_ptr<vector<u32>> px, int hx, int hy);
void hostBeep();

// The Mac's pasteboard. hostText gives text only if it is new since the last call. The Mac's lines
// end in LF.
void hostSetText(const string &s);
bool hostText(string &s);

// Moves the pointer to a place on the desktop.
void hostWarp(int x, int y);
void hostPlay(const string &file);

// Runs the next line of the test script; false: the script is over.
bool hostScript();
void savePng(const string &f, const vector<u32> &px, int w, int h);

// The handle given out last; createWindow counts up from it in steps of 4.
extern u16 hwndNext;

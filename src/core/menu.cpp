// Menus, accelerators, dialogs, message boxes.
//
// The part of USER that programs know as LoadMenu, TrackPopupMenu, TranslateAccelerator, DialogBox and
// MessageBox. The controls in a dialog are in controls.cpp, windows and messages in user.cpp.
//
// In this order:
//   - menu data and resources, the system menu of a window
//   - the menu bar: layout and drawing
//   - pop-up menus and trackMenu(), the loop that runs while a menu is open
//   - the menu functions for programs
//   - accelerators: keys that stand for commands
//   - dialogs: keyboard handling (isDialogMsg), the default procedure, building one from its template,
//     running it
//   - message boxes, which are dialogs without a template
//
// Good to know before changing anything:
//   - A menu is a Menu on our side, found by its handle with M(h). Programs only ever see the handle. The
//     Item flags are the MF_ values of Windows, so they go to and from programs unchanged.
//   - Each Item has a rectangle `r`: from the corner of the bar in a menu bar, from the corner of the menu
//     window in a pop-up. layoutBar() and measure() set it.
//   - sendMsg() runs the program's code, which can change or destroy the menu, the window or the DC. Hence
//     the checks with W(h) and M(h) afterwards. Do not keep an Item pointer across it without need.
//   - Messages are numbers where Windows has different names for the same one: WM_USER is DM_GETDEFID for a
//     dialog, BM_GETCHECK for a button and STM_SETICON for a static.
#include "user.h"
#include <functional>

// Item flags, the MF_ values of Windows. Bmp: `bmp` is a bitmap instead of a text. Popup: `sub` is another
// menu. BarBreak and Break: the item starts a new column, with BarBreak a line before it; in the bar, a new
// row. Owner: the program draws the item. Sep: a separator. Help: at the right end of the bar.
// ByPos is no property of an item: it tells a function that a number is a position, not an id.
enum {
    Gray = 1,
    Dis = 2,
    Bmp = 4,
    Check = 8,
    Popup = 0x10,
    BarBreak = 0x20,
    Break = 0x40,
    ByPos = 0x400,
    Owner = 0x100,
    Sep = 0x800,
    Help = 0x4000
};

// All menus by handle.
static std::map<u16, Menu *> menus;
static u16 nextMenu = 0x2000;
// Height of a row in the menu bar.
constexpr int RowH = 18;

Menu *M(u16 h) {
    auto it = menus.find(h);
    return it == menus.end() ? nullptr : it->second;
}

static u16 newMenu() {
    do nextMenu += 4;
    while (menus.count(nextMenu) || !nextMenu);
    Menu *m = new Menu;
    m->h = nextMenu;
    menus[nextMenu] = m;
    return nextMenu;
}

// Deletes a menu with all its submenus.
void freeMenu(u16 h) {
    Menu *m = M(h);
    if (!m) return;
    menus.erase(h);
    for (auto &i : m->it)
        if (i.sub) freeMenu(i.sub);
    delete m;
}

// Readers for resources: sz takes a text with end mark and moves p behind it, le a 16-bit number.
static string sz(const u8 *&p) {
    string s((const char *)p);
    p += s.size() + 1;
    return s;
}

static u16 le(const u8 *p) {
    return p[0] | p[1] << 8;
}

// Reads a menu from its resource, from p on. An item is: flags (word), id (word, not for a submenu), text
// with end mark. The items of a submenu follow at once. 0x80 (MF_END) marks the last item of each menu.
static u16 parseMenu(const u8 *&p) {
    u16 h = newMenu();
    for (;;) {
        u16 f = le(p);
        p += 2;
        Item i;
        i.flags = f & ~0x80 & 0x7fff;
        if (!(f & Popup)) {
            i.id = le(p);
            p += 2;
        }
        i.text = sz(p);
        if (f & Popup) i.sub = parseMenu(p);
        // No text, no id and no flags: a separator.
        else if (i.text.empty() && !i.id && !(f & ~0x80 & 0xff))
            i.flags |= Sep;
        M(h)->it.push_back(i);
        if (f & 0x80) break;
    }
    return h;
}

// Resource type 4 is a menu. It begins with a version and the size of the rest of the header, both words.
u16 loadMenu(Module *m, const RName &n) {
    const u8 *p = resData(m, findRes(m, rid(4), n));
    if (!p) return 0;
    p += 4 + le(p + 2);
    return parseMenu(p);
}

// Finds an item by position (fl has ByPos) or by its id, also in the submenus. `ow` receives the menu it is
// in.
Item *menuItem(u16 h, u16 id, u16 fl, Menu **ow) {
    Menu *m = M(h);
    if (!m) return nullptr;
    if (fl & ByPos) {
        if (id >= m->it.size()) return nullptr;
        if (ow) *ow = m;
        return &m->it[id];
    }
    for (auto &i : m->it) {
        if (i.sub) {
            if (Item *q = menuItem(i.sub, id, fl, ow)) return q;
        } else if (i.id == id && !(i.flags & Sep)) {
            if (ow) *ow = m;
            return &i;
        }
    }
    // Programs may also name a submenu by its handle where an id is expected.
    for (auto &i : m->it)
        if (i.sub && i.sub == id) {
            if (ow) *ow = m;
            return &i;
        }
    return nullptr;
}

// The system menu of a window. Makes it at the first call; each call sets which commands are gray at present.
// The ids are the SC_ commands: 0xf000 size, 0xf010 move, 0xf020 minimize, 0xf030 maximize, 0xf040 next
// window, 0xf060 close, 0xf120 restore, 0xf130 Task List.
u16 sysMenuOf(Wnd *w) {
    bool kid = w->child() && w->parent && w->parent->cls &&
               !strcasecmp(w->parent->cls->name.c_str(),
                   "MDICLIENT"); // other child windows get the standard menu: Word looks for Switch To in it
    if (!w->sysmenu) {
        u16 h = newMenu();
        Menu *m = M(h);
        auto add = [&](u16 id, const char *t) {
            Item i;
            i.id = id;
            i.text = t;
            if (!*t) i.flags = Sep;
            m->it.push_back(i);
        };
        // mm: has a minimize or maximize button. th: has a sizing frame.
        bool mm = w->style & (WsMinBox | WsMaxBox), th = w->style & WsThick;
        if (mm) add(0xf120, "&Restore");
        add(0xf010, "&Move");
        if (th || mm) add(0xf000, "&Size");
        if (mm) {
            add(0xf020, "Mi&nimize");
            add(0xf030, "Ma&ximize");
            add(0, "");
        }
        add(0xf060, kid ? "&Close\tCtrl+F4" : "&Close\tAlt+F4");
        if (mm || kid) {
            add(0, "");
            if (kid)
                add(0xf040, "Nex&t\tCtrl+F6");
            else
                add(0xf130, "S&witch To...\tCtrl+Esc");
        }
        w->sysmenu = h;
    }
    Menu *m = M(w->sysmenu);
    // big: maximized. ic: an icon.
    bool big = w->style & WsMax, ic = w->iconic();
    if (m)
        for (auto &i : m->it) {
            bool g = false;
            switch (i.id) {
            case 0xf120: g = !big && !ic; break;
            case 0xf010: g = big; break;
            case 0xf000: g = big || ic || !(w->style & WsThick); break;
            case 0xf020: g = ic || !(w->style & WsMinBox); break;
            case 0xf030: g = big || !(w->style & WsMaxBox); break;
            default: continue;
            }
            i.flags = g ? i.flags | Gray : i.flags & ~(Gray | Dis);
        }
    return w->sysmenu;
}

// 13 is SYSTEM_FONT.
static Font *sysFont(DC *d) {
    selectObj(d->h, stockObj(13));
    return fontOf(d);
}

// The text of an item without "&". ul receives the index of the underlined letter or -1. "&&" is a real "&".
// The character 8 (\b, "to the right") is left out as well.
static string plain(const string &s, int *ul = nullptr) {
    string o;
    if (ul) *ul = -1;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '&' && i + 1 < s.size()) {
            i++;
            if (s[i] != '&' && ul) *ul = o.size();
        }
        if (s[i] != 8) o += s[i];
    }
    return o;
}

// The underlined letter as a capital, 0 if there is none.
u32 mnemoOf(const string &s) {
    for (size_t i = 0; i + 1 < s.size(); i++)
        if (s[i] == '&') {
            if (s[i + 1] == '&') {
                i++;
                continue;
            }
            return toupper((u8)s[i + 1]);
        }
    return 0;
}

// Copies the part `f` of a picture to x, y.
static void put(DC *d, int x, int y, Surf *s, Rc f, u32 rop = 0xcc0020) {
    if (s) blit(d, {x, y, x + f.w(), y + f.h()}, s, f, rop);
}

// Draws a text with its underlined letter.
static void drawLabel(DC *d, int x, int y, const string &t, u32 cr) {
    int ul;
    string p = plain(t, &ul);
    d->bkmode = 1;
    textAt(d, x, y, p, cr);
    if (ul >= 0) {
        int a = textWidth(d, p.substr(0, ul)), b = textWidth(d, p.substr(ul, 1));
        int base = fontOf(d)->m.asc + 1;
        fillRect(d, {x + a, y + base, x + a + b, y + base + 1}, cr);
    }
}

// Colors 17 gray text, 14 highlighted text, 7 menu text.
static u32 textColor(const Item &i, bool sel) {
    return i.flags & (Gray | Dis) && i.flags & Gray ? sysColor(17) : sysColor(sel ? 14 : 7);
}

// The bitmap of an item, or null.
static Surf *itemBmp(const Item &i) {
    if (!(i.flags & Bmp)) return nullptr;
    OP b = obj(i.bmp, OBitmap);
    return b ? b->bmp.get() : nullptr;
}

// ---- the bar
// Gives every item of the bar its place and returns the height of the bar with the line below it. width: of
// the client area. Items that do not fit go to another row.
static int layoutBar(Wnd *w, int width) {
    Menu *m = M(w->menu);
    u16 h = newDC();
    extern DC *rawDc(u16);
    DC *d = rawDc(h);
    sysFont(d);
    int x = 0, y = 0;
    size_t helpAt = m->it.size();
    for (size_t k = 0; k < m->it.size(); k++) {
        // Texts have 8 pixels at each side. The two items that a maximized MDI child adds (bitmap 0xfff0 and
        // 0xfff1, see mdiBar in controls.cpp) are 19 pixels wide.
        Item &i = m->it[k];
        Surf *b = itemBmp(i);
        int iw = i.bmp >= 0xfff0 ? 19 : b ? b->w : textWidth(d, plain(i.text)) + 16;
        if (i.flags & Sep) iw = 0;
        if ((x + iw > width && x) || (i.flags & (Break | BarBreak))) {
            x = 0;
            y += RowH + 1;
        }
        i.r = {x, y, x + iw, y + RowH};
        x += iw;
        // Everything from here on belongs to the right edge.
        if ((i.flags & Help) || i.text[0] == 8 || i.bmp == 0xfff1) helpAt = std::min(helpAt, k);
    }
    // Only if these items are all in the last row.
    if (helpAt < m->it.size() && m->it.back().r.t == m->it[helpAt].r.t) {
        int s = width - m->it.back().r.r;
        if (s > 0)
            for (size_t k = helpAt; k < m->it.size(); k++) m->it[k].r = m->it[k].r.off(s, 0);
    }
    freeDC(h);
    return y + RowH + 1;
}

int menuBarHeight(Wnd *w, int width) {
    return layoutBar(w, width);
}

// The rectangle of the bar: directly above the client area. A vertical scroll bar beside the client area does
// not make it narrower.
static Rc barRc(Wnd *w) {
    Rc r{w->cr.l, 0, w->cr.r + (w->style & WsV ? 16 : 0), 0};
    int h = layoutBar(w, r.w());
    r.b = w->cr.t;
    r.t = r.b - h;
    return r;
} // on the screen

// Draws the bar into a DC of the whole window. hot: the item to highlight, any negative number for none.
void drawMenuBar(Wnd *w, DC *d, int hot) {
    Menu *m = M(w->menu);
    if (!m) return;
    Rc b = barRc(w).off(-w->wr.l, -w->wr.t);
    fillRect(d, {b.l, b.t, b.r, b.b - 1}, sysColor(4));
    fillRect(d, {b.l, b.b - 1, b.r, b.b}, sysColor(6));
    u16 of = d->hfont;
    sysFont(d);
    for (size_t k = 0; k < m->it.size(); k++) {
        Item &i = m->it[k];
        Rc r = i.r.off(b.l, b.t);
        bool sel = (int)k == hot;
        if (i.bmp >= 0xfff0 && (i.flags & Bmp)) {
            // 32754 is OBM_CLOSE. Its right half is the system menu box of an MDI child. 32747 is
            // OBM_RESTORE.
            Surf *s = oem(i.bmp == 0xfff0 ? 32754 : 32747);
            if (i.bmp == 0xfff0)
                put(d, r.l, r.t, s, {s ? s->w / 2 : 0, 0, s ? s->w : 0, 18});
            else {
                put(d, r.l + 2, r.t, s, {0, 0, 17, 18});
                fillRect(d, {r.l + 1, r.t, r.l + 2, r.b}, sysColor(6));
            }
            if (sel) invert(d, r);
            continue;
        }
        if (Surf *s = itemBmp(i)) {
            put(d, r.l, r.t, s, {0, 0, s->w, std::min(s->h, RowH)});
            if (sel) invert(d, r);
            continue;
        }
        if (sel) fillRect(d, r, sysColor(13));
        drawLabel(d, r.l + 8, r.t + 1, i.text, textColor(i, sel));
    }
    selectObj(d->h, of);
}

static void redrawBar(Wnd *w, int hot) {
    u16 h = getDC(w, 2);
    if (DC *d = dcOf(h)) drawMenuBar(w, d, hot);
    releaseDC(h);
}

// The item of the bar at a point of the screen, -1 for none.
int menuBarHit(Wnd *w, int x, int y) {
    Menu *m = M(w->menu);
    if (!m || w->child() || w->iconic()) return -1;
    Rc b = barRc(w);
    for (size_t k = 0; k < m->it.size(); k++)
        if (m->it[k].r.off(b.l, b.t).has(x, y)) return k;
    return -1;
}

// ---- pop-ups
// The state of a menu window: its menu, the selected item (-1: none) and the window the menu belongs to.
struct PopState : State {
    Menu *m;
    int sel = -1;
    Wnd *owner;
};

// Gives every item of a pop-up menu its place, and sets the size of the menu: m->w and m->hh. ow gets
// WM_MEASUREITEM for owner-draw items.
static void measure(Menu *m, Wnd *ow) {
    u16 h = newDC();
    extern DC *rawDc(u16);
    DC *d = rawDc(h);
    Font *f = sysFont(d);
    // x, y: where the next item goes. colW: widest text of this column, tab: widest text behind a tab. bot:
    // the lowest point of all columns.
    int x = 1, y = 1, colW = 0, top = 1, bot = 0;
    size_t first = 0;
    int tab = 0;
    // Ends a column that has the items from `first` up to e. 34 pixels are for the check mark and the arrow.
    auto endCol = [&](size_t e) {
        int wd = colW + (tab ? tab + 12 : 0) + 34;
        for (size_t k = first; k < e; k++) {
            m->it[k].r.l = x;
            m->it[k].r.r = x + wd;
        }
        m->tabX = colW;
        x += wd;
        first = e;
        colW = tab = 0;
    };
    for (size_t k = 0; k < m->it.size(); k++) {
        Item &i = m->it[k];
        if (k && (i.flags & (Break | BarBreak))) {
            endCol(k);
            bot = std::max(bot, y);
            y = top;
            if (i.flags & BarBreak) x++;
        }
        int ih = f->m.h + 2, iw = 0;
        if (i.flags & Sep)
            ih = 7;
        else if (i.flags & Owner) {
            // MEASUREITEMSTRUCT: kind 1 (menu), id at 4, width at 6, height at 8, value at 10. 18 pixels come
            // off the width, as much as other items keep free for the check mark.
            Stack s(14);
            w16(s.p, 1);
            w16(s.p + 4, i.id);
            w32(s.p + 10, i.data);
            sendMsg(ow, WM_MEASUREITEM, 0, s.p);
            iw = (s16)r16(s.p + 6) - 18;
            ih = r16(s.p + 8);
        } else if (Surf *b = itemBmp(i)) {
            iw = b->w;
            ih = b->h + 2;
        } else {
            // "Open\tCtrl+O": the part after the tab goes into a column of its own.
            size_t t = i.text.find_first_of("\t\b");
            iw = textWidth(d, plain(i.text.substr(0, t)));
            if (t != string::npos) tab = std::max(tab, textWidth(d, i.text.substr(t + 1)));
        }
        colW = std::max(colW, iw);
        i.r = {0, y, 0, y + ih};
        y += ih;
    }
    endCol(m->it.size());
    bot = std::max(bot, y);
    m->w = x + 1;
    m->hh = bot + 1;
    freeDC(h);
}

// Draws a pop-up menu. sel: the highlighted item.
static void drawPop(DC *d, Menu *m, int sel, Wnd *ow) {
    frame(d, {0, 0, m->w, m->hh}, sysColor(6));
    fillRect(d, {1, 1, m->w - 1, m->hh - 1}, sysColor(4));
    Font *f = sysFont(d);
    for (size_t k = 0; k < m->it.size(); k++) {
        Item &i = m->it[k];
        Rc r = i.r;
        bool s = (int)k == sel;
        if (k && (i.flags & BarBreak)) fillRect(d, {r.l - 1, 1, r.l, m->hh - 1}, sysColor(6));
        if (i.flags & Sep) {
            fillRect(d, {r.l, r.t + 3, r.r, r.t + 4}, sysColor(6));
            continue;
        }
        if (i.flags & Owner) {
            // DRAWITEMSTRUCT, see drawItem() in controls.cpp. In a menu the window is the menu's handle.
            Stack q(26);
            w16(q.p, 1);
            w16(q.p + 4, i.id);
            w16(q.p + 6, 1);
            w16(q.p + 8, (s ? 1 : 0) | (i.flags & (Gray | Dis) ? 6 : 0) | (i.flags & Check ? 8 : 0));
            w16(q.p + 10, m->h);
            w16(q.p + 12, d->h);
            putRc(q.p + 14, r);
            w32(q.p + 22, i.data);
            u16 dc = d->h;
            sendMsg(ow, WM_DRAWITEM, 0, q.p);
            d = dcOf(dc);
            if (!d) return;
            continue;
        }
        if (s) fillRect(d, r, sysColor(13));
        u32 cr = textColor(i, s);
        int y = r.t + (r.h() - f->m.h) / 2;
        // The check mark (OBM_CHECK) is drawn as a black and white picture, in the colors of the text and the
        // background.
        if (i.flags & Check) {
            if (Surf *b = oem(32760)) {
                u32 t = d->text, bk = d->bk;
                bool om = b->mono;
                b->mono = true;
                d->text = cr;
                d->bk = sysColor(s ? 13 : 4);
                put(d, r.l + 3, r.t + (r.h() - b->h) / 2, b, {0, 0, b->w, b->h});
                b->mono = om;
                d->text = t;
                d->bk = bk;
            }
        }
        // A bitmap item is inverted when selected: 0x330008 is NOTSRCCOPY.
        if (Surf *b = itemBmp(i))
            put(d, r.l + 18, r.t + 1, b, {0, 0, b->w, b->h}, s ? 0x330008 : 0xcc0020);
        else {
            size_t t = i.text.find_first_of("\t\b");
            drawLabel(d, r.l + 18, y, i.text.substr(0, t), cr);
            if (t != string::npos) {
                string k = i.text.substr(t + 1);
                // \t aligns with the column, \b with the right edge.
                textAt(d, i.text[t] == '\b' ? r.r - 16 - textWidth(d, k) : r.l + 18 + m->tabX + 12, y, k, cr);
            }
        }
        // The arrow of a submenu, drawn as four lines of shrinking height.
        if (i.sub) {
            int ax = r.r - 9, ay = (r.t + r.b) / 2;
            for (int j = 0; j < 4; j++) fillRect(d, {ax + j, ay - 3 + j, ax + j + 1, ay + 4 - j}, cr);
        }
    }
}

// The window procedure of open menus. 3 is MA_NOACTIVATE: a menu never takes the activation.
API(USER, MenuWndProc, "wwwl") {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    auto *p = dynamic_cast<PopState *>(w->st.get());
    if (a[1] == WM_PAINT && p) {
        Rc r;
        u16 h = beginPaint(w, r);
        if (DC *d = dcOf(h)) drawPop(d, p->m, p->sel, p->owner);
        endPaint(w, h);
        return 0;
    }
    if (a[1] == WM_ERASEBKGND) return 1;
    if (a[1] == WM_MOUSEACTIVATE) return 3;
    return defWindow(w, a[1], a[2], a[3]);
}

// One level of the open menus: the menu, its window and the selected item.
struct Lv {
    Menu *m;
    Wnd *pw;
    int sel;
};

// Time and window of the last click on the system menu box, for the double click.
static u32 lastUp;
static u16 lastW; // a double click on the system menu box closes the window

// Shows a menu and runs until it is closed. Everything the user does meanwhile arrives in the loop below by
// waitHw(), not in the program's message loop.
//
// how:  0 the bar, with the mouse    1 the system menu, with the mouse    2 keyboard
//       3 the system menu of an icon    4 TrackPopupMenu
// x, y  the mouse, or the place of the menu for 3 and 4
// key   for 2: the letter typed with Alt, 0 for Alt alone
// ret   do not post the chosen command, only return its id (0: nothing chosen)
int trackMenu(Wnd *w, u16 menuH, int x, int y, int how, int key, bool ret) {
    static bool busy;
    if (busy) return 0;
    busy = true;

    // Clears `busy` on every way out.
    struct Busy {
        ~Busy() { busy = false; }
    } bz;

    u16 hw = w->h;
    // bar: the menu bar takes part. mb: the menu of the bar, null if the window has none that is visible.
    // sys: there is a system menu to go to.
    bool bar = how < 3, kid = w->child();
    Menu *mb = how == 4 ? nullptr : kid || w->iconic() ? nullptr : M(w->menu);
    bool sys = (w->style & WsSys) && how != 4;
    vector<Lv> lv;
    capture = w;
    setCursor(loadIcon(nullptr, rid(32512), true));
    // The program hears WM_INITMENU before anything is shown, and may change the menu now.
    if (how != 4)
        sendMsg(w, WM_INITMENU, how == 1 || how == 3 ? sysMenuOf(w) : w->menu);
    else
        sendMsg(w, WM_INITMENU, menuH);
    if (!W(hw)) return 0;
    if (!mb && how == 2) {
        if (!sys) {
            capture = nullptr;
            return 0;
        }
    }
    lv.push_back({mb, nullptr, -2}); // bar: sel -1 is the system menu, -2 nothing
    // The result: the id chosen, and if it came from the system menu. isSys: the open pop-up is the system
    // menu.
    u16 chosen = 0;
    bool chosenSys = false, done = false, isSys = false;
    int kids = 0;
    // select: tells the program which item is highlighted (WM_MENUSELECT), for a status bar. The menu is in
    // the high word of lParam, the flags in the low word; 0x2000 is MF_SYSMENU.
    auto select = [&](Item *i, Menu *m) {
        if (!i)
            sendMsg(w, WM_MENUSELECT, 0, 0);
        else
            sendMsg(w, WM_MENUSELECT, i->sub ? i->sub : i->id,
                (u32)m->h << 16 | (i->flags & 0x7fff) | (isSys ? 0x2000 : 0) | (i->sub ? 0x10 : 0));
    };
    auto paintBar = [&] {
        if (!mb || !bar) return;
        redrawBar(w, lv[0].sel >= 0 ? lv[0].sel : -5);
    };
    // closeTo: closes pop-ups until n levels are left. Level 0 is the bar, so closeTo(1) closes all.
    auto closeTo = [&](size_t n) {
        while (lv.size() > n) {
            Wnd *p = lv.back().pw;
            lv.pop_back();
            if (p && W(p->h) == p) {
                p->st = nullptr;
                destroyWindow(p);
            }
        }
    };
    // open: shows menu m at px, py on the screen. avoid: the item it belongs to. If the menu does not fit at
    // the right or at the bottom it goes to the other side of that. first: select the first item, for the
    // keyboard.
    auto open = [&](Menu *m, int px, int py, Rc avoid, bool first) {
        // WM_INITMENUPOPUP: here programs gray or check their items. The index of the item is in the low
        // word, 1 in the high word for the system menu.
        sendMsg(w, WM_INITMENUPOPUP, m->h, (u32)(isSys ? 1 : 0) << 16 | (u16)std::max(0, lv.back().sel));
        if (!M(m->h) || m->it.empty()) return;
        measure(m, w);
        if (px + m->w > scrW)
            px = std::max(0, avoid.empty() ? scrW - m->w : avoid.l - m->w + (lv.size() > 1 ? 3 : avoid.w()));
        if (py + m->hh > scrH)
            py = std::max(0, avoid.empty() ? scrH - m->hh : lv.size() > 1 ? scrH - m->hh : avoid.t - m->hh);
        auto st = std::make_shared<PopState>();
        st->m = m;
        st->owner = w;
        // The window of the menu must not change which window is active. 8 is WS_EX_TOPMOST. 0x53: show it in
        // front, without moving, sizing or activating it.
        Wnd *a = active;
        Wnd *p = createWindow("#32768", "", WsPopup, 8, px, py, m->w, m->hh, nullptr, 0, cur->inst, 0);
        if (!p) return;
        p->proc = thunkOf("USER", "MenuWndProc");
        p->st = st;
        if (first)
            for (size_t k = 0; k < m->it.size(); k++)
                if (!(m->it[k].flags & Sep)) {
                    st->sel = k;
                    break;
                }
        setPos(p, 0, p->wr, 0x53);
        active = a;
        updateWindow(p);
        lv.push_back({m, p, st->sel});
        kids++;
        if (st->sel >= 0) select(&m->it[st->sel], m);
    };
    // openBar: opens the pop-up of the item selected in the bar, -1 is the system menu.
    auto openBar = [&](bool first) {
        closeTo(1);
        int s = lv[0].sel;
        if (s == -1) {
            isSys = true;
            Rc c = kid || w->iconic() ? w->wr : w->wr;
            int f = w->style & WsThick ? 4 : 5;
            open(M(sysMenuOf(w)), c.l + f - 1, w->iconic() ? c.t - 10 : c.t + f + 18,
                {c.l, c.t + f, c.l + 20, c.t + f + 18}, first);
        } else if (s >= 0 && mb) {
            isSys = false;
            Item &i = mb->it[s];
            if (i.sub && !(i.flags & (Gray | Dis)) && M(i.sub)) {
                Rc b = barRc(w), r = i.r.off(b.l, b.t);
                if (i.bmp == 0xfff0) isSys = true;
                open(M(i.sub), r.l, r.b, r, first);
            }
        }
    };
    // setBar: selects item s of the bar. pop: open its menu as well.
    auto setBar = [&](int s, bool pop, bool first) {
        if (lv[0].sel != s || (pop && lv.size() == 1)) {
            closeTo(1);
            lv[0].sel = s;
            paintBar();
            if (s >= 0 && mb) {
                isSys = false;
                select(&mb->it[s], mb);
            }
            if (pop) openBar(first);
        }
    };
    // setSel: selects item s in the pop-up of level n. pop: open its submenu if it has one.
    auto setSel = [&](size_t n, int s, bool pop) {
        if (lv[n].sel == s && (!pop || lv.size() > n + 1)) return;
        closeTo(n + 1);
        lv[n].sel = s;
        auto *p = (PopState *)lv[n].pw->st.get();
        p->sel = s;
        invalidate(lv[n].pw);
        updateWindow(lv[n].pw);
        select(s >= 0 ? &lv[n].m->it[s] : nullptr, lv[n].m);
        if (pop && s >= 0) {
            Item &i = lv[n].m->it[s];
            if (i.sub && !(i.flags & (Gray | Dis)) && M(i.sub)) {
                Rc r = i.r.off(lv[n].pw->wr.l, lv[n].pw->wr.t);
                open(M(i.sub), r.r - 2, r.t - 1, r, false);
            }
        }
    };
    // choose: takes item s of menu m as the result, unless it is gray or a submenu.
    auto choose = [&](Menu *m, int s, bool top) {
        if (s < 0 || s >= (int)m->it.size()) return;
        Item &i = m->it[s];
        if (i.flags & (Gray | Dis | Sep)) return;
        if (i.sub && !(i.bmp >= 0xfff0 && i.bmp == 0xfff1)) return;
        chosen = i.id;
        chosenSys = isSys;
        done = true;
        (void)top;
    };
    // step: the next (dir 1) or previous (-1) item that is not a separator, round and round.
    auto step = [&](size_t n, int dir) {
        Menu *m = lv[n].m;
        int c0 = m->it.size(), s = lv[n].sel;
        for (int k = 0; k < c0; k++) {
            s = s < 0 ? (dir > 0 ? 0 : c0 - 1) : (s + dir + c0) % c0;
            if (!(m->it[s].flags & Sep)) break;
        }
        closeTo(n + 1);
        setSel(n, s, false);
    };
    // barStep: the next or previous item of the bar. The system menu (-1) is before the first one. The
    // restore button of an MDI child is passed over.
    auto barStep = [&](int dir, bool pop) {
        if (!bar) return;
        int n = mb ? (int)mb->it.size() : 0, lo = sys ? -1 : 0, s = lv[0].sel + dir;
        if (mb)
            while (s >= 0 && s < n && mb->it[s].bmp == 0xfff1) s += dir;
        if (s < lo) s = n - 1;
        if (s >= n) s = lo;
        setBar(s, pop, true);
    };
    // letter: a letter typed by the user. First look for an underlined letter, then for items without one
    // that begin with it. Returns false if there is no such item.
    auto letter = [&](int ch) {
        size_t n = lv.size() - 1;
        Menu *m = lv[n].m;
        if (!m && n == 0) return false;
        ch = toupper(ch);
        for (int pass = 0; pass < 2; pass++)
            for (size_t k = 0; k < m->it.size(); k++) {
                Item &i = m->it[k];
                u32 q =
                    pass ? (mnemoOf(i.text) || i.text.empty() ? 0 : toupper((u8)i.text[0])) : mnemoOf(i.text);
                if (!q || (int)q != ch || (i.flags & Sep)) continue;
                if (n == 0) {
                    if (i.sub)
                        setBar(k, true, true);
                    else {
                        setBar(k, false, false);
                        choose(m, k, true);
                    }
                } else {
                    setSel(n, k, false);
                    if (i.sub) {
                        setSel(n, k, true);
                        if (lv.size() > n + 1) step(n + 1, 1);
                    } else
                        choose(m, k, false);
                }
                return true;
            }
        return false;
    };
    // How the menu starts.
    if (how == 0)
        setBar(menuBarHit(w, x, y), true, false);
    else if (how == 1)
        setBar(-1, true, false);
    // Keyboard: Alt+letter arrives with `key`, Alt+Space opens the system menu, Alt+minus that of an MDI
    // child. Alt alone only selects the first item of the bar.
    else if (how == 2) {
        if (key == ' ' && sys)
            setBar(-1, true, true);
        else if (key == '-' && kid)
            setBar(-1, true, true);
        else if (key) {
            if (!letter(key)) {
                beep();
                done = true;
            }
        } else
            setBar(mb && !mb->it.empty() ? (mb->it[0].bmp == 0xfff0 ? 1 : 0) : -1, !mb, true);
        // The menu of an icon opens above it.
    } else if (how == 3) {
        isSys = true;
        Menu *m = M(sysMenuOf(w));
        measure(m, w);
        lv[0].sel = -1;
        open(m, x, y - m->hh, {}, false);
    } else
        open(M(menuH), x, y, {}, false);
    // pressed: the left button is down. fresh: the button has not been released since the menu opened.
    bool pressed = how <= 1 && (keys[1] & 0x80), fresh = true;
    Msg m;
    if (mb && !done && lv.size() == 1 && how == 0 && lv[0].sel >= 0) {}
    while (!done && W(hw) && waitHw(m)) {
        // The Mac window has lost the keyboard: close.
        if (m.msg == 0xfffe) break;
        // Mouse. at: the level whose window is under the pointer, `it` the item there.
        if (m.msg == WM_MOUSEMOVE || m.msg == WM_LBUTTONDOWN || m.msg == WM_LBUTTONUP ||
            m.msg == WM_LBUTTONDBLCLK || m.msg == WM_RBUTTONDOWN || m.msg == WM_RBUTTONUP) {
            if (m.msg == WM_LBUTTONDOWN) pressed = true;
            int at = -1, it = -1;
            // From the last level back, because the newer menus lie on top.
            for (size_t n = lv.size(); n-- > 1;)
                if (lv[n].pw->wr.has(m.x, m.y)) {
                    at = n;
                    for (size_t k = 0; k < lv[n].m->it.size(); k++)
                        if (lv[n].m->it[k].r.off(lv[n].pw->wr.l, lv[n].pw->wr.t).has(m.x, m.y)) it = k;
                    break;
                }
            if (at > 0) {
                bool sepr = it >= 0 && (lv[at].m->it[it].flags & Sep);
                if (m.msg == WM_MOUSEMOVE || m.msg == WM_LBUTTONDOWN) {
                    if (m.msg == WM_LBUTTONDOWN || pressed || how >= 0) setSel(at, sepr ? -1 : it, true);
                } else if (m.msg == WM_LBUTTONUP || m.msg == WM_RBUTTONUP) {
                    if (it >= 0 && !sepr) choose(lv[at].m, it, false);
                    fresh = false;
                    pressed = false;
                }
                continue;
            }
            // Not on a pop-up. b: the item of the bar under the pointer, -1 the system menu box, -2 none of
            // them.
            int b = -2;
            if (bar) {
                b = mb ? menuBarHit(w, m.x, m.y) : -1;
                if (b < 0) {
                    b = sys && ncHit(w, m.x, m.y) == 3 ? -1 : -2;
                }
            }
            if (m.msg == WM_LBUTTONDOWN) {
                // A click beside the menus closes them.
                if (b == -2) {
                    done = true;
                    break;
                }
                // Pressed again within half a second after the last click on the system menu box: a double
                // click, which closes the window. 0xf060 is SC_CLOSE.
                if (b == -1 && lastW == hw && m.time - lastUp < 500) {
                    chosen = 0xf060;
                    chosenSys = true;
                    done = true;
                    lastW = 0;
                    break;
                }
                // A click on the open menu's title closes it.
                if (b == lv[0].sel && lv.size() > 1) {
                    closeTo(1);
                    done = true;
                    break;
                }
                setBar(b, true, false);
                fresh = true;
                continue;
            }
            if (m.msg == WM_LBUTTONUP) {
                pressed = false;
                // Released outside. A pop-up of TrackPopupMenu stays open after the release of the click that
                // opened it.
                if (b == -2) {
                    if (how != 4 || !fresh || true) {
                        if (how == 4 && fresh) {
                            fresh = false;
                            continue;
                        }
                        done = true;
                    }
                    break;
                }
                if (b == -1) {
                    lastUp = m.time;
                    lastW = hw;
                }
                // Items of the bar without a menu count when the button is released.
                if (b >= 0 && mb && (!mb->it[b].sub || mb->it[b].bmp == 0xfff1)) {
                    isSys = mb->it[b].bmp == 0xfff1;
                    choose(mb, b, true);
                    if (!done) done = true;
                }
                fresh = false;
                continue;
            }
            // With a menu open or the button down, the pointer opens the menus it passes over.
            if (m.msg == WM_MOUSEMOVE) {
                if (b != -2 && (pressed || lv.size() > 1) && b != lv[0].sel)
                    setBar(b, true, false);
                else if (b == -2 && lv.size() > 1 && lv.back().sel >= 0 && pressed)
                    setSel(lv.size() - 1, -1, false);
            }
            continue;
        }
        // Keyboard. n: the last open level, 0 if only the bar is active.
        if (m.msg == WM_KEYDOWN) {
            size_t n = lv.size() - 1;
            switch (m.wp) {
            // Escape closes one level.
            case 27:
                if (n >= 1 && !(n == 1 && !bar)) {
                    closeTo(n);
                    if (n == 1 && bar && !mb) done = true;
                } else
                    done = true;
                break;
            // Alt and F10 end it all.
            case 0x12:
            case 0x79: done = true; break;
            // Left and Right: into and out of submenus, else to the neighbor in the bar.
            case 0x25:
                if (n > 1)
                    closeTo(n);
                else
                    barStep(-1, n > 0);
                break;
            case 0x27:
                if (n > 0 && lv[n].sel >= 0 && lv[n].m->it[lv[n].sel].sub) {
                    setSel(n, lv[n].sel, true);
                    if (lv.size() > n + 1) step(n + 1, 1);
                } else
                    barStep(1, n > 0);
                break;
            // Up and Down
            case 0x26:
            case 0x28:
                if (n == 0) {
                    openBar(true);
                } else
                    step(n, m.wp == 0x28 ? 1 : -1);
                break;
            // Enter
            case 13:
                if (n == 0) {
                    if (lv[0].sel >= 0 && mb && !mb->it[lv[0].sel].sub)
                        choose(mb, lv[0].sel, true);
                    else
                        openBar(true);
                } else if (lv[n].sel >= 0) {
                    if (lv[n].m->it[lv[n].sel].sub) {
                        setSel(n, lv[n].sel, true);
                        if (lv.size() > n + 1) step(n + 1, 1);
                    } else
                        choose(lv[n].m, lv[n].sel, false);
                }
                break;
            // Shift and Ctrl alone do nothing.
            case 0x10:
            case 0x11: break;
            // The low byte of lParam is the character of the key.
            default: {
                int ch = m.lp & 255;
                if (ch > 32 && !letter(ch)) beep();
            }
            }
        }
    }
    // Close the menus first, then tell the program: WM_MENUSELECT with 0xffff means "closed". The command
    // itself is posted, so it arrives after everything here is over.
    closeTo(1);
    if (!W(hw)) return 0;
    capture = nullptr;
    if (mb && bar) redrawBar(w, -5);
    sendMsg(w, WM_MENUSELECT, 0, 0xffff);
    if (chosen && !ret)
        postMsg(hw, chosenSys ? WM_SYSCOMMAND : WM_COMMAND, chosen,
            chosenSys ? (u32)(u16)mouseY << 16 | (u16)mouseX : 0);
    return chosen;
}

// ---- menu functions
// Makes an item from the parameters of AppendMenu and its relatives: fl the MF_ flags, id the id or the
// handle of a submenu, p a text, a bitmap handle (low word) or the program's own value.
static Item makeItem(u16 fl, u16 id, FP p) {
    Item i;
    i.flags = fl & (Gray | Dis | Bmp | Check | BarBreak | Break | Owner | Sep | Help);
    if (fl & Popup) {
        i.sub = id;
        i.flags |= Popup;
    } else
        i.id = id;
    if (fl & Owner)
        i.data = p;
    else if (fl & Bmp)
        i.bmp = LO(p);
    else if (!(fl & Sep)) {
        if (HI(p)) i.text = gstr(p);
        // Neither text nor id: a separator.
        else if (!id && !LO(p))
            i.flags |= Sep;
    }
    return i;
}

static void relay(Menu *m) {
    (void)m;
}

// Inserts an item before `pos`, which is an id or a position (ByPos). 0xffff, or an id that does not exist:
// at the end.
static bool insertItem(u16 h, u16 pos, u16 fl, u16 id, FP p) {
    Menu *m = M(h);
    if (!m) return false;
    Item n = makeItem(fl, id, p);
    if (pos == 0xffff) {
        m->it.push_back(n);
        return true;
    }
    if (fl & ByPos) {
        m->it.insert(m->it.begin() + std::min<size_t>(pos, m->it.size()), n);
        return true;
    }
    Menu *o;
    Item *q = menuItem(h, pos, 0, &o);
    if (!q) {
        m->it.push_back(n);
        return true;
    }
    o->it.insert(o->it.begin() + (q - &o->it[0]), n);
    return true;
}

// Removes an item. del: delete its submenu too.
static bool removeItem(u16 h, u16 pos, u16 fl, bool del) {
    Menu *o;
    Item *q = menuItem(h, pos, fl, &o);
    if (!q) return false;
    if (del && q->sub) freeMenu(q->sub);
    o->it.erase(o->it.begin() + (q - &o->it[0]));
    return true;
}

static bool modifyItem(u16 h, u16 pos, u16 fl, u16 id, FP p) {
    Item *q = menuItem(h, pos, fl);
    if (!q) return false;
    Item n = makeItem(fl, id, p);
    if (q->sub && q->sub != n.sub) freeMenu(q->sub);
    *q = n;
    return true;
}

// The functions for programs. Where one takes an item and flags, the item is an id, or a position if the
// flags contain MF_BYPOSITION (0x400).
API(USER, LoadMenu, "wp") {
    return loadMenu(modOf(a[0]), rname(a[1]));
}

API(USER, LoadMenuIndirect, "p") {
    const u8 *p = gp(a[0], 0);
    p += 4 + le(p + 2);
    return parseMenu(p);
}

API(USER, CreateMenu, "") {
    return newMenu();
}

API(USER, CreatePopupMenu, "") {
    return newMenu();
}

API(USER, DestroyMenu, "w") {
    bool k = M(a[0]);
    freeMenu(a[0]);
    return k;
}

API(USER, IsMenu, "w") {
    return M(a[0]) != nullptr;
}

API(USER, AppendMenu, "wwwp") {
    return insertItem(a[0], 0xffff, a[1], a[2], a[3]);
}

API(USER, InsertMenu, "wwwwp") {
    return insertItem(a[0], a[1], a[2], a[3], a[4]);
}

API(USER, ModifyMenu, "wwwwp") {
    return modifyItem(a[0], a[1], a[2], a[3], a[4]);
}

API(USER, DeleteMenu, "www") {
    return removeItem(a[0], a[1], a[2], true);
}

API(USER, RemoveMenu, "www") {
    return removeItem(a[0], a[1], a[2], false);
}

// One function for all of the above. The flags say what to do: 0x100 append, 0x200 delete,
// 0x80 change, 0x1000 remove, none of these insert. 0x1380 is all four together.
API(USER, ChangeMenu, "wwpww") {
    u16 f = a[4];
    if (f & 0x100) return insertItem(a[0], 0xffff, f & ~0x1380, a[3], a[2]);
    if (f & 0x200) return removeItem(a[0], a[1], f & ByPos, true);
    if (f & 0x80) return modifyItem(a[0], a[1], f & ~0x1380, a[3], a[2]);
    if (f & 0x1000) return removeItem(a[0], a[1], f & ByPos, false);
    return insertItem(a[0], a[1], f & ~0x1380, a[3], a[2]);
}

// Check and enable return the state before, -1 without such an item.
API(USER, CheckMenuItem, "www") {
    Item *i = menuItem(a[0], a[1], a[2]);
    if (!i) return -1;
    u16 o = i->flags & Check;
    i->flags = (i->flags & ~Check) | (a[2] & Check);
    return o;
}

API(USER, EnableMenuItem, "www") {
    Item *i = menuItem(a[0], a[1], a[2]);
    if (!i) return -1;
    u16 o = i->flags & 3;
    i->flags = (i->flags & ~3) | (a[2] & 3);
    return o;
}

API(USER, HiliteMenuItem, "wwww") {
    Wnd *w = W(a[0]);
    Item *i = menuItem(a[1], a[2], a[3]);
    if (!w) return 0;
    // 0x80 is MF_HILITE.
    if (i && M(a[1]) && w->menu == a[1]) redrawBar(w, a[3] & 0x80 ? i - &M(a[1])->it[0] : -5);
    return 1;
}

// For a submenu the high byte is the number of its items. A separator also counts as disabled.
API(USER, GetMenuState, "www") {
    Item *i = menuItem(a[0], a[1], a[2]);
    if (!i) return -1;
    if (i->sub) return (M(i->sub) ? M(i->sub)->it.size() : 0) << 8 | (i->flags & 0xff) | Popup;
    return i->flags | (i->flags & 0x800 ? 2 : 0);
}

API(USER, GetMenuString, "wwpww") {
    Item *i = menuItem(a[0], a[1], a[4]);
    string s = i ? i->text : "";
    if (a[3]) pstr(a[2], s, a[3]);
    return std::min<int>(s.size(), std::max<int>(0, a[3] - 1));
}

API(USER, GetMenuItemCount, "w") {
    Menu *m = M(a[0]);
    return m ? m->it.size() : -1;
}

// 0xffff for a submenu, which has no id.
API(USER, GetMenuItemID, "ww") {
    Menu *m = M(a[0]);
    return m && a[1] < m->it.size() ? (m->it[a[1]].sub ? 0xffff : m->it[a[1]].id) : -1;
}

API(USER, GetSubMenu, "ww") {
    Menu *m = M(a[0]);
    return m && a[1] < m->it.size() ? m->it[a[1]].sub : 0;
}

// a[1] = 1 forgets the program's changes: the next call makes a new menu.
API(USER, GetSystemMenu, "ww") {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    if (a[1]) {
        if (w->sysmenu) freeMenu(w->sysmenu);
        w->sysmenu = 0;
        return 0;
    }
    return sysMenuOf(w);
}

// A child window has an id in the place of the menu.
API(USER, GetMenu, "w") {
    Wnd *w = W(a[0]);
    return w ? (w->child() ? w->id : w->menu) : 0;
}

API(USER, SetMenu, "ww") {
    Wnd *w = W(a[0]);
    if (!w || w->child()) return 0;
    w->menu = a[1];
    if (Menu *m = M(a[1])) m->bar = true;
    frameChanged(w);
    return 1;
}

// The bar may need another number of rows after a change; then the whole frame is new.
API(USER, DrawMenuBar, "w") {
    Wnd *w = W(a[0]);
    if (!w || !M(w->menu) || w->child()) return 0;
    Rc c = clientOf(w, w->wr);
    if (!(c == w->cr))
        frameChanged(w);
    else if (reallyVisible(w))
        redrawBar(w, -5);
    return 1;
}

// The flags in a[1] (alignment, mouse button) and the rectangle in a[6] are ignored.
API(USER, TrackPopupMenu, "wwwwwwp") {
    Wnd *w = W(a[5]);
    if (!w || !M(a[0])) return 0;
    return trackMenu(w, a[0], a.s(2), a.s(3), 4) || true;
}

// Accepted without effect: check marks always look like the system's.
API(USER, SetMenuItemBitmaps, "wwwww") {
    return 1;
}

// 14 x 14 pixels
API(USER, GetMenuCheckMarkDimensions, "") {
    return 14 << 16 | 14;
}

// ---- accelerators: 5 bytes each: flags, key, command
// Flags: 1 the key is a virtual key code, otherwise a character; 4 Shift, 8 Ctrl, 0x10 Alt must be down; 0x80
// last one. Resource type 9. The table stays in a block of global memory, whose handle the program gets.
API(USER, LoadAccelerators, "wp") {
    Module *m = modOf(a[0]);
    Res *r = findRes(m, rid(9), rname(a[1]));
    const u8 *p = resData(m, r);
    if (!p) return 0;
    u16 h = galloc(2, r->len, m->h);
    memcpy(gp(glock(h), 0), p, r->len);
    return h;
}

// a[2] is the message from the program's loop. Returns 1 if the key belongs to the table and is dealt with.
API(USER, TranslateAccelerator, "wwp") {
    Wnd *w = W(a[0]);
    FP p = glock(a[1]);
    if (!w || !p) return 0;
    u16 msg = r16(a[2] + 2), wp = r16(a[2] + 4);
    bool key = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN, ch = msg == WM_CHAR || msg == WM_SYSCHAR;
    if (!key && !ch) return 0;
    // The state of Shift, Ctrl and Alt in the same bits as the flags.
    int st = (keys[0x10] & 0x80 ? 4 : 0) | (keys[0x11] & 0x80 ? 8 : 0) | (keys[0x12] & 0x80 ? 16 : 0);
    for (u32 n = gsize(a[1]) / 5; n--; p += 5) {
        u8 f = r8(p);
        u16 k = r16(p + 1), id = r16(p + 3);
        // Virtual keys need exactly these three keys. A character only looks at Alt, which makes it
        // WM_SYSCHAR.
        bool hit =
            f & 1 ? key && k == wp && (f & 0x1c) == st : ch && k == wp && !(f & 16) == (msg == WM_CHAR);
        if (hit) {
            bool en = w->enabled();
            // Does a menu have this command? If its item is gray the key does nothing.
            Item *i = menuItem(w->menu, id, 0);
            if (w->child()) i = nullptr;
            bool sys = false;
            if (!i && w->sysmenu) {
                i = menuItem(w->sysmenu, id, 0);
                sys = i;
            }
            if (i && (i->flags & 3)) return 1;
            // The program sets its gray items when a menu opens. Do as if this one was opened, then look
            // again.
            if (i && !sys) {
                sendMsg(w, WM_INITMENU, w->menu);
                Menu *mb = M(w->menu);
                if (mb)
                    for (size_t q = 0; q < mb->it.size(); q++)
                        if (mb->it[q].sub && menuItem(mb->it[q].sub, id, 0)) {
                            sendMsg(w, WM_INITMENUPOPUP, mb->it[q].sub, q);
                            break;
                        }
                i = menuItem(w->menu, id, 0);
                if (i && (i->flags & 3)) return 1;
            }
            // 1 in the high word of lParam: from an accelerator. No commands while the mouse is captured.
            if (en && !capture) sendMsg(w, sys ? WM_SYSCOMMAND : WM_COMMAND, id, 0x10000);
            return 1;
        }
        if (f & 0x80) break;
    }
    return 0;
}

// ==== dialogs
//
// A dialog is a window of the class #32770 whose window procedure is DefDlgProc. The program's own dialog
// procedure is called from there first. Its address is in the extra bytes of the window, as in Windows:
//   offset 0   DWL_MSGRESULT, a result the procedure may leave there
//   offset 4   DWL_DLGPROC, the address
// Everything else is in Dlg, found by the window handle.
//
// The controls tell what they are and which keys they want by WM_GETDLGCODE, see code(). The bits (DLGC_):
//   1 arrows   2 Tab   4 all keys   8 selectable text   0x10 default push button   0x20 push button
//   0x40 radio button   0x80 characters   0x100 static   0x2000 button

// ended, result   set by EndDialog, which ends the loop in runModal()
// defId           id of the default button, the one Enter stands for
// saved           the control that gets the focus when the dialog is activated again
// bx, by          the dialog units: size of an average character of its font in pixels
struct Dlg {
    bool ended = false;
    u32 result = 0;
    u16 defId = 1, saved = 0, font = 0;
    int bx = 8, by = 16;
};

static std::map<u16, Dlg> dlgs;

static Dlg *dlgOf(Wnd *w) {
    auto it = dlgs.find(w->h);
    return it == dlgs.end() ? nullptr : &it->second;
}

// The DLGC_ bits of a control, 0 for none.
static int code(Wnd *w) {
    return w ? (int)LO(sendMsg(w, WM_GETDLGCODE)) : 0;
}

// The control with this id, or null.
static Wnd *item(Wnd *d, u16 id) {
    for (Wnd *k : d->kids)
        if (k->id == id) return k;
    return nullptr;
}

// The next (or previous) control that Tab stops at, round and round. The order is that of the window list.
// c0: where to start; null stands for the beginning.
static Wnd *nextTab(Wnd *d, Wnd *c0, bool prev) {
    auto &k = d->kids;
    int n = k.size();
    if (!n) return nullptr;
    int i = std::find(k.begin(), k.end(), c0) - k.begin();
    if (i == n) i = prev ? 0 : n - 1;
    for (int q = 0; q < n; q++) {
        i = (i + (prev ? n - 1 : 1)) % n;
        if ((k[i]->style & WsTab) && k[i]->vis() && k[i]->enabled()) return k[i];
    }
    return c0;
}

// The next (or previous) control for an arrow key. It stays in the group of c0, which begins at a control
// with WS_GROUP and ends before the next one.
static Wnd *nextGroup(Wnd *d, Wnd *c0, bool prev) {
    auto &k = d->kids;
    int n = k.size();
    int i = std::find(k.begin(), k.end(), c0) - k.begin();
    if (i == n) return n ? k[0] : nullptr;
    int s = i, e;
    while (s > 0 && !(k[s]->style & WsGroup)) s--;
    e = i + 1;
    while (e < n && !(k[e]->style & WsGroup)) e++;
    int m = e - s;
    for (int q = 0; q < m; q++) {
        i = s + (i - s + (prev ? m - 1 : 1)) % m;
        if (k[i]->vis() && k[i]->enabled()) return k[i];
    }
    return c0;
}

// Gives the thick border to button b and takes it from all others. WM_USER + 4 is BM_SETSTYLE.
static void setDef(Wnd *d, Wnd *b) {
    for (Wnd *k : d->kids)
        if (k != b && (code(k) & 0x10)) sendMsg(k, WM_USER + 4, 0, 1);
    if (b && (code(b) & 0x20)) sendMsg(b, WM_USER + 4, 1, 1);
}

// Moves the focus to a control the way the Tab key does: the text of an edit gets selected, and the default
// button changes.
static void dlgFocus(Wnd *d, Wnd *w) {
    if (!w) return;
    int k = code(w);
    // EM_SETSEL from 0 to the end.
    if (k & 8) sendMsg(w, WM_USER + 1, 0, 0xffff0000);
    setFocus(w);
    // A push button with the focus is the default button. Leaving it, the dialog's own default button is it
    // again: DM_GETDEFID answers with 0x534b in the high word ("the id is valid") and the id in the low one.
    if (k & 0x30)
        setDef(d, w);
    else {
        Dlg *g = dlgOf(d);
        u32 id = sendMsg(d, WM_USER);
        Wnd *b = item(d, HI(id) == 0x534b || HI(id) == 0x534b ? LO(id) : g ? g->defId : 1);
        if (b && !(code(b) & 0x10)) setDef(d, b);
    }
}

// Clicks a button at the point 1, 1.
static void click(Wnd *b) {
    sendMsg(b, WM_LBUTTONDOWN, 1, 0x10001);
    if (W(b->h) == b) sendMsg(b, WM_LBUTTONUP, 0, 0x10001);
}

// The keyboard of a dialog (IsDialogMessage): takes a message from the queue and does everything for it,
// including TranslateMessage and DispatchMessage. Returns false if the message is not for dialog d or a
// window in it.
bool isDialogMsg(Wnd *d, const Msg &m) {
    Wnd *w = W(m.hwnd);
    if (!w || (w != d && !isDesc(w, d))) return false;
    // f: the control in the dialog that contains window w. The two differ for the edit in a combo box, for
    // example.
    Wnd *f = w;
    while (f != d && f->parent != d) f = f->parent;
    if (m.msg == WM_KEYDOWN) {
        int k = code(w);
        // The control wants all keys: nothing for us to do.
        if (k & 4) {
        } else
            switch (m.wp) {
            // Tab, unless the control wants it.
            case 9:
                if (k & 2) break;
                {
                    bool back = keys[0x10] & 0x80;
                    dlgFocus(d, nextTab(d, f == d ? nullptr : f, back));
                    return true;
                }
            // Arrows. A radio button that is reached this way is also clicked if it is an auto radio button
            // (9).
            case 0x25:
            case 0x26:
            case 0x27:
            case 0x28:
                if (k & 1) break;
                if (f != d) {
                    Wnd *n = nextGroup(d, f, m.wp < 0x27);
                    if (n && n != f) {
                        int nk = code(n);
                        if (nk & 0x40) {
                            if ((n->style & 15) == 9 && !LO(sendMsg(n, WM_USER))) {
                                setFocus(n);
                                click(n);
                            } else
                                setFocus(n);
                        } else
                            dlgFocus(d, n);
                    }
                }
                return true;
            // Escape is the button with the id 2 (IDCANCEL), even if there is none.
            case 27: {
                Wnd *b = item(d, 2);
                if (b && !b->enabled()) {
                    beep();
                    return true;
                }
                sendMsg(d, WM_COMMAND, 2, b ? (u32)b->h : 0);
                return true;
            }
            // Enter: the push button with the focus, else the default button.
            case 13: {
                if (f != d && (code(f) & 0x10)) {
                    sendMsg(d, WM_COMMAND, f->id, (u32)f->h);
                    return true;
                }
                u32 id = sendMsg(d, WM_USER);
                u16 i = HI(id) == 0x534b ? LO(id) : 1;
                Wnd *b = item(d, i);
                if (b && !b->enabled()) {
                    beep();
                    return true;
                }
                sendMsg(d, WM_COMMAND, i, b ? (u32)b->h : 0);
                return true;
            }
            }
    }
    // The characters that belong to the keys handled above must not reach the control, where they would beep.
    if (m.msg == WM_CHAR || m.msg == WM_SYSCHAR) {
        int k = code(w);
        if (m.msg == WM_CHAR && (m.wp == 9 || m.wp == 13 || m.wp == 27) && !(k & 4) &&
            !(m.wp == 9 && (k & 2)))
            return true;
        // Underlined letters: with Alt always, without it only if the control does not want characters.
        if (m.msg == WM_SYSCHAR || !(k & 0x84)) {
            if (m.wp > 32) {
                auto &v = d->kids;
                // Start behind the control with the focus, so that repeated keys go from one match to the
                // next. Static 0x80 is SS_NOPREFIX: its "&" is a normal character.
                int n = v.size(), s = f == d ? 0 : std::find(v.begin(), v.end(), f) - v.begin();
                for (int q = 1; q <= n; q++) {
                    Wnd *t = v[(s + q) % n];
                    if (!t->vis() || !t->enabled() || (code(t) & 0x80) ||
                        (t->cls->name == "Static" && (t->style & 0x80)) ||
                        mnemoOf(t->text) != (u32)toupper(m.wp))
                        continue;
                    int tk = code(t);
                    // The letter of a text or a group box (7) belongs to the next control that is neither.
                    if ((tk & 0x100) || (t->cls->sys && t->cls->name == "Button" && (t->style & 15) == 7)) {
                        size_t i = std::find(v.begin(), v.end(), t) - v.begin();
                        for (size_t j = i + 1; j < v.size(); j++)
                            if (v[j]->vis() && v[j]->enabled() && !(code(v[j]) & 0x100)) {
                                dlgFocus(d, v[j]);
                                break;
                            }
                    } else if (tk & 0x2000) {
                        dlgFocus(d, t);
                        click(t);
                    } else
                        dlgFocus(d, t);
                    return true;
                }
                if (m.msg == WM_CHAR) {
                    beep();
                    return true;
                }
            }
        }
    }
    translateMsg(m);
    dispatchMsg(m);
    return true;
}

API(USER, IsDialogMessage, "wp") {
    Wnd *d = W(a[0]);
    if (!d) return 0;
    FP p = a[1];
    // A MSG structure: window, message, wParam (words), lParam, time (32 bits each).
    Msg m{r16(p), r16(p + 2), r16(p + 4), r32(p + 6), r32(p + 10), 0, 0};
    // The program's message filter comes first. 0 is MSGF_DIALOGBOX.
    if (callFilter(0, m)) return 1;
    return isDialogMsg(d, m);
}

// The default behavior of a dialog, for messages its procedure has not handled.
static u32 dlgDef(Wnd *w, u16 msg, u16 wp, u32 lp) {
    Dlg *g = dlgOf(w);
    // The first messages of a dialog, and all of a window that a program creates with this class itself, come
    // before there is a Dlg.
    if (!g) {
        dlgs[w->h] = {};
        g = &dlgs[w->h];
    }
    switch (msg) {
    case WM_ERASEBKGND: {
        DC *d = dcOf(wp);
        if (!d) return 0;
        u16 b = ctlColor(w, wp, 4);
        d = dcOf(wp);
        OP o = obj(b, OBrush);
        if (d) fillBrush(d, {0, 0, w->cr.w(), w->cr.h()}, o ? o : obj(sysBrush(5)));
        return 1;
    }
    // DM_GETDEFID, see dlgFocus()
    case WM_USER: return (u32)0x534b << 16 | g->defId;
    // DM_SETDEFID
    case WM_USER + 1: {
        u16 o = g->defId;
        g->defId = wp;
        if (Wnd *b = item(w, wp)) setDef(w, b);
        (void)o;
        return 1;
    }
    // lParam 1: wParam is the control, else it says whether to go backward.
    case WM_NEXTDLGCTL: {
        Wnd *t = LO(lp) ? W(wp) : nextTab(w, focus, wp);
        dlgFocus(w, t);
        return 0;
    }
    // Remember the focus when the dialog is left and give it back when it returns.
    case WM_ACTIVATE:
        if (!wp) {
            g->saved = focus && isDesc(focus, w) ? focus->h : g->saved;
        } else if (!w->iconic()) {
            Wnd *s = W(g->saved);
            if (s && isDesc(s, w) && s->enabled())
                setFocus(s);
            else if (Wnd *t = nextTab(w, nullptr, false))
                setFocus(t);
            else
                setFocus(w);
        }
        return 0;
    case WM_SETFOCUS: {
        Wnd *s = W(g->saved);
        if (s && s != w && isDesc(s, w))
            setFocus(s);
        else if (Wnd *t = nextTab(w, nullptr, false))
            setFocus(t);
        return 0;
    }
    // Closing the window is the same as Cancel.
    case WM_CLOSE: {
        Wnd *b = item(w, 2);
        if (b && !b->enabled()) {
            beep();
            return 0;
        }
        postMsg(w->h, WM_COMMAND, 2, b ? b->h : 0);
        return 0;
    }
    case WM_SHOWWINDOW:
        if (!wp && focus && isDesc(focus, w)) g->saved = focus->h;
        break;
    case WM_NCDESTROY: {
        if (g->font) deleteObj(g->font);
        dlgs.erase(w->h);
        break;
    }
    case WM_LBUTTONDOWN:
    case WM_NCLBUTTONDOWN: break;
    case WM_GETFONT: return g->font;
    }
    return defWindow(w, msg, wp, lp);
}

API(USER, DefDlgProc, "wwwl") {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    u32 r = 0;
    if (w->extra.size() >= 8) {
        FP p;
        memcpy(&p, &w->extra[4], 4);
        if (HI(p)) {
            // The dialog procedure returns whether it handled the message. The answer to the message itself
            // is at offset 0, except for the messages below, whose answer is the return value.
            memset(&w->extra[0], 0, 4);
            r = callProc(p, {(u16)a[0], (u16)a[1], (u16)a[2], HI(a[3]), LO(a[3])},
                w->inst ? w->inst : cur->inst, true);
            if (W(a[0]) != w) return r;
            if (LO(r)) {
                if (a[1] == WM_CTLCOLOR || a[1] == WM_INITDIALOG || a[1] == WM_VKEYTOITEM ||
                    a[1] == WM_CHARTOITEM || a[1] == WM_COMPAREITEM)
                    return LO(r);
                u32 v;
                memcpy(&v, &w->extra[0], 4);
                return v;
            }
        }
    }
    return dlgDef(w, a[1], a[2], a[3]);
}

// Asks the parent for the colors of a control: it sets the text and background colors of the DC and returns a
// brush. The numbers of `type` are the CTLCOLOR_ values: 1 edit, 2 list box, 3 button, 4 dialog, 5 scroll
// bar, 6 static. If the program returns nothing the default colors apply.
u32 ctlColor(Wnd *w, u16 hdc, int type) {
    Wnd *p = type == 4 ? w : w->parent == desk ? (w->owner ? w->owner : w) : w->parent;
    u32 r = LO(sendMsg(p, WM_CTLCOLOR, hdc, (u32)type << 16 | w->h));
    if (!r) r = LO(defWindow(p, WM_CTLCOLOR, hdc, (u32)type << 16 | w->h));
    return r;
}

// Creates a dialog with its controls from a template p, a resource of type 5. Returns null if there is no
// template or the program destroyed the dialog while it was being created. modal: it will run in runModal().
//
// The template: style (32 bits), number of controls (byte), x, y, width, height (words, in dialog units),
// then menu, class and title, each a text with end mark or 0xff and a number. With style 0x40 (DS_SETFONT) a
// font follows: size in points and name.
static Wnd *makeDialog(Module *m, const u8 *p, Wnd *owner, FP proc, u32 param, u16 inst, bool modal) {
    if (!p) return nullptr;
    u32 st;
    memcpy(&st, p, 4);
    int n = p[4], x = (s16)le(p + 5), y = (s16)le(p + 7), cx = (s16)le(p + 9), cy = (s16)le(p + 11);
    p += 13;
    u16 menu = 0;
    if (*p == 0xff) {
        menu = loadMenu(m, rid(le(p + 1)));
        p += 3;
    } else {
        string s = sz(p);
        if (!s.empty()) menu = loadMenu(m, {true, 0, upper(s)});
    }
    string cls = "#32770";
    if (*p == 0xff) {
        cls = "#" + std::to_string(le(p + 1));
        p += 3;
    } else {
        string s = sz(p);
        if (!s.empty()) cls = s;
    }
    string title = sz(p);
    u16 font = 0;
    // Points to pixels at 96 dots per inch, rounded. Negative: the height of the characters without the space
    // above. Dialogs always use the bold version of the font.
    if (st & 0x40) {
        int pt = (s16)le(p);
        p += 2;
        string face = sz(p);
        OP o = std::make_shared<Obj>(OFont);
        o->lf.h = -(pt * 96 + 36) / 72;
        o->lf.weight = 700;
        if (!same(face, "System")) o->lf.weight = 400;
        o->lf.weight = 700;
        o->lf.face = face;
        o->lf.pitch = 0x22;
        font = addObj(o);
    }
    // Dialog units: a quarter of the average width of a letter and an eighth of the height. Without a font of
    // its own a dialog has the system font, 8 x 16.
    int bx = 8, by = 16;
    {
        u16 h = newDC();
        extern DC *rawDc(u16);
        DC *d = rawDc(h);
        if (font) selectObj(h, font);
        bx = (textWidth(d, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") + 26) / 52;
        by = fontOf(d)->m.h;
        if (!font) bx = 8;
        freeDC(h);
    }
    auto X = [&](int v) {
        return v * bx / 4;
    };
    auto Y = [&](int v) {
        return v * by / 8;
    };
    // From the size of the client area to that of the window: let clientOf() work it out for a window of 1000
    // x 1000 that is not shown, and take the difference. Style 0x80 (DS_MODALFRAME) gives the thick dialog
    // frame.
    Rc r{0, 0, X(cx), Y(cy)};
    u32 ex = st & 0x80 ? 1 : 0;
    {
        Wnd t;
        t.style = st & ~(WsV | WsH);
        t.ex = ex;
        t.menu = menu;
        t.wr = {0, 0, 1000, 1000};
        if (st & WsChild) t.menu = 0;
        Rc q = clientOf(&t, t.wr);
        r = {-q.l, -q.t, r.r + 1000 - q.r, r.b + 1000 - q.b};
    }
    // The position counts from the client area of the owner, unless style 1 (DS_ABSALIGN) is set.
    int ox = 0, oy = 0;
    if (owner && !(st & 1) && !(st & WsChild)) {
        ox = owner->cr.l;
        oy = owner->cr.t;
        if (owner->iconic()) ox = oy = 100;
    }
    int px = ox + X(x), py = oy + Y(y);
    if (x == -32768) {
        px = 80;
        py = 60;
    }
    // Keep it on the screen.
    if (!(st & WsChild)) {
        px = std::max(0, std::min(px, scrW - r.w()));
        py = std::max(0, std::min(py, scrH - r.h()));
    }
    // Created invisible. It is shown at the end, when the program has filled it in.
    Wnd *d = createWindow(cls, title, st & ~WsVisible, ex, px, py, r.w(), r.h(), owner, menu, inst, 0);
    if (!d) return nullptr;
    if (menu && !d->child()) d->menu = menu;
    Dlg &g = dlgs[d->h];
    g.font = font;
    g.bx = bx;
    g.by = by;
    // 30 bytes are the extra bytes of the dialog class (DLGWINDOWEXTRA).
    if (d->extra.size() < 30) d->extra.resize(30);
    memcpy(&d->extra[4], &proc, 4);
    u16 hd = d->h;
    if (font) sendMsg(d, WM_SETFONT, font, 0);
    // Each control: x, y, width, height, id (words), style (32 bits), class and text, then a byte with the
    // length of extra data for the control, which it gets as the parameter of its creation. A class byte from
    // 0x80 to 0x85 stands for one of the standard classes. 4 is WS_EX_NOPARENTNOTIFY.
    for (int i = 0; i < n; i++) {
        int ix = (s16)le(p), iy = (s16)le(p + 2), iw = (s16)le(p + 4), ih = (s16)le(p + 6);
        u16 id = le(p + 8);
        u32 is;
        memcpy(&is, p + 10, 4);
        p += 14;
        string ic;
        if (*p & 0x80) {
            static const char *k[] = {"Button", "Edit", "Static", "ListBox", "ScrollBar", "ComboBox"};
            ic = *p <= 0x85 ? k[*p & 7] : "";
            p++;
        } else
            ic = sz(p);
        string t;
        if (*p == 0xff) {
            t = "#" + std::to_string(le(p + 1));
            p += 3;
        } else
            t = sz(p);
        u32 par = 0;
        int xn = *p++;
        if (xn) {
            u16 seg = galloc(0, xn + 16);
            memcpy(gp(mk(seg, 0), xn), p, xn);
            par = mk(seg, 0);
            p += xn;
        }
        Wnd *k = createWindow(ic, t, is | WsChild, 4, X(ix), Y(iy), X(iw), Y(ih), d, id, inst, par);
        if (!W(hd)) return nullptr;
        if (!k) {
            lg("dialog item %d: class %s failed", id, ic.c_str());
            continue;
        }
        if (font) sendMsg(k, WM_SETFONT, font, 0);
        // The template marks the default button by its style.
        if (code(k) & 0x10) dlgs[hd].defId = id;
    }
    // WM_INITDIALOG with the control that would get the focus. If the program returns 0 it has set the focus
    // itself.
    memcpy(&d->extra[4], &proc, 4);
    Wnd *first = nextTab(d, nullptr, false);
    u16 fh = first ? first->h : 0;
    u32 ok = sendMsg(d, WM_INITDIALOG, fh, param);
    if (W(hd) != d) return nullptr;
    if (LO(ok)) {
        first = nextTab(d, nullptr, false);
        if (first) {
            if (modal || (st & WsVisible)) dlgs[hd].saved = first->h;
            // Select the text of an edit, move the thick border to a button.
            if (code(first) & 8) sendMsg(first, WM_USER + 1, 0, 0x7fff0000);
            if (code(first) & 0x10) setDef(d, first);
            // Even while the dialog is hidden: Microsoft's setup programs show it later without activating it.
            setFocus(first);
        }
    } else if (focus && isDesc(focus, d))
        dlgs[hd].saved = focus->h;
    // The program may have ended the dialog already.
    if (W(hd) == d && dlgs.count(hd) && !dlgs[hd].ended && ((st & WsVisible) || modal)) {
        showWindow(d, 5);
        if (LO(ok) && (st & 0x40000000) && W(fh) && W(hd) == d) {
            if (Wnd *f = nextTab(d, nullptr, false)) setFocus(f);
        } /* a dialog inside a window is not activated, but it gets the keyboard */
    }
    return W(hd);
}

// Runs a modal dialog until EndDialog: the owner is disabled and the messages are handled here. Returns the
// result.
static u32 runModal(Wnd *d, Wnd *owner) {
    u16 h = d->h;
    bool was = owner && owner->enabled();
    if (was) {
        disableWnd(owner);
        sendMsg(owner, WM_ENABLE, 0);
    }
    u32 r = 0;
    Msg m;
    while (W(h) && dlgs.count(h) && !dlgs[h].ended) {
        getMsg(m, 0, 0, 0, true, true);
        // The program is asked to quit: put WM_QUIT back for its own loop and leave.
        if (m.msg == WM_QUIT) {
            postMsg(0, 0, 0, 0);
            extern void requit(int);
            requit(m.wp);
            break;
        }
        if (callFilter(0, m)) continue;
        if (!isDialogMsg(d, m)) {
            translateMsg(m);
            dispatchMsg(m);
        }
    }
    if (dlgs.count(h)) r = dlgs[h].result;
    if (was && W(owner->h) == owner) {
        owner->style &= ~WsDisabled;
        sendMsg(owner, WM_ENABLE, 1);
    }
    // The owner is enabled before the dialog goes, and becomes the active window again after it.
    if (W(h)) destroyWindow(d);
    if (owner && W(owner->h) == owner && !owner->iconic()) setActive(topOf(owner));
    return r;
}

// All DialogBox functions, and dialogs that Windows itself needs. t: the template. Modal it returns the
// result of EndDialog (-1: could not be made), otherwise the window handle (0: could not be made).
u32 dialogBox(Module *m, const u8 *t, Wnd *owner, FP proc, u32 param, u16 inst, bool modal) {
    if (owner) owner = topOf(owner);
    if (owner == desk) owner = nullptr;
    if (!t) {
        lg("dialog template not found");
        return modal ? -1 : 0;
    }
    if (!modal) {
        Wnd *d = makeDialog(m, t, owner, proc, param, inst, false);
        return d ? d->h : 0;
    }
    // A window that holds the mouse has to let go of it.
    if (capture && capture->task == cur) sendMsg(capture, WM_CANCELMODE);
    u32 st;
    memcpy(&st, t, 4);
    u16 before = hwndNext;
    (void)before;
    Wnd *d = makeDialog(m, t, owner, proc, param, inst, true);
    if (!d) return -1;
    return runModal(d, owner);
}

// The template with this name in the program's resources.
static const u8 *tmpl(u16 inst, FP n) {
    Module *m = modOf(inst);
    return resData(m, findRes(m, rid(5), rname(n)));
}

API(USER, DialogBox, "wpwp") {
    return dialogBox(modOf(a[0]), tmpl(a[0], a[1]), W(a[2]), a[3], 0, a[0], true);
}

API(USER, DialogBoxParam, "wpwpl") {
    return dialogBox(modOf(a[0]), tmpl(a[0], a[1]), W(a[2]), a[3], a[4], a[0], true);
}

// Copies a template from the program's memory, up to the end of its segment, because the memory can move or
// change while the dialog is created.
static vector<u8> copyT(FP p) {
    return vector<u8>(gp(p, 0), gp(p, 0) + limitOf(HI(p)) + 1 - LO(p));
}

API(USER, DialogBoxIndirect, "wwwp") {
    auto t = copyT(glock(a[1]));
    return dialogBox(modOf(a[0]), t.data(), W(a[2]), a[3], 0, a[0], true);
}

API(USER, DialogBoxIndirectParam, "wwwpl") {
    auto t = copyT(glock(a[1]));
    return dialogBox(modOf(a[0]), t.data(), W(a[2]), a[3], a[4], a[0], true);
}

// All CreateDialog functions.
static u32 modeless(u16 inst, const u8 *t, u16 owner, FP proc, u32 par) {
    u32 st = 0;
    if (t) memcpy(&st, t, 4);
    Wnd *o = W(owner);
    Wnd *d = t ? makeDialog(modOf(inst), t,
                     st & WsChild ? o
                     : o          ? topOf(o)
                                  : nullptr,
                     proc, par, inst, false)
               : nullptr;
    return d ? d->h : 0;
}

API(USER, CreateDialog, "wpwp") {
    return modeless(a[0], tmpl(a[0], a[1]), a[2], a[3], 0);
}

API(USER, CreateDialogParam, "wpwpl") {
    return modeless(a[0], tmpl(a[0], a[1]), a[2], a[3], a[4]);
}

API(USER, CreateDialogIndirect, "wpwp") {
    auto t = copyT(a[1]);
    return modeless(a[0], t.data(), a[2], a[3], 0);
}

API(USER, CreateDialogIndirectParam, "wpwpl") {
    auto t = copyT(a[1]);
    return modeless(a[0], t.data(), a[2], a[3], a[4]);
}

// Hides the dialog and marks it as ended. The empty message wakes the loop in runModal(), which destroys it.
API(USER, EndDialog, "ww") {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    Dlg &g = dlgs[w->h];
    g.ended = true;
    g.result = a[1];
    if (w->vis()) {
        showWindow(w, 0);
    }
    postMsg(w->h, 0, 0, 0);
    return 1;
}

// Height 16 in the high word and width 8 in the low one: the system font.
API(USER, GetDialogBaseUnits, "") {
    return 16 << 16 | 8;
}

// From dialog units to pixels.
API(USER, MapDialogRect, "wp") {
    Wnd *w = W(a[0]);
    Dlg *g = w ? dlgOf(w) : nullptr;
    if (!g) return 0;
    Rc r = getRc(a[1]);
    putRc(a[1], {r.l * g->bx / 4, r.t * g->by / 8, r.r * g->bx / 4, r.b * g->by / 8});
    return 1;
}

// The functions for one control of a dialog, which is named by its id. For each there is a message to the
// control.
API(USER, GetDlgItem, "ww") {
    Wnd *w = W(a[0]);
    Wnd *k = w ? item(w, a[1]) : nullptr;
    return k ? k->h : 0;
}

API(USER, GetDlgCtrlID, "w") {
    Wnd *w = W(a[0]);
    return w ? w->id : 0;
}

API(USER, SetDlgItemText, "wwp") {
    Wnd *w = W(a[0]), *k = w ? item(w, a[1]) : nullptr;
    return k ? sendMsg(k, WM_SETTEXT, 0, a[2]) : 0;
}

API(USER, GetDlgItemText, "wwpw") {
    Wnd *w = W(a[0]), *k = w ? item(w, a[1]) : nullptr;
    if (!k) {
        if (a[3]) w8(a[2], 0);
        return 0;
    }
    return sendMsg(k, WM_GETTEXT, a[3], a[2]);
}

API(USER, SetDlgItemInt, "wwww") {
    Wnd *w = W(a[0]), *k = w ? item(w, a[1]) : nullptr;
    if (k) setText(k, a[3] ? std::to_string(a.s(2)) : std::to_string(a[2]));
    return 0;
}

// Reads a number, with spaces around it. a[2] receives whether it was valid, a[3]: may be negative.
API(USER, GetDlgItemInt, "wwpw") {
    Wnd *w = W(a[0]), *k = w ? item(w, a[1]) : nullptr;
    string s = k ? getText(k) : "";
    size_t i = 0;
    while (i < s.size() && s[i] == ' ') i++;
    size_t b = i;
    if (a[3] && i < s.size() && s[i] == '-') i++;
    size_t dg = i;
    while (i < s.size() && isdigit(s[i])) i++;
    long v = atol(s.substr(b, i - b).c_str());
    bool ok = i > dg && (a[3] ? v >= -32768 && v <= 32767 : v <= 65535);
    while (i < s.size() && s[i] == ' ') i++;
    ok = ok && i == s.size();
    if (HI(a[2])) w16(a[2], ok);
    return ok ? (u16)v : 0;
}

API(USER, SendDlgItemMessage, "wwwwl") {
    Wnd *w = W(a[0]), *k = w ? item(w, a[1]) : nullptr;
    return k ? sendMsg(k, a[2], a[3], a[4]) : 0;
}

API(USER, CheckDlgButton, "www") {
    Wnd *w = W(a[0]), *k = w ? item(w, a[1]) : nullptr;
    if (k) sendMsg(k, WM_USER + 1, a[2]);
    return 0;
}

// Checks the button a[3] and unchecks the others from a[1] to a[2].
API(USER, CheckRadioButton, "wwww") {
    Wnd *w = W(a[0]);
    if (w)
        for (Wnd *k : vector<Wnd *>(w->kids))
            if (k->id >= a[1] && k->id <= a[2]) sendMsg(k, WM_USER + 1, k->id == a[3]);
    return 0;
}

API(USER, IsDlgButtonChecked, "ww") {
    Wnd *w = W(a[0]), *k = w ? item(w, a[1]) : nullptr;
    return k ? sendMsg(k, WM_USER) : 0;
}

API(USER, GetNextDlgTabItem, "www") {
    Wnd *w = W(a[0]);
    Wnd *k = w ? nextTab(w, W(a[1]), a[2]) : nullptr;
    return k ? k->h : 0;
}

API(USER, GetNextDlgGroupItem, "www") {
    Wnd *w = W(a[0]);
    Wnd *k = w ? nextGroup(w, W(a[1]), a[2]) : nullptr;
    return k ? k->h : 0;
}

// ---- message boxes
//
// A message box is a dialog window with statics and buttons, made without a template. Its dialog procedure is
// ours.
API(USER, MsgBoxProc, "wwwl") {
    Wnd *w = W(a[0]);
    if (!w) return 0;
    if (a[1] == WM_COMMAND) {
        // Escape or Close without a Cancel button. With an OK button it counts as OK; in a box with other
        // buttons nothing happens.
        if (a[2] == 2 && !item(w, 2)) {
            if (Wnd *o = item(w, 1))
                if (w->kids.size() && o) {
                    dlgs[w->h].ended = true;
                    dlgs[w->h].result = 1;
                    postMsg(w->h, 0, 0, 0);
                }
            return 1;
        }
        dlgs[w->h].ended = true;
        dlgs[w->h].result = a[2];
        postMsg(w->h, 0, 0, 0);
        return 1;
    }
    return 0;
}

// Shows a message box and returns the id of the button: 1 OK, 2 Cancel, 3 Abort, 4 Retry, 5 Ignore, 6 Yes, 7
// No.
//
// fl: bits 0 to 3 the set of buttons (index into `sets`), bits 4 to 6 the icon (1 stop, 2 question, 3
// exclamation, 4 information), bits 8 and 9 the default button, 0x1000 (MB_SYSTEMMODAL) in front of all other
// windows.
int messageBox(Wnd *owner, const string &text, const string &title, u16 fl) {
    static const vector<std::pair<int, const char *>> sets[] = {{{1, "OK"}}, {{1, "OK"}, {2, "Cancel"}},
        {{3, "&Abort"}, {4, "&Retry"}, {5, "&Ignore"}}, {{6, "&Yes"}, {7, "&No"}, {2, "Cancel"}},
        {{6, "&Yes"}, {7, "&No"}}, {{4, "&Retry"}, {2, "Cancel"}}};
    auto &bt = sets[std::min(fl & 15, 5)];
    int ic = fl >> 4 & 7;
    u16 h = newDC();
    // Measure the text at half the width of the screen at most. The flags: 0x400 calculate only, 0x800 no
    // "&", 0x10 break lines, 0x40 expand tabs.
    extern DC *rawDc(u16);
    DC *d = rawDc(h);
    Rc r{0, 0, scrW / 2, 0};
    string t = text;
    drawText(d, t.empty() ? " " : t, r, 0xc50 | 0x40);
    int tw = r.w(), th = r.h(), capW = textWidth(d, title) + 60;
    freeDC(h);
    // left: where the text starts, beside the icon if there is one. cw, ch: the client area. 10 and 29 are
    // the frame and the caption.
    int left = ic ? 32 + 24 : 12, bw = 80, bh = 28, bn = bt.size(), rowW = bn * bw + (bn - 1) * 10,
        cw = std::max({left + tw + 16, rowW + 30, capW}), bodyH = std::max(th, ic ? 32 : 0),
        ch = 14 + bodyH + 16 + bh + 12;
    int W0 = cw + 10, H0 = ch + 29;
    Wnd *top = owner ? topOf(owner) : nullptr;
    if (top == desk) top = nullptr;
    // Centered on the owner or on the screen.
    int x = top && !top->iconic() ? (top->wr.l + top->wr.r - W0) / 2 : (scrW - W0) / 2,
        y = top && !top->iconic() ? (top->wr.t + top->wr.b - H0) / 2 : (scrH - H0) / 2;
    x = std::max(0, std::min(x, scrW - W0));
    y = std::max(0, std::min(y, scrH - H0));
    Wnd *w =
        createWindow("#32770", title, WsPopup | WsCaption | WsSys, 1, x, y, W0, H0, top, 0, cur->inst, 0);
    if (!w) return 0;
    FP pr = thunkOf("USER", "MsgBoxProc");
    memcpy(&w->extra[4], &pr, 4);
    // 32513 to 32516 are the IDI_ icons of the system. Static kind 3 is an icon, WM_USER sets its picture.
    if (ic) {
        static const int id[] = {0, 32513, 32514, 32515, 32516};
        Wnd *k =
            createWindow("Static", "", WsChild | WsVisible | 3, 0, 12, 14, 32, 32, w, 0xffff, cur->inst, 0);
        if (k && ic < 5) sendMsg(k, WM_USER, loadIcon(nullptr, rid(id[ic]), false));
    }
    createWindow("Static", t, WsChild | WsVisible | 0x80, 0, left, 14 + (bodyH - th) / 2, tw + 4, th, w,
        0xffff, cur->inst, 0);
    int bx = (cw - rowW) / 2, i = 0, df = fl >> 8 & 3;
    Wnd *first = nullptr;
    for (auto &b : bt) {
        Wnd *k = createWindow("Button", b.second,
            WsChild | WsVisible | WsTab | (i == 0 ? WsGroup : 0) | (i == df ? 1 : 0), 0, bx + i * (bw + 10),
            14 + bodyH + 16, bw, bh, w, b.first, cur->inst, 0);
        if (i == df) {
            first = k;
            dlgs[w->h].defId = b.first;
        }
        i++;
    }
    if (first) dlgs[w->h].saved = first->h;
    if (fl & 0x1000) w->ex |= 8;
    if (ic) beep();
    showWindow(w, 5);
    return runModal(w, top);
}

// Without a title it is "Error".
API(USER, MessageBox, "wppw") {
    string t = gstr(a[1]), k = HI(a[2]) ? gstr(a[2]) : "Error";
    if (trace || headless) lg("message box \"%s\": %s", k.c_str(), t.c_str());
    return messageBox(W(a[0]), t, k, a[3]);
}

API(USER, SysErrorBox, "ppwww") {
    return messageBox(nullptr, gstr(a[0]), gstr(a[1]), 0x10);
}

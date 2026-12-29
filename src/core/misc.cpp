// core/misc.cpp: the smaller modules of One31 Core: KEYBOARD, SOUND, TOOLHELP, and the parts of USER for
// serial ports, networks and dragging.
//
// API(module, name, "signature") declares a function that 16-bit programs can call; see core.h. a[0], a[1]
// ... are its arguments, and what it returns goes to the program in AX, or DX:AX for a long value. Many
// functions here belong to hardware we do not have. They exist because a program that calls a missing
// function is stopped; each gives the answer of a machine without that hardware.
//
// Also here, for mac.mm and user.cpp: vkOfChar, charOfVk and scanOfVk, which translate between characters,
// virtual keys and scan codes, and endTask.

#include "user.h"

// ---- KEYBOARD: code page 437 and Windows characters

// DOS uses "OEM" characters, here code page 437, and Windows "ANSI" characters, code page 1252. Text from
// DOS files and file names may need the change from one to the other.
//
// oemHigh: the characters 80h to FFh of code page 437 in Unicode. toA: OEM -> ANSI, toO: ANSI -> OEM. Both
// are filled at the first use.
static const char16_t oemHigh[] =
    u"ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜ¢£¥₧ƒáíóúñÑªº¿⌐¬½¼¡«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u00a0";
static const u8 oemNear[] = {0x50, 0x83, 0, 0, 0, 0, 0, 0};
static u8 toA[256], toO[256];

// Fills toA and toO. Most entries come from oemHigh; characters that the other side does not have get a
// similar one, such as "+" for a corner of a box. The tables of numbers near the end replace what was worked
// out for ANSI 80h to BFh and for OEM B0h to FFh.
static void tables() {
    if (toA[65]) return;
    (void)oemNear;
    for (int i = 0; i < 128; i++) toA[i] = toO[i] = i;
    // For the box characters from B3h on: | (A6h), + and -.
    static const char box[] =
        "\xa6\xa6\xa6\xa6\xa6\xa6\xa6\xa6\xa6+\xa6++++++--+-+\xa6\xa6++--\xa6-+----++++++++++_\xa6\xa6\xa6\xaf";
    for (int i = 128; i < 256; i++) {
        char16_t u = oemHigh[i - 128];
        int a = u < 256 ? u : u == 0x192 ? 0x83 : 0;
        if (!a) {
            if (i >= 0xb0 && i <= 0xdf)
                a = (u8)(i < 0xb3 ? '_' : box[std::min<int>(i - 0xb3, sizeof box - 2)]);
            else
                a = i == 0xf9   ? 0xb7
                    : i == 0x9e ? 'P'
                    : i == 0xfe ? 0xa6
                    : i == 0xfc ? 'n'
                    : i == 0xe0 ? 'a'
                    : i == 0xe4 ? 'S'
                    : i == 0xe5 ? 's'
                    : i == 0xe3 ? 'p'
                                : '_';
        }
        toA[i] = a;
    }
    // The letters from C0h on without their accents.
    static const char plain[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUY_saaaaaaaceeeeiiiidnooooo/ouuuuy_y";
    for (int i = 128; i < 256; i++) {
        toO[i] = i >= 192 ? plain[i - 192] : '_';
        // If code page 437 has the character itself, that one is used.
        for (int k = 128; k < 256; k++)
            if (oemHigh[k - 128] == (char16_t)i) toO[i] = k;
    }
    toO[0x91] = toO[0x92] = '\'';
    toO[0x93] = toO[0x94] = '"';
    toO[0x96] = toO[0x97] = '-';
    // ANSI 80h to BFh.
    for (int i = 0; i < 64; i++)
        toO[128 + i] =
            "\x80\x81\x2c\x9f\x2c\x5f\xfd\xfc\x88\x25\x53\x3c\x4f\x8d\x8e\x8f\x90\x60\x27\x22\x22\xf9\x2d\x5f\x98\x99\x73\x3e\x6f\x9d\x9e\x59\x20\xad\x9b\x9c\x0f\x9d\xdd\x15\x22\x63\xa6\xae\xaa\x2d\x72\x5f\xf8\xf1\xfd\x33\x27\xe6\x14\xfa\x2c\x31\xa7\xaf\xac\xab\x5f\xa8"
                [i];
    // OEM B0h to FFh.
    for (int i = 0; i < 80; i++)
        toA[176 + i] =
            "\x5f\x5f\x5f\xa6\xa6\xa6\xa6\x2b\x2b\xa6\xa6\x2b\x2b\x2b\x2b\x2b\x2b\x2d\x2d\x2b\x2d\x2b\xa6\xa6\x2b\x2b\x2d\x2d\xa6\x2d\x2b\x2d\x2d\x2d\x2d\x2b\x2b\x2b\x2b\x2b\x2b\x2b\x2b\x5f\x5f\xa6\x5f\x5f\x5f\xdf\x5f\xb6\x5f\x5f\xb5\x5f\x5f\x5f\x5f\x5f\x5f\x5f\x5f\x5f\x5f\xb1\x5f\x5f\x5f\x5f\xf7\x5f\xb0\x95\xb7\x5f\x6e\xb2\x5f\x5f"
                [i];
    // Three signs below 20h have a counterpart: the currency sign, the paragraph mark and the section sign.
    toA[0x0f] = 0xa4;
    toA[0x14] = 0xb6;
    toA[0x15] = 0xa7;
}

// Translates n bytes from s to d with table t. n < 0: up to and including the 0 byte. s and d may be the
// same. The result -1 (FFFFh) is what these functions always return.
static u32 conv(FP s, FP d, int n, const u8 *t) {
    for (int i = 0; n < 0 || i < n; i++) {
        u8 k = r8(s + i);
        w8(d + i, t[k]);
        if (n < 0 && !k) break;
    }
    return 0xffff;
}

API(KEYBOARD, OemToAnsi, "pp") {
    tables();
    return conv(a[0], a[1], -1, toA);
}

API(KEYBOARD, AnsiToOem, "pp") {
    tables();
    return conv(a[0], a[1], -1, toO);
}

// The Buff functions have a length, where 0 means 64 KB.
API(KEYBOARD, OemToAnsiBuff, "ppw") {
    tables();
    return conv(a[0], a[1], a[2] ? a[2] : 65536, toA);
}

API(KEYBOARD, AnsiToOemBuff, "ppw") {
    tables();
    return conv(a[0], a[1], a[2] ? a[2] : 65536, toO);
}

API(KEYBOARD, GetKBCodePage, "") {
    return 437;
}

// 0: the type, 4 is the enhanced keyboard with 101 or 102 keys. 2: the number of function keys.
API(KEYBOARD, GetKeyboardType, "w") {
    return a[0] == 0 ? 4 : a[0] == 2 ? 12 : 0;
}

API(KEYBOARD, ScreenSwitchEnable, "w") {
    return 0;
}

API(KEYBOARD, SetSpeed, "w") {
    return a[0];
}

// The keys of a US keyboard that are not letters: without Shift, with Shift, and their virtual keys, all
// three in the same order.
static const char plainK[] = "`1234567890-=[]\\;',./", shiftK[] = "~!@#$%^&*()_+{}|:\"<>?";
static const u8 vkK[] = {0xc0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 0xbd, 0xbb, 0xdb, 0xdd, 0xdc,
    0xba, 0xde, 0xbc, 0xbe, 0xbf};

// The virtual key that types a character, + 100h if it needs Shift; -1 if there is none. It is also the
// result of VkKeyScan.
int vkOfChar(int ch) {
    if (ch >= 'a' && ch <= 'z') return ch - 32;
    if (ch >= 'A' && ch <= 'Z') return ch | 0x100;
    if (ch == ' ') return 0x20;
    if (ch == 13) return 13;
    if (ch == 9) return 9;
    if (ch == 27) return 27;
    if (ch == 8) return 8;
    if (ch > 0) {
        if (const char *p = strchr(plainK, ch)) return vkK[p - plainK];
        if (const char *p = strchr(shiftK, ch)) return vkK[p - shiftK] | 0x100;
    }
    return -1;
}

// The reverse: the character of a virtual key, sh: with Shift. 0 if it types none. 60h to 6Fh is the number
// block.
int charOfVk(int vk, bool sh) {
    if (vk >= 'A' && vk <= 'Z') return sh ? vk : vk + 32;
    if (vk == 0x20 || vk == 13 || vk == 9 || vk == 27 || vk == 8) return vk;
    if (vk >= 0x60 && vk <= 0x69) return vk - 0x30;
    if (vk >= 0x6a && vk <= 0x6f) return "*+\0-./"[vk - 0x6a];
    for (size_t i = 0; i < sizeof vkK; i++)
        if (vkK[i] == vk) return sh ? shiftK[i] : plainK[i];
    return 0;
}

// {virtual key, scan code}. For scan codes that occur twice, such as 71 for Home and for 7 on the number
// block, the first pair counts in searches by scan code.
static const u8 scans[][2] = {{27, 1}, {'1', 2}, {'2', 3}, {'3', 4}, {'4', 5}, {'5', 6}, {'6', 7}, {'7', 8},
    {'8', 9}, {'9', 10}, {'0', 11}, {0xbd, 12}, {0xbb, 13}, {8, 14}, {9, 15}, {'Q', 16}, {'W', 17}, {'E', 18},
    {'R', 19}, {'T', 20}, {'Y', 21}, {'U', 22}, {'I', 23}, {'O', 24}, {'P', 25}, {0xdb, 26}, {0xdd, 27},
    {13, 28}, {0x11, 29}, {'A', 30}, {'S', 31}, {'D', 32}, {'F', 33}, {'G', 34}, {'H', 35}, {'J', 36},
    {'K', 37}, {'L', 38}, {0xba, 39}, {0xde, 40}, {0xc0, 41}, {0x10, 42}, {0xdc, 43}, {'Z', 44}, {'X', 45},
    {'C', 46}, {'V', 47}, {'B', 48}, {'N', 49}, {'M', 50}, {0xbc, 51}, {0xbe, 52}, {0xbf, 53}, {0x6a, 55},
    {0x12, 56}, {0x20, 57}, {0x14, 58}, {0x70, 59}, {0x71, 60}, {0x72, 61}, {0x73, 62}, {0x74, 63},
    {0x75, 64}, {0x76, 65}, {0x77, 66}, {0x78, 67}, {0x79, 68}, {0x90, 69}, {0x24, 71}, {0x26, 72},
    {0x21, 73}, {0x6d, 74}, {0x25, 75}, {0x0c, 76}, {0x27, 77}, {0x6b, 78}, {0x23, 79}, {0x28, 80},
    {0x22, 81}, {0x2d, 82}, {0x2e, 83}, {0x7a, 87}, {0x7b, 88}, {0x60, 82}, {0x61, 79}, {0x62, 80},
    {0x63, 81}, {0x64, 75}, {0x65, 76}, {0x66, 77}, {0x67, 71}, {0x68, 72}, {0x69, 73}, {0x6e, 83},
    {0x6f, 53}};

// The scan code of a virtual key, + 100h for the gray keys whose code starts with E0: Page Up to Down (21h to
// 28h), Insert, Delete and the "/" of the number block.
int scanOfVk(int vk) {
    for (auto &s : scans)
        if (s[0] == vk)
            return s[1] | ((vk >= 0x21 && vk <= 0x28) || vk == 0x2d || vk == 0x2e || vk == 0x6f ? 0x100 : 0);
    return 0;
}

API(KEYBOARD, VkKeyScan, "w") {
    int v = vkOfChar(a[0] & 255);
    return v < 0 ? 0xffff : v;
}

// a[1] is what to translate: 0 virtual key -> scan code, 1 scan code -> virtual key, 2 virtual key ->
// character.
API(KEYBOARD, MapVirtualKey, "ww") {
    if (a[1] == 0) return scanOfVk(a[0]) & 255;
    if (a[1] == 1) {
        for (auto &s : scans)
            if (s[1] == a[0]) return s[0];
        return 0;
    }
    if (a[0] >= 'A' && a[0] <= 'Z') return a[0];
    int k = a[0] >= 0x60 && a[0] <= 0x6f ? 0 : charOfVk(a[0], false);
    return k < 0 ? 0 : k;
}

// a[2]: the state of all 256 keys; the high bit at 10h (VK_SHIFT) means that Shift is down. The character
// goes to a[3]. Returns the number of characters.
API(KEYBOARD, ToAscii, "wwppw") {
    int k = charOfVk(a[0], r8(a[2] + 0x10) & 0x80);
    if (!k) return 0;
    w32(a[3], k);
    return 1;
}

// The name of a key for menus and settings. The high word of a[0] is as in WM_KEYDOWN: the scan code, and
// 100h for the gray keys. Scan codes 71 to 83 without that bit are on the number block.
API(KEYBOARD, GetKeyNameText, "lpw") {
    int s = HI(a[0]) & 255;
    bool ext = HI(a[0]) & 0x100;
    string t;
    static const std::map<int, const char *> n = {{1, "Esc"}, {14, "Backspace"}, {15, "Tab"}, {28, "Enter"},
        {29, "Ctrl"}, {42, "Shift"}, {54, "Right Shift"}, {56, "Alt"}, {57, "Space"}, {58, "Caps Lock"},
        {69, "Num Lock"}, {70, "Scroll Lock"}, {71, "Home"}, {72, "Up"}, {73, "Page Up"}, {75, "Left"},
        {77, "Right"}, {79, "End"}, {80, "Down"}, {81, "Page Down"}, {82, "Ins"}, {83, "Del"}, {87, "F11"},
        {88, "F12"}};
    static const char *const pad[] = {"7", "8", "9", "-", "4", "5", "6", "+", "1", "2", "3", "0", "Del"};
    auto it = n.find(s);
    if (!ext && s >= 71 && s <= 83)
        t = string("Num ") + pad[s - 71];
    else if (it != n.end())
        t = it->second;
    else if (s >= 59 && s <= 68)
        t = "F" + std::to_string(s - 58);
    else
        for (auto &k : scans)
            if (k[1] == s) {
                t = string(1, (char)charOfVk(k[0], true));
                break;
            }
    pstr(a[1], t, a[2]);
    return std::min<int>(t.size(), a[2] ? a[2] - 1 : 0);
}

// ---- SOUND: the PC speaker stays silent

// The old functions for music on the speaker. All report success.
API(SOUND, OpenSound, "") {
    return 1;
}

API(SOUND, CloseSound, "") {
    return 0;
}

API(SOUND, SetVoiceQueueSize, "ww") {
    return 0;
}

API(SOUND, SetVoiceNote, "wwww") {
    return 0;
}

API(SOUND, SetVoiceAccent, "wwwww") {
    return 0;
}

API(SOUND, SetVoiceEnvelope, "www") {
    return 0;
}

API(SOUND, SetSoundNoise, "ww") {
    return 0;
}

API(SOUND, SetVoiceSound, "wlw") {
    return 0;
}

API(SOUND, StartSound, "") {
    return 0;
}

API(SOUND, StopSound, "") {
    return 0;
}

API(SOUND, WaitSoundState, "w") {
    return 0;
}

API(SOUND, SyncAllVoices, "") {
    return 0;
}

API(SOUND, CountVoiceNotes, "w") {
    return 0;
}

API(SOUND, SetVoiceThreshold, "ww") {
    return 0;
}

// ---- TOOLHELP: a look into the system, for debuggers and the like

// Programs hand in a structure and get it filled. Its first four bytes are its size, so the fields start at
// 4. The First and Next functions keep their position in the last field of the structure.
// The selector of a movable block is its handle with the lowest bit set.
API(TOOLHELP, GlobalHandleToSel, "w") {
    return a[0] ? a[0] | 1 : 0;
}

// Notifications and interrupts can be asked for, but never come.
API(TOOLHELP, NotifyRegister, "wpw") {
    return 1;
}

API(TOOLHELP, NotifyUnregister, "w") {
    return 1;
}

API(TOOLHELP, InterruptRegister, "wp") {
    return 1;
}

API(TOOLHELP, InterruptUnregister, "w") {
    return 1;
}

// 90 percent free in the heaps of USER and GDI. The other two fields are the segments of USER and GDI. Some
// games look for their bitmap inside the real ones: an empty block tells them to draw the normal way.
API(TOOLHELP, SystemHeapInfo, "p") {
    w16(a[0] + 4, 90);
    w16(a[0] + 6, 90);
    static u16 none = 0;
    if (!none) {
        none = galloc(0x42, 0xfff0);
        gsetowner(none, 0xffff);
    }
    w16(a[0] + 8, none);
    w16(a[0] + 10, none);
    return 1;
}

// Every field gets the same large number.
API(TOOLHELP, MemManInfo, "p") {
    u32 n = r32(a[0]);
    for (u32 i = 4; i + 4 <= n; i += 4) w32(a[0] + i, 0x4000);
    return 1;
}

// Milliseconds since the start, and those of this virtual machine, which are the same here.
API(TOOLHELP, TimerCount, "p") {
    w32(a[0] + 4, msNow());
    w32(a[0] + 8, msNow());
    return 1;
}

// Another program is asked to close; the calling one ends at once.
API(TOOLHELP, TerminateApp, "ww") {
    Task *t = a[0] ? taskByH(a[0]) : cur;
    if (t == cur) throw TaskExit{255};
    if (t) endTask(t);
    return 0;
}

// No heap entries and no stack traces.
API(TOOLHELP, GlobalEntryHandle, "pw") {
    return 0;
}

API(TOOLHELP, StackTraceFirst, "pw") {
    return 0;
}

API(TOOLHELP, StackTraceCSIPFirst, "pwwww") {
    return 0;
}

API(TOOLHELP, StackTraceNext, "p") {
    return 0;
}

// Fills the structure at p for program number i. The first in the list of tasks is not a program but our own
// idle task, hence i + 1. As written here: 4 task, 8 instance, 10 module, 24 module name, 36 number of the
// next one.
static u32 taskEntry(FP p, size_t i) {
    auto &v = allTasks();
    if (i + 1 >= v.size()) return 0;
    Task *t = v[i + 1];
    w16(p + 4, taskH(t));
    w16(p + 6, 0);
    w16(p + 8, taskInst(t));
    w16(p + 10, t->mod ? t->mod->h : 0);
    for (int k = 12; k < 24; k += 2) w16(p + k, 0);
    pstr(p + 24, t->mod ? t->mod->name : "", 10);
    w16(p + 34, 0x100);
    w16(p + 36, i + 1);
    return 1;
}

API(TOOLHELP, TaskFirst, "p") {
    return taskEntry(a[0], 0);
}

API(TOOLHELP, TaskNext, "p") {
    return taskEntry(a[0], r16(a[0] + 36));
}

API(TOOLHELP, TaskFindHandle, "pw") {
    auto &v = allTasks();
    for (size_t i = 1; i < v.size(); i++)
        if (taskH(v[i]) == a[1]) return taskEntry(a[0], i - 1);
    return 0;
}

// The same for module number i: 4 name, 14 handle, 16 use count, 18 path, 274 number of the next one.
static u32 modEntry(FP p, size_t i) {
    if (i >= modules.size()) return 0;
    Module *m = modules[i];
    pstr(p + 4, m->name, 10);
    w16(p + 14, m->h);
    w16(p + 16, m->use);
    pstr(p + 18, m->path, 256);
    w16(p + 274, i + 1);
    return m->h;
}

API(TOOLHELP, ModuleFirst, "p") {
    return modEntry(a[0], 0);
}

API(TOOLHELP, ModuleNext, "p") {
    return modEntry(a[0], r16(a[0] + 274));
}

API(TOOLHELP, ModuleFindName, "pp") {
    for (size_t i = 0; i < modules.size(); i++)
        if (same(modules[i]->name, gstr(a[1]))) return modEntry(a[0], i);
    return 0;
}

API(TOOLHELP, ModuleFindHandle, "pw") {
    for (size_t i = 0; i < modules.size(); i++)
        if (modules[i]->h == a[1]) return modEntry(a[0], i);
    return 0;
}

// ---- serial ports: there are none

// USR(name, signature, result): a function of USER that only returns a number. Here -1 is an error, 0 is
// nothing done, and -10 from OpenComm means that there is no such hardware.
#define USR(N, S, R)                                                                                         \
    API(USER, N, S) {                                                                                        \
        return R;                                                                                            \
    }

USR(OpenComm, "pww", (u16)-10)
USR(CloseComm, "w", (u16)-1)
USR(ReadComm, "wpw", 0)
USR(WriteComm, "wpw", 0)
USR(UngetCommChar, "ww", (u16)-1)
USR(TransmitCommChar, "ww", (u16)-1)
USR(GetCommError, "wp", 0)
USR(SetCommState, "p", (u16)-1)
USR(GetCommState, "wp", (u16)-1)
USR(EscapeCommFunction, "ww", (u16)-1)
USR(FlushComm, "ww", 0)
USR(SetCommBreak, "w", (u16)-1)
USR(ClearCommBreak, "w", (u16)-1)
USR(SetCommEventMask, "ww", 0)
USR(GetCommEventMask, "ww", 0)
USR(BuildCommDCB, "pp", (u16)-1)
USR(EnableCommNotification, "wwww", 0)
// ---- networks: none
//
// 1 is WN_NOT_SUPPORTED. WNetGetCaps returns 0: no abilities at all.
USR(WNetGetCaps, "w", 0)
USR(WNetGetConnection, "ppp", 1)
USR(WNetAddConnection, "ppp", 1)
USR(WNetCancelConnection, "pw", 1)
USR(WNetGetErrorText, "wpp", 1)
USR(WNetGetError, "p", 1)
USR(WNetBrowseDialog, "wwp", 1)
USR(WNetConnectionDialog, "ww", 1)
USR(WNetConnectDialog, "ww", 1)
USR(WNetDisconnectDialog, "ww", 1)
USR(WNetRestoreConnection, "wp", 1)
USR(WNetGetUser, "pp", 1)
USR(WNetDeviceMode, "w", 1)
USR(WNetGetDirectoryType, "pp", 1)
USR(WNetDirectoryNotify, "wpw", 1)
USR(WNetPropertyDialog, "wwwpw", 1)
USR(WNetGetPropertyText, "wwppww", 1)

// ---- dragging icons and files between windows

// Asks the windows under x, y whether they take what is being dragged, from the innermost one outward. d
// is the DROPSTRUCT, whose fields are
//   0 source window    2 asked window        4 kind of data    6 the data (long)
//   10, 12 position in the asked window      14 its answer (long)
// The question is WM_QUERYDROPOBJECT (22Bh); wParam is 1 when the pointer is outside the client area.
// Returns the window that said yes, or null.
static Wnd *dropAsk(Wnd *w, FP d, int x, int y) {
    for (Wnd *k : vector<Wnd *>(w->kids))
        if (k->vis() && k->enabled() && k->wr.has(x, y)) {
            if (Wnd *r = dropAsk(k, d, x, y)) return r;
            break;
        }
    if (w == desk || !w->task) return nullptr;
    bool nc = !w->cr.has(x, y) || w->iconic();
    w16(d + 2, w->h);
    w16(d + 10, x - (nc ? 0 : w->cr.l));
    w16(d + 12, y - (nc ? 0 : w->cr.t));
    u16 r = sendMsg(w, 0x22b, nc, d);
    if (!r) return nullptr;
    w32(d + 14, r);
    return w;
}

// Drags something until the button is let go, and drops it. As read here: a[0] only windows within this one
// may take it, 0 is all; a[1] source window; a[2] kind; a[3] data; a[4] the pointer over a window that takes
// it. Returns the answer to the drop, 0 if nobody took it.
//
// Messages: 22Ah WM_DROPOBJECT, 22Dh WM_DRAGLOOP to the source each time the mouse moves, 22Eh WM_DRAGSELECT
// when the target changes (wParam 1 in, 0 out), 22Fh WM_DRAGMOVE while it stays the same.
API(USER, DragObject, "wwwlww") {
    Wnd *scope = W(a[0]);
    if (!scope) scope = desk;
    // The DROPSTRUCT, in memory that the program can read.
    u16 src = a[1], h = galloc(0x2002, 64, cur->inst);
    FP d = glock(h);
    w16(d, src);
    w16(d + 4, a[2]);
    w32(d + 6, a[3]);
    Wnd *oc = capture;
    if (Wnd *s = W(src)) capture = topOf(s);
    // `no` is the pointer for "not here", number 32648 of USER.
    u16 curs = a[4], old = 0;
    Msg m;
    Wnd *sink = nullptr;
    u32 res = 0;
    Module *um = findModule("USER");
    static u16 no;
    if (!no) no = loadIcon(um, rid(32648), true);
    while (waitHw(m)) {
        // FFFEh: another Mac app came to the front (InDeactivate). That ends the drag without a drop.
        if (m.msg == 0xfffe) {
            sink = nullptr;
            break;
        }
        if (m.msg != WM_MOUSEMOVE && m.msg != WM_LBUTTONUP) continue;
        u16 oldSink = sink ? sink->h : 0;
        // t: the main window under the mouse.
        Wnd *t = nullptr;
        for (Wnd *k : desk->kids)
            if (k->vis() && k->wr.has(m.x, m.y)) {
                t = k;
                break;
            }
        sink = t && (scope == desk || t == scope || isDesc(t, scope)) ? dropAsk(t, d, m.x, m.y) : nullptr;
        u16 ns = sink ? sink->h : 0;
        if (ns != oldSink) {
            if (W(oldSink)) sendH(oldSink, 0x22e, 0, d);
            if (ns) sendH(ns, 0x22e, 1, d);
        } else if (ns)
            sendH(ns, 0x22f, 0, d);
        if (W(src)) sendH(src, 0x22d, sink != nullptr, d);
        u16 want = sink ? curs : no ? no : curs;
        if (want && want != old) setCursor(old = want);
        if (m.msg == WM_LBUTTONUP) break;
    }
    capture = oc;
    if (sink && W(sink->h)) {
        u16 s = sink->h;
        sendH(s, 0x22e, 0, d);
        res = sendH(s, 0x22a, src, d);
    }
    gfree(h);
    return res;
}

// Would tell whether the user begins to drag. Always no here.
API(USER, DragDetect, "wpp") {
    return 0;
}

// Asks a program to close: WM_CLOSE to its main windows, as if by the user. Nothing is ended by force.
void endTask(Task *t) {
    for (Wnd *w : vector<Wnd *>(desk->kids))
        if (w->task == t && !w->owner) postMsg(w->h, WM_CLOSE, 0, 0);
}

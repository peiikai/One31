// core.h: what the parts of One31 Core share. Read this first.
//
// One31 Core is our own KERNEL, USER and GDI. The program's 16-bit code runs on the emulated processor
// (cpu.cpp and the translator jit.cpp). Each Windows function it imports is a small piece of code in its
// memory, a thunk: the instruction 0F FF with a number, on which the processor calls onHost() in kernel.cpp.
// That runs the C++ function declared with API() and returns to the program.
//
//   kernel.cpp   memory, loading programs, tasks, .INI files, resources, strings; includes dos.h and media.h
//   user.cpp     windows, messages, input, painting
//   controls.cpp buttons, edit fields, lists; menu.cpp: menus and dialogs
//   gdi.cpp      drawing; with metafile.h, shapes.h and text.mm (fonts)
//   misc.cpp     TOOLHELP and other small modules
//   mac.mm       the Mac side: windows, mouse, keyboard, test scripts
//
// Rules:
//   - Only one program runs at a time, and it changes only where code calls switchTasks(), directly or by
//     waiting. So the core needs no locks among its tasks. The Mac's main thread is separate: it talks to the
//     core through postInput() and takeInput().
//   - Reach a program's memory with gp(), r16(), w16() and so on. They check the segment and throw Fault for
//     a bad pointer; the call then ends with the result 0. gp() also drops translated code that is
//     overwritten, which writing to c.mem directly does not.
//   - After any callProc() or sendMsg(), look handles up again: the window or block may be gone.

#pragma once
#include "../cpu.h"
#include <algorithm>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
using std::string;
using std::vector;

// The program's memory is c.mem, the memory of the emulated processor. A program names a place in it by a far
// pointer, FP: 0x014f0010 is offset 0x10 in the segment with selector 0x014f. An FP is not a Mac pointer.
typedef u32 FP; // selector << 16 | offset

extern Cpu c; // the processor: registers, segments, memory
extern int trace; // the level of TRACE=: 0, 1 (calls) or 2 (results as well)
extern string rootDir; // the Mac folder that is drive C:
// printf to the log, with the running program and its CS:IP in front.
void lg(const char *f, ...);

// ---- guest memory

// Linear address and last valid offset of a selector. limitOf is 0 when the selector is not valid.
u32 baseOf(u16 sel);
u32 limitOf(u16 sel);

// The Mac address of n bytes at p, for reading or writing. Do not keep it: a block can move when it grows.
u8 *gp(FP p, u32 n = 1); // checked: throws Fault 13 as the processor would

// Far pointers and the values behind them: r8, r16, r32 read a byte, word, long; w8, w16, w32 write one.
inline FP mk(u16 sel, u32 off) {
    return (u32)sel << 16 | (off & 0xffff);
}

inline u8 r8(FP p) {
    return *gp(p);
}

inline u16 r16(FP p) {
    u16 v;
    memcpy(&v, gp(p, 2), 2);
    return v;
}

inline u32 r32(FP p) {
    u32 v;
    memcpy(&v, gp(p, 4), 4);
    return v;
}

inline void w8(FP p, u8 v) {
    *gp(p) = v;
}

inline void w16(FP p, u16 v) {
    memcpy(gp(p, 2), &v, 2);
}

inline void w32(FP p, u32 v) {
    memcpy(gp(p, 4), &v, 4);
}

// Text in the program's memory ends with a zero byte. gstr reads it, pstr writes it with that byte.
string gstr(FP p, int max = 65535);
void pstr(FP p, const string &s, int max = 65535); // at most max bytes with the end mark

string upper(string s);
bool same(const string &a, const string &b); // without regard to case

// The order of Windows' lstrcmp (-1, 0, 1), used for lists as well. ci: capitals and small letters are equal.
int cmpText(const string &x, const string &y, bool ci);
bool startsWith(const string &x, const string &p); // without regard to case

// ---- functions offered to programs

// How a call arrives: API(USER, MessageBeep, "w") { ... } defines the function and registers it at the start
// of the app. It finds its arguments in `a`, in the order of the C prototype: a[0], a[1], ... as unsigned
// values, a.s(i) as a signed 16-bit number. A pointer is an FP, so read it with gstr, r16 and so on. The
// result is u32: the low word goes to AX, the high word to DX.
//
// The text after the name, the signature, has one letter for each argument:
//   w  a word: int, BOOL, a handle
//   l  a long: DWORD, LONG, LPARAM
//   p  a far pointer; the same size as l, but the trace shows the text it points to
//   *  at the end: C calling convention with a variable number of arguments (wsprintf only)
// It must match the real function exactly: the arguments are taken off the program's stack by their size.
struct Args {
    u32 v[20];
    int n = 0;

    u32 operator[](int i) const { return v[i]; }

    int s(int i) const { return (s16)v[i]; }

    // Where the variable arguments of a "*" function begin.
    FP rest = 0;
};

typedef u32 (*Fn)(Args &);

// One registered function. fn is null for a function that a program imports but we do not have.
// idx: the number of its thunk, -1 until a program or our own code asks for its address.
struct Api {
    const char *mod, *name, *sig;
    Fn fn;
    int idx = -1;
};

struct Reg {
    Reg(const char *m, const char *n, const char *s, Fn f);
};

// M: the module as in the import tables, N: the name of the function, S: the signature.
#define API(M, N, S)                                                                                         \
    static u32 M##_##N(Args &a);                                                                             \
    static Reg reg_##M##_##N(#M, #N, S, M##_##N);                                                            \
    static u32 M##_##N([[maybe_unused]] Args &a)

extern bool keepRegs; // set by a function that sets the registers itself

string swapDir(string d); // sets the current folder (without C:\), gives back the one before

// Our functions and the program's code can call each other:
//   hostCall   runs one of ours by name; v holds one value for each argument
//   sigOf      its signature, null when there is no such function
//   thunkOf    its address as the program sees it, 0 when there is none
//   callProc   runs code of the program (a window procedure, a callback) until it returns; the result is
//              DX:AX. words: the arguments in the order pushed, a long as HI, LO. ds: the data segment it
//              gets, 0 to leave DS alone. wnd: true for window procedures, see kernel.cpp.
// While callProc runs, anything can happen: other programs run, windows disappear, blocks move.
u32 hostCall(const char *mod, const char *name, const vector<u32> &v);
const char *sigOf(const char *mod, const char *name);
FP thunkOf(const char *mod, const char *name);
u32 callProc(FP proc, std::initializer_list<u16> words, u16 ds, bool wnd = false);

// The upper and lower word of a long. Of a far pointer: selector and offset.
#define HI(x) (u16)((u32)(x) >> 16)
#define LO(x) (u16)(x)

// ---- KERNEL

// A resource in a program file. Type and name are each a number (tid, id) or a text in capitals (type, name);
// tnamed and named say which. off, len: place in the file. h: the memory block with a loaded copy, 0 if not
// loaded, use: how often it was loaded.
struct Res {
    bool named;
    u16 id;
    string name;
    bool tnamed;
    u16 tid;
    string type;
    u32 off, len;
    u16 flags;
    u16 h = 0;
    int use = 0;
};

// A loaded program or library (an NE file, the format of 16-bit Windows).
struct Module {
    string name, path;
    u16 h = 0; // the module handle

    // The whole file, and the offset of the NE header in it.
    vector<u8> file;
    u32 ne = 0;

    // Selectors of the segments; segment 1 of the file is segs[0].
    vector<u16> segs;

    // The automatic data segment: autoSeg is its number in the file (0: none), dgroup the selector. A program
    // has one for each running copy; dgroup is then the newest.
    u16 dgroup = 0;
    int autoSeg = 0;

    // native: one of ours (KERNEL, USER, ...); of the user's file only the names and resources are used.
    bool native = false, dll = false;
    // How many users the module has: running copies or modules that import it.
    int use = 0;
    vector<Res> res;

    // Exported functions: name to number (ordinal), number to name, and number to place. A place is
    // {segment | flags << 16, offset}, where segment 0xfe means that the offset is a constant.
    std::map<string, int> names;
    std::map<int, string> ordName;
    std::map<int, std::pair<int, int>> entries;

    // The modules it imports, in the order of its file; null for one that was not found.
    vector<Module *> deps;

    // Instance handles, which are the data segments of the running copies.
    std::set<u16> insts;
    std::map<int, FP> imports;
};

// A message, with the fields of Windows' MSG: window, number, wParam, lParam, time and mouse position.
struct Msg {
    u16 hwnd, msg, wp;
    u32 lp, time;
    s16 x, y;
};

struct Task;
extern bool noPixels; // the running GDI function does not touch any picture
extern Task *cur;
extern vector<Module *> modules;

// The global heap (GlobalAlloc and so on). flags are the GMEM_ flags of Windows, 2 = movable. A handle h is a
// selector or, for movable blocks, the selector minus 1; most functions take either. owner: the task or
// module with which the block is freed, 0 for the running one, 0xffff for nobody.
u16 galloc(u16 flags, u32 size, u16 owner = 0);
// Returns 0 when it is done, h when there is no such block.
u16 gfree(u16 h);
u16 grealloc(u16 h, u32 size, u16 flags);
u32 gsize(u16 h);
// The address of the block, 0 if it is discarded. Unlike GlobalLock it does not count.
FP glock(u16 h);
void gsetowner(u16 h, u16 o);
u16 ghandle(u16 sel);

// The local heap in the data segment ds (LocalAlloc and so on). flags: LMEM_, 2 = movable. A fixed block's
// handle is its offset. lheap: has this segment a heap?
u16 lalloc(u16 ds, u16 flags, u32 size);
u16 lfree(u16 ds, u16 h);
u16 llock(u16 ds, u16 h);
void lunlock(u16 ds, u16 h);
u16 lsize(u16 ds, u16 h);
bool lheap(u16 ds);
u16 lrealloc(u16 ds, u16 h, u32 size, u16 flags);

// modOf takes a module handle, an instance or any block that belongs to a program; 0 is the running program.
// findModule looks among the loaded ones, by module name or file name. loadModule loads a library if needed;
// it returns null and an error number of WinExec in err (2: not found, 11: not a valid file).
Module *modOf(u16 h);
Module *findModule(const string &name);
Module *loadModule(const string &path, int &err);

// Resources: findRes gives null if there is none, resData the bytes in the module's file.
// Usual call: findRes(m, rid(5), rname(p)), where 5 is the type "dialog".
struct RName {
    bool named;
    u16 id;
    string s;
};

RName rname(FP p); // a resource name: number, "#12" or text
Res *findRes(Module *m, const RName &type, const RName &name);
const u8 *resData(Module *m, Res *r);

inline RName rid(int i) {
    return {false, (u16)i, ""};
}

// Starts a program with arguments. cmd: "NOTEPAD.EXE C:\X.TXT", show: an SW_ value for its window. Returns
// the instance, or an error number below 32; *why is then the name of the program.
int winExec(const string &cmd, int show, string *why = nullptr);

// Tasks: every running program is one, and only one runs at a time. The first in allTasks() is our own idle
// task, which owns the desktop. taskH and taskByH turn a task into its handle and back. endTask asks
// a program to close.
bool switchTasks(); // let other programs run; false when none has work and nothing came in: then sleep
void taskInput(Task *t); // not defined anywhere
u16 taskH(Task *t);
Task *taskByH(u16 h);
vector<Task *> &allTasks();
u16 taskInst(Task *t);
void endTask(Task *t);
bool taskWants(Task *t); // is there a message for it? In user.cpp

// Settings files. file: "WIN.INI" (then in C:\WINDOWS) or a path. iniGet and iniInt return their last
// argument when there is no such line. iniSet removes the line when val is null, and the section when key
// is empty.
string iniGet(const string &file, const string &sec, const string &key, const string &def);
void iniSet(const string &file, const string &sec, const string &key, const string *val);
int iniInt(const string &f, const string &s, const string &k, int d);

// dosFull: "..\x.txt" becomes "C:\DIR\X.TXT". hostPath: the Mac path of a DOS path. It returns false when the
// file does not exist; out is then where it would be, or empty if the folder does not exist either.
string dosFull(const string &p);
bool hostPath(const string &dos, string &out);

// Milliseconds, as GetTickCount. They begin at 600000, as if Windows had been running for ten minutes.
u32 msNow();

// Atoms: numbers for texts. table 0 holds the global ones, else the data segment of the program.
u16 atomAdd(int table, const string &s);
u16 atomFind(int table, const string &s);
string atomName(int table, u16 a);
u16 atomDel(int table, u16 a); // counts down; the atom goes with its last user

// Formats text as wsprintf does. next(n) must deliver the next argument, n is 2 or 4 bytes.
string msgFormat(const string &f, const std::function<u32(int)> &next);

// Thrown to end the running program from any depth. code: what it returns to DOS.
struct TaskExit {
    int code;
};

// What USER and GDI do at the start of the core and when a task or module begins or ends.
void userTaskEnd(Task *t);
void userInit();
void gdiInit();
void userTaskNew(Task *t);
void userModuleEnd(Module *m);

struct TaskUser; // the message queue and so on, in user.cpp

// A running program.
struct Task {
    // Handles: task database, instance (its data segment), program segment prefix.
    u16 tdb = 0, inst = 0, psp = 0, sel = 0;
    Module *mod = nullptr;

    // The arguments without the program's name, and the current folder without "C:\".
    string cmd, cwd;
    int show = 1; // the SW_ value for the first window

    // The processor's registers while another task runs.
    u32 r[8];
    u32 eip, fl;
    Seg s[6];

    // ready: it wants to go on when its turn comes. A task that waits for a message is not ready, but
    // taskWants() says when there is one. dead: it has ended. started: its thread exists.
    bool ready = true, dead = false, started = false;

    int depth = 0; // how many callProc calls are running inside each other
    TaskUser *u = nullptr;
    int events = 1;
    u16 errMode = 0;
    std::map<int, FP> sig;
    void *cv = nullptr; // the std::condition_variable on which its thread sleeps
    int exitCode = 0;
    FP vec[7] = {}; // its own interrupt handlers, see vecOf in kernel.cpp
};

// ---- input and output of the Mac side (mac.mm)

// Something the user did. The Mac's main thread puts these in a queue, the core takes them out when it waits.
// hwnd: the window, 0 if not known. x, y: the mouse on the desktop. a: depends on the kind. time: as msNow().
struct Input {
    int kind;
    u16 hwnd;
    int x, y, a;
    u32 time;
};

enum {
    // a: 0 left button, 1 right button.
    InMove,
    InDown,
    InUp,
    // x: scan code, y: the character or 0, a: Windows' virtual key code, plus 0x100 when it goes down.
    InKey,
    InChar,
    InDeactivate,
    // The user chose a program in the Mac menu; takeRunText() has its command line.
    InRun,
    InClose,
    InQuit,
    // a: steps, more than 0 is up.
    InWheel,
    InActivate,
    // hwnd: 1 = seamless windows, 0 = classic desktop. x, y: the size of the screen.
    InMode
};

// waitInput sleeps until there is input or ms milliseconds have passed.
void postInput(Input i);
bool takeInput(Input &i);
void waitInput(int ms);

// headless: no window, a test script gives the input. scrW, scrH: the size of the desktop in pixels.
extern bool headless;
extern int scrW, scrH;

string takeRunText();

// Runs Windows until it ends, on a thread of its own. root: the folder of drive C:, program: the first
// program. Returns the exit code of the app.
int coreMain(const string &root, const string &program);

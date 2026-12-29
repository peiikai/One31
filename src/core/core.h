// The native core: our own KERNEL, USER and GDI. The programs' 16-bit code runs in the interpreter (cpu.cpp);
// each function they import is a small thunk (0F FF iw) that ends in one of the C++ functions declared with API().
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
typedef u32 FP; // a far pointer of the program: selector << 16 | offset
extern Cpu c;
extern int trace;
extern string rootDir;
void lg(const char *f, ...);
// ---- guest memory
u32 baseOf(u16 sel);
u32 limitOf(u16 sel);
u8 *gp(FP p, u32 n = 1); // checked: throws Fault 13 like the processor would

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

string gstr(FP p, int max = 65535);
void pstr(FP p, const string &s, int max = 65535); // pstr: at most max bytes with the end mark
string upper(string s);
bool same(const string &a, const string &b); // without regard to case
int cmpText(const string &x, const string &y, bool ci);
bool startsWith(const string &x, const string &p); // as lstrcmp, and for lists

// ---- functions offered to programs
struct Args {
    u32 v[20];
    int n = 0;

    u32 operator[](int i) const { return v[i]; }

    int s(int i) const { return (s16)v[i]; }

    FP rest = 0;
};

typedef u32 (*Fn)(Args &);

struct Api {
    const char *mod, *name, *sig;
    Fn fn;
    int idx = -1;
}; // sig: w word, l long or pointer, * the caller cleans up

struct Reg {
    Reg(const char *m, const char *n, const char *s, Fn f);
};

#define API(M, N, S)                                                                                         \
    static u32 M##_##N(Args &a);                                                                             \
    static Reg reg_##M##_##N(#M, #N, S, M##_##N);                                                            \
    static u32 M##_##N([[maybe_unused]] Args &a)
extern bool keepRegs; // set by a function that sets the registers itself
string swapDir(string d); // sets the current folder (without C:\), gives back the one before
u32 hostCall(const char *mod, const char *name, const vector<u32> &v);
const char *sigOf(const char *mod, const char *name); // run one of our functions from another
FP thunkOf(const char *mod, const char *name); // the address of one of our functions
u32 callProc(FP proc, std::initializer_list<u16> words, u16 ds,
    bool wnd = false); // call 16-bit code (or a thunk): pascal, words in the order pushed
#define HI(x) (u16)((u32)(x) >> 16)
#define LO(x) (u16)(x)

// ---- KERNEL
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

struct Module {
    string name, path;
    u16 h = 0;
    vector<u8> file;
    u32 ne = 0;
    vector<u16> segs;
    u16 dgroup = 0;
    int autoSeg = 0;
    bool native = false, dll = false;
    int use = 0;
    vector<Res> res;
    std::map<string, int> names;
    std::map<int, string> ordName;
    std::map<int, std::pair<int, int>> entries;
    vector<Module *> deps;
    std::set<u16> insts;
    std::map<int, FP> imports;
};

struct Msg {
    u16 hwnd, msg, wp;
    u32 lp, time;
    s16 x, y;
};
struct Task;
extern bool noPixels; // the running GDI function does not touch any picture
extern Task *cur;
extern vector<Module *> modules;
u16 galloc(u16 flags, u32 size, u16 owner = 0);
u16 gfree(u16 h);
u16 grealloc(u16 h, u32 size, u16 flags);
u32 gsize(u16 h);
FP glock(u16 h);
void gsetowner(u16 h, u16 o);
u16 ghandle(u16 sel);
u16 lalloc(u16 ds, u16 flags, u32 size);
u16 lfree(u16 ds, u16 h);
u16 llock(u16 ds, u16 h);
void lunlock(u16 ds, u16 h);
u16 lsize(u16 ds, u16 h);
bool lheap(u16 ds);
u16 lrealloc(u16 ds, u16 h, u32 size, u16 flags);
Module *modOf(u16 h);
Module *findModule(const string &name);
Module *loadModule(const string &path, int &err);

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

int winExec(const string &cmd, int show, string *why = nullptr);
bool switchTasks(); // let other programs run; false when none has work and nothing came in: then sleep
void taskInput(Task *t); // the task has work
u16 taskH(Task *t);
Task *taskByH(u16 h);
vector<Task *> &allTasks();
u16 taskInst(Task *t);
void endTask(Task *t);
bool taskWants(Task *t); // taskWants is in user.cpp
string iniGet(const string &file, const string &sec, const string &key, const string &def);
void iniSet(const string &file, const string &sec, const string &key, const string *val);
int iniInt(const string &f, const string &s, const string &k, int d);
string dosFull(const string &p);
bool hostPath(const string &dos, string &out);
u32 msNow();
u16 atomAdd(int table, const string &s);
u16 atomFind(int table, const string &s);
string atomName(int table, u16 a);
u16 atomDel(int table, u16 a); // table 0: global
string msgFormat(const string &f, const std::function<u32(int)> &next); // wsprintf

struct TaskExit {
    int code;
};

void userTaskEnd(Task *t);
void userInit();
void gdiInit();
void userTaskNew(Task *t);
void userModuleEnd(Module *m);
struct TaskUser; // the message queue and so on, in user.cpp

struct Task {
    u16 tdb = 0, inst = 0, psp = 0, sel = 0;
    Module *mod = nullptr;
    string cmd, cwd;
    int show = 1;
    u32 r[8];
    u32 eip, fl;
    Seg s[6];
    bool ready = true, dead = false, started = false;
    int depth = 0;
    TaskUser *u = nullptr;
    int events = 1;
    u16 errMode = 0;
    std::map<int, FP> sig;
    void *cv = nullptr;
    int exitCode = 0;
    FP vec[7] = {};
};

// ---- input and output of the Mac side (mac.mm)
struct Input {
    int kind;
    u16 hwnd;
    int x, y, a;
    u32 time;
}; // see enum

enum {
    InMove,
    InDown,
    InUp,
    InKey,
    InChar,
    InDeactivate,
    InRun,
    InClose,
    InQuit,
    InWheel,
    InActivate,
    InMode
}; // InMode: hwnd 1 = seamless, x, y the size of the screen

void postInput(Input i);
bool takeInput(Input &i);
void waitInput(int ms);
extern bool headless;
extern int scrW, scrH;
string takeRunText();
int coreMain(const string &root, const string &program);

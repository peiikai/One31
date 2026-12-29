// KERNEL: guest memory, the NE loader, tasks, files, .INI files, resources, atoms, strings.
#include "../leave.h"
#include "../places.h"
#include "core.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <mutex>
#include <pthread.h>
#include <sstream>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
constexpr u32 MemSize = 192 << 20, LdtAt = 0x110000, HeapAt = 0x200000, HostAt = 0xf0000;
Cpu c(MemSize);
int trace = 0;
string rootDir;
Task *cur = nullptr;
vector<Module *> modules;
bool keepRegs = false;
static u16 hostSel;
static bool descDirty = false;
static vector<Task *> tasks;
static Task *idleTask;

void lg(const char *f, ...) {
    va_list a;
    va_start(a, f);
    fprintf(stderr, "[%s %04x:%04x] ", cur && cur->mod ? cur->mod->name.c_str() : "-", c.s[CS].sel,
        c.w(-0) * 0 + (c.eip & 0xffff));
    vfprintf(stderr, f, a);
    fputc('\n', stderr);
    va_end(a);
}

string upper(string s) {
    for (char &x : s) x = toupper((u8)x);
    return s;
}

bool same(const string &a, const string &b) {
    return !strcasecmp(a.c_str(), b.c_str());
}

u32 msNow() {
    static auto t0 = std::chrono::steady_clock::now();
    return 600000 +
           (u32)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0)
               .count();
}

// ---- descriptors
static u8 *ent(u16 sel) {
    return &c.mem[LdtAt + (sel & ~7u)];
}

static void setDesc(u16 sel, u32 base, u32 limit, u8 acc) {
    u8 f = 0;
    if (limit > 0xfffff) {
        f = 0x80;
        limit >>= 12;
    }
    u8 *e = ent(sel);
    e[0] = limit;
    e[1] = limit >> 8;
    e[2] = base;
    e[3] = base >> 8;
    e[4] = base >> 16;
    e[5] = acc;
    e[6] = f | (limit >> 16 & 15);
    e[7] = base >> 24;
    descDirty = true;
}

u32 baseOf(u16 sel) {
    if (!(sel & 4)) return (sel & ~7) == 0x40 ? 0x400 : 0;
    u8 *e = ent(sel);
    return e[2] | e[3] << 8 | e[4] << 16 | (u32)e[7] << 24;
}

u32 limitOf(u16 sel) {
    u32 lo, hi;
    if (!(sel & ~3) || !c.desc(sel, lo, hi) || !(hi & 0x8000)) return 0;
    Seg q;
    Cpu::unpack(lo, hi, q);
    return q.limit;
}

u8 *gp(FP p, u32 n) {
    u32 lo, hi;
    u16 sel = HI(p);
    if (!(sel & ~3) || !c.desc(sel, lo, hi) || !(hi & 0x8000)) throw Fault{13, p};
    Seg q;
    Cpu::unpack(lo, hi, q);
    if (n && (u64)LO(p) + n - 1 > q.limit) throw Fault{13, p};
    return c.lin(q.base + LO(p), n ? n : 1);
}

string gstr(FP p, int max) {
    string s;
    if (!HI(p)) return s;
    for (int i = 0; i < max; i++) {
        char x = *gp(p);
        if (!x) break;
        s += x;
        if (LO(p) == 0xffff) break;
        p++;
    }
    return s;
}

void pstr(FP p, const string &s, int max) {
    if (max <= 0) return;
    int n = std::min<int>(s.size(), max - 1);
    u8 *q = gp(p, n + 1);
    memcpy(q, s.data(), n);
    q[n] = 0;
}

static bool freeSel(u32 i) {
    return *(u64 *)&c.mem[LdtAt + i * 8] == 0;
}

static u16 newSel(int n = 1) { // single ones from below, groups from the middle with room to grow
    static u32 next = 16;
    if (n == 1) {
        for (int pass = 0; pass < 2; pass++) {
            for (u32 i = next; i < 5000; i++)
                if (freeSel(i)) {
                    next = i + 1;
                    setDesc(i * 8 | 7, 0, 0, 0xf2);
                    return i * 8 | 7;
                }
            next = 16;
        }
        return 0;
    }
    for (u32 i = 5000; i + n + 4 <= 8192; i++) {
        int k = 0;
        while (k < n + 4 && freeSel(i + k)) k++;
        if (k == n + 4) {
            for (k = 0; k < n; k++) setDesc((i + 2 + k) * 8 | 7, 0, 0, 0xf2);
            return (i + 2) * 8 | 7;
        }
        i += k;
    }
    return 0;
}

static void dropSel(u16 sel) {
    memset(ent(sel), 0, 8);
    descDirty = true;
}

static void fixSegs() { // the processor keeps copies of descriptors: renew them after changes
    descDirty = false;
    for (int i = 0; i < 6; i++) {
        Seg &q = c.s[i];
        if (!(q.sel & 4)) continue;
        u32 lo, hi;
        if (c.desc(q.sel, lo, hi) && (hi & 0x8000))
            Cpu::unpack(lo, hi, q);
        else if (i != CS && i != SS) {
            q.sel = 0;
            q.ok = false;
        }
    }
}

// ---- linear memory
static std::map<u32, u32> lmap;
static u32 lused = 0;

static u32 lget(u32 n) {
    n = (n + 31) & ~31u;
    if (!n) n = 32;
    u32 a = HeapAt;
    static u32 hint = HeapAt; // next fit, then first fit
    for (int pass = 0; pass < 2; pass++) {
        a = pass ? HeapAt : hint;
        auto it = lmap.lower_bound(a);
        if (it != lmap.begin()) {
            auto p = std::prev(it);
            a = std::max(a, p->first + p->second);
        }
        for (; it != lmap.end(); ++it) {
            if (it->first >= a && it->first - a >= n) break;
            a = it->first + it->second;
        }
        if (a + n <= MemSize - 65536) {
            lmap[a] = n;
            lused += n;
            hint = a + n;
            memset(c.lin(a, n), 0, n);
            return a;
        }
    }
    return 0;
}

static void lput(u32 a) {
    auto it = lmap.find(a);
    if (it != lmap.end()) {
        lused -= it->second;
        lmap.erase(it);
    }
}

// ---- global heap: a block has one selector for each 64 KB. Movable: handle = selector - 1
struct GBlk {
    u16 h = 0, sel = 0;
    int n = 0;
    u32 base = 0, size = 0, cap = 0;
    u16 flags = 0;
    int lock = 0;
    u16 owner = 0;
    bool code = false;
};

static std::map<u16, GBlk *> blks; // by selector number

static GBlk *gb(u16 h) {
    if (!(h & 4)) return nullptr;
    auto it = blks.find(h >> 3);
    return it == blks.end() ? nullptr : it->second;
}

static void descs(GBlk *b) {
    for (int i = 0; i < b->n; i++) {
        u32 left = b->size - std::min(b->size, (u32)i << 16);
        setDesc(b->sel + i * 8, b->base + (i << 16), left ? left - 1 : 0,
            b->size ? (b->code ? 0xfb : 0xf3) : 0x73);
    }
}

static int tiles(u32 size) {
    return std::max<int>(1, (size + 0xffff) >> 16);
}

u16 galloc(u16 flags, u32 size, u16 owner) {
    if (size > 64 << 20) return 0;
    GBlk *b = new GBlk;
    b->size = size ? ((size + 31) & ~31u) : 0;
    b->cap = (std::max(b->size, 16u) + 31) & ~31u;
    b->n = tiles(b->size);
    b->base = lget(b->cap);
    b->sel = b->base ? newSel(b->n) : 0;
    if (!b->sel) {
        if (b->base) lput(b->base);
        delete b;
        lg("out of memory for %u bytes", size);
        return 0;
    }
    b->flags = flags;
    b->h = flags & 2 ? b->sel & ~1 : b->sel;
    b->owner = owner ? owner : cur && cur->mod ? (cur->mod->dll ? cur->mod->h : cur->tdb) : 0;
    for (int i = 0; i < b->n; i++) blks[(b->sel >> 3) + i] = b;
    descs(b);
    return b->h;
}

u16 gfree(u16 h) {
    GBlk *b = gb(h);
    if (!b) return h;
    for (int i = 0; i < b->n; i++) {
        blks.erase((b->sel >> 3) + i);
        dropSel(b->sel + i * 8);
    }
    lput(b->base);
    delete b;
    return 0;
}

u16 grealloc(u16 h, u32 size, u16 flags) {
    GBlk *b = gb(h);
    if (!b) return 0;
    if (flags & 0x80) {
        b->flags = (b->flags & 0xff) | (flags & ~0x80);
        return b->h;
    }
    if (size > 64 << 20) return 0;
    if (!size && (flags & 2) && !b->lock) {
        b->size = 0;
        for (int i = 1; i < b->n; i++) {
            blks.erase((b->sel >> 3) + i);
            dropSel(b->sel + i * 8);
        }
        b->n = 1;
        descs(b);
        return b->h;
    }
    size = (std::max(size, 1u) + 31) & ~31u;
    u32 old = b->size;
    if (size > b->cap) {
        u32 cap = (size + 31) & ~31u;
        auto it = lmap.find(b->base), nx = std::next(it);
        u32 lim = nx == lmap.end() ? MemSize - 65536 : nx->first;
        if (b->base + cap <= lim) {
            lused += cap - it->second;
            it->second = cap;
        } else {
            u32 a = lget(cap);
            if (!a) return 0;
            memcpy(&c.mem[a], &c.mem[b->base], old);
            lput(b->base);
            b->base = a;
        }
        b->cap = cap;
    }
    if (size > old) memset(c.lin(b->base + old, size - old), 0, size - old);
    int n = tiles(size);
    if (n > b->n) {
        bool fits = true;
        for (int i = b->n; i < n; i++)
            if ((b->sel >> 3) + i >= 8190 || !freeSel((b->sel >> 3) + i)) fits = false;
        if (!fits) {
            u16 s = newSel(n);
            if (!s) return 0;
            for (int i = 0; i < b->n; i++) {
                blks.erase((b->sel >> 3) + i);
                dropSel(b->sel + i * 8);
            }
            b->sel = s;
            b->h = b->flags & 2 ? s & ~1 : s;
        }
    } else
        for (int i = n; i < b->n; i++) {
            blks.erase((b->sel >> 3) + i);
            dropSel(b->sel + i * 8);
        }
    b->n = n;
    b->size = size;
    for (int i = 0; i < n; i++) blks[(b->sel >> 3) + i] = b;
    descs(b);
    return b->h;
}

u32 gsize(u16 h) {
    GBlk *b = gb(h);
    return b ? b->size : 0;
}

FP glock(u16 h) {
    GBlk *b = gb(h);
    return b && b->size ? mk(b->sel, 0) : 0;
}

u16 ghandle(u16 sel) {
    GBlk *b = gb(sel);
    return b ? b->h : 0;
}

void gsetowner(u16 h, u16 o) {
    if (GBlk *b = gb(h)) b->owner = o;
}

// ---- local heap: a map on our side, the data in the program's segment. A movable handle is the address of a word with the address of the data
struct LB {
    u32 size;
    u16 h;
    u8 lock;
    u8 disc;
};

struct LHeap {
    u32 start, end;
    std::map<u32, LB> b;
    vector<u16> freeH;
};

static std::map<u16, LHeap> lheaps; // by selector number

bool lheap(u16 ds) {
    return lheaps.count(ds >> 3);
}

static void localInit(u16 ds, u32 start, u32 end) {
    if (!start) {
        start = limitOf(ds) + 1 - end;
        end = limitOf(ds);
    }
    start = (start + 3) & ~3u;
    lheaps[ds >> 3] = {start, (end + 1) & ~3u, {}, {}};
    w16(mk(ds, 6), 0xfffe);
}

static u32 lspace(LHeap &l, u32 n) {
    u32 a = l.start;
    for (auto &e : l.b) {
        if (e.first - a >= n) return a;
        a = e.first + e.second.size;
    }
    return a + n <= l.end ? a : 0;
}

static u32 lraw(u16 ds, LHeap &l, u32 n) {
    n = (std::max(n, 4u) + 3) & ~3u;
    u32 a = lspace(l, n);
    if (!a) {
        u32 top = l.start;
        if (!l.b.empty()) top = std::prev(l.b.end())->first + std::prev(l.b.end())->second.size;
        u32 want = top + n;
        if (want > 0xfff0) return 0;
        want = std::min(0xfff0u, std::max(want, l.end + 1024));
        GBlk *g = gb(ds);
        if (!g || !grealloc(g->h, want + 16, 0)) return 0;
        l.end = want & ~3u;
        a = lspace(l, n);
        if (!a) return 0;
    }
    l.b[a] = {n, 0, 0, 0};
    return a;
}

u16 lalloc(u16 ds, u16 flags, u32 size) {
    auto it = lheaps.find(ds >> 3);
    if (it == lheaps.end()) {
        lg("LocalAlloc in a segment without a heap %04x", ds);
        return 0;
    }
    LHeap &l = it->second;
    if (size > 0xfff0) return 0;
    if (!(flags & 2)) {
        if (!size) return 0;
        u32 a = lraw(ds, l, size);
        if (a) memset(gp(mk(ds, a), std::max(size, 1u)), 0, std::max(size, 1u));
        return a;
    }
    if (l.freeH.empty()) {
        u32 t = lraw(ds, l, 132);
        if (!t) return 0;
        for (int i = 31; i >= 0; i--) l.freeH.push_back(t + 2 + i * 4);
    }
    u32 a = 0;
    if (size) {
        a = lraw(ds, l, size);
        if (!a) return 0;
        memset(gp(mk(ds, a), size), 0, size);
    }
    u16 h = l.freeH.back();
    l.freeH.pop_back();
    w16(mk(ds, h), a);
    w16(mk(ds, h + 2), size ? 0 : 0x40);
    if (a) l.b[a].h = h;
    return h;
}

static bool isH(u16 h) {
    return (h & 3) == 2;
}

u16 lfree(u16 ds, u16 h) {
    auto it = lheaps.find(ds >> 3);
    if (it == lheaps.end() || !h) return h;
    LHeap &l = it->second;
    u32 a = isH(h) ? r16(mk(ds, h)) : h;
    auto b = l.b.find(a);
    if (a && b == l.b.end()) return h;
    if (a) l.b.erase(b);
    if (isH(h)) {
        w32(mk(ds, h), 0);
        l.freeH.push_back(h);
    }
    return 0;
}

u16 llock(u16 ds, u16 h) {
    if (!isH(h)) return h;
    auto it = lheaps.find(ds >> 3);
    if (it == lheaps.end()) return 0;
    u16 a = r16(mk(ds, h));
    auto b = it->second.b.find(a);
    if (!a || b == it->second.b.end()) return 0;
    b->second.lock++;
    return a;
}

void lunlock(u16 ds, u16 h) {
    if (!isH(h)) return;
    auto it = lheaps.find(ds >> 3);
    if (it == lheaps.end()) return;
    auto b = it->second.b.find(r16(mk(ds, h)));
    if (b != it->second.b.end() && b->second.lock) b->second.lock--;
}

u16 lsize(u16 ds, u16 h) {
    auto it = lheaps.find(ds >> 3);
    if (it == lheaps.end()) return 0;
    auto b = it->second.b.find(isH(h) ? r16(mk(ds, h)) : h);
    return b == it->second.b.end() ? 0 : b->second.size;
}

u16 lrealloc(u16 ds, u16 h, u32 size, u16 flags) {
    auto it = lheaps.find(ds >> 3);
    if (it == lheaps.end()) return 0;
    LHeap &l = it->second;
    if (flags & 0x80) return h;
    u32 a = isH(h) ? r16(mk(ds, h)) : h;
    auto b = l.b.find(a);
    if (!size && isH(h)) {
        if (a) l.b.erase(a);
        w16(mk(ds, h), 0);
        w16(mk(ds, h + 2), 0x40);
        return h;
    }
    if (a && b == l.b.end()) return 0;
    u32 n = (std::max(size, 4u) + 3) & ~3u, old = a ? b->second.size : 0;
    if (a) {
        auto nx = std::next(b);
        u32 lim = nx == l.b.end() ? l.end : nx->first;
        if (n <= old || a + n <= lim) {
            b->second.size = n;
            if (n > old) memset(gp(mk(ds, a + old), n - old), 0, n - old);
            return h;
        }
    }
    LB keep = a ? b->second : LB{0, h, 0, 0};
    vector<u8> d(old);
    if (old) {
        memcpy(d.data(), gp(mk(ds, a), old), old);
        if (isH(h)) l.b.erase(a);
    } // the old place can be part of the new one
    u32 q = lraw(ds, l, n);
    if (!q) {
        if (old && isH(h)) l.b[a] = keep;
        return 0;
    }
    if (old && !isH(h)) l.b.erase(a);
    memset(gp(mk(ds, q), n), 0, n);
    if (old) memcpy(gp(mk(ds, q), old), d.data(), old);
    l.b[q].h = keep.h;
    l.b[q].lock = keep.lock;
    if (isH(h)) {
        w16(mk(ds, h), q);
        w16(mk(ds, h + 2), 0);
        return h;
    }
    return q;
}

// ---- our functions
static std::map<string, Api *> &apis() {
    static std::map<string, Api *> m;
    return m;
}

static vector<Api *> thunks(1);

Reg::Reg(const char *m, const char *n, const char *s, Fn f) {
    apis()[string(m) + "." + upper(n)] = new Api{m, n, s, f};
}

static FP thunk(Api *a) {
    if (a->idx < 0) {
        a->idx = thunks.size();
        thunks.push_back(a);
        if (a->idx > 8100) {
            lg("too many thunks");
            abort();
        }
        u8 *q = &c.mem[HostAt + a->idx * 8];
        q[0] = 0x0f;
        q[1] = 0xff;
        q[2] = a->idx;
        q[3] = a->idx >> 8;
        q[4] = 0xcb;
    }
    return mk(hostSel, a->idx * 8);
}

FP thunkOf(const char *mod, const char *name) {
    auto it = apis().find(string(mod) + "." + upper(name));
    return it == apis().end() ? 0 : thunk(it->second);
}

struct LongJump {
    int depth;
    u16 w[9];
    u16 val;
};

static bool returned = false;
void present(bool force = false);

static void jumpTo(const LongJump &j) {
    c.loadSeg(SS, j.w[8]);
    c.w(SP) = j.w[2];
    c.w(BP) = j.w[3];
    c.w(SI) = j.w[4];
    c.w(DI) = j.w[5];
    c.loadSeg(DS, j.w[6]);
    c.w(AX) = j.val;
    c.farJump(j.w[1], j.w[0]);
}

[[noreturn]] static void crash(const string &why);
void appError(const string &title, const string &text); // in user
void dibFlush();
static void mmPoll();
bool noPixels = false;

static bool pixelFree(
    Api *a) { // functions that only change or read settings: WinG pictures need no comparison for them
    static std::map<Api *, bool> m;
    auto it = m.find(a);
    if (it != m.end()) return it->second;
    string n = a->name;
    auto is = [&](const char *p) {
        return !n.compare(0, strlen(p), p);
    };
    bool bits = n.find("Pixel") != string::npos || n.find("Bits") != string::npos;
    return m[a] =
               !strcmp(a->mod, "GDI") && !bits &&
               (is("Select") || is("Set") || is("Get") || is("MoveTo") || is("SaveDC") || is("RestoreDC") ||
                   is("CreateCompatible") || is("CreatePen") || is("CreateSolid") || is("RealizePalette"));
}

bool metaCall(Api *a, Args &g, u32 &r); // metafile.h

static u32 invoke(Api *a, Args &g) {
    struct Np {
        bool o = noPixels;

        ~Np() { noPixels = o; }
    } np;

    noPixels = pixelFree(a);
    if (trace) {
        string t;
        for (int i = 0; i < g.n; i++) {
            char b[80];
            snprintf(b, 80, i ? ", %x" : "%x", g[i]);
            t += b;
            if (a->sig[i] == 'p' && HI(g[i])) {
                try {
                    t += "\"" + gstr(g[i], 40) + "\"";
                } catch (Fault) {}
            }
        }
        lg("%s.%s(%s)", a->mod, a->name, t.c_str());
    }
    u32 r = 0;
    try {
        if (!metaCall(a, g, r)) r = a->fn(g);
    } catch (Fault f) {
        lg("%s.%s: bad pointer %04x:%04x", a->mod, a->name, HI(f.err), LO(f.err));
    }
    dibFlush();
    if (trace > 1) lg("  %s = %08x", a->name, r);
    return r;
}

static Api *apiBy(const char *m, const char *n) {
    auto it = apis().find(string(m) + "." + upper(n));
    return it == apis().end() ? nullptr : it->second;
}

const char *sigOf(const char *m, const char *n) {
    Api *a = apiBy(m, n);
    return a ? a->sig : nullptr;
}

u32 hostCall(const char *m, const char *n, const vector<u32> &v) {
    Api *a = apiBy(m, n);
    Args g;
    for (u32 x : v)
        if (g.n < 20) g.v[g.n++] = x;
    return a && a->fn ? invoke(a, g) : 0;
}

static int steps = 0; // STEP=function: shows what runs after it returns

static void onHost(int n) {
    if (!n) {
        returned = true;
        c.stop = true;
        return;
    }
    Api *a = thunks[n];
    if (!a->fn)
        crash(string("The program needs ") + a->mod + "." + a->name +
              ", which the native core does not have yet.");
    Args g;
    int bytes = 0;
    bool star = false;
    for (const char *s = a->sig; *s; s++)
        if (*s == '*')
            star = true;
        else
            bytes += *s == 'w' ? 2 : 4;
    FP sp = mk(c.s[SS].sel, c.w(SP));
    int o = 4 + bytes;
    if (!star)
        for (const char *s = a->sig; *s; s++) {
            if (*s == 'w')
                g.v[g.n++] = r16(sp + (o -= 2));
            else
                g.v[g.n++] = r32(sp + (o -= 4));
        }
    else {
        o = 4;
        for (const char *s = a->sig; *s != '*'; s++) {
            if (*s == 'w') {
                g.v[g.n++] = r16(sp + o);
                o += 2;
            } else {
                g.v[g.n++] = r32(sp + o);
                o += 4;
            }
        }
        g.rest = sp + o;
        bytes = 0;
    }
    keepRegs = false;
    int depth = cur->depth;
    try {
        u32 r = invoke(a, g);
        if (!keepRegs) {
            c.w(AX) = r;
            c.w(DX) = r >> 16;
            if (a->mod[0] == 'K' && a->mod[3] == 'N') c.w(CX) = HI(r) ? HI(r) : LO(r);
        }
        keepRegs = false;
    } catch (LongJump &j) {
        if (j.depth != depth) throw;
        if (descDirty) fixSegs();
        jumpTo(j);
        return;
    }
    if (descDirty) fixSegs();
    u32 ret = c.peek(4, 0);
    c.farJump(HI(ret), LO(ret));
    c.drop(4 + bytes);
    static const char *st = getenv("STEP");
    if (st && !strcmp(st, a->name)) {
        steps = 80;
        c.stop = true;
    }
}

static u32 hist[256][3];
static int histN;
static bool histOn = getenv("HIST");

static void runLoop() {
    for (;;) {
        while (steps > 0 && !returned) {
            steps--;
            c.stop = false;
            u32 q = c.s[CS].base + c.eip;
            fprintf(stderr, "step %04x:%04x ax %04x bx %04x si %04x di %04x", c.s[CS].sel, c.eip, c.w(AX),
                c.w(BX), c.w(SI), c.w(DI));
            for (int k = 0; k < 6; k++) fprintf(stderr, " %02x", c.mem[q + k]);
            fputc('\n', stderr);
            c.run(1);
        }
        if (histOn)
            for (int i = 0; i < 100000 && !c.stop; i++) {
                u32 *h = hist[histN++ & 255];
                h[0] = c.s[CS].sel;
                h[1] = c.eip;
                h[2] = c.r[SP];
                c.run(1);
            }
        else
            c.run(100000);
        if (c.stop) {
            c.stop = false;
            if (returned) {
                returned = false;
                return;
            }
        } else
            mmPoll();
        present();
    }
}

u32 callProc(FP proc, std::initializer_list<u16> words, u16 ds,
    bool wnd) { // wnd: a window procedure gets DS = ES = SS and the instance in AX
    if (!HI(proc)) return 0;
    if ((HI(proc) | 3) == (hostSel | 3)) {
        Api *a = thunks[LO(proc) / 8];
        Args g;
        auto p = words.begin();
        for (const char *s = a->sig; *s && p != words.end(); s++) {
            if (*s == 'w')
                g.v[g.n++] = *p++;
            else {
                u32 h = *p++;
                g.v[g.n++] = h << 16 | *p++;
            }
        }
        keepRegs = false;
        return a->fn ? invoke(a, g) : 0;
    }
    if (cur->depth > 60) {
        lg("too many nested calls");
        return 0;
    }
    u32 r[8];
    memcpy(r, c.r, 32);
    u32 ip = c.eip, fl = c.fl;
    Seg s[6];
    for (int i = 0; i < 6; i++) s[i] = c.s[i];

    struct Depth {
        Depth() { cur->depth++; }

        ~Depth() { cur->depth--; }
    } d;

    if (descDirty) fixSegs();
    for (u16 w : words) c.push(2, w);
    c.push(2, hostSel);
    c.push(2, 0);
    if (wnd) {
        u16 ss = c.s[SS].sel;
        c.loadSeg(DS, ss);
        c.loadSeg(ES, ss);
    } else if (ds) {
        u32 lo, hi;
        if (c.desc(ds, lo, hi) && (hi & 0x8000)) c.loadSeg(DS, ds | 1);
    }
    c.w(AX) = ds | 1;
    c.fl &= ~DF;
    c.farJump(HI(proc), LO(proc));
    runLoop();
    u32 v = (u32)c.w(DX) << 16 | c.w(AX);
    memcpy(c.r, r, 32);
    c.eip = ip;
    c.fl = fl;
    for (int i = 0; i < 6; i++) c.s[i] = s[i];
    descDirty = true;
    return v;
}

// ---- DOS
constexpr int HNone = 0;
static FP pmv
    [256]; // interrupt handlers; Windows keeps some of them per program, so that nobody restores one of a program that has ended

static FP &vecOf(u8 n) {
    static const u8 own[7] = {0, 2, 4, 6, 7, 0x23, 0x24};
    if (cur)
        for (int i = 0; i < 7; i++)
            if (own[i] == n) return cur->vec[i];
    return pmv[n];
}

static u16 dtaSel;
static u32 dtaOff, dtaLin;
static int drive = 2, lastErr = 0;
static string cwd = "WINDOWS";

string swapDir(string d) {
    std::swap(cwd, d);
    return d;
}

static void cf(bool e) {
    c.fl = (c.fl & ~CF) | e;
}

static u32 at(int g, u32 off) {
    return c.s[g].base + off;
}

static string cstr(u32 a, char end = 0) {
    string s;
    while (a < MemSize && c.mem[a] != end && s.size() < 260) s += c.mem[a++];
    return s;
}

static void p16(u32 a, u16 v) {
    memcpy(c.lin(a, 2), &v, 2);
}

static void p32(u32 a, u32 v) {
    memcpy(c.lin(a, 4), &v, 4);
}

static u32 g32(u32 a) {
    u32 v;
    memcpy(&v, c.lin(a, 4), 4);
    return v;
}

static u32 dosTop = 0x9000;
#include "dos.h"

string dosFull(const string &p) {
    return full(p);
}

bool hostPath(const string &d, string &o) {
    return host(d, o);
}

static bool exists(const string &d) {
    string h;
    struct stat st;
    return host(d, h) && !stat(h.c_str(), &st) && !S_ISDIR(st.st_mode);
}

static int dosOpen(const string &n, int mode, int act) {
    u32 r = c.r[AX], fl = c.fl;
    openFile(n, mode, act);
    int v = c.fl & CF ? -1 : c.w(AX);
    c.r[AX] = r;
    c.fl = fl;
    return v;
}

static File *fh(u32 h) {
    return h < 256 ? hnd[h] : nullptr;
}

static void dosClose(int h) {
    File *f = fh(h);
    if (!f) return;
    if (!--f->refs) {
        if (f->fd >= 0) close(f->fd);
        delete f;
    }
    hnd[h] = nullptr;
}

static void soundCall();

static void intr(int n) {
    if (n == 0x21) {
        dtaLin = baseOf(dtaSel) + dtaOff;
        if (c.b(4) != 0x35 && c.b(4) != 0x25 && c.b(4) != 0x59) lastErr = 0;
        int21();
        return;
    }
    if (n == 0x2f) {
        if (c.w(AX) == 0x3134) {
            soundCall();
        } else if (c.w(AX) == 0x3133)
            leaveCall(c);
        else if (c.w(AX) == 0x1600)
            c.w(AX) = 0x0a03;
        else if (c.w(AX) == 0x1680)
            switchTasks();
        else if (c.w(AX) == 0x1686)
            c.w(AX) = 0;
        else if (trace)
            lg("int2f ax=%04x", c.w(AX));
        return;
    }
    if (n == 0x1a) {
        if (c.b(4) == 0) {
            u32 t = (u32)((u64)msNow() * 182 / 10000);
            c.w(CX) = t >> 16;
            c.w(DX) = t;
            c.b(0) = 0;
        }
        return;
    }
    if (n == 0x11) {
        c.w(AX) = 0x4021;
        return;
    }
    if (n == 0x12) {
        c.w(AX) = 640;
        return;
    }
    if (n == 0x10 || n == 0x16 || n == 0x14 || n == 0x13 || n == 0x15 || n == 0x33) {
        if (trace) lg("int%02x ax=%04x", n, c.w(AX));
        return;
    }
    if (n == 0x25 || n == 0x26) {
        c.push(2, c.fl);
        c.w(AX) = 0x0207;
        cf(true);
        return;
    } // reading the raw disk: "no such drive"; the flags stay on the stack
    if (n == 3 || n == 1 || n == 0x41) {
        return;
    }
    if (n == 0x31) {
        u16 bx = c.w(BX);
        cf(false);
        switch (c.w(AX)) {
        case 0: {
            u16 s = newSel(c.w(CX));
            if (!s) {
                cf(true);
                break;
            }
            c.w(AX) = s;
            break;
        }
        case 1: dropSel(bx); break;
        case 3: c.w(AX) = 8; break;
        case 2: {
            static std::map<u16, u16> m;
            if (!m.count(bx)) {
                u16 s = newSel();
                setDesc(s, bx << 4, 0xffff, 0xf3);
                m[bx] = s;
            }
            c.w(AX) = m[bx];
            break;
        }
        case 6: {
            u32 b = baseOf(bx);
            c.w(DX) = b;
            c.w(CX) = b >> 16;
            break;
        }
        case 7: {
            u8 *e = ent(bx);
            u32 b = (u32)c.w(CX) << 16 | c.w(DX);
            e[2] = b;
            e[3] = b >> 8;
            e[4] = b >> 16;
            e[7] = b >> 24;
            descDirty = true;
            break;
        }
        case 8: {
            u32 b = baseOf(bx);
            u8 big = ent(bx)[6] & 0x50;
            setDesc(bx, b, (u32)c.w(CX) << 16 | c.w(DX), ent(bx)[5]);
            ent(bx)[6] |= big;
            break;
        }
        case 9:
            ent(bx)[5] = c.b(CX);
            ent(bx)[6] = (ent(bx)[6] & 0xaf) | (c.b(5) & 0x50);
            descDirty = true;
            break; // bit 6: 32 bit code

        case 0xa: {
            u16 s = newSel();
            memcpy(ent(s), ent(bx), 8);
            ent(s)[5] = 0xf3;
            c.w(AX) = s;
            break;
        }
        case 0xb: memcpy(c.lin(at(ES, c.w(DI)), 8), ent(bx), 8); break;
        case 0xc: {
            u8 d[8];
            memcpy(d, c.lin(at(ES, c.w(DI)), 8), 8);
            d[5] |= 0x60;
            memcpy(ent(bx), d, 8);
            descDirty = true;
            break;
        }
        case 0x500: {
            u32 q = at(ES, c.w(DI));
            memset(c.lin(q, 48), 0xff, 48);
            p32(q, (MemSize - 65536 - HeapAt - lused) / 2);
            break;
        }
        case 0x501: {
            u32 b = lget(((u32)bx << 16 | c.w(CX)) + 4095 & ~4095u);
            if (!b) {
                cf(true);
                break;
            }
            c.w(BX) = c.w(SI) = b >> 16;
            c.w(CX) = c.w(DI) = b;
            break;
        }
        case 0x502: lput((u32)c.w(SI) << 16 | c.w(DI)); break;
        case 0x600:
        case 0x601:
        case 0x702:
        case 0x703: break;
        case 0x604:
            c.w(BX) = 0;
            c.w(CX) = 4096;
            break;
        case 0x204:
            c.w(CX) = HI(vecOf(c.b(BX)));
            c.w(DX) = LO(vecOf(c.b(BX)));
            break;
        case 0x205: vecOf(c.b(BX)) = mk(c.w(CX), c.w(DX)); break;
        case 0x202:
        case 0x203: break;
        case 0x400:
            c.w(AX) = 0x5a;
            c.w(BX) = 5;
            c.b(CX) = 3;
            c.w(DX) = 0x0870;
            break;
        case 0xe00: c.w(AX) = 0; break;
        case 0xe01: break;
        case 0x900:
        case 0x901:
        case 0x902: c.b(0) = 1; break;
        default:
            lg("dpmi unsupported %04x", c.w(AX));
            c.w(AX) = 0x8001;
            cf(true);
        }
        if (descDirty) fixSegs();
        return;
    }
    if (HI(vecOf(n))) {
        c.push(2, c.fl);
        c.push(2, c.s[CS].sel);
        c.push(2, c.eip);
        c.farJump(HI(vecOf(n)), LO(vecOf(n)));
        return;
    }
    lg("int %02x without a handler", n);
}

static void crash(const string &why) {
    lg("STOP %s", why.c_str());
    fprintf(stderr,
        "ax %04x bx %04x cx %04x dx %04x si %04x di %04x bp %04x sp %04x ds %04x es %04x ss %04x\ncode:",
        c.w(AX), c.w(BX), c.w(CX), c.w(DX), c.w(SI), c.w(DI), c.w(BP), c.w(SP), c.s[DS].sel, c.s[ES].sel,
        c.s[SS].sel);
    for (int i = 0; i < 16; i++) {
        u32 a = c.s[CS].base + c.eip + i;
        if (a < MemSize) fprintf(stderr, " %02x", c.mem[a]);
    }
    for (auto m : modules)
        for (size_t i = 0; i < m->segs.size(); i++)
            if ((m->segs[i] | 7) == (c.s[CS].sel | 7))
                fprintf(stderr, "\nin %s segment %zu", m->name.c_str(), i + 1);
    fprintf(stderr, "\n");
    u32 bp = c.w(BP);
    for (int i = 0; i < 10 && bp; i++) {
        u32 a = c.s[SS].base + (bp & ~1u);
        if (a + 6 > MemSize) break;
        u16 *q = (u16 *)&c.mem[a];
        string w;
        for (auto m : modules)
            for (size_t k = 0; k < m->segs.size(); k++)
                if ((m->segs[k] | 7) == (q[2] | 7)) w = m->name + " " + std::to_string(k + 1);
        fprintf(stderr, "  frame %04x: ret %04x:%04x %s\n", bp, q[2], q[1], w.c_str());
        if (*q <= bp) break;
        bp = *q;
    }
    if (histOn)
        for (int i = std::max(0, histN - 60); i < histN; i++) {
            u32 *h = hist[i & 255];
            u32 q = baseOf(h[0]) + h[1];
            fprintf(stderr, "%04x:%08x sp %08x", h[0], h[1], h[2]);
            for (int k = 0; k < 8 && q + k < MemSize; k++) fprintf(stderr, " %02x", c.mem[q + k]);
            fprintf(stderr, "\n");
        }
    static bool inside = false;
    if (!inside) {
        inside = true;
        try {
            appError(cur->mod ? cur->mod->name : "Windows", why);
        } catch (...) {}
        inside = false;
    }
    throw TaskExit{255};
}

static void onFault(int vec, u32 err) {
    if (vec == 0 && HI(vecOf(0))) {
        intr(0);
        return;
    }
    char b[120];
    snprintf(b, 120, "General protection fault (%d, %04x) at %04x:%04x.", vec, err & 0xffff, c.s[CS].sel,
        c.eip & 0xffff);
    crash(b);
}

// ---- tasks: each has a Mac thread for its native stack, only one of them runs at a time
static std::mutex baton;
static Task *running;
static std::map<Task *, std::array<u32, 2>> dtas;

static std::condition_variable &cvOf(Task *t) {
    if (!t->cv) t->cv = new std::condition_variable;
    return *(std::condition_variable *)t->cv;
}

static void *taskMain(void *p);
static std::set<u16> deadSel;

static void switchTo(Task *t) {
    pthread_jit_write_protect_np(1);
    Task *me = cur;
    if (t == me) return;
    bool gone = me->dead;
    memcpy(me->r, c.r, 32);
    me->eip = c.eip;
    me->fl = c.fl;
    for (int i = 0; i < 6; i++) me->s[i] = c.s[i];
    me->cwd = cwd;
    dtas[me] = {dtaSel, dtaOff};
    std::unique_lock<std::mutex> l(baton);
    cur = running = t;
    cwd = t->cwd;
    if (dtas.count(t)) {
        dtaSel = dtas[t][0];
        dtaOff = dtas[t][1];
    }
    if (!t->started) {
        t->started = true;
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 16 << 20);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        pthread_t th;
        pthread_create(&th, &a, taskMain, t);
    } else
        cvOf(t).notify_all();
    if (gone) return;
    cvOf(me).wait(l, [&] { return running == me; });
    l.unlock();
    memcpy(c.r, me->r, 32);
    c.eip = me->eip;
    c.fl = me->fl;
    for (int i = 0; i < 6; i++) c.s[i] = me->s[i];
    fixSegs();
}

bool switchTasks() { // round robin
    size_t i = std::find(tasks.begin(), tasks.end(), cur) - tasks.begin();
    for (size_t k = 1; k <= tasks.size(); k++) {
        Task *t = tasks[(i + k) % tasks.size()];
        if (t == cur) continue;
        if (t->ready || taskWants(t)) {
            switchTo(t);
            return true;
        }
    }
    return false;
}

vector<Task *> &allTasks() {
    return tasks;
}

u16 taskH(Task *t) {
    return t ? t->tdb : 0;
}

u16 taskInst(Task *t) {
    return t->inst;
}

Task *taskByH(u16 h) {
    for (Task *t : tasks)
        if ((t->tdb | 1) == (h | 1) && t != idleTask) return t;
    return nullptr;
}

static void freeModule(Module *m);
static bool freeRing(Module *m);

static void taskEnd(Task *t) {
    userTaskEnd(t);
    for (auto it = lheaps.begin(); it != lheaps.end();)
        if (it->first == t->inst >> 3)
            it = lheaps.erase(it);
        else
            ++it;
    vector<u16> f;
    for (auto &b : blks)
        if (b.second->owner == t->tdb && !(b.second->flags & 0x2000) && b.second->h != t->tdb &&
            (f.empty() || f.back() != b.second->h))
            f.push_back(b.second->h);
    std::sort(f.begin(), f.end());
    f.erase(std::unique(f.begin(), f.end()), f.end());
    for (u16 h : f) gfree(h);
    t->mod->insts.erase(t->inst);
    if (!freeRing(t->mod)) freeModule(t->mod);
    gfree(t->tdb);
}

static void *taskMain(void *p) {
    Task *t = (Task *)p;
    memcpy(c.r, t->r, 32);
    c.eip = t->eip;
    c.fl = t->fl;
    for (int i = 0; i < 6; i++) c.s[i] = t->s[i];
    fixSegs();
    try {
        runLoop();
    } catch (TaskExit &e) {
        t->exitCode = e.code;
    } catch (LongJump &) {
        lg("Throw to a frame that is gone");
    }
    c.stop = returned = false;
    lg("task ends, code %d", t->exitCode);
    t->depth = 0;
    taskEnd(t);
    t->dead = true;
    tasks.erase(std::find(tasks.begin(), tasks.end(), t));
    Task *n = nullptr;
    for (Task *o : tasks)
        if (o->ready || taskWants(o)) {
            n = o;
            break;
        }
    switchTo(n ? n : idleTask);
    return nullptr;
}

// ---- modules
static string baseName(const string &p) {
    size_t k = p.find_last_of("\\/:");
    return k == string::npos ? p : p.substr(k + 1);
}

static string stem(const string &p) {
    string b = baseName(p);
    return b.substr(0, b.rfind('.'));
}

template <class T> static T &fx(Module *m, u32 o) {
    static u8 zero[16];
    if (o + sizeof(T) > m->file.size()) return *(T *)zero;
    return *(T *)&m->file[o];
}

static string pas(Module *m, u32 o) {
    int n = fx<u8>(m, o);
    return o + 1 + n <= m->file.size() ? string((char *)&m->file[o + 1], n) : "";
}

static bool parse(Module *m) { // headers, names, entries and resources; false: not an NE file
    if (m->file.size() < 64 || fx<u16>(m, 0) != 0x5a4d) return false;
    u32 n = m->ne = fx<u32>(m, 0x3c);
    if (fx<u16>(m, n) != 0x454e) return false;
    for (int k = 0; k < 2; k++) {
        u32 q = k ? fx<u32>(m, n + 0x2c) : n + fx<u16>(m, n + 0x26);
        bool first = true;
        while (fx<u8>(m, q)) {
            string s = pas(m, q);
            int o = fx<u16>(m, q + 1 + s.size());
            if (first) {
                if (!k) m->name = upper(s);
                first = false;
            } else {
                m->names[upper(s)] = o;
                if (!m->ordName.count(o)) m->ordName[o] = upper(s);
            }
            q += s.size() + 3;
        }
    }
    u32 q = n + fx<u16>(m, n + 4);
    int o = 1;
    while (int cnt = fx<u8>(m, q)) {
        int k = fx<u8>(m, q + 1);
        q += 2;
        if (!k) {
            o += cnt;
            continue;
        }
        while (cnt--) {
            if (k == 255) {
                m->entries[o++] = {fx<u8>(m, q + 3) | fx<u8>(m, q) << 16, fx<u16>(m, q + 4)};
                q += 6;
            } else {
                m->entries[o++] = {k | fx<u8>(m, q) << 16, fx<u16>(m, q + 1)};
                q += 3;
            }
        }
    }
    u32 r = n + fx<u16>(m, n + 0x24);
    if (r != n + fx<u16>(m, n + 0x26)) {
        int sh = fx<u16>(m, r);
        q = r + 2;
        while (u16 t = fx<u16>(m, q)) {
            int cnt = fx<u16>(m, q + 2);
            q += 8;
            while (cnt--) {
                Res e;
                e.tnamed = !(t & 0x8000);
                e.tid = t & 0x7fff;
                if (e.tnamed) e.type = upper(pas(m, r + t));
                u16 i = fx<u16>(m, q + 6);
                e.named = !(i & 0x8000);
                e.id = i & 0x7fff;
                if (e.named) e.name = upper(pas(m, r + i));
                e.off = (u32)fx<u16>(m, q) << sh;
                e.len = (u32)fx<u16>(m, q + 2) << sh;
                e.flags = fx<u16>(m, q + 4);
                m->res.push_back(e);
                q += 12;
            }
        }
        for (auto &t : m->res)
            if (!t.tnamed && t.tid == 15 &&
                !t.named) { /* a name table (Windows 2 style): numbers with names */
                u32 a = t.off, end = t.off + t.len;
                while (a < end) {
                    u16 l = fx<u16>(m, a);
                    if (!l) break;
                    u16 ty = fx<u16>(m, a + 2) & 0x7fff, id = fx<u16>(m, a + 4) & 0x7fff;
                    string ts((char *)&fx<u8>(m, a + 6)), ns((char *)&fx<u8>(m, a + 7 + ts.size()));
                    for (auto &e : m->res)
                        if (e.tid == ty && !e.named && e.id == id && (!ns.empty() || !ts.empty())) {
                            if (!ns.empty()) {
                                e.named = true;
                                e.name = upper(ns);
                            }
                            if (!ts.empty()) {
                                e.tnamed = true;
                                e.type = upper(ts);
                            }
                        }
                    a += l;
                }
            }
    }
    return true;
}

static bool readFile(const string &h, vector<u8> &d) {
    FILE *f = fopen(h.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    d.resize(ftell(f));
    fseek(f, 0, SEEK_SET);
    fread(d.data(), 1, d.size(), f);
    fclose(f);
    return true;
}

static const char *natives[][2] = {{"KERNEL", "KRNL386.EXE"}, {"USER", "USER.EXE"}, {"GDI", "GDI.EXE"},
    {"KEYBOARD", "KEYBOARD.DRV"}, {"SOUND", "MMSOUND.DRV"}, {"SYSTEM", "SYSTEM.DRV"},
    {"TOOLHELP", "TOOLHELP.DLL"}, {"TIMER", "TIMER.DRV"}, {"WING", "WING.DLL"}, {"DISPLAY", "VGA.DRV"},
    {"MOUSE", "MOUSE.DRV"}, {"COMM", "COMM.DRV"}};

Module *findModule(const string &n) {
    string u = upper(n);
    size_t k = u.find_last_of("\\:");
    if (k != string::npos) u = u.substr(k + 1);
    bool dot = u.find('.') != string::npos;
    for (auto m : modules)
        if (upper(m->name) == u || (dot && upper(m->path.substr(m->path.rfind('\\') + 1)) == u)) return m;
    if (dot)
        for (auto m : modules)
            if (m->native && upper(stem(u)) == m->name) return m;
    return nullptr;
}

static u16 modSeg(Module *m) {
    u16 h = galloc(2, 512, 0xffff);
    FP p = mk(h | 1, 0);
    w16(p, 0x454e);
    pstr(p + 64, m->path);
    gsetowner(h, h);
    return h;
}

static Module *nativeModule(int i) {
    Module *m = new Module;
    string h;
    m->path = string("C:\\WINDOWS\\SYSTEM\\") + natives[i][1];
    if (host(m->path, h)) readFile(h, m->file);
    parse(m);
    m->name = natives[i][0];
    m->native = m->dll = true;
    m->use = 1;
    m->h = modSeg(m);
    modules.push_back(m);
    return m;
}

static FP missing(const string &mod, const string &name) {
    static std::map<string, Api *> all;
    Api *&a = all[mod + "." + name];
    if (!a) a = new Api{strdup(mod.c_str()), strdup(name.c_str()), "", nullptr};
    return thunk(a);
}

static bool constant(const string &n, u32 &v) {
    static const std::map<string, u32> k = {{"__AHSHIFT", 3}, {"__AHINCR", 8}, {"__WINFLAGS", 0x25},
        {"__0000H", 0}, {"__0040H", 0x40}, {"__ROMBIOS", 0x40}, {"__A000H", 0x40}, {"__B000H", 0x40},
        {"__B800H", 0x40}, {"__C000H", 0x40}, {"__D000H", 0x40}, {"__E000H", 0x40}, {"__F000H", 0x40}};
    auto it = k.find(n);
    if (it == k.end()) return false;
    v = it->second;
    return true;
}

static FP nativeProc(Module *m, const string &n, bool load) {
    u32 v;
    if (m->name == "KERNEL" && constant(n, v)) return v;
    if (FP p = thunkOf(m->name.c_str(), n.c_str())) return p;
    if (load && trace) lg("%s.%s is missing", m->name.c_str(), n.c_str());
    return load ? missing(m->name, n) : 0;
}

static FP procOrd(Module *m, int o, bool load) {
    if (m->native) {
        auto it = m->ordName.find(o);
        return nativeProc(m, it == m->ordName.end() ? "#" + std::to_string(o) : it->second, load);
    }
    auto it = m->entries.find(o);
    if (it == m->entries.end()) return load ? missing(m->name, "#" + std::to_string(o)) : 0;
    int s = it->second.first & 0xff;
    if (s == 0xfe) return it->second.second;
    if (!s || s > (int)m->segs.size()) return 0;
    return mk(m->segs[s - 1], it->second.second);
}

static FP procName(Module *m, const string &n, bool load) {
    if (m->native) return nativeProc(m, upper(n), load);
    auto it = m->names.find(upper(n));
    return it == m->names.end() ? (load ? missing(m->name, upper(n)) : 0) : procOrd(m, it->second, load);
}

static void fillSeg(Module *m, int i, u16 sel) { // contents and relocations of segment i
    u32 n = m->ne, st = n + fx<u16>(m, n + 0x22) + i * 8;
    int sh = fx<u16>(m, n + 0x32);
    u32 off = (u32)fx<u16>(m, st) << sh, len = fx<u16>(m, st + 2);
    u16 fl = fx<u16>(m, st + 4);
    if (!off) return;
    if (!len) len = 65536;
    u32 base = baseOf(sel);
    if (off + len > m->file.size()) return;
    if (fl & 8) { /* packed: count, length, bytes; repeated */
        u32 q = off, e = off + len, to = 0, max = limitOf(sel) + 1;
        while (q + 4 <= e) {
            int cnt = fx<u16>(m, q);
            u32 l = fx<u16>(m, q + 2);
            q += 4;
            if (q + l > e) break;
            while (cnt-- > 0 && to + l <= max) {
                if (l) memcpy(c.lin(base + to, l), &m->file[q], l);
                to += l;
            }
            q += l;
        }
    } else
        memcpy(c.lin(base, len), &m->file[off], len);
    if (!(fl & 0x100)) return;
    u32 q = off + len;
    int cnt = fx<u16>(m, q);
    q += 2;
    u32 imp = n + fx<u16>(m, n + 0x2a);
    for (; cnt--; q += 8) {
        int t = fx<u8>(m, q) & 15, f = fx<u8>(m, q + 1);
        u16 at = fx<u16>(m, q + 2), a = fx<u16>(m, q + 4), b = fx<u16>(m, q + 6);
        FP v = 0;
        bool add = f & 4;
        if ((f & 3) == 3) {
            static const u16 one[7] = {0, 0xfe32, 0x0632, 0x0e32, 0x1632, 0x5c32, 0xa23d},
                             two[7] = {0, 0x4000, 0x8000, 0xc000, 0, 0, 0};
            if (a > 0 && a < 7) {
                u16 *w = (u16 *)&c.mem[base + at];
                *w += one[a];
                if (two[a]) *(u16 *)((u8 *)w + 1) += two[a];
            }
            continue;
        } // floating point code for the emulator
        if ((f & 3) == 0) {
            if ((a & 0xff) == 0xff)
                v = procOrd(m, b, true);
            else
                v = (a & 0xff) && (a & 0xff) <= m->segs.size()
                        ? mk((a & 0xff) - 1 == (u32)i ? (m->autoSeg == i + 1 ? sel : m->segs[i])
                                                      : m->segs[(a & 0xff) - 1],
                              b)
                        : 0;
        } else {
            Module *d = a && a <= m->deps.size() ? m->deps[a - 1] : nullptr;
            if (d) v = (f & 3) == 1 ? procOrd(d, b, true) : procName(d, pas(m, imp + b), true);
        }
        for (int guard = 0; guard < 40000; guard++) {
            u8 *p = &c.mem[base + at];
            u16 next = *(u16 *)p;
            switch (t) {
            case 0: *p = add ? *p + v : v; break;
            case 2: *(u16 *)p = add ? next + HI(v) : HI(v); break;
            case 3:
                if (add) {
                    *(u16 *)p += LO(v);
                    *(u16 *)(p + 2) += HI(v);
                } else
                    *(u32 *)p = v;
                break;
            case 5: *(u16 *)p = add ? next + LO(v) : LO(v); break;
            case 13: *(u32 *)p = LO(v); break;
            case 11:
                *(u32 *)p = LO(v);
                *(u16 *)(p + 4) = HI(v);
                break;
            default: lg("relocation type %d", t);
            }
            if (add || next == 0xffff) break;
            at = next;
        }
    }
}

static u16 newData(Module *m) {
    u32 n = m->ne, st = n + fx<u16>(m, n + 0x22) + (m->autoSeg - 1) * 8;
    u32 min = fx<u16>(m, st + 6);
    if (!min) min = 65536;
    int heap = fx<u16>(m, n + 0x10), stack = m->dll ? 0 : std::max<int>(fx<u16>(m, n + 0x12), 5120);
    if (!m->dll && fx<u16>(m, n + 0x12)) stack += 1024; // our nested calls need a little more
    min = (min + 1) & ~1u;
    u32 size = std::min(min + stack + heap, 0xfff0u);
    if (heap > 0xf000) size = 0xfff0;
    u16 s = galloc(0, size, m->dll ? m->h : 0);
    GBlk *b = gb(s);
    (void)b;
    return s;
}

static string loadDir; // the folder of the program that is being loaded

static string findFile(const string &n) {
    if (n.find('\\') != string::npos || n.find(':') != string::npos) return exists(n) ? full(n) : "";
    vector<string> d = {"", "C:\\WINDOWS\\", "C:\\WINDOWS\\SYSTEM\\"};
    if (cur && cur->mod) {
        string p = cur->mod->path;
        d.push_back(p.substr(0, p.rfind('\\') + 1));
    }
    if (!loadDir.empty()) d.push_back(loadDir);
    d.push_back("C:\\WINDOWS\\MSAPPS\\");
    for (auto &x : d)
        if (exists(x + n)) return full(x + n);
    return "";
}

static Module *load(const string &name, int &err, bool dll) {
    for (int i = 0; i < (int)std::size(natives); i++)
        if (dll && (same(stem(name), natives[i][0]) || same(baseName(name), natives[i][1]))) {
            Module *m = findModule(natives[i][0]);
            if (!m) m = nativeModule(i);
            m->use++;
            return m;
        }
    if (dll)
        if (Module *m = findModule(name)) {
            m->use++;
            return m;
        }
    string p = findFile(name);
    if (p.empty() && baseName(name).find('.') == string::npos) p = findFile(name + (dll ? ".DLL" : ".EXE"));
    if (p.empty() && dll && baseName(name).find('.') == string::npos) {
        p = findFile(name + ".DRV");
        if (p.empty()) p = findFile(name + ".EXE");
    }
    if (p.empty()) {
        err = 2;
        return nullptr;
    }
    for (auto m : modules)
        if (same(m->path, p)) {
            m->use++;
            return m;
        }
    Module *m = new Module;
    string h;
    host(p, h);
    readFile(h, m->file);
    m->path = p;
    if (!parse(m)) {
        delete m;
        err = 11;
        return nullptr;
    }
    u32 n = m->ne;
    u16 fl = fx<u16>(m, n + 0xc);
    if (fx<u8>(m, n + 0x36) != 2 && fx<u8>(m, n + 0x36) != 0) {
        delete m;
        err = 12;
        return nullptr;
    }
    m->dll = fl & 0x8000;
    if (fl & 0x0800) {
        lg("%s loads itself: not supported", p.c_str());
        delete m;
        err = 11;
        return nullptr;
    }
    m->use = 1;
    m->autoSeg = fl & 3 ? fx<u16>(m, n + 0xe) : 0;
    m->h = modSeg(m);
    modules.push_back(m);
    int ns = fx<u16>(m, n + 0x1c);
    u32 st = n + fx<u16>(m, n + 0x22), imp = n + fx<u16>(m, n + 0x2a), mt = n + fx<u16>(m, n + 0x28);
    lg("load %s (%s, %d segments)", p.c_str(), m->name.c_str(), ns);
    for (int i = 0; i < ns; i++) {
        u16 f = fx<u16>(m, st + i * 8 + 4);
        u32 min = fx<u16>(m, st + i * 8 + 6), len = fx<u16>(m, st + i * 8 + 2);
        if (!min) min = 65536;
        if (!len && fx<u16>(m, st + i * 8)) len = 65536;
        if (i + 1 == m->autoSeg) {
            m->segs.push_back(m->dgroup = m->dll ? newData(m) : 0);
            continue;
        }
        u16 s = galloc(0, std::max(min, len), m->h);
        GBlk *b = gb(s);
        if (!b) {
            err = 0;
            return nullptr;
        }
        b->code = !(f & 1);
        descs(b);
        m->segs.push_back(s);
    }
    string keepDir = loadDir;
    loadDir = p.substr(0, p.rfind('\\') + 1);
    for (int i = 0, k = fx<u16>(m, n + 0x1e); i < k; i++) {
        string d = pas(m, imp + fx<u16>(m, mt + i * 2));
        int e = 0;
        Module *x = load(d, e, true);
        if (!x) lg("%s needs %s, which is not there", m->name.c_str(), d.c_str());
        if (!x) {
            err = 2;
        }
        m->deps.push_back(x);
    }
    loadDir = keepDir;
    for (int i = 0; i < ns; i++)
        if (i + 1 != m->autoSeg || m->dll) fillSeg(m, i, m->segs[i]);
    for (auto &e : m->entries) {
        int s = e.second.first & 0xff, f = e.second.first >> 16;
        if (!(f & 1) || !s || s > ns || !gb(m->segs[s - 1])) continue;
        if (!gb(m->segs[s - 1])->code) continue;
        u8 *q = c.lin(baseOf(m->segs[s - 1]) + e.second.second, 8);
        if ((q[0] == 0x1e && q[1] == 0x58 && q[2] == 0x90) ||
            (q[0] == 0x8c && q[1] == 0xd8 && q[2] == 0x90)) {
            if (m->dll && m->dgroup) {
                q[0] = 0xb8;
                q[1] = m->dgroup;
                q[2] = m->dgroup >> 8;
            } else
                q[0] = q[1] = q[2] = 0x90;
        }
    }
    if (m->dll) {
        u16 cs = fx<u16>(m, n + 0x16), ip = fx<u16>(m, n + 0x14);
        int heap = fx<u16>(m, n + 0x10);
        if (m->dgroup) m->insts.insert(m->dgroup);
        if (cs && cs <= ns) { // the library's own start code
            u32 r[8];
            memcpy(r, c.r, 32);
            c.w(DI) = m->dgroup ? m->dgroup : m->h;
            c.w(CX) = heap;
            c.w(SI) = 0;
            c.loadSeg(ES, 0);
            c.w(BP) = 0;
            u32 ok = callProc(mk(m->segs[cs - 1], ip), {}, m->dgroup ? m->dgroup : 0);
            memcpy(c.r, r, 32);
            if (!LO(ok)) lg("%s does not want to start", m->name.c_str());
        } else if (heap && m->dgroup && !lheap(m->dgroup))
            localInit(m->dgroup, 0, heap);
    }
    return m;
}

#include "media.h"

// A program and its libraries may import each other (Word and WWINTL.DLL): their counts never reach 0, so they go together
static bool freeRing(Module *m) {
    if (!m || m->dll || !m->insts.empty()) return false;
    vector<Module *> g{m};
    auto in = [&](Module *x) {
        return std::find(g.begin(), g.end(), x) != g.end();
    };
    auto uses = [&](Module *x) {
        for (auto d : x->deps)
            if (d && in(d)) return true;
        return false;
    };
    for (bool more = true; more;) {
        more = false;
        for (auto x : modules)
            if (x->dll && !x->native && !in(x) && uses(x)) {
                g.push_back(x);
                more = true;
            }
    }
    if (g.size() < 2) return false;
    for (auto x : modules)
        if (!in(x) && uses(x)) return false; // another program needs them
    for (auto x : g) modules.erase(std::find(modules.begin(), modules.end(), x));
    for (auto x : g) {
        lg("unload %s", x->name.c_str());
        userModuleEnd(x);
        if (x->dgroup) lheaps.erase(x->dgroup >> 3);
        for (auto &q : x->res)
            if (q.h) gfree(q.h);
        for (u16 k : x->segs)
            if (k) gfree(k);
        for (auto d : x->deps)
            if (d && !in(d)) freeModule(d);
        gfree(x->h);
    }
    for (auto x : g) delete x;
    return true;
}

Module *loadModule(const string &p, int &err) {
    return load(p, err, true);
}

static void freeModule(Module *m) {
    if (!m || m->native || --m->use > 0) return;
    if (m->dll) {
        m->use = 0;
        return;
    } // libraries stay
    lg("unload %s", m->name.c_str());
    userModuleEnd(m);
    for (auto &r : m->res)
        if (r.h) gfree(r.h);
    for (u16 s : m->segs)
        if (s) gfree(s);
    for (auto d : m->deps) freeModule(d);
    gfree(m->h);
    modules.erase(std::find(modules.begin(), modules.end(), m));
    delete m;
}

Module *modOf(u16 h) {
    if (!h) return cur ? cur->mod : nullptr;
    for (auto m : modules) {
        if ((m->h | 1) == (h | 1)) return m;
        for (u16 i : m->insts)
            if ((i | 1) == (h | 1)) return m;
    }
    if (GBlk *b = gb(h)) {
        for (auto m : modules)
            if (m->h == b->owner) return m;
        if (Task *t = taskByH(b->owner)) return t->mod;
    }
    return nullptr;
}

u16 envSel;

static u16 makeEnv() {
    string e = "PATH=C:\\WINDOWS;C:\\WINDOWS\\SYSTEM";
    e += '\0';
    e += "TEMP=C:\\TEMP";
    e += '\0';
    e += "windir=C:\\WINDOWS";
    e += '\0';
    e += '\0';
    u16 s = galloc(0, e.size() + 16, 0xffff);
    memcpy(gp(mk(s, 0), e.size()), e.data(), e.size());
    return s;
}

static u16 newTask = 0; // of the last winExec

int winExec(const string &cmdline, int show, string *why) {
    string s = cmdline;
    while (!s.empty() && s[0] == ' ') s.erase(0, 1);
    size_t k = s.find(' ');
    string prog = s.substr(0, k), tail = k == string::npos ? "" : s.substr(k + 1);
    int err = 2;
    Task *was = cur;
    Module *m = nullptr;
    for (auto x : modules)
        if (!x->dll && same(baseName(x->path), baseName(prog))) m = x;
    if (m)
        m->use++;
    else
        m = load(prog, err, false);
    if (!m) {
        lg("cannot start %s: error %d", prog.c_str(), err);
        if (why) *why = prog;
        return err;
    }
    if (m->dll) return 5;
    if (!m->autoSeg) return 11;
    extern u16 envSel;
    if (!envSel) envSel = makeEnv();
    u16 env = envSel;
    Task *t = new Task;
    t->mod = m;
    t->cmd = tail;
    t->show = show;
    t->cwd = cwd;
    u16 prev = m->insts.empty() ? 0 : *m->insts.rbegin();
    u32 n = m->ne;
    t->tdb = galloc(0, 512, 0xffff);
    gsetowner(t->tdb, t->tdb);
    t->psp = galloc(0, 512, t->tdb);
    t->inst = newData(m);
    gsetowner(t->inst, t->tdb);
    u16 old = m->dgroup;
    m->dgroup = m->segs[m->autoSeg - 1] = t->inst;
    fillSeg(m, m->autoSeg - 1, t->inst);
    (void)old;
    if (!prev)
        for (u32 i = 0; i < m->segs.size(); i++)
            if ((int)i + 1 != m->autoSeg) fillSeg(m, i, m->segs[i]); // code may refer to the data segment
    if (!prev)
        for (auto &e : m->entries) {
            int g = e.second.first & 0xff, f = e.second.first >> 16;
            if (!(f & 1) || !g || g > (int)m->segs.size() || !gb(m->segs[g - 1])->code) continue;
            u8 *q = c.lin(baseOf(m->segs[g - 1]) + e.second.second, 8);
            if ((q[0] == 0x1e && q[1] == 0x58 && q[2] == 0x90) ||
                (q[0] == 0x8c && q[1] == 0xd8 && q[2] == 0x90))
                q[0] = q[1] = q[2] = 0x90;
        }
    m->insts.insert(t->inst);
    FP p = mk(t->psp, 0);
    w16(p, 0x20cd);
    w16(p + 2, 0x9fff);
    w16(p + 0x2c, env);
    string ct = tail.substr(0, 126);
    w8(p + 0x80, ct.size());
    memcpy(gp(p + 0x81, 127), (ct + "\r").c_str(), ct.size() + 1);
    w16(p + 0x32, 20); // the command line is a Pascal string in the PSP
    FP d = mk(t->tdb, 0);
    w16(d + 0x1c, t->inst);
    w16(d + 0x1e, m->h);
    w16(d + 0x60, t->psp);
    w16(d + 0xfa, 0x4454);
    memcpy(gp(d + 0xf2, 8), (m->name + string(8, '\0')).data(), 8);
    u32 st = n + fx<u16>(m, n + 0x22) + (m->autoSeg - 1) * 8, min = fx<u16>(m, st + 6);
    min = (min + 1) & ~1u;
    int heap = fx<u16>(m, n + 0x10);
    u32 top = limitOf(t->inst) + 1 - heap;
    top &= ~1u;
    if (heap > 0xf000) top = min + 5120;
    if (heap) localInit(t->inst, top, limitOf(t->inst));
    w16(mk(t->inst, 0xa), min);
    w16(mk(t->inst, 0xc), top);
    w16(mk(t->inst, 0xe), top);
    memset(t->r, 0, sizeof t->r);
    auto R = [&](int i) -> u16 & {
        return *(u16 *)&t->r[i];
    };
    R(BX) = top - min;
    R(CX) = heap;
    R(DI) = t->inst;
    R(SI) = prev;
    R(SP) = top - 2;
    t->fl = IF | 2;
    t->eip = fx<u16>(m, n + 0x14);
    auto sg = [&](u16 sel) {
        Seg q;
        u32 lo, hi;
        c.desc(sel, lo, hi);
        Cpu::unpack(lo, hi, q);
        q.sel = sel;
        return q;
    };
    t->s[CS] = sg(m->segs[fx<u16>(m, n + 0x16) - 1]);
    t->s[SS] = t->s[DS] = sg(t->inst);
    t->s[ES] = sg(t->psp);
    t->s[FS].sel = t->s[GS].sel = 0;
    t->s[FS].ok = t->s[GS].ok = false;
    dtas[t] = {t->psp, 0x80};
    userTaskNew(t);
    tasks.push_back(t);
    lg("start %s \"%s\"", m->path.c_str(), tail.c_str());
    u16 inst = t->inst, tdb = t->tdb;
    if (was != idleTask) {
        was->ready = true;
        switchTo(t);
    }
    newTask = tdb;
    return inst;
}

// ---- resources
RName rname(FP p) {
    if (!HI(p)) return {false, LO(p), ""};
    string s = gstr(p);
    if (s[0] == '#') return {false, (u16)atoi(s.c_str() + 1), ""};
    return {true, 0, upper(s)};
}

Res *findRes(Module *m, const RName &t, const RName &n) {
    if (!m) return nullptr;
    for (auto &r : m->res)
        if (r.tnamed == t.named && (t.named ? r.type == t.s : r.tid == t.id) && r.named == n.named &&
            (n.named ? r.name == n.s : r.id == n.id))
            return &r;
    return nullptr;
}

const u8 *resData(Module *m, Res *r) {
    return r && r->off + r->len <= m->file.size() ? &m->file[r->off] : nullptr;
}

static Res *resAt(Module *m, u16 h) {
    return m && h && h / 4 <= m->res.size() ? &m->res[h / 4 - 1] : nullptr;
}

API(KERNEL, FindResource, "wpp") {
    Module *m = modOf(a[0]);
    Res *r = findRes(m, rname(a[2]), rname(a[1]));
    return r ? (r - &m->res[0] + 1) * 4 : 0;
}

API(KERNEL, LoadResource, "ww") {
    Module *m = modOf(a[0]);
    Res *r = resAt(m, a[1]);
    if (!r) return 0;
    if (r->h && gb(r->h) && gb(r->h)->size) {
        r->use++;
        return r->h;
    }
    const u8 *d = resData(m, r);
    if (!d) return 0;
    r->h = galloc(2, r->len, m->h);
    memcpy(gp(glock(r->h), 0), d, r->len);
    r->use = 1;
    return r->h;
}

static u32 lockRes(u16 h) {
    if (GBlk *b = gb(h))
        if (b->size) {
            b->lock++;
            return mk(b->sel, 0);
        }
    return 0;
}

API(KERNEL, LockResource, "w") {
    return lockRes(a[0]);
}

API(KERNEL, FreeResource, "w") {
    for (auto m : modules)
        for (auto &r : m->res)
            if (r.h == a[0] && r.h) {
                if (--r.use <= 0) {
                    gfree(r.h);
                    r.h = 0;
                }
                return 0;
            }
    gfree(a[0]);
    return 0;
}

API(KERNEL, SizeofResource, "ww") {
    Res *r = resAt(modOf(a[0]), a[1]);
    return r ? r->len : 0;
}

API(KERNEL, AccessResource, "ww") {
    Module *m = modOf(a[0]);
    Res *r = resAt(m, a[1]);
    if (!r) return -1;
    int h = dosOpen(m->path, 0, 1);
    if (h >= 0) lseek(hnd[h]->fd, r->off, SEEK_SET);
    return h;
}

API(KERNEL, AllocResource, "wwl") {
    Res *r = resAt(modOf(a[0]), a[1]);
    return r ? galloc(2, a[2] ? a[2] : r->len) : 0;
}

API(KERNEL, DirectResAlloc, "www") {
    return galloc(2, a[1]);
}

API(KERNEL, SetResourceHandler, "wpp") {
    return 0;
}

// ---- memory functions
API(KERNEL, GlobalAlloc, "wl") {
    u32 n = a[1];
    u16 h = galloc(a[0], n);
    return h;
}

API(KERNEL, GlobalReAlloc, "wlw") {
    return grealloc(a[0], a[1], a[2]);
}

API(KERNEL, GlobalFree, "w") {
    if (!a[0]) return 0;
    lheaps.erase(a[0] >> 3);
    return gfree(a[0]);
}

API(KERNEL, GlobalLock, "w") {
    return lockRes(a[0]);
}

API(KERNEL, GlobalUnlock, "w") {
    GBlk *b = gb(a[0]);
    if (b && b->lock) b->lock--;
    return b ? b->lock : 0;
}

API(KERNEL, GlobalSize, "w") {
    return gsize(a[0]);
}

API(KERNEL, GlobalHandle, "w") {
    GBlk *b = gb(a[0]);
    return b ? (u32)b->sel << 16 | b->h : 0;
}

API(KERNEL, GlobalHandleNoRip, "w") {
    GBlk *b = gb(a[0]);
    return b ? (u32)b->sel << 16 | b->h : 0;
}

API(KERNEL, GlobalFlags, "w") {
    GBlk *b = gb(a[0]);
    return b ? (b->flags & 0x2100) | (b->flags & 0x100 ? std::min(b->lock, 255) : 0) | (b->size ? 0 : 0x4000)
             : 0;
}

API(KERNEL, GlobalCompact, "l") {
    return (u32)48 << 20;
}

API(KERNEL, GetFreeSpace, "w") {
    return (u32)48 << 20;
}

API(KERNEL, GlobalLRUOldest, "w") {
    return a[0];
}

API(KERNEL, GlobalLRUNewest, "w") {
    return a[0];
}

API(KERNEL, GlobalNotify, "p") {
    return 0;
}

API(KERNEL, GlobalWire, "w") {
    return lockRes(a[0]);
}

API(KERNEL, GlobalUnwire, "w") {
    GBlk *b = gb(a[0]);
    if (b && b->lock) b->lock--;
    return 1;
}

API(KERNEL, GlobalFix, "w") {
    return a[0];
}

API(KERNEL, GlobalUnfix, "w") {
    return 1;
}

API(KERNEL, GlobalPageLock, "w") {
    return 1;
}

API(KERNEL, GlobalPageUnlock, "w") {
    return 0;
}

API(KERNEL, LockSegment, "w") {
    return a[0] == 0xffff ? c.s[DS].sel : a[0];
}

API(KERNEL, UnlockSegment, "w") {
    return a[0] == 0xffff ? c.s[DS].sel : a[0];
}

API(KERNEL, GlobalDosAlloc, "l") {
    u16 h = galloc(0, a[0]);
    return h ? (u32)0x1000 << 16 | h : 0;
}

API(KERNEL, GlobalDosFree, "w") {
    return gfree(a[0]);
}

API(KERNEL, GlobalMasterHandle, "") {
    return 0;
}

API(KERNEL, SetSwapAreaSize, "w") {
    return 0x02000200;
}

API(KERNEL, SwitchStackTo, "www") {
    return 0;
}

API(KERNEL, SwitchStackBack, "") {
    keepRegs = true;
    return 0;
}

API(KERNEL, GetSelectorBase, "w") {
    return baseOf(a[0]);
}

API(KERNEL, GetSelectorLimit, "w") {
    return limitOf(a[0]);
}

API(KERNEL, SetSelectorBase, "wl") {
    u8 *e = ent(a[0]);
    e[2] = a[1];
    e[3] = a[1] >> 8;
    e[4] = a[1] >> 16;
    e[7] = a[1] >> 24;
    descDirty = true;
    return a[0];
}

API(KERNEL, SetSelectorLimit, "wl") {
    u8 big = ent(a[0])[6] & 0x50;
    setDesc(a[0], baseOf(a[0]), a[1], ent(a[0])[5]);
    ent(a[0])[6] |= big;
    return 0;
}

API(KERNEL, AllocSelector, "w") {
    u16 s = newSel();
    if (a[0])
        memcpy(ent(s), ent(a[0]), 8);
    else
        setDesc(s, 0, 0xffff, 0xf3);
    descDirty = true;
    return s;
}

API(KERNEL, FreeSelector, "w") {
    if (!gb(a[0])) dropSel(a[0]);
    return 0;
}

API(KERNEL, AllocDStoCSAlias, "w") {
    u16 s = newSel();
    memcpy(ent(s), ent(a[0]), 8);
    ent(s)[5] = 0xfb;
    return s;
}

API(KERNEL, AllocCStoDSAlias, "w") {
    u16 s = newSel();
    memcpy(ent(s), ent(a[0]), 8);
    ent(s)[5] = 0xf3;
    return s;
}

API(KERNEL, ChangeSelector, "ww") {
    memcpy(ent(a[1]), ent(a[0]), 8);
    ent(a[1])[5] ^= 8;
    descDirty = true;
    return a[1];
}

API(KERNEL, PrestoChangoSelector, "ww") {
    memcpy(ent(a[1]), ent(a[0]), 8);
    ent(a[1])[5] ^= 8;
    descDirty = true;
    return a[1];
}

#define CurDs c.s[DS].sel

API(KERNEL, LocalInit, "www") {
    u16 ds = a[0] ? a[0] : CurDs;
    localInit(ds, a[1], a[2]);
    return 1;
}

API(KERNEL, LocalAlloc, "ww") {
    return lalloc(CurDs, a[0], a[1]);
}

API(KERNEL, LocalFree, "w") {
    return lfree(CurDs, a[0]);
}

API(KERNEL, LocalReAlloc, "www") {
    return lrealloc(CurDs, a[0], a[1], a[2]);
}

API(KERNEL, LocalLock, "w") {
    return llock(CurDs, a[0]);
}

API(KERNEL, LocalUnlock, "w") {
    lunlock(CurDs, a[0]);
    return 0;
}

API(KERNEL, LocalSize, "w") {
    int n = lsize(CurDs, a[0]);
    return isH(a[0]) && n > 2 ? n - 2 : n;
}

API(KERNEL, LocalHandle, "w") {
    auto it = lheaps.find(CurDs >> 3);
    if (it == lheaps.end()) return 0;
    auto b = it->second.b.find(a[0]);
    return b == it->second.b.end() ? 0 : b->second.h ? b->second.h : a[0];
}

API(KERNEL, LocalFlags, "w") {
    if (!isH(a[0])) return 0;
    u16 p = r16(mk(CurDs, a[0]));
    if (!p) return 0x4000;
    auto it = lheaps.find(CurDs >> 3);
    if (it == lheaps.end()) return 0;
    auto b = it->second.b.find(p);
    return b == it->second.b.end() ? 0 : std::min((int)b->second.lock, 255);
}

API(KERNEL, LocalShrink, "ww") {
    return limitOf(a[0] ? a[0] : CurDs) + 1;
}

API(KERNEL, LocalNotify, "p") {
    return 0;
}

static u32 lfreeMax(u16 ds) {
    auto it = lheaps.find(ds >> 3);
    if (it == lheaps.end()) return 0;
    LHeap &l = it->second;
    u32 top = l.start;
    if (!l.b.empty()) top = std::prev(l.b.end())->first + std::prev(l.b.end())->second.size;
    return top < 0xffe0 ? 0xffe0 - top : 0;
}

API(KERNEL, LocalCompact, "w") {
    return lfreeMax(CurDs);
}

API(KERNEL, LocalCountFree, "") {
    return lfreeMax(CurDs);
}

API(KERNEL, LocalHeapSize, "") {
    auto it = lheaps.find(CurDs >> 3);
    return it == lheaps.end() ? 0 : it->second.end - it->second.start;
}

static bool canWrite(FP p) {
    u32 lo, hi;
    return c.desc(HI(p), lo, hi) && (hi & 0x0a00) == 0x0200;
}

static bool okPtr(FP p, u32 n) {
    try {
        u32 l = limitOf(HI(p));
        return l && (u64)LO(p) + n <= (u64)l + 1;
    } catch (Fault) {
        return false;
    }
}

API(KERNEL, IsBadReadPtr, "pw") {
    return !okPtr(a[0], a[1]);
}

API(KERNEL, IsBadWritePtr, "pw") {
    return !okPtr(a[0], a[1]) || !canWrite(a[0]);
}

API(KERNEL, IsBadHugeReadPtr, "pl") {
    return !okPtr(a[0], a[1]);
}

API(KERNEL, IsBadHugeWritePtr, "pl") {
    return !okPtr(a[0], a[1]) || !canWrite(a[0]);
}

API(KERNEL, IsBadCodePtr, "p") {
    return !okPtr(a[0], 1);
}

API(KERNEL, IsBadStringPtr, "pw") {
    return !okPtr(a[0], 1);
}

API(KERNEL, hmemcpy, "ppl") {
    u32 n = a[2];
    if (n) memmove(gp(a[0], n), gp(a[1], n), n);
    return 0;
}

API(KERNEL, LongPtrAdd, "pl") {
    u32 o = LO(a[0]) + a[1];
    return mk(HI(a[0]) + (o >> 16) * 8, o);
}

// ---- modules and tasks
API(KERNEL, GetModuleHandle, "p") {
    Module *m = HI(a[0]) ? findModule(gstr(a[0])) : modOf(LO(a[0]));
    return m ? m->h : 0;
}

API(KERNEL, GetModuleFileName, "wpw") {
    Module *m = modOf(a[0]);
    if (!m) return 0;
    pstr(a[1], m->path, a[2]);
    return std::min<int>(m->path.size(), std::max<int>(a[2] - 1, 0));
}

API(KERNEL, GetModuleUsage, "w") {
    Module *m = modOf(a[0]);
    return m ? std::max<int>(m->use, 1) : 0;
}

API(KERNEL, GetExePtr, "w") {
    Module *m = modOf(a[0]);
    return m ? m->h : 0;
}

API(KERNEL, IsRomModule, "pw") {
    return 0;
}

API(KERNEL, IsRomFile, "w") {
    return 0;
}

API(KERNEL, GetExpWinVer, "w") {
    Module *m = modOf(a[0]);
    return m && m->ne ? fx<u16>(m, m->ne + 0x3e) : 0x30a;
}

API(KERNEL, GetExeVersion, "") {
    return cur->mod ? fx<u16>(cur->mod, cur->mod->ne + 0x3e) : 0x30a;
}

API(KERNEL, LoadLibrary, "p") {
    int e = 0;
    string n = gstr(a[0]);
    Module *m = load(n, e, true);
    if (!m) {
        lg("LoadLibrary %s: error %d", n.c_str(), e);
        return std::min(e, 31);
    }
    return m->dgroup ? m->dgroup : m->h;
}

API(KERNEL, FreeLibrary, "w") {
    Module *m = modOf(a[0]);
    if (m && m->dll) freeModule(m);
    return 0;
}

API(KERNEL, FreeModule, "w") {
    Module *m = modOf(a[0]);
    if (m && m->dll) freeModule(m);
    return 0;
}

API(KERNEL, GetProcAddress, "wp") {
    Module *m = modOf(a[0]);
    if (!m) return 0;
    FP p;
    if (HI(a[1])) {
        string n = gstr(a[1]);
        p = n[0] == '#' ? procOrd(m, atoi(n.c_str() + 1), false) : procName(m, n, false);
        if (!p) lg("GetProcAddress %s.%s: none", m->name.c_str(), n.c_str());
    } else
        p = procOrd(m, LO(a[1]), false);
    return p;
}

API(KERNEL, WinExec, "pw") {
    return winExec(gstr(a[0]), a[1]);
}

API(KERNEL, LoadModule, "pp") {
    FP p = a[1];
    if (!HI(p)) {
        int e = 0;
        Module *m = load(gstr(a[0]), e, true);
        return m ? (m->dgroup ? m->dgroup : m->h) : e;
    }
    FP cl = r32(p + 2), sh = r32(p + 6);
    int n = r8(cl);
    string t = n ? string((char *)gp(cl + 1, n), n) : "";
    if (upper(gstr(a[0])).find(".TSK") == string::npos) {
        t = t.c_str();
        while (!t.empty() && t[0] == ' ') t.erase(0, 1);
    } /* MMTASK.TSK gets binary data */
    u32 r = winExec(gstr(a[0]) + (t.empty() ? "" : " " + t), HI(sh) ? r16(sh + 2) : 1);
    return r > 32 ? r | (u32)newTask << 16 : r;
}

struct Thk {
    u16 seg;
    vector<u16> free;
    int next = 0;
};

static Thk thk;

API(KERNEL, MakeProcInstance, "pw") {
    FP p = a[0];
    if ((HI(p) | 3) == (hostSel | 3) || !HI(p)) return p;
    Module *m = modOf(a[1]);
    if (m && m->dll) return p;
    u16 ds = a[1] ? a[1] | 1 : CurDs;
    if (!thk.seg) {
        thk.seg = galloc(0, 0xfff0, 0xffff);
        gb(thk.seg)->code = true;
        descs(gb(thk.seg));
    }
    int o;
    if (!thk.free.empty()) {
        o = thk.free.back();
        thk.free.pop_back();
    } else {
        o = thk.next;
        thk.next += 8;
        if (o > 0xffe0) return 0;
    }
    u8 *q = c.lin(baseOf(thk.seg) + o, 8);
    q[0] = 0xb8;
    memcpy(q + 1, &ds, 2);
    q[3] = 0xea;
    memcpy(q + 4, &p, 4);
    return mk(thk.seg, o);
}

API(KERNEL, FreeProcInstance, "p") {
    if (HI(a[0]) == thk.seg && thk.seg) thk.free.push_back(LO(a[0]));
    return 1;
}

API(KERNEL, GetInstanceData, "www") {
    u32 n = a[2];
    memcpy(gp(mk(CurDs, a[1]), n), gp(mk(a[0] | 1, a[1]), n), n);
    return n;
}

API(KERNEL, InitTask, "") {
    Task *t = cur;
    c.w(CX) = t->r[BX];
    c.w(DI) = t->inst;
    c.w(SI) = 0;
    for (u16 i : t->mod->insts)
        if (i != t->inst) c.w(SI) = i;
    c.w(DX) = t->show;
    c.loadSeg(ES, t->psp);
    c.w(BX) = 0x81;
    string s = t->cmd.substr(0, 126);
    memcpy(gp(mk(t->psp, 0x81), 127), s.c_str(), s.size() + 1);
    c.w(AX) = 1;
    c.w(BP) = 0;
    keepRegs = true;
    return 1;
}

API(KERNEL, WaitEvent, "w") {
    return 0;
}

API(KERNEL, PostEvent, "w") {
    return 0;
}

API(KERNEL, SetPriority, "ww") {
    return 0;
}

API(KERNEL, LockCurrentTask, "w") {
    return 0;
}

API(KERNEL, IsTaskLocked, "") {
    return 0;
}

void pumpSent();

static void yieldNow() {
    cur->ready = true;
    pumpSent();
    switchTasks();
}

API(KERNEL, Yield, "") {
    yieldNow();
    return 0;
}

API(KERNEL, OldYield, "") {
    yieldNow();
    return 0;
}

API(KERNEL, DirectedYield, "w") {
    yieldNow();
    return 0;
}

API(KERNEL, GetCurrentTask, "") {
    return (cur->tdb) | (u32)(tasks.size() > 1 ? taskH(tasks[1]) : 0) << 16;
}

API(KERNEL, IsTask, "w") {
    return taskByH(a[0]) != nullptr;
}

API(KERNEL, GetNumTasks, "") {
    return tasks.size() - 1;
}

API(KERNEL, IsWinOldApTask, "w") {
    return 0;
}

API(KERNEL, GetTaskDS, "") {
    return cur->inst;
}

API(KERNEL, GetCurPID, "l") {
    return 0;
}

API(KERNEL, GetCurrentPDB, "") {
    return cur->psp;
}

API(KERNEL, GetTaskQueue, "w") {
    return taskByH(a[0]) ? a[0] : 0;
}

API(KERNEL, SetTaskQueue, "ww") {
    return 0;
}

API(KERNEL, SetTaskSignalProc, "wp") {
    return 0;
}

API(KERNEL, SetSigHandler, "ppppw") {
    return 0;
}

API(KERNEL, RegisterPtrace, "p") {
    return 0;
}

API(KERNEL, GetDOSEnvironment, "") {
    if (!cur->psp) {
        if (!envSel) envSel = makeEnv();
        return mk(envSel, 0);
    }
    return mk(r16(mk(cur->psp, 0x2c)), 0);
}

API(KERNEL, GetVersion, "") {
    return 0x06160a03;
}

API(KERNEL, GetWinFlags, "") {
    return 0x25;
}

API(KERNEL, SetErrorMode, "w") {
    u16 o = cur->errMode;
    cur->errMode = a[0];
    return o;
}

API(KERNEL, GetCodeInfo, "pp") { // the segment table entry of a function's segment
    for (Module *m : modules)
        for (size_t i = 0; !m->native && i < m->segs.size(); i++)
            if (m->segs[i] && (m->segs[i] | 1) == (HI(a[0]) | 1)) {
                u32 st = m->ne + fx<u16>(m, m->ne + 0x22) + i * 8;
                for (int k = 0; k < 4; k++) w16(a[1] + k * 2, fx<u16>(m, st + k * 2));
                w16(a[1] + 8, m->segs[i]);
                w16(a[1] + 10, fx<u16>(m, m->ne + 0x32));
                return 1;
            }
    return 0;
}

API(KERNEL, GetCodeHandle, "p") {
    return HI(a[0]);
}

API(KERNEL, OutputDebugString, "p") {
    lg("debug: %s", gstr(a[0]).c_str());
    return 0;
}

API(KERNEL, DebugBreak, "") {
    return 0;
}

API(KERNEL, LogParamError, "wpl") {
    return 0;
}

API(KERNEL, LogError, "wp") {
    return 0;
}

API(KERNEL, ValidateCodeSegments, "") {
    return 0;
}

API(KERNEL, ValidateFreeSpaces, "") {
    return 0;
}

API(KERNEL, SwapRecording, "w") {
    return 0;
}

API(KERNEL, ProfInsChk, "w") {
    return 0;
}

API(KERNEL, FatalExit, "w") {
    throw TaskExit{(int)a[0]};
}

API(KERNEL, FatalAppExit, "wp") {
    appError(cur->mod->name, gstr(a[1]));
    throw TaskExit{255};
}

API(KERNEL, ExitKernel, "w") {
    return 0;
}

API(KERNEL, Catch, "p") {
    u16 w[9];
    u32 ret = c.peek(4, 0);
    w[0] = LO(ret);
    w[1] = HI(ret);
    w[2] = c.w(SP) + 8;
    w[3] = c.w(BP);
    w[4] = c.w(SI);
    w[5] = c.w(DI);
    w[6] = c.s[DS].sel;
    w[7] = cur->depth;
    w[8] = c.s[SS].sel;
    memcpy(gp(a[0], 18), w, 18);
    return 0;
}

API(KERNEL, Throw, "pw") {
    LongJump j;
    memcpy(j.w, gp(a[0], 18), 18);
    j.val = a[1];
    j.depth = j.w[7];
    throw j;
}

API(KERNEL, SetHandleCount, "w") {
    return a[0];
}

API(KERNEL, A20Proc, "w") {
    return 0;
}

API(KERNEL, GetFreeMemInfo, "") {
    return 0x20002000;
}

API(KERNEL, IsDBCSLeadByte, "w") {
    return 0;
}

API(KERNEL, FileCDR, "p") {
    return 0;
}

API(KERNEL, DOS3Call, "") {
    keepRegs = true;
    u16 ax = c.b(4);
    intr(0x21);
    (void)ax;
    return 0;
}

API(KERNEL, NoHookDOSCall, "") {
    keepRegs = true;
    intr(0x21);
    return 0;
}

API(KERNEL, GetLPErrMode, "") {
    return 0;
}

API(KERNEL, KbdRst, "") {
    return 0;
}

// ---- files
API(KERNEL, _lopen, "pw") {
    return dosOpen(gstr(a[0]), a[1], 1);
}

API(KERNEL, _lcreat, "pw") {
    return dosOpen(gstr(a[0]), 2, 2);
}

API(KERNEL, _lclose, "w") {
    if (!fh(a[0])) return -1;
    dosClose(a[0]);
    return 0;
}

API(KERNEL, _llseek, "wlw") {
    File *f = fh(a[0]);
    if (!f || f->fd < 0) return -1;
    return lseek(f->fd, (s32)a[1], a[2] == 0 ? SEEK_SET : a[2] == 1 ? SEEK_CUR : SEEK_END);
}

static u32 hread(u16 h, FP p, u32 n) {
    File *f = fh(h);
    if (!f) return -1;
    if (f->fd < 0 || !n) return 0;
    return read(f->fd, gp(p, n), n);
}

static u32 hwrite(u16 h, FP p, u32 n) {
    File *f = fh(h);
    if (!f) return -1;
    if (f->fd < 0) return n;
    if (!n) {
        ftruncate(f->fd, lseek(f->fd, 0, SEEK_CUR));
        return 0;
    }
    return write(f->fd, gp(p, n), n);
}

API(KERNEL, _lread, "wpw") {
    return hread(a[0], a[1], a[2]);
}

API(KERNEL, _lwrite, "wpw") {
    return hwrite(a[0], a[1], a[2]);
}

API(KERNEL, _hread, "wpl") {
    return hread(a[0], a[1], a[2]);
}

API(KERNEL, _hwrite, "wpl") {
    return hwrite(a[0], a[1], a[2]);
}

API(KERNEL, OpenFile, "ppw") {
    string n = gstr(a[0]);
    FP o = a[1];
    u16 m = a[2];
    if (m & 0x8000) n = gstr(o + 8, 128);
    string p = m & 0x1000 ? full(n) : findFile(n);
    if (p.empty() && (m & 0x8500) == 0x400) p = findFile(n.substr(n.find_last_of("\\:") + 1));
    if (p.empty() || (m & 0x100)) p = full(n);
    w8(o, 8 + p.size());
    w8(o + 1, 1);
    w16(o + 2, 0);
    pstr(o + 8, p, 128);
    if (m & 0x100) return 0;
    if (m & 0x200) {
        string h;
        if (!host(p, h) || unlink(h.c_str())) {
            w16(o + 2, 2);
            return -1;
        }
        return 1;
    }
    int h = dosOpen(p, m & 0x73, m & 0x1000 ? 2 : 1);
    if (h < 0) {
        w16(o + 2, lastErr ? lastErr : 2);
        return -1;
    }
    struct stat st;
    if (hnd[h]->fd >= 0 && !fstat(hnd[h]->fd, &st)) {
        u16 d, t;
        dosTime(st.st_mtime, d, t);
        if ((m & 0x8400) != 0x8400) {
            w16(o + 4, d);
            w16(o + 6, t);
        } else if (r16(o + 4) != d || r16(o + 6) != t) {
            dosClose(h);
            return -1;
        }
    }
    if (m & 0x4000) dosClose(h);
    return h;
}

API(KERNEL, DeletePathname, "p") {
    string h;
    return host(gstr(a[0]), h) && !unlink(h.c_str()) ? 1 : 0;
}

API(KERNEL, GetTempFileName, "wpwp") {
    char b[80];
    string pre = HI(a[1]) ? upper(gstr(a[1], 3)) : "";
    u16 n = a[2] ? a[2] : (msNow() & 0x7fff) | 1;
    for (;; n++) {
        snprintf(b, 80, "C:\\TEMP\\~%s%04X.TMP", pre.c_str(), n);
        if (a[2] || !exists(b)) break;
    }
    if (!a[2]) {
        int h = dosOpen(b, 2, 2);
        if (h >= 0) dosClose(h);
    }
    pstr(a[3], b, 144);
    return n;
}

API(KERNEL, GetTempDrive, "w") {
    return 'C' | ':' << 8;
}

API(KERNEL, GetDriveType, "w") {
    return a[0] == 2 ? 3 : 0;
}

API(KERNEL, GetWindowsDirectory, "pw") {
    if (a[1] < 11) return 11;
    pstr(a[0], "C:\\WINDOWS", a[1]);
    return 10;
}

API(KERNEL, GetSystemDirectory, "pw") {
    if (a[1] < 18) return 18;
    pstr(a[0], "C:\\WINDOWS\\SYSTEM", a[1]);
    return 17;
}

// ---- .INI files
struct Ini {
    timespec t{};
    off_t size = -1;
    vector<string> l;
};

static Ini &ini(const string &file, string &h) {
    static std::map<string, Ini> all;
    string p =
        file.find('\\') == string::npos && file.find(':') == string::npos ? "C:\\WINDOWS\\" + file : file;
    host(p, h);
    Ini &i = all[upper(p)];
    struct stat st;
    if (h.empty() || stat(h.c_str(), &st)) {
        i.l.clear();
        i.size = -1;
        return i;
    }
    if (st.st_size == i.size && st.st_mtimespec.tv_sec == i.t.tv_sec &&
        st.st_mtimespec.tv_nsec == i.t.tv_nsec)
        return i;
    i.size = st.st_size;
    i.t = st.st_mtimespec;
    vector<u8> d;
    readFile(h, d);
    i.l.clear();
    string s;
    for (u8 x : d) {
        if (x == 26) break;
        if (x == '\n') {
            i.l.push_back(s);
            s.clear();
        } else if (x != '\r')
            s += x;
    }
    if (!s.empty()) i.l.push_back(s);
    return i;
}

static string trim(string s) {
    size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == string::npos ? "" : s.substr(a, b - a + 1);
}

static int iniSec(Ini &i, const string &sec) {
    for (size_t k = 0; k < i.l.size(); k++) {
        string s = trim(i.l[k]);
        if (s.size() > 1 && s[0] == '[') {
            size_t e = s.find(']');
            if (same(s.substr(1, e - 1), sec)) return k;
        }
    }
    return -1;
}

static bool iniFind(const string &f, const string &sec, const string &key, string &v) {
    string h;
    Ini &i = ini(f, h);
    int k = iniSec(i, sec);
    if (k < 0) return false;
    for (size_t n = k + 1; n < i.l.size(); n++) {
        string s = trim(i.l[n]);
        if (s[0] == '[') break;
        size_t e = s.find('=');
        if (e == string::npos || s[0] == ';') continue;
        if (same(trim(s.substr(0, e)), key)) {
            v = trim(s.substr(e + 1));
            return true;
        }
    }
    return false;
}

string iniGet(const string &f, const string &s, const string &k, const string &d) {
    string v;
    return iniFind(f, s, k, v) ? v : d;
}

int iniInt(const string &f, const string &s, const string &k, int d) {
    string v;
    return iniFind(f, s, k, v) ? atoi(v.c_str()) : d;
}

void iniSet(const string &f, const string &sec, const string &key, const string *val) {
    string h;
    Ini &i = ini(f, h);
    if (h.empty()) return;
    int k = iniSec(i, sec);
    vector<string> &l = i.l;
    if (k < 0) {
        if (!val) return;
        if (!l.empty() && !l.back().empty()) l.push_back("");
        l.push_back("[" + sec + "]");
        k = l.size() - 1;
    }
    size_t e = k + 1;
    while (e < l.size() && trim(l[e])[0] != '[') e++;
    if (key.empty())
        l.erase(l.begin() + k, l.begin() + e);
    else {
        size_t n = k + 1;
        for (; n < e; n++) {
            size_t q = l[n].find('=');
            if (q != string::npos && l[n][0] != ';' && same(trim(l[n].substr(0, q)), key)) break;
        }
        if (n < e) {
            if (val)
                l[n] = key + "=" + *val;
            else
                l.erase(l.begin() + n);
        } else if (val) {
            while (e > (size_t)k + 1 && trim(l[e - 1]).empty()) e--;
            l.insert(l.begin() + e, key + "=" + *val);
        }
    }
    FILE *o = fopen(h.c_str(), "wb");
    if (!o) return;
    for (auto &s : l) fprintf(o, "%s\r\n", s.c_str());
    fclose(o);
    i.size = -1;
}

static u32 getStr(const string &f, FP sec, FP key, FP def, FP buf, int n) {
    if (n <= 0) return 0;
    string s = gstr(sec), v;
    if (!HI(key) || (HI(key) && !LO(key) && 0)) {
        string h;
        Ini &i = ini(f, h);
        int k = iniSec(i, s);
        if (k >= 0)
            for (size_t q = k + 1; q < i.l.size(); q++) {
                string t = trim(i.l[q]);
                if (t[0] == '[') break;
                size_t e = t.find('=');
                if (e != string::npos && t[0] != ';') {
                    v += trim(t.substr(0, e));
                    v += '\0';
                }
            }
        if (v.empty()) {
            w8(buf, 0);
            return 0;
        }
        bool cut = (int)v.size() > n - 1;
        if (cut) {
            v = v.substr(0, std::max(n - 3, 0));
            v += '\0';
        }
        u8 *q = gp(buf, v.size() + 1);
        memcpy(q, v.data(), v.size());
        q[v.size()] = 0;
        return cut ? n - 2 : v.size();
    }
    if (!iniFind(f, s, gstr(key), v)) {
        v = gstr(def);
        while (!v.empty() && v.back() == ' ') v.pop_back();
    } else if (v.size() > 1 && (v[0] == '"' || v[0] == '\'') && v.back() == v[0])
        v = v.substr(1, v.size() - 2);
    pstr(buf, v, n);
    return std::min<int>(v.size(), n - 1);
}

API(KERNEL, GetProfileString, "ppppw") {
    return getStr("WIN.INI", a[0], a[1], a[2], a[3], a[4]);
}

API(KERNEL, GetPrivateProfileString, "ppppwp") {
    return getStr(gstr(a[5]), a[0], a[1], a[2], a[3], a[4]);
}

API(KERNEL, GetProfileInt, "ppw") {
    return iniInt("WIN.INI", gstr(a[0]), gstr(a[1]), (s16)a[2]);
}

API(KERNEL, GetPrivateProfileInt, "ppwp") {
    return iniInt(gstr(a[3]), gstr(a[0]), gstr(a[1]), (s16)a[2]);
}

static u32 setStr(const string &f, FP s, FP k, FP v) {
    if (!HI(s)) return 1;
    string t = gstr(v);
    iniSet(f, gstr(s), gstr(k), HI(v) && HI(k) ? &t : nullptr);
    return 1;
}

API(KERNEL, WriteProfileString, "ppp") {
    return setStr("WIN.INI", a[0], a[1], a[2]);
}

API(KERNEL, WritePrivateProfileString, "pppp") {
    return setStr(gstr(a[3]), a[0], a[1], a[2]);
}

// ---- strings and atoms
API(KERNEL, lstrlen, "p") {
    return gstr(a[0]).size();
}

API(KERNEL, lstrcpy, "pp") {
    string s = gstr(a[1]);
    pstr(a[0], s);
    return a[0];
}

API(KERNEL, lstrcat, "pp") {
    string s = gstr(a[1]);
    pstr(a[0] + gstr(a[0]).size(), s);
    return a[0];
}

API(KERNEL, lstrcpyn, "ppw") {
    pstr(a[0], gstr(a[1]), a[2]);
    return a[0];
}

struct Atom {
    string s;
    int n;
};

static std::map<int, std::map<u16, Atom>> atoms;

u16 atomAdd(int t, const string &s) {
    if (s[0] == '#') return atoi(s.c_str() + 1);
    if (s.empty()) return 0;
    auto &m = atoms[t];
    for (auto &e : m)
        if (same(e.second.s, s)) {
            e.second.n++;
            return e.first;
        }
    u16 k = 0xc000;
    while (m.count(k)) k++;
    m[k] = {s.substr(0, 255), 1};
    return k;
}

u16 atomFind(int t, const string &s) {
    if (s[0] == '#') return atoi(s.c_str() + 1);
    for (auto &e : atoms[t])
        if (same(e.second.s, s)) return e.first;
    return 0;
}

string atomName(int t, u16 a) {
    if (a < 0xc000) return a ? "#" + std::to_string(a) : "";
    auto it = atoms[t].find(a);
    return it == atoms[t].end() ? "" : it->second.s;
}

u16 atomDel(int t, u16 a) {
    auto it = atoms[t].find(a);
    if (it != atoms[t].end() && !--it->second.n) atoms[t].erase(it);
    return 0;
}

#define ASTR(p) (HI(p) ? gstr(p) : "#" + std::to_string(LO(p)))

API(KERNEL, InitAtomTable, "w") {
    return 1;
}

API(KERNEL, AddAtom, "p") {
    return atomAdd(CurDs, ASTR(a[0]));
}

API(KERNEL, FindAtom, "p") {
    return atomFind(CurDs, ASTR(a[0]));
}

API(KERNEL, DeleteAtom, "w") {
    return atomDel(CurDs, a[0]);
}

API(KERNEL, GetAtomName, "wpw") {
    string s = atomName(CurDs, a[0]);
    pstr(a[1], s, a[2]);
    return std::min<int>(s.size(), a[2]);
}

API(KERNEL, GetAtomHandle, "w") {
    return a[0];
}

API(USER, GlobalAddAtom, "p") {
    return atomAdd(0, ASTR(a[0]));
}

API(USER, GlobalFindAtom, "p") {
    return atomFind(0, ASTR(a[0]));
}

API(USER, GlobalDeleteAtom, "w") {
    return atomDel(0, a[0]);
}

API(USER, GlobalGetAtomName, "wpw") {
    string s = atomName(0, a[0]);
    pstr(a[1], s, a[2]);
    return std::min<int>(s.size(), a[2]);
}

string msgFormat(const string &f, const std::function<u32(int)> &next) {
    string o;
    for (size_t i = 0; i < f.size(); i++) {
        if (f[i] != '%') {
            o += f[i];
            continue;
        }
        if (++i >= f.size()) break;
        if (f[i] == '%') {
            o += '%';
            continue;
        }
        string sp = "%";
        bool lng = false;
        while (i < f.size() && strchr("-#0", f[i])) sp += f[i++];
        while (i < f.size() && (isdigit(f[i]) || f[i] == '.')) sp += f[i++];
        while (i < f.size() && (f[i] == 'l' || f[i] == 'h' || f[i] == 'N' || f[i] == 'F')) {
            if (f[i] == 'l') lng = true;
            i++;
        }
        if (i >= f.size()) break;
        char b[400];
        switch (f[i]) {
        case 'd':
        case 'i': {
            u32 v = next(lng ? 4 : 2);
            snprintf(b, 400, (sp + "d").c_str(), lng ? (s32)v : (s16)v);
            break;
        }
        case 'u':
        case 'x':
        case 'X': {
            u32 v = next(lng ? 4 : 2);
            snprintf(b, 400, (sp + f[i]).c_str(), v);
            break;
        }
        case 'c': snprintf(b, 400, (sp + "c").c_str(), next(2) & 255); break;
        case 's': {
            string s = gstr(next(4));
            snprintf(b, 400, (sp + "s").c_str(), s.c_str());
            if (sp == "%") {
                o += s;
                continue;
            }
            break;
        }
        default: b[0] = f[i]; b[1] = 0;
        }
        o += b;
    }
    return o;
}

API(USER, _wsprintf, "pp*") {
    FP p = a.rest;
    pstr(a[0], msgFormat(gstr(a[1]), [&](int n) {
        u32 v = n == 2 ? r16(p) : r32(p);
        p += n;
        return v;
    }));
    return gstr(a[0]).size();
}

API(USER, wvsprintf, "ppp") {
    FP p = a[2];
    pstr(a[0], msgFormat(gstr(a[1]), [&](int n) {
        u32 v = n == 2 ? r16(p) : r32(p);
        p += n;
        return v;
    }));
    return gstr(a[0]).size();
}

static u8 up(u8 x) {
    return (x >= 'a' && x <= 'z') || (x >= 0xe0 && x != 0xf7 && x != 0xff) ? x - 32
           : x == 0x9a || x == 0x9c                                        ? x - 16
           : x == 0xff                                                     ? 0x9f
                                                                           : x;
}

static u8 low(u8 x) {
    return (x >= 'A' && x <= 'Z') || (x >= 0xc0 && x <= 0xde && x != 0xd7) ? x + 32
           : x == 0x8a || x == 0x8c                                        ? x + 16
           : x == 0x9f                                                     ? 0xff
                                                                           : x;
}

// the order of Windows: signs, accented letters, digits, letters; capitals first where all else is equal
int cmpText(const string &x, const string &y, bool ci) {
    auto key = [](u8 k) {
        u8 l = low(k);
        return (isalpha(l) && l < 128       ? 3
                   : isdigit(l)             ? 2
                   : k >= 0xc0 && k != 0xd7 ? 1
                                            : 0)
                   << 8 |
               (k < 0xc0 && k > 127 ? k : l);
    };
    size_t i = 0;
    int tie = 0;
    for (; i < x.size() && i < y.size(); i++) {
        int p = key(x[i]), q = key(y[i]);
        if (p != q) return p < q ? -1 : 1;
        if (!tie && x[i] != y[i]) tie = (u8)x[i] < (u8)y[i] ? -1 : 1;
    }
    if (x.size() != y.size()) return x.size() < y.size() ? -1 : 1;
    return ci ? 0 : tie;
}

bool startsWith(const string &x, const string &p) {
    if (x.size() < p.size()) return false;
    for (size_t i = 0; i < p.size(); i++)
        if (low(x[i]) != low(p[i])) return false;
    return true;
}

API(USER, lstrcmp, "pp") {
    return cmpText(gstr(a[0]), gstr(a[1]), false);
}

API(USER, lstrcmpi, "pp") {
    return cmpText(gstr(a[0]), gstr(a[1]), true);
}

API(USER, AnsiUpper, "p") {
    if (!HI(a[0])) return up(a[0]);
    string s = gstr(a[0]);
    for (char &x : s) x = up(x);
    pstr(a[0], s);
    return a[0];
}

API(USER, AnsiLower, "p") {
    if (!HI(a[0])) return low(a[0]);
    string s = gstr(a[0]);
    for (char &x : s) x = low(x);
    pstr(a[0], s);
    return a[0];
}

API(USER, AnsiUpperBuff, "pw") {
    u32 n = a[1] ? a[1] : std::min(65536u, limitOf(HI(a[0])) + 1 - LO(a[0]));
    u8 *q = gp(a[0], n);
    for (u32 i = 0; i < n; i++) q[i] = up(q[i]);
    return a[1];
}

API(USER, AnsiLowerBuff, "pw") {
    u32 n = a[1] ? a[1] : std::min(65536u, limitOf(HI(a[0])) + 1 - LO(a[0]));
    u8 *q = gp(a[0], n);
    for (u32 i = 0; i < n; i++) q[i] = low(q[i]);
    return a[1];
}

API(USER, AnsiNext, "p") {
    return r8(a[0]) ? a[0] + 1 : a[0];
}

API(USER, AnsiPrev, "pp") {
    return a[1] > a[0] ? a[1] - 1 : a[0];
}

API(USER, IsCharAlpha, "w") {
    u8 x = a[0];
    return up(x) != low(x) || x == 0xdf || x == 0xff;
}

API(USER, IsCharAlphaNumeric, "w") {
    u8 x = a[0];
    return up(x) != low(x) || isdigit(x) || x == 0xdf;
}

API(USER, IsCharUpper, "w") {
    return low(a[0]) != (u8)a[0];
}

API(USER, IsCharLower, "w") {
    return up(a[0]) != (u8)a[0] || (u8)a[0] == 0xdf;
}

API(USER, LoadString, "wwpw") {
    Module *m = modOf(a[0]);
    u16 id = a[1];
    const u8 *d = resData(m, findRes(m, rid(6), rid(id / 16 + 1)));
    if (!d) {
        if (a[3]) w8(a[2], 0);
        return 0;
    }
    for (int i = 0; i < id % 16; i++) d += *d + 1;
    string s((char *)d + 1, *d);
    pstr(a[2], s, a[3]);
    return std::min<int>(s.size(), std::max<int>(a[3] - 1, 0));
}

// ---- start
int coreMain(const string &root, const string &program) {
    rootDir = root;
    bringBack(root + "/WINDOWS", scrW, scrH);
    iconDepth(root + "/WINDOWS", 24);
    trace = getenv("TRACE") ? atoi(getenv("TRACE")) : 0;
    c.pm = true;
    c.ldt = LdtAt;
    c.ldtLimit = 0xffff;
    c.onHost = onHost;
    c.onInt = intr;
    c.onFault = onFault;
    c.onIrq = [] {
    };
    c.in = [](u16, int) -> u32 {
        return ~0u;
    };
    c.out = [](u16, u32, int) {
    };
    c.vrd = [](u32) -> u8 {
        return 0;
    };
    c.vwr = [](u32, u8) {
    };
    hostSel = newSel();
    setDesc(hostSel, HostAt, 0xffff, 0xfb);
    c.mem[HostAt] = 0x0f;
    c.mem[HostAt + 1] = 0xff;
    for (int i = 0; i < 5; i++) {
        hnd[i] = new File;
        hnd[i]->con = true;
    }
    idleTask = new Task;
    idleTask->ready = false;
    idleTask->started = true;
    idleTask->cwd = cwd;
    tasks.push_back(idleTask);
    cur = running = idleTask;
    u16 st = galloc(0, 16384, 0xffff);
    c.loadSeg(SS, st);
    c.loadSeg(DS, st);
    c.w(SP) = 16000;
    c.loadSeg(CS, st);
    c.s[CS] = c.codeSeg(hostSel);
    idleTask->inst = st;
    userTaskNew(idleTask);
    for (int i = 0; i < (int)std::size(natives); i++) nativeModule(i);
    {
        const char *j = getenv("JIT");
        if (getenv("CHECK") || !j || atoi(j)) c.jitOn(getenv("CHECK"));
    }
    gdiInit();
    userInit();
    soundStart();
    string why;
    if (!program.empty() && winExec(program, 1, &why) < 32) {
        if (headless) return 1;
        appError("Windows", "Cannot find or start " + program);
    }
    extern void idleLoop();
    idleLoop();
    if (!headless) sysSound("SystemExit", true);
    audioEnd();
    return 0;
}

bool dosChdir(const string &p) {
    string h;
    struct stat st;
    if (!host(p, h) || stat(h.c_str(), &st) || !S_ISDIR(st.st_mode)) return false;
    cwd = full(p).substr(3);
    return true;
}

API(KERNEL, LocalHandleDelta, "w") {
    static u16 d = 32;
    if (a[0]) d = a[0];
    return d;
} // how many handles a local heap adds at a time: ours has no such limit

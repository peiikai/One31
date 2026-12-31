// host.cpp: everything below Windows in Original Windows Core.
//
// Microsoft's KRNL386, USER and GDI run in the processor emulator (cpu.cpp, jit.cpp) and expect
// a PC with DOS under them. This file is that PC, as far as Windows notices: the loader, DOS
// (INT 21h), the DPMI host (INT 31h), the BIOS, timer, keyboard, mouse and a few I/O ports. No
// code of a real DOS or BIOS runs. display.h and sound.h are parts of this file: they are
// included in the middle and use its functions. One31 Core does not use it at all.
//
// How the guest gets here: every interrupt vector first leads to an entry point of four
// bytes, 0F FF and a number. The processor passes that number to hostCall(). Windows
// and programs may put handlers of their own in front; when they call the old one, they
// arrive here. An INT n itself goes through vector(), never straight to us.
//
// Memory of the guest (linear addresses):
//   00000   real mode vectors, then the BIOS data area at 400h
//   00600   DOS: the InDOS flag; 00720 the list of lists; 00800 the environment; 02000 the file table
//   04000   the PSP of Windows
//   90000   the top of KRNL386.EXE, which is loaded right below; from here on memory for dosAlloc()
//   F0000   our entry points
//   108000  stack for exception handlers, 10C000 stack for interrupts, 16 KB each
//   110000  the LDT, 64 KB
//   200000  blocks of the DPMI host, up to the end of memory
//
// Threads: hostMain() runs the guest on one thread. In the app the Mac's main thread calls the other
// host...() functions of host.h; input goes through `input` under inLock.
//
// Rules: write guest memory through c.lin(), p16() or p32(), because these drop translated code made from it.
// c.mem[] directly is only right where no code can be. In a test (live = false) all time comes from the
// count of instructions, so do not use the Mac's clock for anything that decides what Windows does next.
//
// Registers: c.w(AX) is AX, c.r[AX] is EAX, c.b(i) is a byte register in the order of the 386's encoding:
//   0 AL  1 CL  2 DL  3 BL  4 AH  5 CH  6 DH  7 BH, so c.b(DX) is DL.

#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include "vga.h"
#include "leave.h"
#include "places.h"
#include "host.h"
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <sstream>
#include <algorithm>
#include <array>
#include <atomic>
#include <ctime>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
using std::string;

// The memory of the guest and the fixed places in it. HostSeg is the real mode segment of our entry points,
// KernelLdt the limit of the part of the LDT that KRNL386 may edit itself.
constexpr u32 MemSize = 160 << 20, LdtAt = 0x110000, HeapAt = 0x200000, HostSeg = 0xf000, KernelLdt = 0x7fff;

// Entry points above the 256 interrupts: the DPMI mode switch, the "MS-DOS"
// vendor entry, the return from an exception handler, real mode services we do
// not have, and the return from a hardware interrupt or an event procedure.
constexpr u32 HDpmi = 0x100, HVendor = 0x101, HExcRet = 0x102, HRm = 0x103, HMouse = 0x104;

// c is the processor with its memory, root the Mac folder that is drive C:, trace the value of TRACE.
static Cpu c(MemSize);
static Vga vga;
static string root;
static int trace = 0;

// A far pointer in protected mode.
struct Vec {
    u16 sel = 0;
    u32 off = 0;
};

// pmv: protected mode interrupt vectors. exc: exception handlers, set with DPMI 0203h.
// hostCs: code selector for our entry points. excSs, excSp: the stack for exception handlers.
static Vec pmv[256], exc[32];
static u16 hostCs, hostDs, excSs, pspSel, kernCs;
static u32 excSp = 0x3ff0;

// The current PSP and the disk transfer area (DTA), both also as linear addresses.
static u32 pspLin;
static u16 dtaSel;
static u32 dtaOff, dtaLin;

// Current drive (2 = C:) and directory, without drive and first backslash. lastErr is for INT 21h AH=59h.
static int drive = 2;
static string cwd;
static int lastErr = 0;
static std::map<u32, u32> heap; // DPMI blocks: linear -> size

// dosSel: selector of a DPMI 0100h block -> its segment.
// segSel: real mode segment -> the selector made for it.
static std::map<u16, u32> dosSel;
static u32 dosTop = 0x9000; // paragraphs handed out by 0100h/48h
static std::map<u16, u16> segSel;

// Something the guest will be interrupted for:
//   vec 8    timer tick
//   vec 9    key, a = byte of the scan code
//   vec -1   mouse, a = flags as in hostMouse(), at pixel x, y
//   vec -2   sound notifications are waiting (sound.h)
// `input` is what the Mac has sent, filled from any thread; `irqs` is what the guest gets next.
struct Irq {
    int vec, a, x, y;
};

static std::deque<Irq> irqs, input;
static std::mutex inLock;
static std::condition_variable inCv;
static bool live = false,
            inService = false; // the interrupt controller waits for the end of the last interrupt
static std::atomic<bool> quit{false};

// restart: Windows ended with code 42h and wants to start again. stopWhy: the reason of a stop, for
// hostError(). nextTick: when the next timer tick is due, in microseconds of now(). skipped: time a test did
// not wait for. idles: how often Windows said it has nothing to do. key: the scan code at port 60h.
static bool restart = false;
static string stopWhy;
static u64 nextTick = 0, skipped = 0, idles = 0;
static u8 key = 0;

// The timer chip (ports 40h to 43h): the divisor and the state of its two-byte reads and writes.
static u32 pit = 65536;
static u8 pitLo = 0;
static bool pitHi = false, pitRead = false;
static u32 pitLatch = 0;
static u8 cmos = 0;

// mSel:mOff is the procedure Windows gave the mouse driver for its events, mSel = 0 without one.
static u16 mSel = 0, mOff = 0;

// The clock of the guest's hardware in microseconds: real time in the window. In a test it is counted
// instructions, 50 in a microsecond, plus the time skipped while Windows was idle.
static u64 now() {
    if (!live) return c.count / 50 + skipped;
    static auto t0 = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0)
        .count();
}

// Length of one timer tick in microseconds. The timer chip counts at 1193182 Hz.
static u64 tickUs() {
    return (u64)pit * 1000000 / 1193182;
}

// Writes a line to the log, with the instruction count and CS:IP of the guest.
static void lg(const char *f, ...) {
    va_list a;
    va_start(a, f);
    fprintf(stderr, "[%llu %04x:%04x] ", c.count, c.s[CS].sel, c.eip);
    vfprintf(stderr, f, a);
    fputc('\n', stderr);
    va_end(a);
}

// Stops the guest and logs registers, code, stack and the calling functions. `why` becomes the reason for the
// user, unless it starts with "(".
static void dump(const char *why) {
    lg("STOP %s", why);
    if (stopWhy.empty() && why[0] != '(') stopWhy = why;
    fprintf(stderr, "ax %x bx %x cx %x dx %x si %x di %x bp %x sp %x fl %x\n", c.r[AX], c.r[BX], c.r[CX],
        c.r[DX], c.r[SI], c.r[DI], c.r[BP], c.r[SP], c.fl);
    const char *n[] = {"es", "cs", "ss", "ds", "fs", "gs"};
    for (int i = 0; i < 6; i++)
        fprintf(stderr, "%s %04x base %x lim %x acc %x ok %d\n", n[i], c.s[i].sel, c.s[i].base, c.s[i].limit,
            c.s[i].acc, c.s[i].ok);
    fprintf(stderr, "code:");
    for (int i = -8; i < 24; i++) {
        u32 a = c.s[CS].base + c.eip + i;
        if (a < MemSize) fprintf(stderr, "%s%02x", i ? " " : " | ", c.mem[a]);
    }
    fprintf(stderr, "\nstack:");
    for (int i = 0; i < 32; i++) {
        u32 a = c.s[SS].base + c.w(SP) + i * 2;
        if (a < MemSize - 1) fprintf(stderr, " %04x", *(u16 *)&c.mem[a]);
    }
    fprintf(stderr, "\n");
    // Follow the chain of BP. Windows functions mark a far frame by making the saved BP odd, hence the & ~1.
    u32 bp = c.w(BP);
    for (int i = 0; i < 12 && bp; i++) {
        u32 a = c.s[SS].base + (bp & ~1u);
        if (a + 6 > MemSize) break;
        u16 *q = (u16 *)&c.mem[a];
        fprintf(stderr, "  frame %04x: ret %04x:%04x\n", bp, q[2], q[1]);
        if ((q[0] & ~1) <= (int)bp) break;
        bp = q[0];
    }
    // PEEK=hex address: also show 64 bytes from there.
    if (const char *q = getenv("PEEK")) {
        u32 a = strtoul(q, 0, 16);
        for (int i = 0; i < 64; i++) fprintf(stderr, "%02x%s", c.mem[a + i], i % 16 == 15 ? "\n" : " ");
    }
    if (getenv("DUMPMEM")) {
        FILE *f = fopen(getenv("DUMPMEM"), "wb");
        fwrite(c.mem.data(), 1, MemSize, f);
        fclose(f);
    }
    c.stop = true;
}

// ---- Descriptors

// The 8 bytes of a descriptor. The low three bits of a selector are flags, the rest is the offset in the LDT.
static u8 *ent(u16 sel) {
    return &c.mem[LdtAt + (sel & ~7u)];
}

// Writes a descriptor. acc is its access byte: F2h data, FAh code, both present and for ring 3. big: 32 bit.
// A limit over 1 MB is stored in pages of 4 KB, which bit 80h in byte 6 says.
static void setDesc(u16 sel, u32 base, u32 limit, u8 acc, bool big = false) {
    u8 f = big ? 0x40 : 0;
    if (limit > 0xfffff) {
        f |= 0x80;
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
}

static u32 baseOf(u16 sel) {
    u8 *e = ent(sel);
    return e[2] | e[3] << 8 | e[4] << 16 | (u32)e[7] << 24;
}

// Finds n free selectors in a row and makes them empty data segments. Returns the first, 0 if there are none.
// The first 16 entries stay unused. "| 7" means: in the LDT, for ring 3.
static u16 newSel(int n = 1) {
    for (u32 i = 16; i + n <= 8192; i++) {
        int k = 0;
        while (k < n && *(u64 *)&c.mem[LdtAt + (i + k) * 8] == 0) k++;
        if (k == n) {
            for (k = 0; k < n; k++) setDesc((i + k) * 8 | 7, 0, 0, 0xf2);
            return i * 8 | 7;
        }
        i += k;
    }
    return 0;
}

// The selector for a real mode segment. The same segment always gives the same one, as DPMI 0002h demands.
static u16 segToSel(u16 seg) {
    auto it = segSel.find(seg);
    if (it != segSel.end()) return it->second;
    u16 s = newSel();
    setDesc(s, seg << 4, 0xffff, 0xf2);
    return segSel[seg] = s;
}

// The carry flag: how DOS and DPMI report an error.
static void cf(bool e) {
    c.fl = (c.fl & ~CF) | e;
}

// Short helpers for guest memory: at() = linear address of offset off in segment register g, cstr() = text up
// to `end`, p16/p32 write and g16/g32 read a number at a linear address.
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

static u16 g16(u32 a) {
    u16 v;
    memcpy(&v, c.lin(a, 2), 2);
    return v;
}

static u32 g32(u32 a) {
    u32 v;
    memcpy(&v, c.lin(a, 4), 4);
    return v;
}

// ---- Files

static string upper(string s) {
    for (char &x : s) x = toupper(x);
    return s;
}

// A DOS path in full: "..\readme.txt" becomes "C:\DIR\README.TXT", without "." and "..".
static string full(string p) {
    int d = drive;
    p = upper(p);
    std::replace(p.begin(), p.end(), '/', '\\');
    if (p.size() > 1 && p[1] == ':') {
        d = p[0] - 'A';
        p = p.substr(2);
    }
    if (p.empty() || p[0] != '\\') p = "\\" + cwd + "\\" + p;
    std::vector<string> v;
    string t;
    for (char x : p + "\\") {
        if (x != '\\') {
            t += x;
            continue;
        }
        if (t == "..") {
            if (!v.empty()) v.pop_back();
        } else if (!t.empty() && t != ".")
            v.push_back(t);
        t.clear();
    }
    string o = string(1, 'A' + d) + ":\\";
    for (size_t i = 0; i < v.size(); i++) o += (i ? "\\" : "") + v[i];
    return o;
}

static void midiFile(const string &name);

// Finds the Mac file for a DOS path. DOS does not care about capitals and the Mac's file system may, so each
// folder is searched for its name. Returns true and the Mac path in `out` if the file or folder exists.
// If not, `out` is where it would be, or "" when its folder does not exist either. Only drive C: exists.
static bool host(const string &dos, string &out) {
    string f = full(dos);
    if (f[0] != 'C') {
        out = "";
        return false;
    }
    string h = root, t;
    bool ok = true;
    f = f.substr(3);
    if (f.empty()) {
        out = h;
        return true;
    }
    for (char x : f + "\\") {
        if (x != '\\') {
            t += x;
            continue;
        }
        if (!ok) {
            out = "";
            return false;
        }
        bool hit = false;
        if (DIR *d = opendir(h.c_str())) {
            while (dirent *e = readdir(d))
                if (!strcasecmp(e->d_name, t.c_str())) {
                    h += string("/") + e->d_name;
                    hit = true;
                    break;
                }
            closedir(d);
        }
        // Only the last part of a path may be missing.
        if (!hit) {
            h += "/" + t;
            ok = false;
        }
        t.clear();
    }
    out = h;
    return ok;
}

// An open file, shared by all handles that INT 21h 45h and 46h make from it (refs). con: a device such as CON
// or NUL: it reads as empty.
struct File {
    int fd = -1;
    int refs = 1;
    string name;
    bool con = false;
};

// WinG works out the length of a line (width times 24 bits) with 16 bits. Above 2730
// pixels its buffer is then too small and it writes past the end. `now` does the same
// steps with all 32 bits. It is put in place while Windows loads the code; the file
// stays as it is. Without memory for the buffer WinG draws another way by itself.
//   name   DOS path of the file being read        p, n   the bytes just read
static void wingFix(const string &name, u8 *p, size_t n) {
    static const u8 was[] = {0xf7, 0xee, 5, 0x1f, 0, 0x24, 0xe0, 0x99, 0x83, 0xe2, 7, 3, 0xc2, 0xc1, 0xf8, 3,
        0x99},
                    now[] = {0xf7, 0xee, 5, 0x1f, 0, 0x83, 0xd2, 0, 0x24, 0xe0, 0x0f, 0xac, 0xd0, 3, 0x99,
                        0x90, 0x90};
    static_assert(sizeof was == sizeof now);
    if (name.size() < 8 || strcasecmp(name.c_str() + name.size() - 8, "WING.DLL")) return;
    for (u8 *e = p + n; (p = (u8 *)memmem(p, e - p, was, sizeof was)); p += sizeof was)
        memcpy(p, now, sizeof now);
}

// Open files, as DOS keeps them: one table for the whole machine, and for each program a table in its PSP that
// turns its handles into numbers of the first one. 0 to 4 are the standard devices, 255 stands for nothing.
// Windows changes to its own PSP for its own files, so they do not use up the 20 handles of a program: the C
// library of many programs refuses a file with a higher handle.
static File *files[256];

// The number of handles of the current program, and its table. Both are in the PSP, the table as a segment.
static u32 handleCount() {
    return std::min<u32>(g16(pspLin + 0x32), 255);
}

static u8 *handles() {
    return &c.mem[(g16(pspLin + 0x36) << 4) + g16(pspLin + 0x34)];
}

static File *fileOf(u32 h) {
    if (h >= handleCount()) return nullptr;
    u8 k = handles()[h];
    return k == 255 ? nullptr : files[k];
}

// Handle h of the current program does not use its file any more. The last one closes it.
static void dropH(u32 h) {
    u8 &k = handles()[h];
    if (File *f = k == 255 ? nullptr : files[k])
        if (!--f->refs) {
            if (f->fd >= 0) close(f->fd);
            delete f;
            files[k] = nullptr;
        }
    k = 255;
}

// A handle of the current program for f, the lowest that is free, or -1.
static int newH(File *f) {
    int k = 0;
    while (k < 255 && files[k] != f) k++;
    if (k == 255) // not in the table yet
        for (k = 5; k < 255 && files[k]; k++) {}
    if (k == 255) return -1;
    u8 *t = handles();
    for (u32 i = 0; i < handleCount(); i++)
        if (t[i] == 255) {
            files[k] = f;
            t[i] = k;
            return i;
        }
    return -1;
}

// Ends a DOS call with error e. Used here: 1 function, 2 file, 3 path, 4 too many files, 5 access, 6 handle,
// 8 memory, 18 no more files, 25 seek, 80 file exists.
static void dosErr(int e) {
    lastErr = e;
    c.w(AX) = e;
    cf(true);
}

// DOS date and time in 16 bits each: year since 1980, month, day / hour, minute, seconds divided by 2.
static void dosTime(time_t t, u16 &d, u16 &h) {
    tm m;
    localtime_r(&t, &m);
    d = (std::max(m.tm_year - 80, 0)) << 9 | (m.tm_mon + 1) << 5 | m.tm_mday;
    h = m.tm_hour << 11 | m.tm_min << 5 | m.tm_sec / 2;
}

// Searches in progress. DOS keeps its position in the program's
// DTA; ours holds only a number, the key of `finds`.
struct Found {
    string name;
    struct stat st;
};

static std::map<u32, std::deque<Found>> finds;
static u32 findId = 1;

static bool wild(const char *p, const char *n) { // both as 11 characters
    for (int i = 0; i < 11; i++)
        if (p[i] != '?' && p[i] != n[i]) return false;
    return true;
}

// Turns a name into the 11 characters of a directory entry: "A*.TXT" becomes "A???????TXT". Returns whether
// it fits DOS's 8.3; other Mac files stay invisible. o needs 12 bytes.
static bool fcb(const string &n, char *o) {
    memset(o, ' ', 11);
    o[11] = 0;
    if (n == ".." || n == ".") {
        memcpy(o, n.data(), n.size());
        return true;
    }
    size_t d = n.rfind('.');
    string a = n.substr(0, d), b = d == string::npos ? "" : n.substr(d + 1);
    bool ok = a.size() <= 8 && b.size() <= 3 && !a.empty();
    auto put = [&](const string &s, char *q, int l) {
        for (int i = 0; i < l && i < (int)s.size(); i++) {
            if (s[i] == '*') {
                while (i < l) q[i++] = '?';
                break;
            }
            q[i] = toupper(s[i]);
        }
    };
    put(a, o, 8);
    put(b, o + 8, 3);
    return ok;
}

// AH=4Fh: writes the next file to the DTA. The search number is at 0Ch, in the part DOS keeps for itself.
static void findNext() {
    u32 id = g32(dtaLin + 0x0c);
    auto it = finds.find(id);
    if (it == finds.end() || it->second.empty()) {
        if (it != finds.end()) finds.erase(it);
        return dosErr(18);
    }
    Found f = it->second.front();
    it->second.pop_front();
    u16 d, h;
    dosTime(f.st.st_mtime, d, h);
    // 15h attribute (10h folder, 20h archive), 16h time, 18h date, 1Ah size, 1Eh name.
    u8 *q = c.lin(dtaLin, 43);
    q[0x15] = S_ISDIR(f.st.st_mode) ? 0x10 : 0x20;
    p16(dtaLin + 0x16, h);
    p16(dtaLin + 0x18, d);
    p32(dtaLin + 0x1a, S_ISDIR(f.st.st_mode) ? 0 : f.st.st_size);
    memset(q + 0x1e, 0, 13);
    strncpy((char *)q + 0x1e, upper(f.name).c_str(), 12);
    c.w(AX) = 0;
    cf(false);
}

// AH=4Eh: collects all matches at once and returns the first. attr 16 includes folders, 8 asks for the label
// of the drive, which has none.
static void findFirst(string p, int attr) {
    p = full(p);
    size_t k = p.rfind('\\');
    string dir = p.substr(0, k + 1), pat = p.substr(k + 1), h;
    if (attr == 8) return dosErr(18);
    if (!host(dir, h)) return dosErr(3);
    char pf[12], nf[12];
    fcb(pat, pf);
    std::deque<Found> l;
    if (DIR *d = opendir(h.c_str())) {
        while (dirent *e = readdir(d)) {
            string n = e->d_name;
            // Hidden Mac files stay out, "." and ".." appear except in the root.
            if (n[0] == '.' && !(n.size() < 3 && dir.size() > 3)) continue;
            if (!fcb(n, nf) || !wild(pf, nf)) continue;
            Found f;
            f.name = n;
            if (stat((h + "/" + n).c_str(), &f.st)) continue;
            if (S_ISDIR(f.st.st_mode) && !(attr & 16)) continue;
            l.push_back(f);
        }
        closedir(d);
    }
    std::sort(l.begin(), l.end(),
        [](const Found &a, const Found &b) { return strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
    c.lin(dtaLin, 43)[0] = 3;
    memcpy(c.lin(dtaLin + 1, 11), pf, 11);
    p32(dtaLin + 0x0c, findId);
    finds[findId++] = l;
    findNext();
}

// Opens a file and returns its handle in AX. mode: 0 read, 1 write, 2 both.
// act: 1 open, 2 create or truncate, 4 create new.
static void openFile(const string &name, int mode, int act) {
    string h;
    string u = upper(name);
    size_t k = u.find_last_of("\\:/");
    string leaf = k == string::npos ? u : u.substr(k + 1);
    // Device names count in any folder and with any extension.
    leaf = leaf.substr(0, leaf.find('.'));
    if (leaf == "NUL" || leaf == "CON" || leaf == "AUX" || leaf == "PRN" || leaf == "LPT1" ||
        leaf == "COM1") {
        File *f = new File;
        f->con = true;
        f->name = leaf;
        int i = newH(f);
        if (i < 0) {
            delete f;
            return dosErr(4);
        }
        c.w(AX) = i;
        return cf(false);
    }
    // Windows looks for the EMS driver and SmartDrive under these names. Neither is there.
    if (leaf.find("XXXX") != string::npos || leaf == "EMMXXXX0" || leaf == "SMARTAAR") return dosErr(2);
    bool ex = host(name, h);
    struct stat st;
    if (h.empty()) return dosErr(3);
    if (ex && !stat(h.c_str(), &st) && S_ISDIR(st.st_mode)) return dosErr(5);
    if (!ex && act == 1) return dosErr(2);
    if (ex && act == 4) return dosErr(80);
    int m = mode & 3, fl = m == 0 ? O_RDONLY : m == 1 ? O_WRONLY : O_RDWR;
    if (act != 1) fl = O_RDWR | O_CREAT | O_TRUNC;
    int fd = open(h.c_str(), fl, 0644);
    if (fd < 0) return dosErr(5);
    File *f = new File;
    f->fd = fd;
    f->name = name;
    int i = newH(f);
    if (i < 0) {
        close(fd);
        delete f;
        return dosErr(4);
    }
    c.w(AX) = i;
    cf(false);
}

// Conventional memory in paragraphs of 16 bytes. It is given out once and never taken back. 0: none left.
static u32 dosAlloc(u32 paras) {
    if (dosTop + paras > 0x9ff0) return 0;
    u32 s = dosTop;
    dosTop += paras;
    return s;
}

// ---- DOS (INT 21h). Function in AH, errors through dosErr() with the carry flag

static void int21() {
    u8 ah = c.b(4), al = c.b(0);
    auto dsdx = [&] {
        return at(DS, c.w(DX));
    };
    if (trace > 1 || (trace && (ah == 0x3d || ah == 0x3c || ah == 0x4b || ah == 0x4e || ah == 0x43)))
        lg("int21 ax=%04x bx=%04x cx=%04x dx=%04x %s", c.w(AX), c.w(BX), c.w(CX), c.w(DX),
            ah == 0x3d || ah == 0x3c || ah == 0x4b || ah == 0x4e || ah == 0x43 ? cstr(dsdx()).c_str() : "");
    // The file for the handle in BX, or an error and null.
    auto H = [&]() -> File * {
        File *f = fileOf(c.w(BX));
        if (!f) dosErr(6);
        return f;
    };
    time_t now = time(nullptr);
    tm m;
    localtime_r(&now, &m);
    string h, h2;
    switch (ah) {
    // 00h: end the program. KRNL386 calls it for each program that ends and goes on after the call. DOS closes
    // the program's files and goes back to the PSP of the parent. KRNL386 has put a selector there.
    case 0x00: {
        u16 up = g16(pspLin + 0x16);
        u32 lo, hi;
        lg("program ends, psp %04x, parent %04x", pspSel, up);
        for (u32 i = 0; i < handleCount(); i++) dropH(i);
        if (c.pm && (up & 4) && c.desc(up, lo, hi) && (hi & 0x8000)) {
            pspSel = up;
            pspLin = baseOf(up);
        }
        cf(false);
        break;
    }
    // 02h to 0Bh: the console. Output goes to the log, there is never a key.
    case 0x02: fputc(c.b(DX), stderr); break;
    case 0x06:
        if (c.b(DX) != 255)
            fputc(c.b(DX), stderr);
        else {
            c.fl |= ZF;
            c.b(0) = 0;
        }
        break;
    case 0x09: fprintf(stderr, "DOS: %s\n", cstr(dsdx(), '$').c_str()); break;
    case 0x0b: c.b(0) = 0; break;
    case 0x0d: break;
    // 0Eh and 19h: current drive. Only C: can be chosen; 26 is the number of drive letters.
    case 0x0e:
        if (c.b(DX) == 2) drive = 2;
        c.b(0) = 26;
        break;
    case 0x19: c.b(0) = drive; break;
    // 1Ah and 2Fh: set and get the DTA. In protected mode a DTA that was still set in real mode
    // is replaced by its default place, offset 80h of the PSP.
    case 0x1a:
        dtaSel = c.s[DS].sel;
        dtaOff = c.w(DX);
        dtaLin = dsdx();
        break;
    case 0x2f:
        if (c.pm && !(dtaSel & 4)) {
            dtaSel = pspSel;
            dtaOff = 0x80;
        }
        c.loadSeg(ES, dtaSel);
        c.w(BX) = dtaOff;
        break;
    // 25h and 35h: set and get an interrupt vector, in the table of the current mode.
    case 0x25:
        if (c.pm)
            pmv[al] = {c.s[DS].sel, c.w(DX)};
        else {
            p16(al * 4, c.w(DX));
            p16(al * 4 + 2, c.s[DS].sel);
        }
        break;
    case 0x35:
        if (c.pm) {
            c.loadSeg(ES, pmv[al].sel);
            c.w(BX) = pmv[al].off;
        } else {
            c.loadSeg(ES, g16(al * 4 + 2));
            c.w(BX) = g16(al * 4);
        }
        break;
    // 2Ah and 2Ch: date and time of the Mac. 2Bh and 2Dh would set them: ignored.
    case 0x2a:
        c.w(CX) = m.tm_year + 1900;
        c.b(6) = m.tm_mon + 1;
        c.b(2) = m.tm_mday;
        c.b(0) = m.tm_wday;
        break;
    case 0x2c: {
        timeval tv;
        gettimeofday(&tv, nullptr);
        c.b(5) = m.tm_hour;
        c.b(1) = m.tm_min;
        c.b(6) = m.tm_sec;
        c.b(2) = tv.tv_usec / 10000;
        break;
    }
    case 0x2b:
    case 0x2d: c.b(0) = 0; break;
    case 0x2e: break;
    case 0x54: c.b(0) = 0; break;
    // 30h: version, DOS 6.0.
    case 0x30:
        c.w(AX) = 0x0006;
        c.w(BX) = 0;
        c.w(CX) = 0;
        break;
    // 33h: 0 Ctrl+Break check is off, 5 start drive is C:, 6 true version.
    case 0x33:
        if (al == 0)
            c.b(DX) = 0;
        else if (al == 5)
            c.b(DX) = 3;
        else if (al == 6) {
            c.w(BX) = 0x0006;
            c.w(DX) = 0;
        }
        break;
    // 34h: address of the InDOS flag, always 0 here.
    case 0x34:
        c.loadSeg(ES, c.pm ? segToSel(0x60) : 0x60);
        c.w(BX) = 0;
        break;
    // 52h: the list of lists. KRNL386 follows it to the file table, see hostMain().
    case 0x52:
        c.loadSeg(ES, c.pm ? segToSel(0x70) : 0x70);
        c.w(BX) = 0x20;
        break;
    // 36h: free space. 32 sectors in a cluster, 4000h free
    // clusters, 512 bytes in a sector: always 256 MB free.
    case 0x36:
        c.w(AX) = 32;
        c.w(BX) = 0x4000;
        c.w(CX) = 512;
        c.w(DX) = 0xffff;
        break;
    // 37h: the character for options.
    case 0x37:
        c.b(0) = 0;
        c.b(DX) = '/';
        break;
    // 38h: country, always the USA: the format of dates, money and numbers.
    case 0x38: {
        u8 *q = c.lin(dsdx(), 34);
        memset(q, 0, 34);
        q[2] = '$';
        q[7] = ',';
        q[9] = '.';
        q[11] = '/';
        q[13] = ':';
        q[16] = 2;
        q[22] = ',';
        c.w(BX) = 1;
        c.w(AX) = 1;
        cf(false);
        break;
    }
    // 39h, 3Ah, 3Bh, 47h: make, remove, change and get the directory.
    case 0x39:
        if (host(cstr(dsdx()), h) || h.empty() || mkdir(h.c_str(), 0755)) return dosErr(h.empty() ? 3 : 5);
        cf(false);
        break;
    case 0x3a:
        if (!host(cstr(dsdx()), h) || rmdir(h.c_str())) return dosErr(5);
        cf(false);
        break;
    case 0x3b: {
        string f = cstr(dsdx());
        struct stat st;
        if (!host(f, h) || stat(h.c_str(), &st) || !S_ISDIR(st.st_mode)) return dosErr(3);
        cwd = full(f).substr(3);
        cf(false);
        break;
    }
    case 0x47: {
        u32 a = at(DS, c.w(SI));
        memcpy(c.lin(a, 64), cwd.c_str(), std::min<size_t>(cwd.size() + 1, 64));
        c.w(AX) = 0x100;
        cf(false);
        break;
    }
    // 3Ch create, 5Bh create new, 3Dh open.
    case 0x3c: openFile(cstr(dsdx()), 2, 2); break;
    case 0x5b: openFile(cstr(dsdx()), 2, 4); break;
    // midiFile() looks into the file when it is a MIDI file, see sound.h.
    case 0x3d:
        midiFile(cstr(dsdx()));
        openFile(cstr(dsdx()), al, 1);
        break;
    // 6Ch: extended open. DL says what to do: bits 0 to 3 if the file exists (1 open, 2 truncate), bit 4
    // create it if not. CX returns what was done: 1 opened, 2 created, 3 replaced.
    case 0x6c: {
        string f = cstr(at(DS, c.w(SI)));
        int a = c.b(DX);
        bool ex = host(f, h);
        openFile(f, c.b(BX), ex ? (a & 2 ? 2 : a & 1 ? 1 : 4) : (a & 16 ? 4 : 1));
        if (!(c.fl & CF)) c.w(CX) = ex ? (a & 2 ? 3 : 1) : 2;
        break;
    }
    // 3Eh: close.
    case 0x3e: {
        if (!H()) return;
        dropH(c.w(BX));
        cf(false);
        break;
    }
    // 3Fh: read. The buffer may be a code segment, so there is no check for write access. A 32 bit data
    // segment has its offset in EDX.
    case 0x3f: {
        File *f = H();
        if (!f) return;
        if (f->con) {
            c.w(AX) = 0;
            return cf(false);
        }
        u32 n = c.w(CX), o = c.pm && c.s[DS].big ? c.r[DX] : c.w(DX);
        u8 *to = n ? c.lin(at(DS, o), n) : nullptr;
        ssize_t k = n ? read(f->fd, to, n) : 0;
        if (k < 0) return dosErr(5);
        if (k > 0) wingFix(f->name, to, k);
        c.w(AX) = k;
        cf(false);
        break;
    }
    // 40h: write. Handles 0 to 2 go to the log. Writing 0 bytes cuts the file off at the current position.
    case 0x40: {
        File *f = H();
        if (!f) return;
        u32 n = c.w(CX);
        if (f->con) {
            if (c.w(BX) < 3) fwrite(c.lin(dsdx(), n), 1, n, stderr);
            c.w(AX) = n;
            return cf(false);
        }
        if (!n) {
            ftruncate(f->fd, lseek(f->fd, 0, SEEK_CUR));
            c.w(AX) = 0;
            return cf(false);
        }
        ssize_t k = write(f->fd, c.lin(dsdx(), n), n);
        if (k < 0) return dosErr(5);
        c.w(AX) = k;
        cf(false);
        break;
    }
    // 41h: delete.
    case 0x41:
        if (!host(cstr(dsdx()), h)) return dosErr(2);
        if (unlink(h.c_str())) return dosErr(5);
        cf(false);
        break;
    // 42h: move the position, CX:DX from the start, the position or the end (AL).
    case 0x42: {
        File *f = H();
        if (!f) return;
        if (f->con) {
            c.w(AX) = c.w(DX) = 0;
            return cf(false);
        }
        off_t p = lseek(f->fd, (s32)((u32)c.w(CX) << 16 | c.w(DX)),
            al == 0   ? SEEK_SET
            : al == 1 ? SEEK_CUR
                      : SEEK_END);
        if (p < 0) return dosErr(25);
        c.w(AX) = p;
        c.w(DX) = p >> 16;
        cf(false);
        break;
    }
    // 43h: attributes. Reading gives folder or archive; changing them does nothing.
    case 0x43: {
        struct stat st;
        if (!host(cstr(dsdx()), h) || stat(h.c_str(), &st)) return dosErr(2);
        if (!al) c.w(CX) = S_ISDIR(st.st_mode) ? 16 : 32;
        c.w(AX) = c.w(CX);
        cf(false);
        break;
    }
    // 44h: device control. 0 device information (bit 7: a device), 1 set it, 6 and
    // 7 ready for input and output, 8 not removable, 9 and 0Ah neither drive nor
    // file is on a network, 0Bh sharing retries, 0Eh one drive letter.
    case 0x44:
        switch (al) {
        case 0: {
            File *f = H();
            if (!f) return;
            c.w(DX) = c.w(AX) = f->con ? 0x80d3 : 0x0002;
            return cf(false);
        }
        case 1: return cf(false);
        case 7:
        case 6: c.b(0) = 255; return cf(false);
        case 8: c.w(AX) = 1; return cf(false);
        case 9: c.w(DX) = 0; return cf(false);
        case 0xa: c.w(DX) = 0; return cf(false);
        case 0xe: c.b(0) = 0; return cf(false);
        case 0xb: return cf(false);
        default: return dosErr(1);
        }
    // 45h and 46h: a second handle for the same file, 46h with the number in CX.
    case 0x45: {
        File *f = H();
        if (!f) return;
        int i = newH(f);
        if (i < 0) return dosErr(4);
        f->refs++;
        c.w(AX) = i;
        cf(false);
        break;
    }
    case 0x46: {
        File *f = H();
        if (!f) return;
        u32 t = c.w(CX);
        if (t >= handleCount()) return dosErr(6);
        u8 k = handles()[c.w(BX)];
        f->refs++; // first, the two may be the same
        dropH(t);
        handles()[t] = k;
        cf(false);
        break;
    }
    // 48h, 49h, 4Ah: allocate, free, resize memory. In protected mode the result is a selector.
    case 0x48: {
        u32 s = dosAlloc(c.w(BX));
        if (!s) {
            c.w(BX) = 0x9ff0 - dosTop;
            return dosErr(8);
        }
        c.w(AX) = c.pm ? segToSel(s) : s;
        cf(false);
        break;
    }
    case 0x49: cf(false); break;
    case 0x4a: cf(false); break;
    // 4Ch: end the program. Windows' own end stops the machine. Any other program would return through the
    // address at 0Ah of its PSP; that is not done, it is a reason to stop as well.
    case 0x4c:
        lg("exit code %d", al);
        if (g16(pspLin + 0x16) == pspLin >> 4 || pspLin == 0x4000 || !c.pm) {
            restart = al == 0x42; // WIN.COM would start Windows again
            dump("terminated");
            break;
        }
        {
            u32 ip = g16(pspLin + 0xa), cs = g16(pspLin + 0xc);
            lg("return to %04x:%04x", cs, ip);
            dump("terminate vector");
        }
        break;
    case 0x4d: c.w(AX) = 0; break;
    case 0x4e: findFirst(cstr(dsdx()), c.w(CX)); break;
    case 0x4f: findNext(); break;
    // 50h sets, 51h and 62h get the current PSP: a segment in real mode, a selector in protected mode.
    case 0x50:
        pspSel = c.w(BX);
        pspLin = c.pm ? baseOf(pspSel) : pspSel << 4;
        break;
    case 0x51:
    case 0x62: c.w(BX) = pspSel; break;
    // 55h: make a PSP at DX for a child program, from the current one.
    case 0x55: {
        u32 d = c.pm ? baseOf(c.w(DX)) : c.w(DX) << 4;
        u8 *q = c.lin(d, 256);
        memcpy(q, c.lin(pspLin, 256), 256);
        // The child gets a handle table of its own. With the parent's,
        // KRNL386 frees its own table each time a program ends.
        for (int i = 0; i < 20; i++) q[0x18 + i] = i < 5 ? i : 0xff;
        for (int i = 0; i < 5; i++) files[i]->refs++;
        // PSP: 16h parent, 32h number of handles, 34h far pointer to the handle table (at 18h).
        p16(d + 0x16, pspLin >> 4);
        p16(d + 0x32, 20);
        p16(d + 0x34, 0x18);
        p16(d + 0x36, d >> 4);
        break;
    }
    // 56h: rename or move.
    case 0x56: {
        string to = cstr(at(ES, c.w(DI)));
        if (!host(cstr(dsdx()), h)) return dosErr(2);
        if (host(to, h2)) return dosErr(5);
        if (h2.empty()) return dosErr(3);
        if (rename(h.c_str(), h2.c_str())) return dosErr(5);
        cf(false);
        break;
    }
    // 57h: date and time of a file. Setting them is accepted but does nothing.
    case 0x57: {
        File *f = H();
        if (!f) return;
        if (!al) {
            struct stat st;
            if (f->con || fstat(f->fd, &st)) st.st_mtime = now;
            u16 d, t;
            dosTime(st.st_mtime, d, t);
            c.w(DX) = d;
            c.w(CX) = t;
        }
        cf(false);
        break;
    }
    // 58h: allocation strategy.
    case 0x58:
        if (!al) c.w(AX) = 0;
        cf(false);
        break;
    // 59h: details of the last error: AX the error, BH class, BL
    // suggested action, CH place. It must not clear the error.
    case 0x59:
        c.w(AX) = lastErr;
        c.b(7) = 8;
        c.b(3) = 4;
        c.b(5) = 1;
        break;
    // 5Ch lock, 68h commit: accepted.
    case 0x5c:
    case 0x68: cf(false); break;
    // 67h: number of handles. More than there are need a larger table, in conventional memory.
    case 0x67: {
        u32 n = std::min<u32>(c.w(BX), 255), o = handleCount();
        if (n > o) {
            u32 s = dosAlloc((n + 15) / 16);
            if (!s) return dosErr(8);
            memset(&c.mem[s << 4], 255, n);
            memcpy(&c.mem[s << 4], handles(), o);
            p16(pspLin + 0x32, n);
            p16(pspLin + 0x34, 0);
            p16(pspLin + 0x36, s);
        }
        cf(false);
        break;
    }
    // 60h: full path name. 66h: code page 437, the American one.
    case 0x60: {
        string f = full(cstr(at(DS, c.w(SI))));
        strcpy((char *)c.lin(at(ES, c.w(DI)), 128), f.c_str());
        cf(false);
        break;
    }
    case 0x66:
        c.w(BX) = c.w(DX) = 437;
        cf(false);
        break;
    // Known but not supported, and everything else. From 70h on (long file names) nothing changes, not even
    // the carry flag. Those and the network calls are logged only with TRACE.
    case 0x65:
    case 0x5d:
    case 0x5e:
    case 0x5f:
    case 0x63:
    default:
        if (trace || (ah != 0x5d && ah != 0x5e && ah != 0x5f && ah < 0x70 && ah != 0xdc))
            lg("int21 unsupported ax=%04x", c.w(AX));
        if (ah < 0x70) dosErr(1);
        break;
    }
}

// ---- DPMI (INT 31h)

// `heap` lists the blocks by address. Pages of 4 KB; heapGet() takes the first gap that is large enough,
// clears it and returns its linear address, 0 if there is none.
static u32 heapUsed() {
    u32 n = 0;
    for (auto &b : heap) n += b.second;
    return n;
}

static u32 heapGet(u32 n) {
    n = (n + 4095) & ~4095u;
    u32 a = HeapAt;
    for (auto &b : heap) {
        if (b.first - a >= n) break;
        a = b.first + b.second;
    }
    if (a + n > MemSize || !n) return 0;
    heap[a] = n;
    memset(c.lin(a, n), 0, n);
    return a;
}

static void intr(int n);

// The DPMI host: function in AX, selector often in BX, errors 80xxh in AX with the carry flag. The LDT is
// ordinary guest memory. KRNL386 also edits it directly, so nothing about descriptors is kept elsewhere.
static void int31() {
    u32 f = c.w(AX);
    if (trace > 1) lg("dpmi %04x bx=%04x cx=%04x dx=%04x", f, c.w(BX), c.w(CX), c.w(DX));
    cf(false);
    auto bad = [&](int e) {
        c.w(AX) = e;
        cf(true);
    };
    u16 bx = c.w(BX);
    // Functions that change a descriptor need one of the LDT and not one of the first 16.
    auto okSel = [&] {
        return (bx & 4) && (bx & ~7) >= 128;
    };
    if (((f >= 1 && f <= 1) || (f >= 6 && f <= 0xc)) && !okSel()) return bad(0x8022);
    auto cxdx = [&] {
        return (u32)c.w(CX) << 16 | c.w(DX);
    };
    // The processor keeps a copy of each loaded descriptor. After a change here the copies must follow.
    auto refresh = [&] {
        for (int i = 0; i < 6; i++)
            if (c.s[i].ok && (c.s[i].sel & ~7) == (bx & ~7)) {
                u32 lo, hi;
                c.desc(bx, lo, hi);
                if (hi & 0x8000) Cpu::unpack(lo, hi, c.s[i]);
            }
    };
    switch (f) {
    // 0000h: allocate CX selectors, 0001h: free one.
    case 0x0000: {
        u16 s = newSel(c.w(CX));
        if (!s) return bad(0x8011);
        c.w(AX) = s;
        break;
    }
    case 0x0001:
        // Segment registers that still hold it become empty. CS and SS are left alone.
        memset(ent(bx), 0, 8);
        for (auto &s : c.s)
            if (&s != &c.s[CS] && &s != &c.s[SS] && (s.sel & ~7) == (bx & ~7)) {
                s.sel = 0;
                s.ok = false;
            }
        break;
    // 0002h: selector for a real mode segment. 0003h: distance between selectors allocated together.
    case 0x0002: c.w(AX) = segToSel(bx); break;
    case 0x0003: c.w(AX) = 8; break;
    case 0x0004:
    case 0x0005:
        break; // lock and unlock selector
    // 0006h get base, 0007h set base, 0008h set limit, 0009h
    // set access rights (CL access byte, CH size bits).
    case 0x0006: {
        u32 b = baseOf(bx);
        c.w(DX) = b;
        c.w(CX) = b >> 16;
        break;
    }
    case 0x0007: {
        u32 b = cxdx();
        u8 *e = ent(bx);
        e[2] = b;
        e[3] = b >> 8;
        e[4] = b >> 16;
        e[7] = b >> 24;
        refresh();
        break;
    }
    case 0x0008: {
        u32 l = cxdx();
        u8 *e = ent(bx);
        bool g = l > 0xfffff;
        if (g) l >>= 12;
        e[0] = l;
        e[1] = l >> 8;
        e[6] = (e[6] & 0x70) | (l >> 16 & 15) | (g ? 0x80 : 0);
        refresh();
        break;
    }
    case 0x0009: {
        u8 *e = ent(bx);
        e[5] = c.b(CX);
        e[6] = (e[6] & 0x8f) | (c.b(5) & 0x70);
        refresh();
        break;
    }
    // 000Ah: a second selector for the same memory, as writable data. This is how code gets changed.
    case 0x000a: {
        u16 s = newSel();
        if (!s) return bad(0x8011);
        memcpy(ent(s), ent(bx), 8);
        ent(s)[5] = (ent(s)[5] & 0xf0) | 2;
        c.w(AX) = s;
        break;
    }
    // 000Bh and 000Ch: copy a whole descriptor out and in. 000Dh: allocate a certain selector.
    case 0x000b: memcpy(c.lin(at(ES, c.w(DI)), 8), ent(bx), 8); break;
    case 0x000c:
        memcpy(ent(bx), c.lin(at(ES, c.w(DI)), 8), 8);
        refresh();
        break;
    case 0x000d:
        if (*(u64 *)ent(bx)) return bad(0x8011);
        setDesc(bx, 0, 0, 0xf2);
        break;
    // 0100h: DOS memory, BX paragraphs. Returns segment AX and selector DX. 0101h and 0102h do nothing.
    case 0x0100: {
        u32 s = dosAlloc(bx);
        if (!s) {
            c.w(BX) = 0x9ff0 - dosTop;
            return bad(8);
        }
        u16 q = newSel();
        setDesc(q, s << 4, bx * 16 - 1, 0xf2);
        dosSel[q] = s;
        c.w(AX) = s;
        c.w(DX) = q;
        break;
    }
    case 0x0101:
    case 0x0102: break;
    // 0200h, 0201h: real mode vectors. 0202h, 0203h: exception
    // handlers. 0204h, 0205h: protected mode vectors.
    case 0x0200:
        c.w(CX) = g16(c.b(BX) * 4 + 2);
        c.w(DX) = g16(c.b(BX) * 4);
        break;
    case 0x0201:
        p16(c.b(BX) * 4 + 2, c.w(CX));
        p16(c.b(BX) * 4, c.w(DX));
        break;
    case 0x0202:
        c.w(CX) = exc[c.b(BX) & 31].sel;
        c.w(DX) = exc[c.b(BX) & 31].off;
        break;
    case 0x0203: exc[c.b(BX) & 31] = {c.w(CX), c.w(DX)}; break;
    case 0x0204:
        c.w(CX) = pmv[c.b(BX)].sel;
        c.w(DX) = pmv[c.b(BX)].off;
        break;
    case 0x0205: pmv[c.b(BX)] = {c.w(CX), c.w(DX)}; break;
    // 0300h: simulate a real mode interrupt. ES:DI points to a structure of
    // 32h bytes with all registers. Real mode code is not run: the registers
    // are swapped, intr() serves the call, and they are swapped back.
    case 0x0300: {
        // Offsets in it: 0 EDI, 4 ESI, 8 EBP, 10h EBX, 14h EDX, 18h ECX, 1Ch EAX, 20h flags, 22h ES, 24h DS.
        u32 q = at(ES, c.w(DI));
        u32 sr[8], sf = c.fl;
        memcpy(sr, c.r, 32);
        Seg ss[6];
        for (int i = 0; i < 6; i++) ss[i] = c.s[i];
        int n = c.b(BX);
        if (trace) lg("simulated int %02x ax=%04x", n, g16(q + 28));
        static const int o[8] = {28, 24, 20, 16, -1, 8, 4, 0};
        for (int i = 0; i < 8; i++)
            if (o[i] >= 0) c.r[i] = g32(q + o[i]);
        c.pm = false;
        c.loadSeg(ES, g16(q + 34));
        c.loadSeg(DS, g16(q + 36));
        c.fl = g16(q + 32) | 2;
        intr(n);
        for (int i = 0; i < 8; i++)
            if (o[i] >= 0) p32(q + o[i], c.r[i]);
        p16(q + 32, c.fl);
        p16(q + 34, c.s[ES].sel);
        p16(q + 36, c.s[DS].sel);
        c.pm = true;
        memcpy(c.r, sr, 32);
        c.fl = sf;
        for (int i = 0; i < 6; i++) c.s[i] = ss[i];
        cf(false);
        break;
    }
    // 0303h callback from real mode, 0305h and 0306h raw mode switch. The addresses lead to HRm, where the
    // machine stops: they are not supported.
    case 0x0303:
        c.w(CX) = HostSeg;
        c.w(DX) = HRm * 4;
        break;
    case 0x0304: break;
    case 0x0305:
        c.w(AX) = 0;
        c.w(BX) = HostSeg;
        c.w(CX) = HRm * 4;
        c.w(SI) = hostCs;
        c.w(DI) = HRm * 4;
        break;
    case 0x0306:
        c.w(BX) = HostSeg;
        c.w(CX) = HRm * 4;
        c.w(SI) = hostCs;
        c.w(DI) = HRm * 4;
        break;
    // 0400h: version 0.90, 32 bit host, a 386, interrupt controllers at 08h and 70h.
    case 0x0400:
        c.w(AX) = 0x005a;
        c.w(BX) = 5;
        c.b(CX) = 3;
        c.w(DX) = 0x0870;
        break;
    // 0500h: free memory in the 48 bytes at ES:DI. Only 128 MB of the 160 MB are reported. The first number
    // is the largest free block in bytes, the others count pages. FFFFFFFFh means unknown.
    case 0x0500: {
        u32 a = at(ES, c.w(DI)), fr = (128u << 20) - std::min(heapUsed(), 128u << 20);
        memset(c.lin(a, 48), 255, 48);
        p32(a, fr);
        p32(a + 4, fr / 4096);
        p32(a + 8, fr / 4096);
        p32(a + 12, 4096);
        p32(a + 16, 4096);
        p32(a + 20, fr / 4096);
        p32(a + 24, 4096);
        p32(a + 28, fr / 4096);
        p32(a + 32, 0);
        break;
    }
    // 0501h allocate, 0502h free, 0503h resize. Size in BX:CX,
    // address in BX:CX, handle in SI:DI. The handle is the address.
    case 0x0501: {
        u32 a = heapGet((u32)bx << 16 | c.w(CX));
        if (!a) return bad(0x8013);
        c.w(BX) = c.w(SI) = a >> 16;
        c.w(CX) = c.w(DI) = a;
        break;
    }
    case 0x0502: heap.erase((u32)c.w(SI) << 16 | c.w(DI)); break;
    case 0x0503: {
        u32 a = (u32)c.w(SI) << 16 | c.w(DI), n = (((u32)bx << 16 | c.w(CX)) + 4095) & ~4095u;
        auto it = heap.find(a);
        if (it == heap.end()) return bad(0x8023);
        auto nx = std::next(it);
        // Grow in place up to the next block, otherwise move.
        u32 lim = nx == heap.end() ? MemSize : nx->first;
        if (n <= lim - a)
            it->second = n;
        else {
            u32 o = it->second, b2 = heapGet(n);
            if (!b2) return bad(0x8013);
            memcpy(c.lin(b2, o), &c.mem[a], o);
            heap.erase(a);
            a = b2;
        }
        c.w(BX) = c.w(SI) = a >> 16;
        c.w(CX) = c.w(DI) = a;
        break;
    }
    // 0600h to 0703h: locking and paging. There is no paging here. 0604h: page size.
    case 0x0600:
    case 0x0601:
    case 0x0602:
    case 0x0603:
    case 0x0700:
    case 0x0701:
    case 0x0702:
    case 0x0703: break;
    case 0x0604:
        c.w(BX) = 0;
        c.w(CX) = 4096;
        break;
    case 0x0800:
        c.w(BX) = bx;
        break; // physical address mapping: identity
    // 0900h to 0902h: turn interrupts off or on, or ask. AL returns the state before.
    case 0x0900:
        c.b(0) = !!(c.fl & IF);
        c.fl &= ~IF;
        break;
    case 0x0901:
        c.b(0) = !!(c.fl & IF);
        c.fl |= IF;
        break;
    case 0x0902: c.b(0) = !!(c.fl & IF); break;
    // 0E00h, 0E01h: coprocessor. Bit 1 of BX: its instructions fault, so that an emulator can take over.
    case 0x0e00: c.w(AX) = 0; break;
    case 0x0e01: c.em = bx & 2; break;
    default: lg("dpmi unsupported %04x bx=%04x cx=%04x", f, bx, c.w(CX)); bad(0x8001);
    }
}

static void idle();
static int scrW();
static int scrH();

// Two decimal digits as the BIOS clock stores them: 59 is 59h.
static u8 bcd(int v) {
    return v / 10 << 4 | v % 10;
}

// Both files use everything above. They are not usable alone.
#include "display.h"
#include "sound.h"

// ---- The Display item of the Control Panel (W31DISP.CPL): sizes the Mac's screen has room for

// macW x macH: the Mac's screen. wantW, wantH, wantDeep:
// the choice for the next start. ds has the current one.
static int macW = 8192, macH = 4096, wantW = 0, wantH = 0;
static bool wantDeep = false;
static std::vector<std::pair<int, int>> sizes;

void hostMonitor(int w, int h) {
    macW = w;
    macH = h;
}

// INT 2Fh AX=3133h with BX = 0, 1, 2. The registers are described in src/drv/display.cpl.s.
static void settingsCall() {
    if (!wantW) {
        // The first call builds the list: usual sizes that fit, the Mac's screen and the current size.
        wantW = ds.w;
        wantH = ds.h;
        wantDeep = ds.deep;
        for (auto [w, h] : {std::pair{640, 480}, {800, 600}, {1024, 768}, {1280, 1024}, {1600, 1200},
                 {1920, 1080}, {1920, 1200}, {2560, 720}, {2560, 1440}, {3440, 1440}, {3840, 1080},
                 {3840, 1600}, {5120, 1440}})
            if (w <= macW && h <= macH) sizes.push_back({w, h});
        if (macW < 8192 && macW % 8 == 0) sizes.push_back({macW, macH});
        sizes.push_back({wantW, wantH});
        std::sort(sizes.begin(), sizes.end());
        sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    }
    u32 o = at(ES, c.w(DI));
    int i = c.w(CX);
    char t[48];
    switch (c.w(BX)) {
    case 0:
        c.w(CX) = 0x3133;
        c.w(AX) = sizes.size();
        c.w(DX) = std::find(sizes.begin(), sizes.end(), std::pair{wantW, wantH}) - sizes.begin();
        c.w(SI) = wantDeep;
        break;
    case 1:
        if (i >= (int)sizes.size()) i = 0;
        snprintf(t, 48, "%d x %d%s", sizes[i].first, sizes[i].second,
            sizes[i] == std::pair{macW, macH} ? " (Mac screen)" : "");
        memcpy(c.lin(o, 48), t, 48);
        break;
    case 2: {
        // Remember the choice and return the two texts that go into SYSTEM.INI.
        if (i >= (int)sizes.size()) {
            c.w(AX) = 0;
            break;
        }
        bool deep = c.w(DX);
        c.w(AX) = sizes[i] != std::pair{wantW, wantH} || deep != wantDeep;
        wantW = sizes[i].first;
        wantH = sizes[i].second;
        wantDeep = deep;
        char *q = (char *)c.lin(o, 32);
        snprintf(q, 16, "%dx%d", wantW, wantH);
        snprintf(q + 16, 16, "%s", deep ? "millions" : "256");
    }
    }
}

// ---- The BIOS and other interrupts

// Serves interrupt n after the guest's own handlers have passed it on. Registers in, registers out.
static void intr(int n) {
    switch (n) {
    // 08h: the timer. The BIOS counts ticks since midnight at 0046Ch.
    case 0x08: p32(0x46c, g32(0x46c) + 1); break;
    case 0x09: break;
    // These are there for programs to hook; without a hook nothing happens.
    case 0x1c:
    case 0x1b:
    case 0x23:
    case 0x24:
    case 0x28:
    case 0x2a: break;
    case 0x02:
    case 0x01:
    case 0x03:
    case 0x04:
    case 0x05:
    case 0x41:
    case 0x5c: break;
    // 10h: video. Only for VGA.DRV, which sets mode 12h (640x480 with 16 colors), and for programs that ask.
    case 0x10:
        if (trace) lg("int10 ax=%04x bx=%04x", c.w(AX), c.w(BX));
        // The functions, in AH:
        //   00h set mode    0Fh get mode, 80 columns    03h cursor    0Eh print a character
        //   12h with BL=10h: a VGA with 256 KB          1Ah a VGA with a color screen
        //   10h colors, in AL: 0 one of the 16 palette entries, 2 all, 10h one of the 256 colors, 12h several
        switch (c.b(4)) {
        case 0:
            c.mem[0x449] = c.b(0) & 127;
            if ((c.b(0) & 127) == 0x12) vga.mode12();
            break;
        case 0x0f:
            c.b(0) = c.mem[0x449];
            c.b(4) = 80;
            c.b(7) = 0;
            break;
        case 0x1a:
            if (!c.b(0)) {
                c.b(0) = 0x1a;
                c.w(BX) = 8;
            }
            break;
        case 0x12:
            if (c.b(3) == 0x10) {
                c.w(BX) = 3;
                c.w(CX) = 9;
            } else
                c.b(0) = 0x12;
            break;
        case 0x03:
            c.w(CX) = 0x607;
            c.w(DX) = 0;
            break;
        case 0x0e: fputc(c.b(0), stderr); break;
        case 0x10: {
            u32 a = at(ES, c.w(DX));
            if (c.b(0) == 0)
                vga.attr[c.b(3) & 31] = c.b(7);
            else if (c.b(0) == 2)
                memcpy(vga.attr, c.lin(a, 16), 16);
            else if (c.b(0) == 0x10) {
                vga.dac[c.b(3)][0] = c.b(6);
                vga.dac[c.b(3)][1] = c.b(5);
                vga.dac[c.b(3)][2] = c.b(1);
            } else if (c.b(0) == 0x12)
                for (int i = 0; i < c.w(CX) && c.w(BX) + i < 256; i++)
                    memcpy(vga.dac[c.w(BX) + i], c.lin(a + i * 3, 3), 3);
            break;
        }
        }
        break;
    // 11h: installed devices. 12h: 640 KB of memory. 13h: no disks. 14h: no serial port. 17h: no printer.
    case 0x11: c.w(AX) = g16(0x410); break;
    case 0x12: c.w(AX) = 640; break;
    case 0x13:
        c.b(4) = 1;
        cf(true);
        break;
    case 0x14: c.b(4) = 0x80; break;
    case 0x17: c.b(4) = 0x30; break;
    // 15h: 4Fh is called for each key, carry means "use it". All else is not supported.
    case 0x15:
        if (c.b(4) == 0x4f) {
            cf(true);
            break;
        }
        c.b(4) = 0x86;
        cf(true);
        break;
    // 16h: the keyboard. Windows has its own driver, so there is never a key.
    case 0x16:
        if ((c.b(4) & 15) == 1)
            c.fl |= ZF;
        else if ((c.b(4) & 15) == 2)
            c.b(0) = 0;
        else
            c.w(AX) = 0;
        break;
    // 1Ah: 0 ticks since midnight, 2 time and 4 date from the clock chip.
    case 0x1a: {
        time_t t = time(nullptr);
        tm m;
        localtime_r(&t, &m);
        switch (c.b(4)) {
        case 0: {
            u32 k = g32(0x46c);
            c.w(CX) = k >> 16;
            c.w(DX) = k;
            c.b(0) = 0;
            break;
        }
        case 2:
            c.b(5) = bcd(m.tm_hour);
            c.b(1) = bcd(m.tm_min);
            c.b(6) = bcd(m.tm_sec);
            c.b(2) = 0;
            cf(false);
            break;
        case 4:
            c.b(5) = 0x20;
            c.b(1) = bcd(m.tm_year % 100);
            c.b(6) = bcd(m.tm_mon + 1);
            c.b(2) = bcd(m.tm_mday);
            cf(false);
            break;
        }
        break;
    }
    case 0x21: int21(); break;
    case 0x31: int31(); break;
    // 25h, 26h: read and write disk sectors. Refused. These usually end in hostCall() already.
    case 0x25:
    case 0x26:
        c.w(AX) = 0x207;
        cf(true);
        break;
    // 2Fh: the multiplex interrupt. AX 3131h to 3134h are services for our own drivers, chosen by us.
    case 0x2f:
        if (c.w(AX) == 0x3132) {
            displayCall();
            break;
        } // W31DISP.DRV
        if (c.w(AX) == 0x3133) {
            if (!leaveCall(c)) settingsCall();
            break;
        } // W31DISP.CPL
        if (c.w(AX) == 0x3134) {
            soundCall();
            break;
        } // W31SND.DRV
        if (trace && c.w(AX) != 0x1680 && c.w(AX) != 0x1689) lg("int2f ax=%04x bx=%04x", c.w(AX), c.w(BX));
        switch (c.w(AX)) {
        // 1600h: which Windows? 3.10 in 386 enhanced mode, STANDARD=1 says no.
        case 0x1600: c.w(AX) = getenv("STANDARD") ? 0x1600 : 0x0a03; break;
        // 1680h, 1689h: the program or KRNL386 has nothing to do.
        case 0x1680:
        case 0x1689: idle(); break;
        case 0x3131:
            if (c.w(BX)) {
                mSel = c.s[ES].sel;
                mOff = c.w(DI);
            } else
                mSel = 0;
            break; // W31MOUSE.DRV
        // 1686h: is this protected mode? 0 = yes.
        case 0x1686:
            if (c.pm) c.w(AX) = 0;
            break;
        // 1687h: is there a DPMI host? Yes, version 0.90, 32 bit programs allowed, and the address in ES:DI
        // switches to protected mode.
        case 0x1687:
            c.w(AX) = 0;
            c.w(BX) = 1;
            c.b(CX) = 3;
            c.w(DX) = 0x5a;
            c.w(SI) = 0;
            c.loadSeg(ES, HostSeg);
            c.w(DI) = HDpmi * 4;
            break;
        // 168Ah: an entry point for the named vendor. KRNL386 does not start without the one of "MS-DOS".
        case 0x168a: {
            string v = cstr(at(DS, c.w(SI)));
            lg("vendor \"%s\"", v.c_str());
            if (v == "MS-DOS") {
                c.b(0) = 0;
                c.loadSeg(ES, hostCs);
                c.w(DI) = HVendor * 4;
            }
            break;
        }
        // 4300h: no XMS driver. 1500h: no CD-ROM drives.
        case 0x4300: c.b(0) = 0; break;
        case 0x1500: c.w(BX) = 0; break;
        }
        break;
    // 33h: no DOS mouse driver. Windows uses W31MOUSE.DRV.
    case 0x33:
        if (trace) lg("int33 ax=%04x cx=%04x dx=%04x", c.w(AX), c.w(CX), c.w(DX));
        c.w(AX) = 0;
        break;
    default:
        // 3Fh is Windows' call to load a segment and 0 a division by zero. Neither may arrive here.
        lg("int %02x unhandled ax=%04x", n, c.w(AX));
        if (n == 0x3f || n == 0) dump("int");
    }
}

// ---- Entering and leaving handlers

// The state of the guest before an interrupt.
struct Saved {
    u32 r[8], eip, fl;
    Seg s[6];
};

static std::vector<Saved> saved;
static u16 irqSs = 0;

// Saves everything and switches to the interrupt stack; HMouse in hostCall() puts it back. As in real
// enhanced mode interrupts have a stack of their own, because WinG's drawing loops use SS and SP for other
// things. An interrupt inside an interrupt stays on that stack.
static void enter() {
    saved.push_back({{}, c.eip, c.fl, {}});
    memcpy(saved.back().r, c.r, sizeof c.r);
    for (int k = 0; k < 6; k++) saved.back().s[k] = c.s[k];
    if (saved.size() == 1) {
        c.loadSeg(SS, irqSs);
        c.r[SP] = 0x4000;
    }
}

// Enters the guest's handler of interrupt n, like INT n on the chip. 3000h: the I/O privilege level, 3.
static void vector(int n) {
    c.push(2, c.fl | (c.pm ? 0x3000 : 0));
    c.push(2, c.s[CS].sel);
    c.push(2, c.eip);
    c.fl &= ~(IF | TF);
    if (c.pm)
        c.farJump(pmv[n].sel, pmv[n].off);
    else
        c.farJump(g16(n * 4 + 2), g16(n * 4));
}

// The guest has reached entry point `id` (0F FF id).
static void hostCall(int id) {
    if (id < 256) {
        // INT n reached its end here. Go back to the caller first, then serve the call on the caller's frame.
        u32 ip = c.peek(2, 0), cs = c.peek(2, 2), f = c.peek(2, 4);
        c.farJump(cs, ip);
        bool raw = id == 0x25 || id == 0x26;
        c.drop(raw ? 4 : 6);
        c.fl = (c.fl & ~IF) | (f & IF);
        if (raw) {
            c.w(AX) = 0x0207;
            cf(true);
            return;
        } // no raw disk; DOS leaves the flags of these two on the stack
        // A timer or key handler has finished: all flags return, and the next interrupt may come.
        if (id == 8 || id == 9) {
            c.fl = f | 2;
            inService = false;
        }
        intr(id);
        return;
    }
    switch (id) {
    // The far call that switches to protected mode. CS, DS, SS and the PSP get selectors for the memory they
    // already use. ES returns the PSP, and the environment in the PSP becomes a selector too.
    case HDpmi: {
        u16 ip = c.pop(2), cs = c.pop(2);
        lg("DPMI switch, %s, cs %04x ds %04x ss %04x es %04x psp %04x", c.b(0) & 1 ? "32 bit" : "16 bit", cs,
            c.s[DS].sel, c.s[SS].sel, c.s[ES].sel, pspSel);
        u16 ds = c.s[DS].sel, ss = c.s[SS].sel;
        u16 q = newSel();
        setDesc(q, cs << 4, 0xffff, 0xfa);
        u16 d = newSel();
        setDesc(d, ds << 4, 0xffff, 0xf2);
        u16 t = d;
        if (ss != ds) {
            t = newSel();
            setDesc(t, ss << 4, 0xffff, 0xf2);
        }
        u16 p = newSel();
        setDesc(p, pspLin, 0xff, 0xf2);
        u16 e = newSel();
        setDesc(e, g16(pspLin + 0x2c) << 4, 0x3ff, 0xf2);
        p16(pspLin + 0x2c, e);
        pspSel = p;
        kernCs = q;
        c.pm = true;
        c.farJump(q, ip);
        c.loadSeg(DS, d);
        c.loadSeg(SS, t);
        c.loadSeg(ES, p);
        c.loadSeg(FS, 0);
        c.loadSeg(GS, 0);
        cf(false);
        break;
    }
    case HVendor: {
        u16 ip = c.pop(2), cs = c.pop(2);
        c.farJump(cs, ip);
        // Function 100h: a selector for the LDT itself, writable.
        // KRNL386 then edits descriptors without DPMI.
        if (c.w(AX) == 0x100) {
            u16 s = newSel();
            setDesc(s, LdtAt, KernelLdt, 0xf2);
            c.w(AX) = s;
            cf(false);
            lg("LDT handed out as %04x", s);
        } else
            cf(true);
        break;
    }
    // An exception handler has returned. On the stack: error code, then IP, CS, flags, SP, SS, which it may
    // have changed. FD5h: the flags a program may set.
    case HExcRet: {
        u32 ip = c.peek(2, 2), cs = c.peek(2, 4), f = c.peek(2, 6), sp = c.peek(2, 8), ss = c.peek(2, 10);
        c.farJump(cs, ip);
        c.loadSeg(SS, ss);
        c.w(SP) = sp;
        c.fl = (f & 0xfd5) | 2;
        excSp += 0x200;
        break;
    }
    // A hardware interrupt or event procedure has returned: undo enter().
    case HMouse: {
        Saved &q = saved.back();
        memcpy(c.r, q.r, sizeof c.r);
        c.eip = q.eip;
        c.fl = q.fl;
        for (int k = 0; k < 6; k++) c.s[k] = q.s[k];
        saved.pop_back();
        break;
    }
    default: dump("host call");
    }
}

// Exception v from the processor, with CS:IP still at the instruction that caused it. Calls the handler set
// with DPMI 0203h on a stack of its own. When that handler returns, the instruction runs again. Exception 11
// is everyday business: a segment is not in memory and KRNL386 loads it.
static void fault(int v, u32 err) {
    if (trace && v != 11) {
        lg("fault %d err %x", v, err);
        if (c.pm) {
            bool st = c.stop;
            dump("(fault, continuing)");
            c.stop = st;
        }
    }
    // Nobody to ask, or too many exceptions inside each other: the machine stops.
    if (!c.pm || v > 31 || !exc[v].sel || excSp < 0x400) {
        char t[64];
        snprintf(t, 64, "fault %d err %x without handler", v, err);
        return dump(t);
    }
    if (v == 11 && trace) lg("segment %04x not present", err);
    u16 ss = c.s[SS].sel, sp = c.w(SP), cs = c.s[CS].sel;
    u32 ip = c.eip, f = c.fl;
    c.loadSeg(SS, excSs);
    // Each exception inside another one gets the next 512 bytes of the stack.
    c.r[SP] = excSp;
    excSp -= 0x200;
    for (u32 x : {(u32)ss, (u32)sp, f, (u32)cs, ip, err, (u32)hostCs, HExcRet * 4}) c.push(2, x);
    c.fl &= ~(IF | TF);
    c.farJump(exc[v].sel, exc[v].off);
}

// ---- Input and time

// Runs the next line of the test script when it is time.
static void script();

// When the next key may be handed over. Keys come no faster than from a real keyboard: a burst (Alt and F4
// down and up at once) confuses Windows.
static u64 nextKey = 0;

// Can the first input go to the guest now? t is now().
static bool ready(u64 t) {
    return !input.empty() && (!live || input.front().vec != 9 || t >= nextKey);
}

// Turns time and the Mac's input into interrupts. Called
// after each 20000 instructions and while Windows is idle.
static void pump() {
    u64 t = now();
    if (!nextTick) nextTick = t + tickUs();
    if (t >= nextTick) {
        nextTick += tickUs();
        // More than 2 seconds behind, as after the Mac slept: do not make up for the lost ticks.
        if (nextTick + 2000000 < t) nextTick = t + tickUs();
        int q = 0;
        for (auto &i : irqs) q += i.vec == 8;
        if (q < 8) irqs.push_back({8, 0, 0, 0});
    }
    {
        std::lock_guard<std::mutex> g(inLock);
        while (ready(t)) {
            Irq i = input.front();
            irqs.push_back(i);
            input.pop_front();
            // 12 ms between keys. E0h is only the first half of a key.
            if (i.vec == 9 && i.a != 0xe0) nextKey = t + 12000;
        }
    }
    if (!live) {
        // A test script waits for an idle Windows, but a program that polls never idles. After POLL
        // milliseconds (1000 without it) without idling the script goes on anyway.
        static u64 seen = 0, since = 0, poll = getenv("POLL") ? atoi(getenv("POLL")) * 1000 : 1000000;
        if (idles != seen) {
            seen = idles;
            since = t;
        } else if (t > since + poll) {
            idles += 20;
            seen = idles;
            since = t;
            script();
        }
    }
    // The sound also needs the time where no sound device asks for data.
    audioTime(t / 1e6);
    if (sndSel && sndNow.exchange(false)) irqs.push_back({-2, 0, 0, 0});
    c.irq = !irqs.empty() && !c.stop;
}

// The guest has nothing to do: wait for the next tick or for input.
static void idle() {
    idles++;
    pump();
    if (c.irq) return;
    script();
    pump();
    if (c.irq) return;
    u64 t = now();
    if (nextTick <= t) return;
    // In a test nobody waits: the clock jumps, at most 5 ms at a time.
    if (!live) {
        skipped += std::min<u64>(nextTick - t, 5000);
        return pump();
    }
    std::unique_lock<std::mutex> g(inLock);
    // A key that was held back for the 12 ms ends the wait too.
    u64 end = !input.empty() && nextKey > t ? std::min(nextTick, nextKey) : nextTick;
    inCv.wait_for(
        g, std::chrono::microseconds(end - t), [] { return ready(now()) || quit || (sndSel && sndNow); });
}

// The processor calls this between two instructions when interrupts are allowed: delivers one from irqs.
static void irq() {
    c.irq = false;
    if (irqs.empty()) return;
    // Timer and keys wait until the last handler has told the interrupt controller that it is done.
    if (inService && irqs.front().vec >= 0) return;
    Irq i = irqs.front();
    irqs.pop_front();
    if (i.vec >= 0) {
        if (i.vec == 9) key = i.a;
        inService = true;
        if (c.pm) {
            // The handler ends with IRET, so flags, CS and IP of HMouse are on the stack.
            enter();
            c.push(2, c.fl & ~IF);
            c.push(2, hostCs);
            c.push(2, HMouse * 4);
            c.fl &= ~(IF | TF);
            c.farJump(pmv[i.vec].sel, pmv[i.vec].off);
        } else
            vector(i.vec);
    } else if (i.vec == -2 ? sndSel : mSel) {
        // The event procedure Windows gave the mouse driver, or that of the sound driver. Both return far, to
        // HMouse, with nothing else on the stack.
        enter();
        c.push(2, hostCs);
        c.push(2, HMouse * 4);
        c.fl &= ~(IF | DF);
        if (i.vec == -2) {
            c.farJump(sndSel, sndOff);
            c.irq = !irqs.empty();
            return;
        }
        c.farJump(mSel, mOff);
        // Mouse event: AX flags, 8000h = absolute, BX and CX position from 0 to 65535, DX number of buttons.
        c.r[AX] = 0x8000 | i.a;
        c.r[BX] = ((u64)i.x * 65536 + 32768) / scrW();
        c.r[CX] = ((u64)i.y * 65536 + 32768) / scrH();
        c.r[DX] = 2;
        c.r[SI] = c.r[DI] = 0;
    }
    c.irq = !irqs.empty();
}

// ---- What the Mac side sees (host.h)

// The size of the picture: ours, or the fixed one of VGA.DRV.
static int scrW() {
    return ds.on ? ds.w : 640;
}

static int scrH() {
    return ds.on ? ds.h : 480;
}

// The lowest bit says which display is on, so the number also changes with the display.
u64 hostVersion() {
    return ds.on ? ds.version << 1 | 1 : vga.writes << 1;
}

void hostSize(int &w, int &h) {
    w = scrW();
    h = scrH();
}

// The rows changed since the last call, none if a >= b. VGA.DRV: always all.
void hostDirty(int &a, int &b) {
    if (!ds.on) {
        a = 0;
        b = 480;
        return;
    }
    a = ds.d0.exchange(1 << 30);
    b = ds.d1.exchange(0);
    // The two values are not read together. If a drawing call came in between, take more rows.
    if (a == 1 << 30 && b) a = 0;
    if (a < ds.h && !b) b = ds.h;
}

// Rows a to b of the screen with the pointer, as 0xffRRGGBB, into a picture with rows of `wide` pixels.
// o is the picture's first row, not row a.
void hostRows(u32 *o, int wide, int a, int b) {
    if (!ds.on) {
        static std::vector<u32> t(640 * 480);
        vga.frame(t.data());
        for (int y = a; y < b && y < 480; y++) memcpy(o + y * wide, &t[y * 640], 2560);
        return;
    }
    int w = ds.w;
    u32 p[256];
    if (!ds.deep)
        for (int i = 0; i < 256; i++)
            p[i] = 0xff000000 | ds.pal[i][0] << 16 | ds.pal[i][1] << 8 | ds.pal[i][2];
    for (int y = a; y < b; y++) {
        u32 *q = o + y * wide, *s = &ds.px[y * w];
        if (ds.deep)
            for (int i = 0; i < w; i++) q[i] = 0xff000000 | s[i];
        else
            for (int i = 0; i < w; i++) q[i] = p[s[i] & 255];
    }
    // The pointer is not in the screen's memory; it is added
    // here. AND mask 0 makes black, XOR mask 1 inverts.
    if (ds.curOn)
        for (int j = 0; j < 32; j++)
            for (int i = 0; i < 32; i++) {
                int x = ds.cx - ds.hx + i, y = ds.cy - ds.hy + j;
                if (x < 0 || y < a || x >= w || y >= b) continue;
                u32 &v = o[y * wide + x];
                if (!ds.cAnd[j][i]) v = 0xff000000;
                if (ds.cXor[j][i]) v ^= 0xffffff;
            }
}

void hostShot(const char *f) {
    int w, h;
    hostSize(w, h);
    std::vector<u32> o(w * h);
    hostRows(o.data(), w, 0, h);
    FILE *t = fopen(f, "wb");
    if (!t) return;
    fprintf(t, "P6 %d %d 255\n", w, h);
    std::vector<u8> b;
    b.reserve(o.size() * 3);
    for (u32 v : o) b.insert(b.end(), {(u8)(v >> 16), (u8)(v >> 8), (u8)v});
    fwrite(b.data(), 1, b.size(), t);
    fclose(t);
}

std::string hostError() {
    return stopWhy == "terminated" ? "" : stopWhy;
}

void hostQuit() {
    quit = true;
    inCv.notify_all();
}

// Queues one input. Several mouse moves in a row become one.
static void put(Irq i) {
    {
        std::lock_guard<std::mutex> g(inLock);
        if (i.vec == -1 && i.a == 1 && !input.empty() && input.back().vec == -1 && input.back().a == 1)
            input.back() = i;
        else
            input.push_back(i);
    }
    inCv.notify_all();
}

// A key with 100h sends two bytes, E0h first. Bit 80h means released.
void hostKey(int sc, bool down) {
    if (sc & 0x100) put({9, 0xe0, 0, 0});
    put({9, (sc & 0x7f) | (down ? 0 : 0x80), 0, 0});
}

void hostMouse(int f, int x, int y) {
    put({-1, f, std::clamp(x, 0, scrW() - 1), std::clamp(y, 0, scrH() - 1)});
}

// ---- Test scripts
//
// SCRIPT=file: one action a line, each when Windows has been idle for a moment. Lines with # are comments.
//   text Hello                          types the rest of the line
//   key alt+f                           keys together, names in scanOf()
//   move, down, up, click, dclick, rclick x y
//   wait ms    shot file.ppm    end     end stops the machine at once
//   leave                               asks Windows to exit, like the Mac app does (leave.h)

// The scan code for a name ("enter") or a character. 100h marks keys that send E0h first.
static int scanOf(const string &k) {
    static const std::map<string, int> m = {{"esc", 1}, {"back", 14}, {"tab", 15}, {"enter", 28},
        {"ctrl", 29}, {"shift", 42}, {"alt", 56}, {"space", 57}, {"f1", 59}, {"f2", 60}, {"f3", 61},
        {"f4", 62}, {"f5", 63}, {"f6", 64}, {"f10", 68}, {"up", 0x148}, {"left", 0x14b}, {"right", 0x14d},
        {"down", 0x150}, {"home", 0x147}, {"end", 0x14f}, {"del", 0x153}, {"minus", 12}};
    auto i = m.find(k);
    if (i != m.end()) return i->second;
    // The rows of an American keyboard. Scan codes count up along a row from `base`.
    static const char *rows[] = {"1234567890-=", "qwertyuiop[]", "asdfghjkl;'`", "\\zxcvbnm,./"};
    const int base[] = {2, 16, 30, 43};
    for (int r = 0; r < 4; r++)
        if (const char *f = strchr(rows[r], k[0])) return base[r] + (int)(f - rows[r]);
    return 0;
}

static void script() {
    static std::deque<string> q;
    static bool loaded = false;
    static u64 next = 0;
    if (!loaded) {
        loaded = true;
        if (const char *f = getenv("SCRIPT")) {
            std::ifstream i(f);
            string l;
            while (getline(i, l))
                if (!l.empty() && l[0] != '#') q.push_back(l);
        }
    }
    // Keys and buttons of one line follow each other at the pace
    // of a fast typist: 15 ms apart, then a pause of 60 ms.
    static std::deque<Irq> ev;
    auto pk = [&](int sc, bool d) {
        if (sc & 0x100) ev.push_back({9, 0xe0, 0, 0});
        ev.push_back({9, (sc & 0x7f) | (d ? 0 : 0x80), 0, 0});
    };
    auto pm = [&](int f, int x, int y) {
        ev.push_back({-1, f, x, y});
    };
    if (!ev.empty()) {
        if (now() >= next) {
            put(ev.front());
            ev.pop_front();
            next = now() + (ev.empty() ? 60000 : 15000);
            idles = 0;
        }
        return;
    }
    // The next line runs when Windows has been idle 20 times since the last one.
    if (q.empty() || now() < next || idles < 20) return;
    idles = 0;
    string l = q.front();
    q.pop_front();
    next = now() + 60000;
    std::istringstream i(l);
    string op, a;
    i >> op;
    lg("script: %s", l.c_str());
    if (op == "text") {
        for (char ch : l.substr(std::min<size_t>(5, l.size()))) {
            // sh and un: characters with Shift and the keys they are on.
            static const string sh = "!@#$%^&*()_+{}:\"~|<>?", un = "1234567890-=[];'`\\,./";
            size_t p = sh.find(ch);
            bool up = isupper(ch) || p != string::npos;
            char b = p != string::npos ? un[p] : tolower(ch);
            int sc = b == ' ' ? 57 : scanOf(string(1, b));
            if (up) pk(42, true);
            pk(sc, true);
            pk(sc, false);
            if (up) pk(42, false);
        }
    } else if (op == "key") {
        // "alt+f": press all in order, release in the opposite one.
        i >> a;
        std::vector<int> v;
        std::istringstream k(a);
        string t;
        while (getline(k, t, '+')) v.push_back(scanOf(t));
        for (int x : v) pk(x, true);
        for (size_t x = v.size(); x--;) pk(v[x], false);
    } else if (op == "wait") {
        int ms;
        i >> ms;
        next = now() + ms * 1000ull;
    } else if (op == "shot") {
        i >> a;
        hostShot(a.c_str());
    } else if (op == "end")
        quit = true;
    else if (op == "leave")
        leaveState = 1;
    else {
        // The mouse: every action first moves there. r = 4 turns the flags of the left button into the right.
        int x = 0, y = 0;
        i >> x >> y;
        pm(1, x, y);
        int r = op == "rclick" ? 4 : 1;
        if (op == "down" || op.find("click") != string::npos) pm(2 * r, x, y);
        if (op == "up" || op.find("click") != string::npos) pm(4 * r, x, y);
        if (op == "dclick") {
            pm(2, x, y);
            pm(4, x, y);
        }
    }
}

// ---- Start

// Runs Windows until it ends. v[1] is the Mac folder of drive C:. In a test (lv = false) v[2] is the limit in
// millions of instructions and v[3] a file for a picture of the last screen.
// Returns 0 after a normal end, 42h if Windows wants to start again, 1 after an error.
int hostMain(int n, char **v, bool lv) {
    live = lv;
    root = v[1];
    u64 lim = live ? ~0ull : (n > 2 ? atoll(v[2]) : 100) * 1000000ull;
    if (getenv("TRACE")) trace = atoi(getenv("TRACE"));
    // Screen size and colors from [one31] in SYSTEM.INI. SCREEN and COLORS in the environment go first.
    {
        string f;
        int w = 1024, hh = 768;
        if (host("C:\\WINDOWS\\SYSTEM.INI", f)) {
            std::ifstream i(f);
            string l;
            bool in = false;
            while (getline(i, l)) {
                if (l[0] == '[')
                    in = !strncasecmp(l.c_str(), "[one31]", 7);
                else if (in) {
                    sscanf(l.c_str(), "screen=%dx%d", &w, &hh);
                    if (!strncasecmp(l.c_str(), "colors=", 7))
                        ds.deep = !strncasecmp(l.c_str() + 7, "millions", 8);
                }
            }
        }
        if (const char *e = getenv("SCREEN")) sscanf(e, "%dx%d", &w, &hh);
        if (const char *e = getenv("COLORS")) ds.deep = !strcmp(e, "millions");
        // The width must be a multiple of 8.
        displaySize(std::clamp(w, 640, 8192) & ~7, std::clamp(hh, 480, 4096));
    }
    bringBack(root + "/WINDOWS", ds.w, ds.h);
    iconDepth(root + "/WINDOWS", ds.deep ? 24 : 8);
    audioInit(live, sndWake);
    c.ldt = LdtAt;
    c.ldtLimit = 0xffff;
    // Handles 0 to 4: the standard devices of DOS.
    for (int i = 0; i < 5; i++) {
        files[i] = new File;
        files[i]->con = true;
    }
    // The entry points: 0F FF and the number. The real mode vectors lead to them.
    for (u32 i = 0; i < 0x110; i++) {
        u8 *p = &c.mem[0xf0000 + i * 4];
        p[0] = 0x0f;
        p[1] = 0xff;
        p[2] = i;
        p[3] = i >> 8;
        if (i < 256) {
            p16(i * 4, i * 4);
            p16(i * 4 + 2, HostSeg);
        }
    }
    // BIOS data area: 410h installed devices, 413h KB of memory, 449h video mode, 44Ah columns, 463h port of
    // the video controller, 484h rows less one, 496h a keyboard with 101 keys. FFFFEh: the model, an AT.
    p16(0x410, 0x0021);
    p16(0x413, 640);
    c.mem[0x449] = 3;
    p16(0x44a, 80);
    p16(0x463, 0x3d4);
    c.mem[0x484] = 24;
    c.mem[0x496] = 0x10;
    c.mem[0xffffe] = 0xfc;
    // 46Ch: ticks since midnight, 18.2065 in a second.
    time_t t0 = time(nullptr);
    tm m0;
    localtime_r(&t0, &m0);
    p32(0x46c, (u32)((m0.tm_hour * 3600 + m0.tm_min * 60 + m0.tm_sec) * 18.2065));
    // Selectors for the entry points and the two stacks. All protected mode vectors lead to the entry points.
    hostCs = newSel();
    setDesc(hostCs, 0xf0000, 0xffff, 0xfa);
    excSs = newSel();
    setDesc(excSs, 0x108000, 0x3fff, 0xf2);
    irqSs = newSel();
    setDesc(irqSs, 0x10c000, 0x3fff, 0xf2);
    for (int i = 0; i < 256; i++) pmv[i] = {hostCs, (u32)i * 4};
    // The environment as DOS stores it: texts that end with
    // 0, an empty one, a count of 1 and the program's path.
    u32 env = 0x80;
    string e = string("PATH=C:\\WINDOWS") + '\0' + "TEMP=C:\\TEMP" + '\0' + "windir=C:\\WINDOWS" + '\0' +
               '\0' + '\1' + '\0' + "C:\\WINDOWS\\SYSTEM\\KRNL386.EXE" + '\0';
    memcpy(&c.mem[env << 4], e.data(), e.size());
    // KRNL386 measures the entries of the file table by looking for "CON " at equal distances in low memory.
    // The list of lists at 00720h has its address at +4: 0200:0000. A table begins with the address of the
    // next one (none), then the number of entries. Each has 59 bytes, as in DOS 4 to 6, with the name at 20h.
    p32(0x724, 0x02000000);
    p32(0x2000, 0xffffffff);
    p16(0x2004, 0x80);
    for (int i = 0; i < 8; i++) {
        p16(0x2006 + i * 59, 1);
        memcpy(&c.mem[0x2006 + i * 59 + 0x20], "CON        ", 11);
    }
    // The PSP: 0 INT 20h, 2 end of memory, 16h parent (itself), 18h handles, 2Ch environment, 32h and 34h
    // size and address of the handle table, 80h an empty command line.
    u32 psp = 0x400;
    pspSel = psp;
    pspLin = psp << 4;
    dtaSel = psp;
    dtaOff = 0x80;
    dtaLin = pspLin + 0x80;
    p16(pspLin, 0x20cd);
    p16(pspLin + 2, 0x9000);
    p16(pspLin + 0x16, psp);
    p16(pspLin + 0x2c, env);
    p16(pspLin + 0x32, 20);
    p16(pspLin + 0x34, 0x18);
    p16(pspLin + 0x36, psp);
    for (int i = 0; i < 20; i++) c.mem[pspLin + 0x18 + i] = i < 5 ? i : 255;
    c.mem[pspLin + 0x81] = 13;
    // KRNL386.EXE as DOS loads it: an MZ file whose image is the whole NE file.
    string h;
    if (!host("C:\\WINDOWS\\SYSTEM\\KRNL386.EXE", h)) {
        fprintf(stderr, "no KRNL386.EXE\n");
        return 1;
    }
    FILE *k = fopen(h.c_str(), "rb");
    std::vector<u8> b(1 << 20);
    size_t l = fread(b.data(), 1, b.size(), k);
    fclose(k);
    // MZ header, in words: 4 its size in paragraphs, 5 and 6
    // least and most extra memory, 7 SS, 8 SP, 10 IP, 11 CS.
    u16 *mz = (u16 *)b.data();
    u32 hdr = mz[4] * 16, load = (psp + 0x10) << 4;
    // No extra memory asked for: DOS loads it at the top. Loaded low, KRNL386's own arithmetic overflows.
    if (!mz[5] && !mz[6]) load = 0x90000 - ((l - hdr + 15) & ~15u);
    memcpy(&c.mem[load], &b[hdr], l - hdr);
    u32 ls = load >> 4;
    c.loadSeg(CS, ls + mz[11]);
    c.eip = mz[10];
    c.loadSeg(SS, ls + mz[7]);
    c.r[SP] = mz[8];
    c.loadSeg(DS, psp);
    c.loadSeg(ES, psp);
    c.fl = IF | 2;
    // Connect the processor to this file.
    c.onInt = vector;
    c.onHost = hostCall;
    c.onFault = fault;
    c.vrd = [](u32 a) {
        return vga.rd(a);
    };
    c.vwr = [](u32 a, u8 x) {
        vga.wr(a, x);
    };
    c.onIrq = irq;
    // I/O ports, byte by byte. 3C0h to 3DFh are the VGA. The others:
    //   20h, 21h, A0h, A1h  interrupt controllers    40h, 43h  timer    60h, 64h  keyboard    61h  speaker
    c.in = [](u16 p, int z) -> u32 {
        u32 r = 0;
        for (int i = 0; i < z; i++) {
            u16 q = p + i;
            u8 x = 255;
            if (q >= 0x3c0 && q < 0x3e0)
                x = vga.in(q);
            else if (q == 0x60)
                x = key;
            else if (q == 0x61)
                x = 0;
            else if (q == 0x64)
                x = 0x14;
            else if (q == 0x20 || q == 0x21 || q == 0xa0 || q == 0xa1)
                x = 0;
            else if (q == 0x40) {
                // The timer's counter, low byte first: the time left until the next tick.
                if (!pitRead) {
                    u64 t = now(), left = nextTick > t ? nextTick - t : 0;
                    pitLatch = std::min<u64>(left * 1193182 / 1000000, pit - 1);
                }
                x = pitRead ? pitLatch >> 8 : pitLatch;
                pitRead = !pitRead;
            } else if (trace)
                lg("in %x", q);
            r |= x << (8 * i);
        }
        return r;
    };
    c.out = [](u16 p, u32 x, int z) {
        for (int i = 0; i < z; i++) {
            u16 q = p + i;
            u8 b2 = x >> (8 * i);
            if (q >= 0x3c0 && q < 0x3e0)
                vga.out(q, b2);
            else if (q == 0x20 || q == 0xa0 || q == 0x21 || q == 0xa1 || q == 0x61) {
                // "End of interrupt", in the general form (20h) or for
                // one interrupt (61h, as KEYBOARD.DRV sends it).
                if (q == 0x20 && (b2 & 0x38) == 0x20) {
                    inService = false;
                    c.irq = !irqs.empty();
                }
            } else if (q == 0x43) {
                pitHi = false;
                pitRead = false;
            } else if (q == 0x40) {
                // The divisor, low byte first. 0 means 65536: 18.2 ticks in a second.
                if (!pitHi)
                    pitLo = b2;
                else {
                    pit = pitLo | b2 << 8;
                    if (!pit) pit = 65536;
                    lg("timer divisor %u", pit);
                }
                pitHi = !pitHi;
            } else if (trace)
                lg("out %x,%x", q, b2);
        }
    };
    // JIT=0 leaves everything to the interpreter, CHECK=1 compares both.
    {
        const char *j = getenv("JIT");
        if (getenv("CHECK") || !j || atoi(j)) c.jitOn(getenv("CHECK"));
    }
    // WATCH=selector: log each change of its descriptor. One instruction at a time, so this is slow.
    // WATCHDUMP=count: also show the whole state, once that many instructions have run.
    if (const char *w = getenv("WATCH")) {
        u32 sel = strtoul(w, nullptr, 16);
        u64 old = 0;
        while (!c.stop && c.count < lim && !quit) {
            for (int i = 0; i < 20000 && !c.stop; i++) {
                u16 cs = c.s[CS].sel;
                u32 ip = c.eip;
                c.run(1);
                u64 d = *(u64 *)ent(sel);
                if (d != old) {
                    u8 *e = ent(sel);
                    lg("descriptor %04x: base %x limit %x access %02x (was %02x), by %04x:%04x ax=%04x", sel,
                        e[2] | e[3] << 8 | e[4] << 16 | e[7] << 24, e[0] | e[1] << 8, e[5],
                        (u32)(old >> 40) & 255, cs, ip, c.w(AX));
                    if (getenv("WATCHDUMP") && c.count > strtoull(getenv("WATCHDUMP"), nullptr, 10)) {
                        bool st = c.stop;
                        string sw = stopWhy;
                        dump("(watch)");
                        c.stop = st;
                        stopWhy = sw;
                    }
                    old = d;
                }
            }
            pump();
        }
    }
    // The main loop.
    while (!c.stop && c.count < lim && !quit) {
        c.run(20000);
        pump();
    }
    if (getenv("JITSTATS") || getenv("CHECK")) c.jitStats();
    audioEnd();
    lg("end, %llu VGA writes", vga.writes);
    if (n > 3) hostShot(v[3]);
    return !hostError().empty() ? 1 : restart ? 0x42 : 0;
}

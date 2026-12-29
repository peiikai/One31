// A small 80386 interpreter for 16-bit protected mode Windows: real mode and
// ring 3 protected mode with an LDT in guest memory, restartable faults.
#pragma once
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>
struct Jit;
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

enum { AX, CX, DX, BX, SP, BP, SI, DI };

enum { ES, CS, SS, DS, FS, GS };

enum { CF = 1, PF = 4, AF = 16, ZF = 64, SF = 128, TF = 256, IF = 512, DF = 1024, OF = 2048 };

struct Seg {
    u16 sel = 0;
    u32 base = 0, limit = 0xffff;
    u8 acc = 0x93;
    bool big = false, ok = true;
};

struct Fault {
    int vec;
    u32 err;
};

struct Cpu {
    u32 r[8] = {}, eip = 0, fl = 2;
    // the translator's side of the state (jit.cpp); translated code reaches it at small offsets
    u32 jf[6] = {}; // lazy flags: operands a and b, result, carry, kind, the other flags
    s64 jbud = 0; // instructions left

    struct Fast {
        u8 *hp;
        s64 rl, wl;
    } fast[6] = {}; // host address of offset 0, last readable and writable offset

    void *jexit = nullptr, *jtab = nullptr;
    u8 *jmapb = nullptr;
    u32 jctx = 0, jsalt = 0;
    Seg s[6];
    bool pm = false;
    std::vector<u8> mem;
    u32 ldt = 0, ldtLimit = 0; // linear address of the LDT
    u64 count = 0;
    bool shadow = false; // the instruction after one that loads SS runs without interrupts
    bool irq = false; // set by the host: call onIrq when IF is set
    bool stop = false;
    bool em =
        false; // coprocessor instructions fault (7); otherwise they do nothing, as on a 386 without a 387
    // host callbacks
    std::function<void(int)> onInt; // software interrupt, eip after it
    std::function<void(int, u32)> onFault; // eip at the faulting instruction
    std::function<void(int)> onHost; // opcode 0F FF iw
    std::function<void()> onIrq;
    std::function<u32(u16, int)> in;
    std::function<void(u16, u32, int)> out;
    std::function<u8(u32)> vrd; // A0000h-AFFFFh
    std::function<void(u32, u8)> vwr;

    // translated code: one byte for 16 bytes of memory, not zero where translated code came from
    Jit *jit = nullptr;
    std::vector<u8> cmap;
    bool quiet = false;

    struct Wr {
        u32 a, z, old, now;
        int step;
    };

    std::vector<Wr> *journal = nullptr;
    int jstep = 0;
    void touched(u32 a, u32 n); // memory changed: drop the translations made from it

    void touch(u32 a, u32 n) {
        if (!jit || !n) return;
        for (u32 g = a >> 4, e = (a + n - 1) >> 4; g <= e; g++)
            if (cmap[g]) {
                touched(a, n);
                return;
            }
    }

    void jitOn(bool check);
    void runJit(u64 n);
    void one();
    void jitStats();

    explicit Cpu(u32 size) : mem(size) {}

    void run(u64 n);
    void step();

    // registers
    u16 &w(int i) { return *(u16 *)&r[i]; }

    u8 &b(int i) { return i < 4 ? *(u8 *)&r[i] : ((u8 *)&r[i - 4])[1]; }

    u32 reg(int i, int z) { return z == 1 ? b(i) : z == 2 ? w(i) : r[i]; }

    void setreg(int i, int z, u32 v) {
        if (z == 1)
            b(i) = v;
        else if (z == 2)
            w(i) = v;
        else
            r[i] = v;
    }

    // linear memory
    u8 *raw(u32 a, u32 n) {
        if (a >= mem.size() || n > mem.size() - a) throw Fault{14, a};
        return &mem[a];
    }

    u8 *lin(u32 a, u32 n) {
        u8 *p = raw(a, n);
        touch(a, n);
        return p;
    } // for the host, which may write there

    u32 lrd(u32 a, int z) {
        if (a - 0xa0000 < 0x10000) {
            u32 v = 0;
            for (int i = 0; i < z; i++) v |= (u32)vrd(a + i) << (8 * i);
            return v;
        }
        u8 *p = raw(a, z);
        if (z == 1) return *p;
        if (z == 2) {
            u16 v;
            memcpy(&v, p, 2);
            return v;
        }
        u32 v;
        memcpy(&v, p, 4);
        return v;
    }

    void lwr(u32 a, int z, u32 v) {
        if (a - 0xa0000 < 0x10000) {
            for (int i = 0; i < z; i++) vwr(a + i, v >> (8 * i));
            return;
        }
        u8 *p = raw(a, z);
        if (journal) {
            u32 o = 0;
            memcpy(&o, p, z);
            journal->push_back({a, (u32)z, o, z == 4 ? v : v & ((1u << 8 * z) - 1), jstep});
        }
        if (z == 1)
            *p = v;
        else if (z == 2) {
            u16 x = v;
            memcpy(p, &x, 2);
        } else
            memcpy(p, &v, 4);
        if (jit && (cmap[a >> 4] | cmap[(a + z - 1) >> 4]) && !quiet) touched(a, z);
    }

    u32 addr(int g, u32 off, int z, bool wr) {
        Seg &q = s[g];
        if (!q.ok) throw Fault{13, 0};
        int vec = g == SS ? 12 : 13;
        if ((q.acc & 0x1c) == 0x14) { // expand down data
            u32 top = q.big ? 0xffffffff : 0xffff;
            if (off <= q.limit || off > top || top - off < (u32)z - 1) throw Fault{vec, 0};
        } else if (off > q.limit || q.limit - off < (u32)z - 1)
            throw Fault{vec, 0};
        if (pm && wr && ((q.acc & 8) || !(q.acc & 2))) throw Fault{vec, 0};
        return q.base + off;
    }

    u32 rd(int g, u32 off, int z) { return lrd(addr(g, off, z, false), z); }

    void wr(int g, u32 off, int z, u32 v) { lwr(addr(g, off, z, true), z, v); }

    void push(int z, u32 v) {
        u32 m = s[SS].big ? 0xffffffff : 0xffff, sp = (r[SP] - z) & m;
        wr(SS, sp, z, v);
        r[SP] = (r[SP] & ~m) | sp;
    }

    u32 peek(int z, u32 d) {
        u32 m = s[SS].big ? 0xffffffff : 0xffff;
        return rd(SS, (r[SP] + d) & m, z);
    }

    void drop(u32 n) {
        u32 m = s[SS].big ? 0xffffffff : 0xffff;
        r[SP] = (r[SP] & ~m) | ((r[SP] + n) & m);
    }

    u32 pop(int z) {
        u32 v = peek(z, 0);
        drop(z);
        return v;
    }

    // descriptors
    bool desc(u16 sel, u32 &lo, u32 &hi);
    static void unpack(u32 lo, u32 hi, Seg &o);
    void loadSeg(int g, u16 sel);
    Seg codeSeg(u16 sel);

    void farJump(u16 sel, u32 ip) {
        Seg c = codeSeg(sel);
        if (ip > c.limit) throw Fault{13, 0};
        s[CS] = c;
        eip = ip;
    }

    // decode state
    int segov;
    bool o32, a32;
    int rep;
    int mod, regf, rm;
    int eseg;
    u32 eoff;
    u32 snapR[8], snapFl, snapIp;
    u32 fetch(int z);
    void modrm();

    u32 ea(int z) { return mod == 3 ? reg(rm, z) : rd(eseg, eoff, z); }

    void setea(int z, u32 v) {
        if (mod == 3)
            setreg(rm, z, v);
        else
            wr(eseg, eoff, z, v);
    }

    void szp(u32 v, int z);
    u32 alu(int op, u32 a, u32 b, int z);
    u32 incdec(u32 a, int z, bool dec);
    u32 shift(int op, u32 a, u32 n, int z);
    bool cond(int c);

    void jump(u32 ip) {
        if (!o32) ip &= 0xffff;
        if (ip > s[CS].limit) throw Fault{13, 0};
        eip = ip;
    }

    void strop(int op);
    void grp3(int z);
    void op0f();

    void setfl(u32 v, u32 m) { fl = (fl & ~m) | (v & m) | 2; }

    void snap() {
        memcpy(snapR, r, sizeof r);
        snapFl = fl;
    }
};

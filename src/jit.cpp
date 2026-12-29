// The translator: turns blocks of 386 code into ARM64 code. The interpreter (cpu.cpp) stays the reference:
// - whatever a block cannot do exactly (a fault, a rare instruction, a write into translated code) leaves the block
//   before the instruction has changed anything, and the interpreter does that one instruction;
// - instructions are counted as the interpreter counts them, so a test run gives the same result with both;
// - CHECK=1 runs each block with both and compares registers, flags and memory.
// Registers in translated code: x19 Cpu, w20-w27 the eight 386 registers, x28 the map of translated memory (biased),
// w8 w9 w10 w11 w12 w13 lazy flags (operands, result, carry, kind, other flags), x14 instructions left.
#include "cpu.h"
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <algorithm>
#include <array>
#include <unordered_map>
#pragma clang diagnostic ignored "-Winvalid-offsetof"
#define OFF(f) ((u32)offsetof(Cpu, f))

enum {
    KFl,
    KAdd,
    KSub,
    KLogic,
    KInc,
    KDec,
    KShl,
    KShr,
    KSar,
    KMul,
    KRt = 15
}; // kind of the last flag operation, | size << 4

static u32 msk(int z) {
    return z == 4 ? ~0u : (1u << 8 * z) - 1;
}

static s32 sx(u32 v, int z) {
    return z == 1 ? (s8)v : z == 2 ? (s16)v : (s32)v;
}

static u32 lazy(u32 kind, u32 a, u32 b, u32 r, u32 fc, u32 fl) { // the real flags
    int k = kind & 15, z = kind >> 4;
    if (k == KFl) return fl;
    u32 t = 1u << (8 * z - 1), c = 0, o = 0, h = 0;
    switch (k) {
    case KAdd:
    case KInc:
        c = ((a & b) | ((a | b) & ~r)) & t;
        o = (a ^ r) & (b ^ r) & t;
        h = (a ^ b ^ r) & 16;
        break;
    case KSub:
    case KDec:
        c = ((~a & b) | ((~a | b) & r)) & t;
        o = (a ^ b) & (a ^ r) & t;
        h = (a ^ b ^ r) & 16;
        break;
    case KShl:
        c = (u32)((u64)a << b >> 8 * z) & 1;
        o = !!(r & t) ^ c;
        break;
    case KShr:
        c = (u64)a >> (b - 1) & 1;
        o = a & t;
        break;
    case KSar: c = (s64)sx(a, z) >> (b - 1) & 1; break;
    case KMul: c = o = fc; break;
    }
    if (k == KInc || k == KDec) c = fc;
    fl &= ~(CF | PF | AF | ZF | SF | OF);
    if (c) fl |= CF;
    if (o) fl |= OF;
    if (h) fl |= AF;
    if (!r) fl |= ZF;
    if (r & t) fl |= SF;
    if (!(__builtin_popcount(r & 255) & 1)) fl |= PF;
    return fl;
}
struct Block;

struct Exit {
    void *code;
    u32 eip;
    bool interp;
    Block *to;
};

struct Block {
    u64 key;
    u32 lin, end, n;
    void *code;
    std::vector<Exit *> exits, in;
    std::vector<u32> pcs;
};

struct Slot {
    u64 key;
    void *code;
};

enum { Tab = 1 << 16, Region = 64 << 20 };

struct Ctx {
    Seg cs;
    bool pm, ssBig;
    u32 id;
};

struct Snap {
    u32 r[8], fl, eip;
};

struct Jit {
    Cpu &c;
    bool both;
    int hot = getenv("JITHOT") ? atoi(getenv("JITHOT")) : 6; // runs before code is translated
    u32 *mem = nullptr, *pc = nullptr, *lim = nullptr;
    void (*enter)(Cpu *, void *) = nullptr;
    u32 *leave = nullptr, *direct = nullptr, *lookup = nullptr;
    u32 *body = nullptr;
    std::vector<Slot> tab, empty;
    std::unordered_map<u64, Block *> blocks;
    std::unordered_map<u32, std::vector<Block *>> gran;
    std::unordered_map<u64, int> smc;
    std::vector<Ctx> ctxs;
    std::unordered_map<u64, std::vector<u32>> ctxOf;
    std::vector<u8> cold;
    Seg seen[6];
    bool seenPm = false;
    u32 ctxAt = 0;
    u64 nBlocks = 0, nIns = 0, nDrop = 0, nOne = 0, nEnter = 0, nFlush = 0, bad = 0;
    std::unordered_map<u32, u64> why, ran;
    bool stats = false;
    std::vector<Block *> dead;
    Jit(Cpu &c, bool check);

    // ---- assembler
    void w(u32 v) { *pc++ = v; }

    static u32 X(bool q) { return q ? 0x80000000u : 0; }

    void movr(int d, int n, bool q = false) {
        if (d != n) w(0x2a0003e0 | X(q) | n << 16 | d);
    }

    void movi(int d, u32 v) {
        if (v < 0x10000)
            w(0x52800000 | v << 5 | d);
        else if (~v < 0x10000)
            w(0x12800000 | ~v << 5 | d);
        else if (!(v & 0xffff))
            w(0x52a00000 | v >> 16 << 5 | d);
        else {
            w(0x52800000 | (v & 0xffff) << 5 | d);
            w(0x72a00000 | v >> 16 << 5 | d);
        }
    }

    void add(int d, int n, int m, int s = 0, bool q = false) {
        w(0x0b000000 | X(q) | m << 16 | s << 10 | n << 5 | d);
    }

    void sub(int d, int n, int m, int s = 0, bool q = false) {
        w(0x4b000000 | X(q) | m << 16 | s << 10 | n << 5 | d);
    }

    void cmp(int n, int m, int s = 0, bool q = false) { w(0x6b00001f | X(q) | m << 16 | s << 10 | n << 5); }

    void cmn(int n, int m, int s = 0) { w(0x2b00001f | m << 16 | s << 10 | n << 5); }

    void addi(int d, int n, u32 i, bool q = false) { w(0x11000000 | X(q) | i << 10 | n << 5 | d); }

    void subi(int d, int n, u32 i, bool q = false) { w(0x51000000 | X(q) | i << 10 | n << 5 | d); }

    void cmpi(int n, u32 i, bool q = false) { w(0x7100001f | X(q) | i << 10 | n << 5); }

    void addv(int d, int n, u32 v) {
        if (v < 4096)
            addi(d, n, v);
        else if (-v < 4096)
            subi(d, n, -v);
        else {
            movi(17, v);
            add(d, n, 17);
        }
    }

    void land(int d, int n, int m, int s = 0) { w(0x0a000000 | m << 16 | s << 10 | n << 5 | d); }

    void lbic(int d, int n, int m) { w(0x0a200000 | m << 16 | n << 5 | d); }

    void lor(int d, int n, int m, int s = 0, bool q = false) {
        w(0x2a000000 | X(q) | m << 16 | s << 10 | n << 5 | d);
    }

    void lorn(int d, int n, int m) { w(0x2a200000 | m << 16 | n << 5 | d); }

    void lxor(int d, int n, int m, int s = 0) { w(0x4a000000 | m << 16 | s << 10 | n << 5 | d); }

    void lxorR(int d, int n, int m, int s) { w(0x4a400000 | m << 16 | s << 10 | n << 5 | d); } // m >> s

    void tst(int n, int bit) { w(0x7200001f | ((32 - bit) & 31) << 16 | n << 5); } // one bit

    void andrun(int d, int n, int lo, int len) {
        w(0x12000000 | ((32 - lo) & 31) << 16 | (len - 1) << 10 | n << 5 | d);
    }

    void clrbit(int d, int n, int bit) { w(0x12000000 | (31 - bit) << 16 | 30 << 10 | n << 5 | d); }

    void orbit(int d, int n, int bit) { w(0x32000000 | ((32 - bit) & 31) << 16 | n << 5 | d); }

    void xorbit(int d, int n, int bit) { w(0x52000000 | ((32 - bit) & 31) << 16 | n << 5 | d); }

    void ubfx(int d, int n, int lsb, int len) {
        w(0x53000000 | lsb << 16 | (lsb + len - 1) << 10 | n << 5 | d);
    }

    void sbfx(int d, int n, int lsb, int len) {
        w(0x13000000 | lsb << 16 | (lsb + len - 1) << 10 | n << 5 | d);
    }

    void bfi(int d, int n, int lsb, int len) {
        w(0x33000000 | ((32 - lsb) & 31) << 16 | (len - 1) << 10 | n << 5 | d);
    }

    void lsl(int d, int n, int s) {
        if (!s)
            movr(d, n);
        else
            w(0x53000000 | (32 - s) << 16 | (31 - s) << 10 | n << 5 | d);
    }

    void lsr(int d, int n, int s) { ubfx(d, n, s, 32 - s); }

    void lslq(int d, int n, int s) { w(0xd3400000 | ((64 - s) & 63) << 16 | (63 - s) << 10 | n << 5 | d); }

    void lsrq(int d, int n, int s) { w(0xd3400000 | s << 16 | 63 << 10 | n << 5 | d); }

    void sxq(int d, int n, int bits) { w(0x93400000 | (bits - 1) << 10 | n << 5 | d); }

    void shv(int op, int d, int n, int m, bool q) {
        w(0x1ac02000 | X(q) | m << 16 | op << 10 | n << 5 | d);
    } // 0 lsl 1 lsr 2 asr 3 ror

    void zx(int d, int n, int z) {
        if (z == 4)
            movr(d, n);
        else
            ubfx(d, n, 0, 8 * z);
    }

    void sxr(int d, int n, int z) {
        if (z == 4)
            movr(d, n);
        else
            sbfx(d, n, 0, 8 * z);
    }

    void cset(int d, int cc) { w(0x1a9f07e0 | (cc ^ 1) << 12 | d); }

    void csel(int d, int n, int m, int cc) { w(0x1a800000 | m << 16 | cc << 12 | n << 5 | d); }

    void ldx(int t, int n, u32 o) { w(0xf9400000 | o / 8 << 10 | n << 5 | t); }

    void stx(int t, int n, u32 o) { w(0xf9000000 | o / 8 << 10 | n << 5 | t); }

    void ld(int z, int t, int n, u32 o = 0) {
        w((z == 1 ? 0x39400000 : z == 2 ? 0x79400000 : 0xb9400000) | o / z << 10 | n << 5 | t);
    }

    void st(int z, int t, int n, u32 o = 0) {
        w((z == 1 ? 0x39000000 : z == 2 ? 0x79000000 : 0xb9000000) | o / z << 10 | n << 5 | t);
    }

    void ldbx(int t, int n, int m) { w(0x38606800 | m << 16 | n << 5 | t); }

    void ldp(int t, int u, int n, int o, bool q = false) {
        w((q ? 0xa9400000 | (o / 8 & 127) << 15 : 0x29400000 | (o / 4 & 127) << 15) | u << 10 | n << 5 | t);
    }

    void stp(int t, int u, int n, int o, bool q = false) {
        w((q ? 0xa9000000 | (o / 8 & 127) << 15 : 0x29000000 | (o / 4 & 127) << 15) | u << 10 | n << 5 | t);
    }

    void br(int n) { w(0xd61f0000 | n << 5); }

    void blr(int n) { w(0xd63f0000 | n << 5); }

    void ret() { w(0xd65f03c0); }

    void b(const u32 *t) { w(0x14000000 | ((u32)(t - pc) & 0x3ffffff)); }

    // forward branches, filled in later
    u32 *bcc(int cc) {
        w(0x54000000 | cc);
        return pc - 1;
    }

    u32 *cbz(int r, bool q = false) {
        w(0x34000000 | X(q) | r);
        return pc - 1;
    }

    u32 *cbnz(int r) {
        w(0x35000000 | r);
        return pc - 1;
    }

    void land_(u32 *at) { *at |= ((u32)(pc - at) & 0x7ffff) << 5; }

    std::vector<std::pair<u32 *, u64>> lits;

    void lit(int t, u64 v) {
        lits.push_back({pc, v});
        w(0x58000000 | t);
    }

    void litDone() {
        if ((uintptr_t)pc & 4) w(0xd503201f);
        std::unordered_map<u64, u32 *> at;
        for (auto &[p, v] : lits) {
            u32 *&q = at[v];
            if (!q) {
                q = pc;
                memcpy(pc, &v, 8);
                pc += 2;
            }
            *p |= ((u32)(q - p) & 0x7ffff) << 5;
        }
        lits.clear();
    }

    enum { EQ, NE, CS_, CC, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL };

    // ---- the state of the block being translated
    Block *cur;
    int kind, count;
    bool plain, big, pm, ssBig;
    u32 csBase, csLim, ip, at; // at: eip of the instruction

    struct Side {
        u32 *from;
        int kind, count;
        bool plain, interp;
        u32 eip;
    };

    std::vector<Side> sides;

    struct Ins {
        int op, z, v, seg, rep, mod, reg, rm, eseg, b1, ix, sc;
        bool o32, a32;
        u32 disp, imm, imm2;
    } i;

    bool got;

    u32 rdc(int z) {
        u32 l = csBase + ip;
        if (ip > csLim || csLim - ip < (u32)z - 1 || l >= c.mem.size() || c.mem.size() - l < (u32)z) {
            got = false;
            return 0;
        }
        u32 v = 0;
        memcpy(&v, &c.mem[l], z);
        ip += z;
        return v;
    }

    void sideAt(u32 *from) { sides.push_back({from, kind, count, plain, true, at}); }

    void sideIf(int cc) { sideAt(bcc(cc)); }

    void entry();
    void sync();
    u32 ctx();
    Block *make(u32 eip);
    bool decode();
    int gen();
    void finish(Block *b);
    void drop(Block *b);
    void flush();
    void run(u64 n);
    void runCheck(Block *b, u64 left);

    // ---- flags
    void set(int k, int z, bool p = false) {
        kind = k | z << 4;
        plain = p;
    }

    void carry() { // the carry flag into w11
        int k = kind & 15, z = kind >> 4, t = 8 * z - 1;
        switch (k) {
        case KFl: andrun(11, 13, 0, 1); break;
        case KAdd:
            if (plain) {
                cmp(10, 8);
                cset(11, CC);
            } else {
                land(16, 8, 9);
                lor(17, 8, 9);
                lbic(17, 17, 10);
                lor(16, 16, 17);
                ubfx(11, 16, t, 1);
            }
            break;
        case KSub:
            if (plain) {
                cmp(8, 9);
                cset(11, CC);
            } else {
                lbic(16, 9, 8);
                lorn(17, 9, 8);
                land(17, 17, 10);
                lor(16, 16, 17);
                ubfx(11, 16, t, 1);
            }
            break;
        case KLogic: movi(11, 0); break;
        case KShl:
            shv(0, 16, 8, 9, true);
            lsrq(16, 16, 8 * z);
            andrun(11, 16, 0, 1);
            break;
        case KShr:
            subi(16, 9, 1);
            shv(1, 16, 8, 16, true);
            andrun(11, 16, 0, 1);
            break;
        case KSar:
            subi(16, 9, 1);
            sxr(17, 8, z);
            shv(2, 16, 17, 16, false);
            andrun(11, 16, 0, 1);
            break;
        default: break;
        } // inc, dec, mul and what comes from another block: w11 is right already
    }

    void leaveFlags() {
        carry();
        if ((kind & 15) != KRt) movi(12, kind);
    }

    void toReg() {
        leaveFlags();
        set(KRt, 0);
    } // from here on the kind is known only while running

    void call(void *f) { // f(Cpu, w1...); keeps everything but x0-x7 and x15-x17
        stp(8, 9, 19, OFF(jf));
        stp(10, 11, 19, OFF(jf) + 8);
        stp(12, 13, 19, OFF(jf) + 16);
        stx(14, 19, OFF(jbud));
        movr(0, 19, true);
        lit(16, (u64)f);
        blr(16);
        ldp(8, 9, 19, OFF(jf));
        ldp(10, 11, 19, OFF(jf) + 8);
        ldp(12, 13, 19, OFF(jf) + 16);
        ldx(14, 19, OFF(jbud));
    }

    static u32 hFlags(Cpu *c) { return lazy(c->jf[4], c->jf[0], c->jf[1], c->jf[2], c->jf[3], c->jf[5]); }

    void real() { // all flags into w13
        int k = kind & 15, z = kind >> 4, t = 8 * z - 1;
        if (k == KFl) return;
        if (k == KRt) {
            call((void *)hFlags);
            movr(13, 0);
            set(KFl, 0);
            return;
        }
        carry();
        movi(0, 0xffffffff ^ (CF | PF | AF | ZF | SF | OF));
        land(13, 13, 0);
        lor(13, 13, 11);
        cmpi(10, 0);
        cset(0, EQ);
        lor(13, 13, 0, 6);
        ubfx(0, 10, t, 1);
        lor(13, 13, 0, 7);
        lxorR(0, 10, 10, 4);
        lxorR(0, 0, 0, 2);
        lxorR(0, 0, 0, 1);
        xorbit(0, 0, 0);
        andrun(0, 0, 0, 1);
        lor(13, 13, 0, 2);
        if (k == KAdd || k == KInc || k == KSub || k == KDec) {
            lxor(0, 8, 9);
            lxor(1, 8, 10);
            lxor(2, 0, 10);
            andrun(2, 2, 4, 1);
            lor(13, 13, 2); // AF
            if (k == KAdd || k == KInc) {
                lxor(2, 9, 10);
                land(1, 1, 2);
            } else
                land(1, 1, 0);
            ubfx(1, 1, t, 1);
            lor(13, 13, 1, 11);
        } else if (k == KShl) {
            ubfx(0, 10, t, 1);
            lxor(0, 0, 11);
            lor(13, 13, 0, 11);
        } else if (k == KShr) {
            ubfx(0, 8, t, 1);
            lor(13, 13, 0, 11);
        } else if (k == KMul)
            lor(13, 13, 11, 11);
        set(KFl, 0);
    }

    int cond(int cc) { // makes the ARM flags, gives the ARM condition for the 386 condition cc
        int k = kind & 15, z = kind >> 4, s = 32 - 8 * z, n = cc & 1;
        auto r = [&](int a) {
            return a ^ n;
        };
        auto shifted = [&](bool neg) {
            int m = 8;
            if (s) {
                lsl(0, 8, s);
                m = 0;
            }
            if (neg)
                cmn(m, 9, s);
            else
                cmp(m, 9, s);
        };
        if (k != KFl && k != KRt) switch (cc >> 1) {
            case 2: cmpi(10, 0); return r(EQ);
            case 4:
                if (z == 4)
                    cmpi(10, 0);
                else {
                    lsl(0, 10, s);
                    cmpi(0, 0);
                }
                return r(MI);
            case 1:
                if (k == KSub && plain) {
                    cmp(8, 9);
                    return r(CC);
                }
                carry();
                cmpi(11, 0);
                return r(NE);
            case 3:
                if (k == KSub && plain) {
                    cmp(8, 9);
                    return r(LS);
                }
                if (k == KLogic) {
                    cmpi(10, 0);
                    return r(EQ);
                }
                break;
            case 6:
            case 7:
                if (k == KLogic) {
                    if (z == 4)
                        cmpi(10, 0);
                    else {
                        lsl(0, 10, s);
                        cmpi(0, 0);
                    }
                    return r(cc >> 1 == 6 ? LT : LE);
                }
                if (((k == KSub || k == KAdd) && plain) || k == KInc || k == KDec) {
                    shifted(k == KAdd || k == KInc);
                    return r(cc >> 1 == 6 ? LT : LE);
                }
                break;
            case 0:
                if (((k == KSub || k == KAdd) && plain) || k == KInc || k == KDec) {
                    shifted(k == KAdd || k == KInc);
                    return r(VS);
                }
                break;
            }
        if (k == KRt && cc >> 1 == 1) {
            cmpi(11, 0);
            return r(NE);
        }
        real();
        switch (cc >> 1) {
        case 0: tst(13, 11); break;
        case 1: tst(13, 0); break;
        case 2: tst(13, 6); break;
        case 4: tst(13, 7); break;
        case 5: tst(13, 2); break;
        case 3:
            lxorR(0, 13, 13, 6);
            land(1, 13, 13);
            w(0x2a400000 | 13 << 16 | 6 << 10 | 1 << 5 | 0);
            tst(0, 0);
            break;
        case 6:
            lxorR(0, 13, 13, 4);
            tst(0, 7);
            break;
        case 7:
            lxorR(0, 13, 13, 4);
            w(0x2a400000 | 13 << 16 | 0 << 10 | 31 << 5 | 1);
            lsl(1, 1, 1);
            lor(0, 0, 1);
            tst(0, 7);
            break;
        }
        return r(NE);
    }

    // ---- registers and memory
    static int R(int i) { return 20 + i; }

    void getr(int d, int i, int z) {
        if (z == 1)
            ubfx(d, R(i & 3), i > 3 ? 8 : 0, 8);
        else
            zx(d, R(i), z);
    }

    void putr(int i, int z, int n) {
        if (z == 1)
            bfi(R(i & 3), n, i > 3 ? 8 : 0, 8);
        else if (z == 2)
            bfi(R(i), n, 0, 16);
        else
            movr(R(i), n);
    }

    void ea() { // the offset into w0
        if (i.b1 < 0 && i.ix < 0) {
            movi(0, i.a32 ? i.disp : i.disp & 0xffff);
            return;
        }
        int a = i.b1 >= 0 ? R(i.b1) : -1;
        if (i.ix >= 0) {
            if (a < 0)
                lsl(0, R(i.ix), i.sc);
            else
                add(0, a, R(i.ix), i.sc);
            a = 0;
        }
        if (i.disp) {
            addv(0, a, i.disp);
            a = 0;
        }
        if (!i.a32)
            ubfx(0, a, 0, 16);
        else
            movr(0, a);
    }

    void check(int g, int z,
        bool wr) { // offset in w0: its host address into x15, or out of the block; keeps w0, w1, w6, w7
        ldp(2, 3, 19, OFF(fast) + g * 24, true);
        if (wr) ldx(3, 19, OFF(fast) + g * 24 + 16);
        if (z > 1) {
            addi(4, 0, z - 1, true);
            cmp(4, 3, 0, true);
        } else
            cmp(0, 3, 0, true);
        sideIf(GT);
        add(15, 2, 0, 0, true);
        if (wr) {
            lsrq(5, 15, 4);
            ldbx(5, 28, 5);
            sideAt(cbnz(5));
        }
    }

    void load(int d, int z) {
        if (i.mod == 3)
            getr(d, i.rm, z);
        else {
            ea();
            check(i.eseg, z, false);
            ld(z, d, 15);
        }
    } // modrm operand

    void pushw(int z) { // w1; keeps w6, w7
        subi(0, R(SP), z);
        if (!ssBig) ubfx(0, 0, 0, 16);
        check(SS, z, true);
        st(z, 1, 15);
        if (ssBig)
            movr(R(SP), 0);
        else
            bfi(R(SP), 0, 0, 16);
    }

    void peekw(int d, int z, int dist = 0) {
        int a = R(SP);
        if (dist) {
            addi(0, a, dist);
            a = 0;
        }
        if (!ssBig)
            ubfx(0, a, 0, 16);
        else
            movr(0, a);
        check(SS, z, false);
        ld(z, d, 15);
    }

    void dropw(u32 n) {
        if (ssBig)
            addv(R(SP), R(SP), n);
        else {
            addv(0, R(SP), n);
            bfi(R(SP), 0, 0, 16);
        }
    }

    // ---- ways out
    void spend(int n) {
        if (n) subi(14, 14, n, true);
    }

    void outDirect(u32 eip, bool interp, int n) {
        Exit *e = new Exit{nullptr, eip, interp, nullptr};
        e->code = direct;
        cur->exits.push_back(e);
        leaveFlags();
        spend(n);
        lit(16, (u64)e);
        if (interp)
            b(direct);
        else {
            ldx(17, 16, 0);
            br(17);
        }
    }

    void outIndirect(int n) {
        movr(6, 0);
        leaveFlags();
        movr(0, 6);
        spend(n);
        b(lookup);
    } // eip in w0

    void branchTo(u32 *from, u32 eip) { sides.push_back({from, kind, count + 1, plain, false, eip}); }

    void alu(int op, int z);
    void shifts(int z, bool byCl, u32 n);

    static u32 hSeg(Cpu *c, u32 g, u32 sel);
    static u32 hJmp(Cpu *c, u32 sel, u32 off);
    static u32 hStr(Cpu *c, u32 how);
    static u32 hCall(Cpu *c, u32 sel, u32 off, u32 v, u32 back, u32 sp);
    static u32 hRet(Cpu *c, u32 v, u32 n, u32 sp);

    void sideZero() { sideAt(cbz(0)); }
};

static void fastSeg(Cpu &c, int g) {
    Seg &q = c.s[g];
    auto &f = c.fast[g];
    u32 n = c.mem.size();
    f.hp = c.mem.data() + q.base;
    f.rl = f.wl = -1;
    if (!q.ok || (q.acc & 0x1c) == 0x14 || q.base >= n) return;
    s64 l = std::min<s64>(q.limit, (s64)n - 1 - q.base);
    if (q.base < 0xa0000)
        l = std::min<s64>(l, 0x9ffff - q.base);
    else if (q.base < 0xb0000)
        return;
    f.rl = l;
    if (!(c.pm && ((q.acc & 8) || !(q.acc & 2)))) f.wl = l;
}

static bool same(const Seg &a, const Seg &b) {
    return a.base == b.base && a.limit == b.limit && a.acc == b.acc && a.big == b.big && a.ok == b.ok;
}

u32 Jit::hSeg(Cpu *c, u32 g, u32 sel) {
    try {
        c->loadSeg(g, sel);
    } catch (Fault) {
        return 0;
    }
    c->jit->seen[g] = c->s[g];
    fastSeg(*c, g);
    if (g == SS) {
        c->shadow = true;
        c->jctx = c->jit->ctx();
    }
    return 1;
}

static bool stackOk(Cpu *c, s64 lo, int n,
    bool wr) { // all of it plain memory: then nothing happens twice if the interpreter takes over
    u32 m = c->s[SS].big ? 0xffffffff : 0xffff;
    auto &f = c->fast[SS];
    lo &= m;
    return lo + n - 1 <= (wr ? f.wl : f.rl) && lo + n - 1 <= m;
}

u32 Jit::hCall(Cpu *c, u32 sel, u32 off, u32 v, u32 back, u32 sp) {
    if (!stackOk(c, (s64)sp - 2 * v, 2 * v, true)) return 0;
    c->r[SP] = sp;
    try {
        Seg n = c->codeSeg(sel);
        if (off > n.limit) return 0;
        c->push(v, c->s[CS].sel);
        c->push(v, back);
        c->s[CS] = n;
    } catch (Fault) {
        return 0;
    }
    c->eip = off;
    c->jit->seen[CS] = c->s[CS];
    fastSeg(*c, CS);
    c->jctx = c->jit->ctx();
    return 1;
}

u32 Jit::hJmp(Cpu *c, u32 sel, u32 off) {
    try {
        c->farJump(sel, off);
    } catch (Fault) {
        return 0;
    }
    c->jit->seen[CS] = c->s[CS];
    fastSeg(*c, CS);
    c->jctx = c->jit->ctx();
    return 1;
}

// a string instruction in one go, when all of it is plain memory without translated code and goes upwards; else 0 and nothing done
u32 Jit::hStr(Cpu *c, u32 how) {
    int op = how & 0xfe, z = how >> 8 & 7, src = how >> 12 & 7, rep = how >> 16;
    u32 am = how & 0x800 ? 0xffffffff : 0xffff;
    if (c->jf[5] & DF) return 0;
    u32 n = rep ? c->r[CX] & am : 1, si = c->r[SI] & am, di = c->r[DI] & am;
    if (n > 65536) return 0;
    if (!n) return 1;
    u32 len = n * z;
    auto &S = c->fast[src], &D = c->fast[ES];
    auto room = [&](u32 o, s64 top) {
        return (s64)o + z <= std::min<s64>(top, am) + 1 ? (std::min<s64>(top, am) + 1 - o) / z : 0;
    };
    auto step = [&](int i, u32 by) {
        c->r[i] = (c->r[i] & ~am) | ((c->r[i] + by) & am);
    };
    bool rs = op != 0xaa && op != 0xae;
    if (op == 0xa4 || op == 0xaa) {
        if (room(di, D.wl) < n || (rs && room(si, S.rl) < n)) return 0;
        u8 *d = D.hp + di;
        const u8 *q = S.hp + si;
        u32 l = d - c->mem.data();
        for (u32 g = l >> 4, e = (l + len - 1) >> 4; g <= e; g++)
            if (c->cmap[g]) return 0;
        if (rs) {
            if (d > q && d < q + len) {
                for (u32 k = 0; k < len; k += z) {
                    u32 v = 0;
                    memcpy(&v, q + k, z);
                    memcpy(d + k, &v, z);
                }
            } else
                memmove(d, q, len);
            step(SI, len);
        } else {
            u32 v = c->r[AX];
            if (z == 1)
                memset(d, v, len);
            else if (z == 2)
                for (u32 k = 0; k < len; k += 2) memcpy(d + k, &v, 2);
            else
                for (u32 k = 0; k < len; k += 4) memcpy(d + k, &v, 4);
        }
        step(DI, len);
        if (rep) step(CX, -n);
        return 1;
    }
    u32 most = std::min<s64>(n, std::min<s64>(room(di, D.rl), rs ? room(si, S.rl) : n)), k = 0,
        a = c->reg(AX, z) & msk(z), b = 0;
    const u8 *d = D.hp + di, *q = S.hp + si;
    bool out = false;
    while (k < most && !out) {
        b = 0;
        memcpy(&b, d + k * z, z);
        if (rs) {
            a = 0;
            memcpy(&a, q + k * z, z);
        }
        k++;
        out = !rep || (rep == 0xf3) != (a == b);
    }
    if (!out && k < n) return 0;
    c->jf[5] = lazy(KSub | z << 4, a, b, (a - b) & msk(z), 0, c->jf[5]);
    if (rs) step(SI, k * z);
    step(DI, k * z);
    if (rep) step(CX, -k);
    return 1;
}

u32 Jit::hRet(Cpu *c, u32 v, u32 n, u32 sp) {
    if (!stackOk(c, sp, 2 * v, false)) return 0;
    c->r[SP] = sp;
    try {
        u32 o = c->peek(v, 0);
        u16 q = c->peek(v, v);
        c->farJump(q, o);
    } catch (Fault) {
        return 0;
    }
    c->drop(2 * v + n);
    c->jit->seen[CS] = c->s[CS];
    fastSeg(*c, CS);
    c->jctx = c->jit->ctx();
    return 1;
}

// ---- translating one instruction
bool Jit::decode() {
    i = {};
    i.seg = -1;
    i.o32 = i.a32 = big;
    got = true;
    int op;
    for (;;) {
        op = rdc(1);
        if (!got) return false;
        switch (op) {
        case 0x26: i.seg = ES; continue;
        case 0x2e: i.seg = CS; continue;
        case 0x36: i.seg = SS; continue;
        case 0x3e: i.seg = DS; continue;
        case 0x64: i.seg = FS; continue;
        case 0x65: i.seg = GS; continue;
        case 0x66: i.o32 = !big; continue;
        case 0x67: i.a32 = !big; continue;
        case 0xf0: continue;
        case 0xf2:
        case 0xf3: i.rep = op; continue;
        }
        break;
    }
    if (op == 0x0f) {
        op = 0x100 | rdc(1);
    }
    i.op = op;
    i.v = i.o32 ? 4 : 2;
    i.z = op & 1 ? i.v : 1;
    int v = i.v, z = i.z;
    bool m = false;
    int im = 0;
    if (op < 0x40) {
        if ((op & 7) < 4)
            m = true;
        else if ((op & 7) < 6)
            im = z;
    } else if (op < 0x100)
        switch (op) {
        case 0x62:
        case 0x63:
        case 0x84 ... 0x8f:
        case 0xc4:
        case 0xc5:
        case 0xd0 ... 0xd3:
        case 0xd8 ... 0xdf:
        case 0xfe:
        case 0xff: m = true; break;
        case 0x69:
        case 0x81:
        case 0xc7:
            m = true;
            im = v;
            break;
        case 0x6b:
        case 0x80:
        case 0x82:
        case 0x83:
        case 0xc0:
        case 0xc1:
        case 0xc6:
            m = true;
            im = 1;
            break;
        case 0x68:
        case 0xa9:
        case 0xb8 ... 0xbf:
        case 0xe8:
        case 0xe9: im = v; break;
        case 0x6a:
        case 0x70 ... 0x7f:
        case 0xa8:
        case 0xb0 ... 0xb7:
        case 0xe0 ... 0xe3:
        case 0xeb: im = 1; break;
        case 0xa0 ... 0xa3: im = i.a32 ? 4 : 2; break;
        case 0xc2:
        case 0xca: im = 2; break;
        case 0x9a:
        case 0xea: im = v; break;
        case 0xf6:
        case 0xf7: m = true; break;
        case 0xc8: im = 2; break;
        }
    else if ((op & 0xf0) == 0x80)
        im = v;
    else if ((op & 0xf0) == 0x90 || op == 0x1af || (op >= 0x1b4 && op <= 0x1b7) || op == 0x1be || op == 0x1bf)
        m = true;
    i.b1 = i.ix = -1;
    if (m) {
        u32 q = rdc(1);
        i.mod = q >> 6;
        i.reg = q >> 3 & 7;
        i.rm = q & 7;
        int g = DS;
        if (i.mod != 3) {
            if (!i.a32) {
                static const s8 B[8] = {BX, BX, BP, BP, SI, DI, BP, BX},
                                I[8] = {SI, DI, SI, DI, -1, -1, -1, -1};
                i.b1 = B[i.rm];
                i.ix = I[i.rm];
                if (i.rm == 6 && !i.mod) {
                    i.b1 = -1;
                    i.disp = rdc(2);
                } else if (i.b1 == BP)
                    g = SS;
                if (i.mod == 1)
                    i.disp = (s8)rdc(1);
                else if (i.mod == 2)
                    i.disp = (s16)rdc(2);
            } else {
                int bs = i.rm;
                if (bs == 4) {
                    u32 s = rdc(1);
                    i.sc = s >> 6;
                    i.ix = s >> 3 & 7;
                    if (i.ix == 4) i.ix = -1;
                    bs = s & 7;
                }
                if (bs == 5 && !i.mod)
                    i.disp = rdc(4);
                else {
                    i.b1 = bs;
                    if (bs == 4 || bs == 5) g = SS;
                }
                if (i.mod == 1)
                    i.disp = (s8)rdc(1);
                else if (i.mod == 2)
                    i.disp = rdc(4);
            }
        }
        i.eseg = i.seg >= 0 ? i.seg : g;
        if ((op == 0xf6 || op == 0xf7) && i.reg < 2) im = z;
    }
    if (im) i.imm = rdc(im);
    if (op == 0x9a || op == 0xea) i.imm2 = rdc(2);
    if (op == 0xc8) i.imm2 = rdc(1);
    return got;
}

void Jit::alu(int op, int z) { // a in w1, b in w2; result in w10, flags stay lazy
    if (op == 2 || op == 3) carry();
    movr(8, 1);
    movr(9, 2);
    switch (op) {
    case 0: add(10, 1, 2); break;
    case 2:
        add(10, 1, 2);
        add(10, 10, 11);
        break;
    case 3:
        sub(10, 1, 2);
        sub(10, 10, 11);
        break;
    case 5:
    case 7: sub(10, 1, 2); break;
    case 1: lor(10, 1, 2); break;
    case 4: land(10, 1, 2); break;
    case 6: lxor(10, 1, 2); break;
    }
    if (z < 4 && op != 1 && op != 4 && op != 6) zx(10, 10, z);
    set(op == 0 || op == 2 ? KAdd : op == 3 || op == 5 || op == 7 ? KSub : KLogic, z, op != 2 && op != 3);
}

void Jit::shifts(int z, bool byCl, u32 n) { // i.reg: which; the operand is the modrm one
    int op = i.reg, bits = 8 * z;
    bool m = i.mod != 3;
    auto store = [&] {
        if (m)
            st(z, 10, 15);
        else
            putr(i.rm, z, 10);
    };
    if (op < 4) real(); // first: it may call
    if (m) {
        ea();
        check(i.eseg, z, true);
        ld(z, 1, 15);
    } else
        getr(1, i.rm, z);
    u32 *none = nullptr;
    if (byCl) {
        toReg();
        andrun(6, R(CX), 0, 5);
        none = cbz(6);
    }
    if (op >= 4) {
        movr(8, 1);
        if (byCl)
            movr(9, 6);
        else
            movi(9, n);
        if (op == 7) {
            sxr(2, 1, z);
            if (z == 4)
                sxq(2, 1, 32);
            else
                sxq(2, 2, 32);
            shv(2, 10, 2, 9, true);
        } else
            shv(op == 5 ? 1 : 0, 10, 8, 9, true);
        zx(10, 10, z);
        set(op == 7 ? KSar : op == 5 ? KShr : KShl, z);
        store();
        if (byCl) {
            toReg();
            land_(none);
        }
        return;
    }
    // rotations change only carry and overflow
    if (op == 2) {
        andrun(3, 13, 0, 1);
        lsl(10, 1, 1);
        lor(10, 10, 3);
        ubfx(3, 1, bits - 1, 1);
        zx(10, 10, z);
        ubfx(4, 10, bits - 1, 1);
        lxor(4, 4, 3);
    } else if (op == 3) {
        andrun(3, 13, 0, 1);
        ubfx(4, 1, bits - 1, 1);
        lxor(4, 4, 3);
        lsr(10, 1, 1);
        lor(10, 10, 3, bits - 1);
        andrun(3, 1, 0, 1);
    } else {
        int k = n % bits;
        if (!k)
            movr(10, 1);
        else {
            if (op == 1) k = bits - k;
            lsl(10, 1, k);
            w(0x2a400000 | 1 << 16 | (bits - k) << 10 | 10 << 5 | 10);
            zx(10, 10, z);
        }
        if (op == 0) {
            andrun(3, 10, 0, 1);
            ubfx(4, 10, bits - 1, 1);
            lxor(4, 4, 3);
        } else {
            ubfx(3, 10, bits - 1, 1);
            ubfx(4, 10, bits - 2, 1);
            lxor(4, 4, 3);
        }
    }
    bfi(13, 3, 0, 1);
    bfi(13, 4, 11, 1);
    store();
}

// 0: the interpreter must do it; 1: done; 2: done and the block ends here
int Jit::gen() {
    int op = i.op, z = i.z, v = i.v;
    bool m = i.mod != 3;
    u32 next = ip, imm = i.imm;
    auto target = [&](s32 d) {
        u32 t = next + d;
        return i.o32 ? t : t & 0xffff;
    };
    if (op < 0x40 && (op & 7) < 6) {
        int k = op >> 3;
        switch (op & 7) {
        case 0:
        case 1:
            if (m) {
                ea();
                check(i.eseg, z, k != 7);
                ld(z, 1, 15);
            } else
                getr(1, i.rm, z);
            getr(2, i.reg, z);
            alu(k, z);
            if (k != 7) {
                if (m)
                    st(z, 10, 15);
                else
                    putr(i.rm, z, 10);
            }
            return 1;
        case 2:
        case 3:
            load(2, z);
            getr(1, i.reg, z);
            alu(k, z);
            if (k != 7) putr(i.reg, z, 10);
            return 1;
        default:
            getr(1, AX, z);
            movi(2, imm);
            alu(k, z);
            if (k != 7) putr(AX, z, 10);
            return 1;
        }
    }
    if (op >= 0x40 && op < 0x50) {
        int r = op & 7;
        carry();
        bool d = op & 8;
        getr(8, r, v);
        movi(9, 1);
        if (d)
            subi(10, 8, 1);
        else
            addi(10, 8, 1);
        zx(10, 10, v);
        set(d ? KDec : KInc, v);
        putr(r, v, 10);
        return 1;
    }
    if (op >= 0x50 && op < 0x58) {
        getr(1, op & 7, v);
        pushw(v);
        return 1;
    }
    if (op >= 0x58 && op < 0x60) {
        peekw(1, v);
        dropw(v);
        putr(op & 7, v, 1);
        return 1;
    }
    if ((op >= 0x70 && op < 0x80) || (op & 0x1f0) == 0x180) {
        u32 t = target(op < 0x100 ? (s8)imm : sx(imm, v));
        if (t > csLim) return 0;
        int cc = cond(op & 15);
        branchTo(bcc(cc), t);
        return 1;
    }
    if (op >= 0x91 && op < 0x98) {
        getr(1, AX, v);
        getr(2, op & 7, v);
        putr(AX, v, 2);
        putr(op & 7, v, 1);
        return 1;
    }
    if (op >= 0xb0 && op < 0xb8) {
        movi(1, imm);
        putr(op & 7, 1, 1);
        return 1;
    }
    if (op >= 0xb8 && op < 0xc0) {
        if (v == 4)
            movi(R(op & 7), imm);
        else {
            movi(1, imm);
            putr(op & 7, 2, 1);
        }
        return 1;
    }
    if ((op & 0x1f0) == 0x190) {
        int cc = cond(op & 15);
        cset(1, cc);
        if (m) {
            ea();
            check(i.eseg, 1, true);
            st(1, 1, 15);
        } else
            putr(i.rm, 1, 1);
        return 1;
    }
    switch (op) {
    case 0x06:
    case 0x0e:
    case 0x16:
    case 0x1e:
    case 0x1a0:
    case 0x1a8: {
        int g = op == 0x1a0 ? FS : op == 0x1a8 ? GS : op >> 3;
        ld(2, 1, 19, OFF(s) + g * sizeof(Seg));
        pushw(v);
        return 1;
    }
    // a new stack segment ends the block: its size is part of what the next one was translated for
    case 0x17:
        peekw(2, v);
        zx(2, 2, 2);
        movi(1, SS);
        call((void *)hSeg);
        sideZero();
        {
            u32 o = OFF(s) + SS * sizeof(Seg) + offsetof(Seg, big); // SP moves by the size of the new segment
            ld(1, 1, 19, o);
            addi(0, R(SP), v);
            movr(2, R(SP));
            bfi(2, 0, 0, 16);
            cmpi(1, 0);
            csel(R(SP), 0, 2, NE);
        }
        movi(0, next);
        outIndirect(count + 1);
        return 2;
    case 0x07:
    case 0x1f:
    case 0x1a1:
    case 0x1a9:
        peekw(2, v);
        zx(2, 2, 2);
        movi(1, op == 0x1a1 ? FS : op == 0x1a9 ? GS : op >> 3);
        call((void *)hSeg);
        sideZero();
        dropw(v);
        return 1;
    case 0x68:
        movi(1, imm);
        pushw(v);
        return 1;
    case 0x6a:
        movi(1, (u32)(s8)imm & msk(v));
        pushw(v);
        return 1;
    case 0x69:
    case 0x6b:
    case 0x1af: {
        load(1, v);
        sxr(1, 1, v);
        if (op == 0x1af) {
            getr(2, i.reg, v);
            sxr(2, 2, v);
        } else
            movi(2, op == 0x69 ? sx(imm, v) : (s8)imm);
        w(0x9b207c00 | 2 << 16 | 1 << 5 | 3);
        zx(10, 3, v);
        if (v == 4)
            sxq(4, 3, 32);
        else {
            sbfx(4, 3, 0, 16);
            sxq(4, 4, 32);
        }
        cmp(3, 4, 0, true);
        cset(11, NE);
        set(KMul, v);
        putr(i.reg, v, 10);
        return 1;
    }
    case 0x80:
    case 0x81:
    case 0x82:
    case 0x83: {
        int k = i.reg;
        if (m) {
            ea();
            check(i.eseg, z, k != 7);
            ld(z, 1, 15);
        } else
            getr(1, i.rm, z);
        movi(2, (op == 0x81 ? imm : (u32)(s8)imm) & msk(z));
        alu(k, z);
        if (k != 7) {
            if (m)
                st(z, 10, 15);
            else
                putr(i.rm, z, 10);
        }
        return 1;
    }
    case 0x84:
    case 0x85:
        load(1, z);
        getr(2, i.reg, z);
        alu(4, z);
        return 1;
    case 0x86:
    case 0x87:
        if (m) {
            ea();
            check(i.eseg, z, true);
            ld(z, 1, 15);
            getr(2, i.reg, z);
            st(z, 2, 15);
        } else {
            getr(1, i.rm, z);
            getr(2, i.reg, z);
            putr(i.rm, z, 2);
        }
        putr(i.reg, z, 1);
        return 1;
    case 0x88:
    case 0x89:
        getr(1, i.reg, z);
        if (m) {
            ea();
            check(i.eseg, z, true);
            st(z, 1, 15);
        } else
            putr(i.rm, z, 1);
        return 1;
    case 0x8a:
    case 0x8b:
        load(1, z);
        putr(i.reg, z, 1);
        return 1;
    case 0x8c:
        if (i.reg > 5) return 0;
        ld(2, 1, 19, OFF(s) + i.reg * sizeof(Seg));
        if (m) {
            ea();
            check(i.eseg, 2, true);
            st(2, 1, 15);
        } else
            putr(i.rm, v, 1);
        return 1;
    case 0x8d:
        if (!m) return 0;
        ea();
        putr(i.reg, v, 0);
        return 1;
    case 0x8e:
        if (i.reg > 5 || i.reg == CS) return 0;
        load(2, 2);
        movi(1, i.reg);
        call((void *)hSeg);
        sideZero();
        if (i.reg != SS) return 1;
        movi(0, next);
        outIndirect(count + 1);
        return 2;
    case 0x90:
    case 0x9b: return 1;
    case 0x98:
        if (v == 4)
            sbfx(R(AX), R(AX), 0, 16);
        else {
            sbfx(1, R(AX), 0, 8);
            putr(AX, 2, 1);
        }
        return 1;
    case 0x99:
        if (v == 4)
            sbfx(R(DX), R(AX), 31, 1);
        else {
            sbfx(1, R(AX), 15, 1);
            putr(DX, 2, 1);
        }
        return 1;
    case 0x9c:
        real();
        andrun(1, 13, 0, 15);
        orbit(1, 1, 1);
        if (pm) {
            orbit(1, 1, 12);
            orbit(1, 1, 13);
        }
        pushw(v);
        return 1;
    case 0x9f:
        real();
        movi(1, 0xd5);
        land(1, 13, 1);
        orbit(1, 1, 1);
        putr(4, 1, 1);
        return 1;
    case 0x9e:
        real();
        movi(1, 0xd5);
        lbic(13, 13, 1);
        getr(2, 4, 1);
        land(2, 2, 1);
        lor(13, 13, 2);
        orbit(13, 13, 1);
        return 1;
    case 0xa0:
    case 0xa1:
        movi(0, imm);
        check(i.seg >= 0 ? i.seg : DS, z, false);
        ld(z, 1, 15);
        putr(AX, z, 1);
        return 1;
    case 0xa2:
    case 0xa3:
        movi(0, imm);
        check(i.seg >= 0 ? i.seg : DS, z, true);
        getr(1, AX, z);
        st(z, 1, 15);
        return 1;
    case 0xa4:
    case 0xa5:
    case 0xaa:
    case 0xab:
    case 0xac:
    case 0xad: {
        if (i.rep) {
            if (op >= 0xac) return 0;
            goto str;
        }
        bool rdm = op < 0xaa || op > 0xab, wrm = op < 0xac;
        int a = i.a32 ? 4 : 2;
        if (rdm) {
            zx(0, R(SI), a);
            check(i.seg >= 0 ? i.seg : DS, z, false);
            ld(z, 1, 15);
        } else
            getr(1, AX, z);
        if (wrm) {
            zx(0, R(DI), a);
            check(ES, z, true);
            st(z, 1, 15);
        } else
            putr(AX, z, 1);
        movi(2, z);
        movi(3, (u32)-z);
        tst(13, 10);
        csel(2, 3, 2, NE);
        if (rdm) {
            add(3, R(SI), 2);
            putr(SI, a, 3);
        }
        if (wrm) {
            add(3, R(DI), 2);
            putr(DI, a, 3);
        }
        return 1;
    }
    case 0xa6:
    case 0xa7:
    case 0xae:
    case 0xaf:
        real();
    str:
        for (int k = 0; k < 8; k += 2) stp(20 + k, 21 + k, 19, OFF(r) + 4 * k);
        movi(1, (op & 0xff) | z << 8 | (i.a32 ? 0x800 : 0) | (i.seg >= 0 ? i.seg : DS) << 12 | i.rep << 16);
        call((void *)hStr);
        sideZero();
        ldp(20, 21, 19, OFF(r));
        ldp(26, 27, 19, OFF(r) + 24);
        return 1;
    case 0x8f:
        if (m && i.a32 && i.b1 == SP) return 0;
        peekw(6, v);
        if (m) {
            ea();
            check(i.eseg, v, true);
            st(v, 6, 15);
            dropw(v);
        } else {
            dropw(v);
            putr(i.rm, v, 6);
        }
        return 1;
    case 0x9d:
        real();
        peekw(1, v);
        dropw(v);
        movi(2, 0xfd5);
        lbic(13, 13, 2);
        land(1, 1, 2);
        lor(13, 13, 1);
        orbit(13, 13, 1); // interrupts may be on now: back to run()
        leaveFlags();
        movi(0, next);
        st(4, 0, 19, OFF(eip));
        spend(count + 1);
        b(leave);
        return 2;
    case 0xea:
        movi(1, i.imm2);
        movi(2, imm);
        call((void *)hJmp);
        sideZero();
        ld(4, 0, 19, OFF(eip));
        outIndirect(count + 1);
        return 2;
    case 0xa8:
    case 0xa9:
        getr(1, AX, z);
        movi(2, imm);
        alu(4, z);
        return 1;
    case 0xc0:
    case 0xc1:
    case 0xd0:
    case 0xd1: {
        u32 n = op < 0xd0 ? imm & 31 : 1;
        if (!n) return 0;
        if ((i.reg == 2 || i.reg == 3) && n != 1) return 0;
        shifts(z, false, n);
        return 1;
    }
    case 0xd2:
    case 0xd3:
        if (i.reg < 4) return 0;
        shifts(z, true, 0);
        return 1;
    case 0xc2:
    case 0xc3:
        peekw(6, v);
        if (csLim < 0xffff || v == 4) {
            movi(1, csLim);
            cmp(6, 1);
            sideIf(HI);
        }
        dropw(v + (op == 0xc2 ? imm : 0));
        movr(0, 6);
        outIndirect(count + 1);
        return 2;
    case 0xc4:
    case 0xc5:
    case 0x1b4:
    case 0x1b5: {
        if (!m) return 0;
        ea();
        check(i.eseg, v + 2, false);
        ld(v, 6, 15);
        ld(2, 2, 15, v);
        st(4, 6, 19, OFF(eip));
        movi(1, op == 0xc4 ? ES : op == 0xc5 ? DS : op == 0x1b4 ? FS : GS);
        call((void *)hSeg);
        sideZero();
        ld(4, 6, 19, OFF(eip));
        putr(i.reg, v, 6);
        return 1;
    }
    case 0xc6:
    case 0xc7:
        movi(1, imm);
        if (m) {
            ea();
            check(i.eseg, z, true);
            st(z, 1, 15);
        } else
            putr(i.rm, z, 1);
        return 1;
    case 0xc8:
        if (i.imm2 & 31) return 0;
        getr(1, BP, v);
        pushw(v);
        putr(BP, v, R(SP));
        if (ssBig)
            addv(R(SP), R(SP), -imm);
        else {
            addv(0, R(SP), -imm);
            bfi(R(SP), 0, 0, 16);
        }
        return 1;
    case 0xc9:
        if (ssBig)
            movr(0, R(BP));
        else
            ubfx(0, R(BP), 0, 16);
        check(SS, v, false);
        ld(v, 1, 15);
        if (ssBig)
            addi(R(SP), 0, v);
        else {
            addi(0, 0, v);
            bfi(R(SP), 0, 0, 16);
        }
        putr(BP, v, 1);
        return 1;
    case 0x9a:
        movi(1, i.imm2);
        movi(2, imm);
    farcall:
        movi(3, v);
        movi(4, next);
        movr(5, R(SP));
        call((void *)hCall);
        sideZero();
        ld(4, R(SP), 19, OFF(r) + 4 * SP);
        ld(4, 0, 19, OFF(eip));
        outIndirect(count + 1);
        return 2;
    case 0xca:
    case 0xcb:
        movi(1, v);
        movi(2, op == 0xca ? imm : 0);
        movr(3, R(SP));
        call((void *)hRet);
        sideZero();
        ld(4, R(SP), 19, OFF(r) + 4 * SP);
        ld(4, 0, 19, OFF(eip));
        outIndirect(count + 1);
        return 2;
    case 0xd7:
        zx(0, R(BX), i.a32 ? 4 : 2);
        ubfx(1, R(AX), 0, 8);
        add(0, 0, 1);
        if (!i.a32) ubfx(0, 0, 0, 16);
        check(i.seg >= 0 ? i.seg : DS, 1, false);
        ld(1, 1, 15);
        putr(AX, 1, 1);
        return 1;
    case 0xe2: {
        u32 t = target((s8)imm);
        if (t > csLim) return 0;
        int a = i.a32 ? 4 : 2;
        subi(1, R(CX), 1);
        putr(CX, a, 1);
        zx(1, R(CX), a);
        branchTo(cbnz(1), t);
        return 1;
    }
    case 0xe3: {
        u32 t = target((s8)imm);
        if (t > csLim) return 0;
        zx(1, R(CX), i.a32 ? 4 : 2);
        branchTo(cbz(1), t);
        return 1;
    }
    case 0xe8: {
        u32 t = target(sx(imm, v));
        if (t > csLim) return 0;
        movi(1, next & msk(v));
        pushw(v);
        outDirect(t, false, count + 1);
        return 2;
    }
    case 0xe9:
    case 0xeb: {
        u32 t = target(op == 0xeb ? (s8)imm : sx(imm, v));
        if (t > csLim) return 0;
        outDirect(t, false, count + 1);
        return 2;
    }
    case 0xf5:
        real();
        xorbit(13, 13, 0);
        return 1;
    case 0xf8:
        real();
        clrbit(13, 13, 0);
        return 1;
    case 0xf9:
        real();
        orbit(13, 13, 0);
        return 1;
    case 0xfa: clrbit(13, 13, 9); return 1;
    case 0xfc: clrbit(13, 13, 10); return 1;
    case 0xfd: orbit(13, 13, 10); return 1;
    case 0xf6:
    case 0xf7:
        switch (i.reg) {
        case 0:
        case 1:
            load(1, z);
            movi(2, imm);
            alu(4, z);
            return 1;
        case 2:
            if (m) {
                ea();
                check(i.eseg, z, true);
                ld(z, 1, 15);
            } else
                getr(1, i.rm, z);
            lorn(1, 31, 1);
            if (m)
                st(z, 1, 15);
            else
                putr(i.rm, z, 1);
            return 1;
        case 3:
            if (m) {
                ea();
                check(i.eseg, z, true);
                ld(z, 2, 15);
            } else
                getr(2, i.rm, z);
            movi(1, 0);
            alu(5, z);
            if (m)
                st(z, 10, 15);
            else
                putr(i.rm, z, 10);
            return 1;
        case 4:
        case 5:
            load(1, z);
            getr(2, AX, z);
            if (i.reg == 5) {
                sxr(1, 1, z);
                sxr(2, 2, z);
                w(0x9b207c00 | 2 << 16 | 1 << 5 | 3);
            } else
                w(0x9ba07c00 | 2 << 16 | 1 << 5 | 3);
            zx(10, 3, z);
            if (i.reg == 4) {
                lsrq(4, 3, 8 * z);
                w(0xf100001f | 4 << 5);
            } else {
                sxr(4, 3, z);
                sxq(4, 4, 32);
                cmp(3, 4, 0, true);
            }
            cset(11, NE);
            set(KMul, z);
            if (z == 1)
                putr(AX, 2, 3);
            else {
                lsrq(4, 3, 8 * z);
                putr(AX, z, 10);
                putr(DX, z, 4);
            }
            return 1;
        case 6:
            load(1, z);
            sideAt(cbz(1));
            if (z == 1)
                zx(2, R(AX), 2);
            else if (z == 2) {
                zx(2, R(AX), 2);
                bfi(2, R(DX), 16, 16);
            } else {
                movr(2, R(AX));
                lor(2, 2, R(DX), 32, true);
            }
            w(0x9ac00800 | 1 << 16 | 2 << 5 | 3);
            w(0x9b008000 | 1 << 16 | 2 << 10 | 3 << 5 | 4);
            lsrq(5, 3, 8 * z);
            w(0xf100001f | 5 << 5);
            sideIf(NE); // udiv, msub
            if (z == 1) {
                putr(0, 1, 3);
                putr(4, 1, 4);
            } else {
                putr(AX, z, 3);
                putr(DX, z, 4);
            }
            return 1;
        case 7:
            if (z == 4) return 0;
            load(1, z);
            sideAt(cbz(1));
            sxr(1, 1, z);
            if (z == 1)
                sxr(2, R(AX), 2);
            else {
                zx(2, R(AX), 2);
                bfi(2, R(DX), 16, 16);
            }
            sxq(1, 1, 32);
            sxq(2, 2, 32);
            w(0x9ac00c00 | 1 << 16 | 2 << 5 | 3);
            w(0x9b008000 | 1 << 16 | 2 << 10 | 3 << 5 | 4);
            sxq(5, 3, 8 * z);
            cmp(5, 3, 0, true);
            sideIf(NE);
            if (z == 1) {
                putr(0, 1, 3);
                putr(4, 1, 4);
            } else {
                putr(AX, z, 3);
                putr(DX, z, 4);
            }
            return 1;
        }
        return 0;
    case 0xfe:
    case 0xff:
        if (i.reg < 2) {
            if (m) {
                ea();
                check(i.eseg, z, true);
                ld(z, 6, 15);
                movr(7, 15, true);
            } else
                getr(6, i.rm, z);
            carry();
            movr(8, 6);
            movi(9, 1);
            if (i.reg)
                subi(10, 8, 1);
            else
                addi(10, 8, 1);
            zx(10, 10, z);
            set(i.reg ? KDec : KInc, z);
            if (m)
                st(z, 10, 7);
            else
                putr(i.rm, z, 10);
            return 1;
        }
        if (op == 0xfe) return 0;
        if (i.reg == 2 || i.reg == 4) {
            load(6, v);
            if (csLim < 0xffff || v == 4) {
                movi(1, csLim);
                cmp(6, 1);
                sideIf(HI);
            }
            if (i.reg == 2) {
                movi(1, next & msk(v));
                pushw(v);
            }
            movr(0, 6);
            outIndirect(count + 1);
            return 2;
        }
        if (i.reg == 6) {
            load(1, v);
            pushw(v);
            return 1;
        }
        if (i.reg == 3 && m) {
            ea();
            check(i.eseg, v + 2, false);
            ld(v, 2, 15);
            ld(2, 1, 15, v);
            goto farcall;
        }
        return 0;
    case 0x1b6:
        load(1, 1);
        putr(i.reg, v, 1);
        return 1;
    case 0x1b7:
        load(1, 2);
        putr(i.reg, v, 1);
        return 1;
    case 0x1be:
        load(1, 1);
        sxr(1, 1, 1);
        putr(i.reg, v, 1);
        return 1;
    case 0x1bf:
        load(1, 2);
        sxr(1, 1, 2);
        putr(i.reg, v, 1);
        return 1;
    }
    return 0;
}

// ---- blocks
u32 Jit::ctx() { // code segments with the same base, limit and size share translations
    Seg &q = c.s[CS];
    bool sb = c.s[SS].big;
    if (!ctxs.empty()) {
        Ctx &x = ctxs[ctxAt];
        if (same(x.cs, q) && x.pm == c.pm && x.ssBig == sb) goto found;
    }
    {
        auto &l = ctxOf[(u64)q.base << 32 | q.limit];
        for (u32 k : l) {
            Ctx &x = ctxs[k];
            if (x.cs.big == q.big && x.pm == c.pm && x.ssBig == sb) {
                x.cs = q;
                ctxAt = k;
                goto found;
            }
        }
        ctxAt = ctxs.size();
        ctxs.push_back({q, c.pm, sb, ctxAt});
        l.push_back(ctxAt);
    }
found:
    c.jsalt = ctxAt * 0x9e37u;
    return ctxAt;
}

void Jit::sync() { // the interpreter or the host may have changed segments
    bool all = c.pm != seenPm;
    seenPm = c.pm;
    for (int g = 0; g < 6; g++)
        if (all || !same(seen[g], c.s[g])) {
            seen[g] = c.s[g];
            fastSeg(c, g);
        }
    c.jctx = ctx();
}

void Jit::entry() {
    pc = mem;
    u32 *start = pc;
    w(0xa9ba7bfd);
    stp(19, 20, 31, 16, true);
    stp(21, 22, 31, 32, true);
    stp(23, 24, 31, 48, true);
    stp(25, 26, 31, 64, true);
    stp(27, 28, 31, 80, true); // stp x29,x30,[sp,#-96]!
    movr(19, 0, true);
    for (int k = 0; k < 8; k += 2) ldp(20 + k, 21 + k, 19, OFF(r) + 4 * k);
    ldp(8, 9, 19, OFF(jf));
    ldp(10, 11, 19, OFF(jf) + 8);
    ldp(12, 13, 19, OFF(jf) + 16);
    ldx(14, 19, OFF(jbud));
    ldx(28, 19, OFF(jmapb));
    br(1);
    direct = pc;
    stx(16, 19, OFF(jexit));
    leave = pc;
    for (int k = 0; k < 8; k += 2) stp(20 + k, 21 + k, 19, OFF(r) + 4 * k);
    stp(8, 9, 19, OFF(jf));
    stp(10, 11, 19, OFF(jf) + 8);
    stp(12, 13, 19, OFF(jf) + 16);
    stx(14, 19, OFF(jbud));
    ldp(19, 20, 31, 16, true);
    ldp(21, 22, 31, 32, true);
    ldp(23, 24, 31, 48, true);
    ldp(25, 26, 31, 64, true);
    ldp(27, 28, 31, 80, true);
    w(0xa8c67bfd);
    ret();
    lookup = pc;
    ldp(1, 2, 19, OFF(jctx));
    lxor(3, 0, 2);
    andrun(3, 3, 0, 16);
    ldx(7, 19, OFF(jtab));
    add(3, 7, 3, 4, true);
    ldp(4, 5, 3, 0, true);
    lor(6, 0, 1, 32, true);
    cmp(4, 6, 0, true);
    u32 *miss = bcc(NE);
    br(5);
    land_(miss);
    st(4, 0, 19, OFF(eip));
    b(leave);
    while ((uintptr_t)pc & 15) w(0xd503201f);
    body = pc;
    enter = (void (*)(Cpu *, void *))start;
}

Jit::Jit(Cpu &cc, bool chk) : c(cc), both(chk) {
    mem = (u32 *)mmap(
        nullptr, Region, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    if (mem == MAP_FAILED) {
        mem = nullptr;
        return;
    }
    lim = mem + (Region - (1 << 20)) / 4;
    tab.assign(Tab, {~0ull, nullptr});
    empty = tab;
    cold.assign(Tab, 0);
    c.cmap.assign(c.mem.size() / 16 + 1, 0);
    c.jmapb = c.cmap.data() - ((uintptr_t)c.mem.data() >> 4);
    c.jtab = both ? empty.data() : tab.data();
    stats = getenv("JITSTATS");
    pthread_jit_write_protect_np(0);
    entry();
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(mem, (char *)pc - (char *)mem);
}

Block *Jit::make(u32 eip) {
    if (pc >= lim) flush();
    Seg &q = c.s[CS];
    csBase = q.base;
    csLim = q.limit;
    big = q.big;
    pm = c.pm;
    ssBig = c.s[SS].big;
    cur = new Block{(u64)c.jctx << 32 | eip, csBase + eip, 0, 0, nullptr, {}, {}, {}};
    blocks[cur->key] = cur;
    sides.clear();
    count = 0;
    kind = KRt;
    plain = false;
    ip = eip;
    u32 *start = pc, *patch;
    pthread_jit_write_protect_np(0);
    patch = pc;
    w(0);
    u32 *no = bcc(LT);
    bool ended = false;
    auto &s = smc[(u64)csBase + eip];
    while (count < 64 && s < 24 && pc < start + 6000) {
        at = ip;
        u32 *back = pc;
        size_t ns = sides.size(), nl = lits.size(), nx = cur->exits.size();
        int k0 = kind;
        bool p0 = plain;
        cur->pcs.push_back(at);
        int r = decode() ? gen() : 0;
        if (!r) {
            ip = at;
            pc = back;
            sides.resize(ns);
            lits.resize(nl);
            cur->exits.resize(nx);
            kind = k0;
            plain = p0;
            if (stats) why[i.op | (i.op == 0xff || i.op == 0xf7 ? i.reg << 12 : 0) | (i.rep ? 0x10000 : 0)]++;
            if (!count) break;
            outDirect(at, true, count);
            ended = true;
            break;
        }
        count++;
        if (r == 2) {
            ended = true;
            break;
        }
    }
    if (!count) {
        pc = start;
        lits.clear();
        pthread_jit_write_protect_np(1);
        cur->n = 0;
        cur->end = cur->lin + 1;
    } // nothing to translate: one step of the interpreter
    else {
        if (!ended) outDirect(ip, false, count);
        cur->n = count;
        cur->end = csBase + ip;
        *patch = 0xf10001df | count << 10; // cmp x14, #n
        u32 *t = pc;
        land_(no);
        movi(0, eip);
        st(4, 0, 19, OFF(eip));
        b(leave);
        (void)t;
        for (size_t k = 0; k < sides.size(); k++) {
            Side s2 = sides[k];
            land_(s2.from);
            kind = s2.kind;
            plain = s2.plain;
            outDirect(s2.eip, s2.interp, s2.count);
        }
        litDone();
        while ((uintptr_t)pc & 15) w(0xd503201f);
        pthread_jit_write_protect_np(1);
        sys_icache_invalidate(start, (char *)pc - (char *)start);
        cur->code = start;
        nBlocks++;
        nIns += count;
        tab[(eip ^ c.jsalt) & (Tab - 1)] = {cur->key, start};
    }
    // 3 bytes earlier: a write that begins there may reach into the block
    if (cur->code)
        for (u32 g = (cur->lin < 3 ? 0 : cur->lin - 3) >> 4; g <= (cur->end - 1) >> 4; g++) {
            gran[g].push_back(cur);
            c.cmap[g] = 1;
        }
    return cur;
}

void Jit::drop(Block *b) {
    nDrop++;
    for (Exit *e : b->in) {
        e->code = direct;
        e->to = nullptr;
    }
    b->in.clear();
    for (Exit *e : b->exits)
        if (e->to) {
            auto &l = e->to->in;
            for (size_t k = 0; k < l.size(); k++)
                if (l[k] == e) {
                    l[k] = l.back();
                    l.pop_back();
                    break;
                }
            e->to = nullptr;
            e->code = direct;
        }
    for (u32 g = (b->lin < 3 ? 0 : b->lin - 3) >> 4; g <= (b->end - 1) >> 4; g++) {
        auto f = gran.find(g);
        if (f == gran.end()) continue;
        auto &l = f->second;
        for (size_t k = 0; k < l.size(); k++)
            if (l[k] == b) {
                l[k] = l.back();
                l.pop_back();
                break;
            }
        if (l.empty()) {
            gran.erase(f);
            c.cmap[g] = 0;
        }
    }
    Slot &t = tab[((u32)b->key ^ (u32)((b->key >> 32) * 0x9e37u)) & (Tab - 1)];
    if (t.key == b->key) t = {~0ull, nullptr};
    blocks.erase(b->key);
    dead.push_back(b);
} // its code may still be running: freed with the next flush

void Jit::flush() {
    nFlush++;
    for (auto &[k, b] : blocks) dead.push_back(b);
    for (Block *b : dead) {
        for (Exit *e : b->exits) delete e;
        delete b;
    }
    dead.clear();
    blocks.clear();
    for (auto &[g, l] : gran) c.cmap[g] = 0;
    gran.clear();
    std::fill(tab.begin(), tab.end(), Slot{~0ull, nullptr});
    std::fill(cold.begin(), cold.end(), 0);
    pc = body;
}

void Cpu::touched(u32 a, u32 n) {
    Jit &j = *jit;
    std::vector<Block *> hit;
    for (u32 g = a >> 4, e = (a + n - 1) >> 4; g <= e; g++)
        if (cmap[g])
            for (Block *b : j.gran[g])
                if (b->lin < a + n && b->end > a) hit.push_back(b);
    for (Block *b : hit)
        if (j.blocks.count(b->key) && j.blocks[b->key] == b) {
            if (n <= 4) j.smc[b->lin]++;
            j.drop(b);
        }
}

void Cpu::jitOn(bool check) {
    jit = new Jit(*this, check);
    if (!jit->mem) {
        fprintf(stderr, "no memory for translated code: interpreting\n");
        jit = nullptr;
        cmap.clear();
    }
}

void Cpu::runJit(u64 n) {
    jit->run(n);
}

void Jit::run(u64 n) {
    u64 end = c.count + n;
    Exit *from = nullptr;
    while (c.count < end && !c.stop) {
        bool sh = c.shadow;
        if (c.irq && (c.fl & IF) && !sh) {
            c.onIrq();
            from = nullptr;
        }
        c.shadow = false;
        if (sh && c.irq) {
            c.one();
            from = nullptr;
            continue;
        }
        sync();
        Slot &t = tab[(c.eip ^ c.jsalt) & (Tab - 1)];
        u64 key = (u64)c.jctx << 32 | c.eip;
        Block *b = nullptr;
        void *code = nullptr;
        if (t.key == key && !from && !both)
            code = t.code;
        else {
            auto f = blocks.find(key);
            if (f != blocks.end())
                b = f->second;
            else {
                u8 &h = cold[(c.eip ^ c.jsalt) & (Tab - 1)];
                if (++h >= hot || both) {
                    u64 fl = nFlush;
                    b = make(c.eip);
                    if (fl != nFlush) from = nullptr;
                }
            }
            if (b && b->code) {
                code = b->code;
                t = {key, code};
                if (from && !from->to && !both) {
                    from->to = b;
                    from->code = code;
                    b->in.push_back(from);
                }
            }
        }
        from = nullptr;
        if (code && (!b || b->n <= end - c.count)) {
            if (both) {
                runCheck(b, end - c.count);
                continue;
            }
            c.jbud = end - c.count;
            c.jf[4] = KFl;
            c.jf[5] = c.fl;
            c.jf[3] = c.fl & CF;
            c.jexit = nullptr;
            s64 b0 = c.jbud;
            enter(&c, code);
            if (stats) nEnter++;
            c.count += b0 - c.jbud;
            c.fl = lazy(c.jf[4], c.jf[0], c.jf[1], c.jf[2], c.jf[3], c.jf[5]);
            Exit *e = (Exit *)c.jexit;
            if (e) {
                c.eip = e->eip;
                if (!e->interp) {
                    from = e;
                    continue;
                }
            } else if (c.jbud != b0)
                continue; // else: too few instructions left for this block
            if (c.count >= end) break; // the block's own instructions used it up
        }
        if (c.irq && (c.fl & IF) && !c.shadow) continue;
        // cold code: interpret up to the next jump
        for (;;) {
            u32 o = c.eip;
            Seg &q = c.s[CS];
            u32 bs = q.base;
            if (stats) {
                nOne++;
                u32 l = bs + o;
                if (l + 1 < c.mem.size()) {
                    int q = c.mem[l];
                    ran[q == 0x0f || q == 0x66 || q == 0xf2 || q == 0xf3 || q == 0x26 || q == 0xff ||
                                q == 0xf7
                            ? q << 8 | c.mem[l + 1]
                            : q]++;
                }
            }
            c.one();
            if (b || code) break;
            if (c.count >= end || c.stop || c.shadow || q.base != bs || c.eip - o > 15 || c.eip == o ||
                (c.irq && (c.fl & IF)))
                break;
        }
    }
}

void Jit::runCheck(Block *b, u64) {
    std::vector<Snap> sn;
    std::vector<Cpu::Wr> jr;
    auto snap = [&] {
        Snap s;
        memcpy(s.r, c.r, 32);
        s.fl = c.fl;
        s.eip = c.eip;
        sn.push_back(s);
    };
    Seg s0[6], s1[6];
    for (int g = 0; g < 6; g++) s0[g] = c.s[g];
    std::vector<std::array<Seg, 6>> ss;
    auto segs = [&] {
        std::array<Seg, 6> a;
        for (int g = 0; g < 6; g++) a[g] = c.s[g];
        ss.push_back(a);
    };
    snap();
    segs();
    u64 c0 = c.count;
    c.journal = &jr;
    c.quiet = true;
    for (u32 k = 0; k < b->n && c.eip == b->pcs[k] && same(c.s[CS], s0[CS]); k++) {
        c.jstep = k;
        size_t j0 = jr.size();
        try {
            c.snapIp = c.eip;
            c.step();
        } catch (Fault) {
            for (size_t q = jr.size(); q-- > j0;) memcpy(&c.mem[jr[q].a], &jr[q].old, jr[q].z);
            jr.resize(j0);
            break;
        }
        snap();
        segs();
    }
    c.journal = nullptr;
    c.quiet = false;
    for (size_t q = jr.size(); q--;) memcpy(&c.mem[jr[q].a], &jr[q].old, jr[q].z);
    memcpy(c.r, sn[0].r, 32);
    c.fl = sn[0].fl;
    c.eip = sn[0].eip;
    for (int g = 0; g < 6; g++) c.s[g] = s0[g];
    c.shadow = false;
    sync();
    c.jbud = b->n;
    c.jf[4] = KFl;
    c.jf[5] = c.fl;
    c.jf[3] = c.fl & CF;
    c.jexit = nullptr;
    enter(&c, b->code);
    u32 did = b->n - c.jbud;
    c.count = c0 + did;
    u32 kd = c.jf[4];
    c.fl = lazy(c.jf[4], c.jf[0], c.jf[1], c.jf[2], c.jf[3], c.jf[5]);
    Exit *e = (Exit *)c.jexit;
    if (e) c.eip = e->eip;
    const char *w = nullptr;
    char t[160];
    if (did >= sn.size()) {
        snprintf(t, 160, "did %u, the interpreter %zu", did, sn.size() - 1);
        w = t;
    } else {
        Snap &s = sn[did];
        if (s.eip != c.eip)
            w = "eip";
        else if (s.fl != c.fl) {
            snprintf(t, 160, "flags %x, should be %x (kind %x)", c.fl, s.fl, kd);
            w = t;
        }
        for (int k = 0; k < 8; k++)
            if (s.r[k] != c.r[k]) {
                snprintf(t, 160, "register %d is %x, should be %x", k, c.r[k], s.r[k]);
                w = t;
            }
        for (int g = 0; g < 6; g++)
            if (!same(ss[did][g], c.s[g]) || ss[did][g].sel != c.s[g].sel) w = "segment";
        std::unordered_map<u32, u8> m;
        for (auto &q : jr)
            if (q.step < (int)did)
                for (u32 k = 0; k < q.z; k++) m[q.a + k] = q.now >> 8 * k;
        for (auto &[a, v] : m)
            if (c.mem[a] != v) {
                snprintf(t, 160, "memory %x is %02x, should be %02x", a, c.mem[a], v);
                w = t;
            }
    }
    if (w && bad++ < 20) {
        fprintf(stderr, "[%llu] CHECK %04x:%04x..%04x did %u of %u: %s; code", c0, s0[CS].sel, sn[0].eip,
            sn.back().eip, did, b->n, w);
        for (u32 a = b->lin; a < b->end && a < b->lin + 48; a++) fprintf(stderr, " %02x", c.mem[a]);
        fprintf(stderr, "\n");
    }
    if (e && e->interp && c.count < c0 + 100000 && !(c.irq && (c.fl & IF))) {
        c.one();
    } else if (!e && !did)
        c.one();
}

void Cpu::jitStats() {
    if (!jit) return;
    Jit &j = *jit;
    fprintf(stderr,
        "translator: %llu blocks, %llu instructions, %llu dropped, %llu flushes, %llu MB, %llu interpreted of %llu, %llu entries, %llu wrong\n",
        j.nBlocks, j.nIns, j.nDrop, j.nFlush, (u64)((char *)j.pc - (char *)j.mem) >> 20, j.nOne, count,
        j.nEnter, j.bad);
    std::vector<std::pair<u64, u32>> v;
    for (auto &[k, n] : j.ran) v.push_back({n, k});
    std::sort(v.rbegin(), v.rend());
    for (size_t k = 0; k < v.size() && k < 24; k++) fprintf(stderr, " %x:%llu", v[k].second, v[k].first);
    if (v.size()) fprintf(stderr, "\n");
}

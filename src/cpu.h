// cpu.h: the 386 processor that Windows programs run on: its registers, its memory and the basic accesses.
//
// Two engines work on the one struct Cpu declared here:
//   cpu.cpp   the interpreter: step() decodes and executes one instruction. It is the reference.
//   jit.cpp   the translator: turns blocks of 386 code into ARM64 code and leaves the rest to step().
//
// Covered are real mode and ring 3 protected mode with a local descriptor table (LDT) in guest memory.
// Not covered: paging (a linear address is an index into `mem`), privilege levels, task switches, the
// single step trap (TF is stored, nothing more) and the 387. DOS, DPMI and devices are the host's work:
// host.cpp in one mode, core/kernel.cpp in the other. The host fills in the callbacks and calls run().
//
// Rules for a change:
//   - An instruction that faults must be able to run again, because Windows loads segments on demand: the
//     fault handler brings the segment in and returns to the same instruction. one() restores the registers;
//     each instruction must take care of the memory it writes.
//   - Both engines must agree on results, flags and the number of instructions. tools/fuzz.sh compares them.
//   - The host writes guest memory through lin(), never straight into `mem`, or old translations stay alive.
//
// Short names used everywhere:
//   z    operand size in bytes: 1, 2 or 4         g    number of a segment register (ES ... GS)
//   r    the registers, s the segment registers   fl   the flags, eip the offset of the next instruction
//   sel  a selector                               off  an offset in a segment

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

// ---- Numbers of registers and flags

// The general registers in the order in which instructions encode them.
enum { AX, CX, DX, BX, SP, BP, SI, DI };

// The segment registers, also in the order of the encoding.
enum { ES, CS, SS, DS, FS, GS };

// Bits of the flags register.
enum { CF = 1, PF = 4, AF = 16, ZF = 64, SF = 128, TF = 256, IF = 512, DF = 1024, OF = 2048 };

// A segment register with the hidden part that the chip keeps from the descriptor. Changing the descriptor
// in the LDT has no effect here until the selector is loaded again.
struct Seg {
    u16 sel = 0;
    // limit is the last valid offset, not the size.
    u32 base = 0, limit = 0xffff;
    // Access byte: 80h present, 60h privilege, 10h code or data, 8 code, 4 expand down (data), 2 writable
    // (data) or readable (code), 1 accessed. 93h is present, writable data.
    u8 acc = 0x93;
    // big: 32-bit code, or a stack that uses ESP instead of SP. ok: false after loading a null selector,
    // which is allowed as long as nothing is accessed through it.
    bool big = false, ok = true;
};

// Thrown by an instruction that cannot finish; one() catches it and tells the host. `vec` is the exception:
// 0 divide, 5 BOUND, 6 invalid opcode, 7 no coprocessor, 11 segment not present, 12 stack, 13 general
// protection, 14 address outside the memory. `err` is its error code, usually a selector or 0; for 14 it is
// the linear address.
struct Fault {
    int vec;
    u32 err;
};

struct Cpu {
    // fl starts as 2: bit 1 of the flags is always set.
    u32 r[8] = {}, eip = 0, fl = 2;
    // the translator's side of the state (jit.cpp); translated code reaches it at small offsets
    u32 jf[6] = {}; // lazy flags: operands a and b, result, carry, kind, the other flags
    s64 jbud = 0; // instructions left

    // What translated code needs of each segment, made from Seg by fastSeg() in jit.cpp. An offset beyond rl
    // or wl, or any offset when they are -1, goes to the interpreter.
    struct Fast {
        u8 *hp;
        s64 rl, wl;
    } fast[6] = {}; // host address of offset 0, last readable and writable offset

    // jexit: the Exit through which a block was left. jtab: table of translated blocks. jmapb: `cmap`, moved
    // so that a host address / 16 is the index. jctx, jsalt: number of the current context (see Jit::ctx) and
    // its share of the table index.
    void *jexit = nullptr, *jtab = nullptr;
    u8 *jmapb = nullptr;
    u32 jctx = 0, jsalt = 0;

    // ---- State of the machine
    Seg s[6];
    // false in real mode, where a segment starts at selector * 16.
    bool pm = false;
    // All of the guest's memory. The index is the linear address.
    std::vector<u8> mem;
    u32 ldt = 0, ldtLimit = 0; // linear address of the LDT
    // Instructions executed so far. A repeated string instruction counts as one. Test scripts take their time
    // from this number, so both engines must count alike.
    u64 count = 0;
    bool shadow = false; // the instruction after one that loads SS runs without interrupts
    bool irq = false; // set by the host: call onIrq when IF is set
    // Set by the host to make run() return.
    bool stop = false;
    bool em =
        false; // coprocessor instructions fault (7); otherwise they do nothing, as on a 386 without a 387

    // Host callbacks. They may change any register, also CS and eip, and so decide where execution goes on.
    std::function<void(int)> onInt; // software interrupt, eip after it
    std::function<void(int, u32)> onFault; // eip at the faulting instruction
    std::function<void(int)> onHost; // opcode 0F FF iw
    std::function<void()> onIrq;
    // Ports: number and size, and the value for out.
    std::function<u32(u16, int)> in;
    std::function<void(u16, u32, int)> out;
    // A000h segment, the memory of a VGA card: byte by byte through the host.
    std::function<u8(u32)> vrd; // A0000h-AFFFFh
    std::function<void(u32, u8)> vwr;

    // translated code: one byte for 16 bytes of memory, not zero where translated code came from
    Jit *jit = nullptr;
    std::vector<u8> cmap;
    // For CHECK=1 (Jit::runCheck), which runs a block in the interpreter first, takes everything back and
    // runs the translation. journal notes each write as address, size, old and new value and the number of
    // the instruction in the block (jstep). While quiet is set, a write drops no translations.
    bool quiet = false;

    struct Wr {
        u32 a, z, old, now;
        int step;
    };

    std::vector<Wr> *journal = nullptr;
    int jstep = 0;
    void touched(u32 a, u32 n); // memory changed: drop the translations made from it

    // To be called after a change of n bytes at a. Cheap when no code was translated from there.
    void touch(u32 a, u32 n) {
        if (!jit || !n) return;
        for (u32 g = a >> 4, e = (a + n - 1) >> 4; g <= e; g++)
            if (cmap[g]) {
                touched(a, n);
                return;
            }
    }

    // jitOn switches the translator on; check: run every block in both engines. runJit is run() with the
    // translator. one executes a single instruction in the interpreter. jitStats prints the counters.
    void jitOn(bool check);
    void runJit(u64 n);
    void one();
    void jitStats();

    explicit Cpu(u32 size) : mem(size) {}

    // run executes up to n instructions, fewer if `stop` gets set. step is one instruction without the
    // handling of faults.
    void run(u64 n);
    void step();

    // ---- Registers

    // w: 16 bits (AX ... DI). b: 8 bits in the order of the encoding: AL CL DL BL AH CH DH BH, so 4 to 7 are
    // the second bytes of registers 0 to 3.
    u16 &w(int i) { return *(u16 *)&r[i]; }

    u8 &b(int i) { return i < 4 ? *(u8 *)&r[i] : ((u8 *)&r[i - 4])[1]; }

    // Read and write a register as z bytes. The upper part of the register stays as it is.
    u32 reg(int i, int z) { return z == 1 ? b(i) : z == 2 ? w(i) : r[i]; }

    void setreg(int i, int z, u32 v) {
        if (z == 1)
            b(i) = v;
        else if (z == 2)
            w(i) = v;
        else
            r[i] = v;
    }

    // ---- Linear memory

    // Host address of n bytes at the linear address a.
    u8 *raw(u32 a, u32 n) {
        if (a >= mem.size() || n > mem.size() - a) throw Fault{14, a};
        return &mem[a];
    }

    u8 *lin(u32 a, u32 n) {
        u8 *p = raw(a, n);
        touch(a, n);
        return p;
    } // for the host, which may write there

    // Read and write z bytes at a linear address, with the detour for A0000h. The bytes need not be aligned.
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
        // raw() has checked the address, so from here on nothing can fail.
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

    // ---- Memory through a segment register

    // Checks an access of z bytes at g:off as the chip does and returns the linear address. A bad access
    // through SS is a stack fault (12), through any other register a general protection fault (13).
    u32 addr(int g, u32 off, int z, bool wr) {
        Seg &q = s[g];
        if (!q.ok) throw Fault{13, 0};
        int vec = g == SS ? 12 : 13;
        // An expand down segment is valid above its limit, not below it.
        if ((q.acc & 0x1c) == 0x14) { // expand down data
            u32 top = q.big ? 0xffffffff : 0xffff;
            if (off <= q.limit || off > top || top - off < (u32)z - 1) throw Fault{vec, 0};
        } else if (off > q.limit || q.limit - off < (u32)z - 1)
            throw Fault{vec, 0};
        // Code can never be written, data only if its descriptor says so.
        if (pm && wr && ((q.acc & 8) || !(q.acc & 2))) throw Fault{vec, 0};
        return q.base + off;
    }

    u32 rd(int g, u32 off, int z) { return lrd(addr(g, off, z, false), z); }

    void wr(int g, u32 off, int z, u32 v) { lwr(addr(g, off, z, true), z, v); }

    // The stack. SP or ESP counts, depending on the size of the stack segment, and the upper half of ESP
    // stays as it is with a 16-bit stack. z is the size of the item, 2 or 4.
    void push(int z, u32 v) {
        // SP changes only after the write has succeeded.
        u32 m = s[SS].big ? 0xffffffff : 0xffff, sp = (r[SP] - z) & m;
        wr(SS, sp, z, v);
        r[SP] = (r[SP] & ~m) | sp;
    }

    // Reads z bytes, d bytes above the top, and removes nothing. Instructions that can still fault peek first
    // and drop at the end.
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

    // ---- Descriptors and jumps

    // desc: the two halves of the descriptor of sel, false if there is none. unpack: base, limit and access
    // byte from these halves. loadSeg: what MOV and POP to a segment register do. codeSeg: checks a selector
    // as the target of a far jump and returns the segment without loading it.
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

    // ---- State while decoding one instruction

    // segov: segment register of a prefix, or -1. o32, a32: 32-bit operands and addresses. rep: 0, F2h or
    // F3h.
    int segov;
    bool o32, a32;
    int rep;
    // The ModRM byte. mod 3 means that the operand is register rm; otherwise it is in memory at eseg:eoff.
    // regf is the middle field: a register, or a part of the opcode.
    int mod, regf, rm;
    int eseg;
    u32 eoff;
    // Registers, flags and eip from before the instruction, for one() to go back to after a fault.
    u32 snapR[8], snapFl, snapIp;
    // fetch: the next z bytes of code. modrm: reads the ModRM byte with all that belongs to it.
    u32 fetch(int z);
    void modrm();

    // Read and write the operand that ModRM names.
    u32 ea(int z) { return mod == 3 ? reg(rm, z) : rd(eseg, eoff, z); }

    void setea(int z, u32 v) {
        if (mod == 3)
            setreg(rm, z, v);
        else
            wr(eseg, eoff, z, v);
    }

    // Arithmetic that sets the flags; see cpu.cpp.
    void szp(u32 v, int z);
    u32 alu(int op, u32 a, u32 b, int z);
    u32 incdec(u32 a, int z, bool dec);
    u32 shift(int op, u32 a, u32 n, int z);
    bool cond(int c);

    // Near jump to ip.
    void jump(u32 ip) {
        if (!o32) ip &= 0xffff;
        if (ip > s[CS].limit) throw Fault{13, 0};
        eip = ip;
    }

    // Groups of instructions: strings, F6h/F7h, and those that start with 0Fh.
    void strop(int op);
    void grp3(int z);
    void op0f();

    // Sets the flags in the mask m from v; the others stay.
    void setfl(u32 v, u32 m) { fl = (fl & ~m) | (v & m) | 2; }

    // Marks the current registers as the state to return to if the instruction faults.
    void snap() {
        memcpy(snapR, r, sizeof r);
        snapFl = fl;
    }
};

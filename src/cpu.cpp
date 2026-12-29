// cpu.cpp: the interpreter of the 386, one instruction at a time. It is the reference for the translator
// (jit.cpp), which leaves every rare or faulting instruction to it. The struct Cpu and what the short names
// mean are in cpu.h.
//
// How the file is organized:
//   desc, unpack, loadSeg, codeSeg   descriptors and segment registers
//   fetch, modrm                     reading an instruction
//   szp, alu, incdec, shift, cond    arithmetic and flags
//   strop, grp3, op0f                groups of instructions: strings, F6h/F7h, and those after 0Fh
//   step                             all other instructions: prefixes, then a switch over the opcode
//   one, run                         one instruction with its fault handling, and the loop
//
// step() throws a Fault when an instruction cannot be done. one() then puts registers, flags and eip back and
// tells the host, so an instruction may change registers before a check. Memory does not go back: write it
// after the last check, or where writing it twice does no harm (PUSHA and far CALL on the stack).
//
// The comments at the cases give the names of the instructions; "/2" means that the middle field of the
// ModRM byte is 2.
//
// Flags that the chip leaves undefined have a fixed value here, and the translator gives the same one.
#include "cpu.h"

// The mask for z bytes, their top bit, and the value of z bytes with its sign.
static inline u32 msk(int z) {
    return z == 4 ? 0xffffffffu : (1u << (8 * z)) - 1;
}

static inline u32 top(int z) {
    return 1u << (8 * z - 1);
}

static inline s32 sx(u32 v, int z) {
    return z == 1 ? (s8)v : z == 2 ? (s16)v : (s32)v;
}

// ---- Descriptors and segment registers

// Finds the descriptor of a selector. Bit 2 of a selector says LDT, the bits from 3 up are the offset of the
// 8 bytes in the table.
bool Cpu::desc(u16 sel, u32 &lo, u32 &hi) {
    if (!(sel & 4)) { // the only GDT selector programs use: 40h, the BIOS data area
        if ((sel & ~7) != 0x40) return false;
        // Base 400h, limit FFFFh, writable data.
        lo = 0x04000000u | 0xffff;
        hi = 0x0000f300;
        return true;
    }
    u32 i = sel & ~7u;
    if (i + 7 > ldtLimit) return false;
    memcpy(&lo, &mem[ldt + i], 4);
    memcpy(&hi, &mem[ldt + i + 4], 4);
    return true;
}

// The fields of a descriptor are in pieces: the base in bits 16-39 and 56-63, the limit in bits 0-15 and
// 48-51. Bit 55 (G) makes the limit count pages of 4 KB, bit 54 (D/B) is `big`.
void Cpu::unpack(u32 lo, u32 hi, Seg &o) {
    o.base = (lo >> 16) | (hi & 0xff) << 16 | (hi & 0xff000000);
    o.limit = (lo & 0xffff) | (hi & 0xf0000);
    if (hi & 0x800000) o.limit = o.limit << 12 | 0xfff;
    o.acc = hi >> 8;
    o.big = hi >> 22 & 1;
    o.ok = true;
}

// Loads segment register g with a selector; in real mode the segment starts at selector * 16. No instruction
// loads CS this way, only the host does so at the start.
void Cpu::loadSeg(int g, u16 sel) {
    if (!pm) {
        s[g].sel = sel;
        s[g].base = sel << 4;
        s[g].limit = 0xffff;
        s[g].acc = 0x93;
        s[g].big = false;
        s[g].ok = true;
        return;
    }
    // A null selector, 0 to 3, can be loaded into all but SS. Using it faults later.
    if (!(sel & ~3)) {
        if (g == SS) throw Fault{13, 0};
        s[g].sel = sel;
        s[g].ok = false;
        return;
    }
    // The error code of the faults is the selector without its two privilege bits.
    u32 lo, hi, e = sel & ~3u;
    if (!desc(sel, lo, hi)) throw Fault{13, e};
    u8 a = hi >> 8;
    // 10h: a segment of code or data, not a system descriptor. Then SS wants writable data, the others
    // anything that can be read.
    if (!(a & 0x10)) throw Fault{13, e};
    if (g == SS ? ((a & 8) || !(a & 2)) : ((a & 8) && !(a & 2))) throw Fault{13, e};
    // Not present: Windows' kernel loads the segment on exception 11 and has the instruction repeated.
    if (!(a & 0x80)) throw Fault{g == SS ? 12 : 11, e};
    // The chip sets the accessed bit in the table when a segment is loaded.
    if ((sel & 4) && !(a & 1)) {
        mem[ldt + (sel & ~7u) + 5] |= 1;
        hi |= 0x100;
    }
    unpack(lo, hi, s[g]);
    s[g].sel = sel;
}

// The segment for a far jump, call or return. Real mode takes any value; in protected mode it must be a code
// segment that is present. Call gates and task gates are not supported.
Seg Cpu::codeSeg(u16 sel) {
    Seg o;
    if (!pm) {
        o.sel = sel;
        o.base = sel << 4;
        o.acc = 0x9b;
        return o;
    }
    u32 lo, hi, e = sel & ~3u;
    if (!(sel & ~3) || !desc(sel, lo, hi)) throw Fault{13, e};
    u8 a = hi >> 8;
    if ((a & 0x18) != 0x18) throw Fault{13, e};
    if (!(a & 0x80)) throw Fault{11, e};
    if ((sel & 4) && !(a & 1)) {
        mem[ldt + (sel & ~7u) + 5] |= 1;
        hi |= 0x100;
    }
    unpack(lo, hi, o);
    // Programs run in ring 3, and CS shows that in its two lowest bits.
    o.sel = sel | 3;
    return o;
}

// ---- Reading an instruction

// The next z bytes of code. eip moves on; one() puts it back if the instruction faults.
u32 Cpu::fetch(int z) {
    Seg &c = s[CS];
    if (eip > c.limit || c.limit - eip < (u32)z - 1) throw Fault{13, 0};
    const u8 *p = raw(c.base + eip, z);
    eip += z;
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

// Reads the ModRM byte, the SIB byte and the displacement, and works out the address of the operand.
void Cpu::modrm() {
    u32 m = fetch(1);
    mod = m >> 6;
    regf = m >> 3 & 7;
    rm = m & 7;
    if (mod == 3) return;
    // BP and SP as a base mean the stack segment, everything else DS. A prefix overrides both.
    int g = DS;
    u32 o = 0;
    // 16-bit addresses: one of eight pairs of registers, and the sum wraps at 64 KB.
    if (!a32) {
        switch (rm) {
        case 0: o = w(BX) + w(SI); break;
        case 1: o = w(BX) + w(DI); break;
        case 2:
            o = w(BP) + w(SI);
            g = SS;
            break;
        case 3:
            o = w(BP) + w(DI);
            g = SS;
            break;
        case 4: o = w(SI); break;
        case 5: o = w(DI); break;
        case 6:
            // [BP] without a displacement does not exist; its encoding is a plain address.
            if (mod == 0)
                o = fetch(2);
            else {
                o = w(BP);
                g = SS;
            }
            break;
        case 7: o = w(BX); break;
        }
        if (mod == 1)
            o += (s8)fetch(1);
        else if (mod == 2)
            o += fetch(2);
        o &= 0xffff;
    } else {
        // 32-bit addresses. rm 4 announces a SIB byte: scale, index and base. Index 4 means none.
        int base = rm;
        if (rm == 4) {
            u32 q = fetch(1);
            int sc = q >> 6, ix = q >> 3 & 7;
            base = q & 7;
            if (ix != 4) o += r[ix] << sc;
        }
        // Base 5 without a displacement is, again, a plain address.
        if (base == 5 && mod == 0)
            o += fetch(4);
        else {
            o += r[base];
            if (base == 4 || base == 5) g = SS;
        }
        if (mod == 1)
            o += (s8)fetch(1);
        else if (mod == 2)
            o += fetch(4);
    }
    eoff = o;
    eseg = segov >= 0 ? segov : g;
}

// ---- Arithmetic and flags

// Sign, zero and parity from a result. Parity looks at the lowest byte only and is set for an even number of
// ones.
void Cpu::szp(u32 v, int z) {
    fl &= ~(SF | ZF | PF);
    v &= msk(z);
    if (!v) fl |= ZF;
    if (v & top(z)) fl |= SF;
    if (!(__builtin_popcount(v & 255) & 1)) fl |= PF;
}

// The eight operations in the order of the opcodes: 0 ADD, 1 OR, 2 ADC, 3 SBB, 4 AND, 5 SUB, 6 XOR, 7 CMP.
// Returns the result and sets all flags; for CMP the caller drops the result.
u32 Cpu::alu(int op, u32 a, u32 b, int z) {
    u32 m = msk(z), t = top(z), v;
    a &= m;
    b &= m;
    u32 c = 0;
    switch (op) {
    case 2: c = fl & CF; [[fallthrough]];
    case 0: {
        u64 x = (u64)a + b + c;
        v = x & m;
        fl &= ~(CF | OF | AF);
        if (x > m) fl |= CF;
        // Overflow: both operands have the same sign and the result has the other one.
        if (~(a ^ b) & (a ^ v) & t) fl |= OF;
        if ((a ^ b ^ v) & 16) fl |= AF;
        break;
    }
    case 3: c = fl & CF; [[fallthrough]];
    case 5:
    case 7: {
        // b + carry can need 33 bits.
        u64 y = (u64)b + c;
        v = (a - (u32)y) & m;
        fl &= ~(CF | OF | AF);
        if (a < y) fl |= CF;
        // Overflow: the operands differ in sign and the result has not the sign of a.
        if ((a ^ b) & (a ^ v) & t) fl |= OF;
        if ((a ^ b ^ v) & 16) fl |= AF;
        break;
    }
    case 1:
        v = a | b;
        fl &= ~(CF | OF | AF);
        break;
    case 4:
        v = a & b;
        fl &= ~(CF | OF | AF);
        break;
    default:
        v = a ^ b;
        fl &= ~(CF | OF | AF);
        break;
    }
    szp(v, z);
    return v;
}

// INC and DEC leave the carry flag alone.
u32 Cpu::incdec(u32 a, int z, bool dec) {
    u32 c = fl & CF;
    u32 v = alu(dec ? 5 : 0, a, 1, z);
    fl = (fl & ~CF) | c;
    return v;
}

// Shifts and rotations in the order of the opcodes: 0 ROL, 1 ROR, 2 RCL, 3 RCR, 4 SHL, 5 SHR, 6 SHL again,
// 7 SAR. c becomes the carry, the last bit shifted out, and o the overflow flag. The chip defines overflow
// for a count of 1 only; larger counts get a fixed value here.
u32 Cpu::shift(int op, u32 a, u32 n, int z) {
    // The 386 uses the lowest five bits of the count. With 0 no flag changes.
    n &= 31;
    if (!n) return a & msk(z);
    int bits = 8 * z;
    u32 m = msk(z), t = top(z);
    a &= m;
    u32 v = a;
    bool c = fl & CF, o = false;
    // The rotations go bit by bit, because RCL and RCR turn through the carry (9, 17 or 33 bits).
    switch (op) {
    case 0:
        for (u32 i = 0; i < n; i++) {
            c = v & t;
            v = ((v << 1) | c) & m;
        }
        o = !!(v & t) ^ c;
        break;
    case 1:
        for (u32 i = 0; i < n; i++) {
            c = v & 1;
            v = (v >> 1) | (c ? t : 0);
        }
        o = !!(v & t) ^ !!(v & (t >> 1));
        break;
    case 2:
        for (u32 i = 0; i < n; i++) {
            bool d = v & t;
            v = ((v << 1) | c) & m;
            c = d;
        }
        o = !!(v & t) ^ c;
        break;
    case 3:
        // The top bit after one step is the old carry, so with a count of 1 the overflow is known before the
        // loop.
        o = !!(v & t) ^ c;
        for (u32 i = 0; i < n; i++) {
            bool d = v & 1;
            v = (v >> 1) | (c ? t : 0);
            c = d;
        }
        break;
    case 4:
    case 6: {
        u64 x = (u64)a << n;
        v = x & m;
        c = x >> bits & 1;
        o = !!(v & t) ^ c;
        break;
    }
    case 5:
        c = (u64)a >> (n - 1) & 1;
        v = (u64)a >> n;
        o = a & t;
        break;
    case 7: {
        s64 x = sx(a, z);
        c = x >> (n - 1) & 1;
        v = (u32)(x >> n) & m;
        break;
    }
    }
    // Rotations change only carry and overflow, shifts all flags.
    fl &= ~(CF | OF);
    if (c) fl |= CF;
    if (o) fl |= OF;
    if (op >= 4) {
        szp(v, z);
        fl &= ~AF;
    } // AF is undefined after shifts and products: always 0 here, so that both engines agree
    return v;
}

// The 16 conditions of Jcc and SETcc: O, B, E, BE, S, P, L, LE, each followed by its opposite.
bool Cpu::cond(int c) {
    bool v;
    switch (c >> 1) {
    case 0: v = fl & OF; break;
    case 1: v = fl & CF; break;
    case 2: v = fl & ZF; break;
    case 3: v = fl & (CF | ZF); break;
    case 4: v = fl & SF; break;
    case 5: v = fl & PF; break;
    case 6: v = !!(fl & SF) != !!(fl & OF); break;
    default: v = (fl & ZF) || (!!(fl & SF) != !!(fl & OF)); break;
    }
    return v ^ (c & 1);
}

// ---- Groups of instructions

// String instructions, with or without a repeat prefix. The source is DS:SI (a prefix can change DS), the
// target always ES:DI. op decides: A4 MOVS, A6 CMPS, AA STOS, AC LODS, AE SCAS, 6C INS, 6E OUTS; odd opcodes
// work on words or dwords.
void Cpu::strop(int op) {
    int z = op & 1 ? (o32 ? 4 : 2) : 1;
    // am: the part of SI, DI and CX that takes part, by address size.
    u32 am = a32 ? 0xffffffff : 0xffff;
    int src = segov >= 0 ? segov : DS;
    // Moves an index register one element on, or back when DF is set.
    auto adv = [&](int i) {
        u32 d = fl & DF ? -z : z;
        r[i] = (r[i] & ~am) | ((r[i] + d) & am);
    };
    u32 start = snapIp;
    for (u32 n = 0;; n++) {
        if (rep && !(r[CX] & am)) return;
        u32 si = r[SI] & am, di = r[DI] & am;
        bool cmp = false;
        switch (op & ~1) {
        case 0xa4:
            wr(ES, di, z, rd(src, si, z));
            adv(SI);
            adv(DI);
            break;
        case 0xa6: {
            u32 a = rd(src, si, z), b2 = rd(ES, di, z);
            alu(7, a, b2, z);
            adv(SI);
            adv(DI);
            cmp = true;
            break;
        }
        case 0xaa:
            wr(ES, di, z, reg(AX, z));
            adv(DI);
            break;
        case 0xac:
            setreg(AX, z, rd(src, si, z));
            adv(SI);
            break;
        case 0xae:
            alu(7, reg(AX, z), rd(ES, di, z), z);
            adv(DI);
            cmp = true;
            break;
        case 0x6c:
            wr(ES, di, z, in(w(DX), z));
            adv(DI);
            break;
        case 0x6e:
            out(w(DX), rd(src, si, z), z);
            adv(SI);
            break;
        }
        if (!rep) return;
        r[CX] = (r[CX] & ~am) | ((r[CX] - 1) & am);
        snap(); // a fault in the next round restarts there
        // CMPS and SCAS also end on the flag: REPE (F3h) at the first difference, REPNE (F2h) at the first
        // match.
        if (cmp && (rep == 0xf3) != !!(fl & ZF)) return;
        // After 65537 rounds the instruction is left with eip still on it, so that interrupts get a turn. The
        // registers show what is left to do, as on the chip.
        if (n > 65536) {
            eip = start;
            return;
        }
    }
}

// Opcodes F6h and F7h: TEST, NOT, NEG, MUL, IMUL, DIV and IDIV with one operand.
void Cpu::grp3(int z) {
    modrm();
    u32 a = ea(z);
    switch (regf) {
    // /0 and /1 TEST, /2 NOT, /3 NEG
    case 0:
    case 1: alu(4, a, fetch(z), z); break;
    case 2: setea(z, ~a); break;
    case 3: {
        u32 v = alu(5, 0, a, z);
        setea(z, v);
        break;
    }
    // /4 MUL and /5 IMUL: AL * a goes to AX, larger ones to DX:AX or EDX:EAX.
    case 4:
    case 5: {
        u64 v =
            regf == 4 ? (u64)(reg(AX, z) & msk(z)) * (a & msk(z)) : (u64)((s64)sx(reg(AX, z), z) * sx(a, z));
        if (z == 1)
            w(AX) = v;
        else {
            setreg(AX, z, v);
            setreg(DX, z, v >> (8 * z));
        }
        // Carry and overflow say that the upper half is needed: not zero for MUL, not just the sign for IMUL.
        bool c = regf == 4 ? (v >> (8 * z)) != 0 && z != 4 ? ((v >> (8 * z)) & msk(z)) != 0
                                                           : (v >> 32) != 0 && z == 4
                           : (s64)v != (s64)sx((u32)v, z);
        fl &= ~(CF | OF | AF);
        szp((u32)v, z);
        if (c) fl |= CF | OF;
        break;
    }
    // /6 DIV: quotient to AL or (E)AX, remainder to AH or (E)DX. A quotient that does not fit is exception 0,
    // like a division by zero. The flags stay.
    case 6: {
        if (!(a & msk(z))) throw Fault{0, 0};
        u64 n = z == 1 ? w(AX) : z == 2 ? ((u32)w(DX) << 16 | w(AX)) : ((u64)r[DX] << 32 | r[AX]);
        u64 q = n / a, m = n % a;
        if (q > msk(z)) throw Fault{0, 0};
        if (z == 1) {
            b(0) = q;
            b(4) = m;
        } else {
            setreg(AX, z, q);
            setreg(DX, z, m);
        }
        break;
    }
    // /7 IDIV
    case 7: {
        s64 d = sx(a, z);
        if (!d) throw Fault{0, 0};
        s64 n = z == 1   ? (s16)w(AX)
                : z == 2 ? (s32)((u32)w(DX) << 16 | w(AX))
                         : (s64)((u64)r[DX] << 32 | r[AX]);
        // This one division would overflow in C++ as well.
        if (d == -1 && n == INT64_MIN) throw Fault{0, 0};
        s64 q = n / d, m = n % d;
        if (q != sx((u32)q, z)) throw Fault{0, 0};
        if (z == 1) {
            b(0) = q;
            b(4) = m;
        } else {
            setreg(AX, z, q);
            setreg(DX, z, m);
        }
        break;
    }
    }
}

// The instructions with the first byte 0Fh. A few of them came only with the 486: BSWAP, CMPXCHG and XADD.
void Cpu::op0f() {
    int z = o32 ? 4 : 2;
    u32 op = fetch(1);
    // Jcc with a long distance, SETcc, BSWAP
    if ((op & 0xf0) == 0x80) {
        s32 d = sx(fetch(z), z);
        if (cond(op & 15)) jump(eip + d);
        return;
    }
    if ((op & 0xf0) == 0x90) {
        modrm();
        setea(1, cond(op & 15));
        return;
    }
    if ((op & 0xf8) == 0xc8) {
        r[op & 7] = __builtin_bswap32(r[op & 7]);
        return;
    }
    switch (op) {
    // /0 SLDT and /1 STR store 0. /4 VERR and /5 VERW: may this selector be read, or written?
    case 0x00: {
        modrm();
        if (regf < 2) {
            setea(2, 0);
            return;
        }
        if (regf != 4 && regf != 5) throw Fault{6, 0};
        u16 sel = ea(2);
        u32 lo, hi;
        fl &= ~ZF;
        if (pm && (sel & ~3) && desc(sel, lo, hi)) {
            u8 a = hi >> 8;
            if ((a & 0x10) && (regf == 4 ? !(a & 8) || (a & 2) : !(a & 8) && (a & 2))) fl |= ZF;
        }
        return;
    }
    // /4 SMSW: bit 0 is protected mode, bit 4 is always set. /0 SGDT and /1 SIDT store only a zero word.
    case 0x01:
        modrm();
        if (regf == 4) {
            setea(2, pm ? 0x11 : 0x10);
            return;
        }
        if (regf < 2) {
            setea(2, 0);
            return;
        }
        throw Fault{13, 0};
    // LAR and LSL: access rights and limit of a selector. ZF tells whether it is valid.
    case 0x02:
    case 0x03: {
        modrm();
        u16 sel = ea(2);
        u32 lo, hi;
        fl &= ~ZF;
        if (pm && (sel & ~3) && desc(sel, lo, hi) && (hi >> 8 & 0x10)) {
            fl |= ZF;
            if (op == 2)
                setreg(regf, z, hi & 0x00ffff00);
            else {
                Seg q;
                unpack(lo, hi, q);
                setreg(regf, z, q.limit);
            }
        }
        return;
    }
    // CLTS is for ring 0 only.
    case 0x06: throw Fault{13, 0};
    // PUSH and POP of FS and GS. The selector is loaded before SP moves, because loading may fault.
    case 0xa0: push(z, s[FS].sel); return;
    case 0xa1: {
        u32 v = peek(z, 0);
        loadSeg(FS, v);
        drop(z);
        return;
    }
    case 0xa8: push(z, s[GS].sel); return;
    case 0xa9: {
        u32 v = peek(z, 0);
        loadSeg(GS, v);
        drop(z);
        return;
    }
    // BT, BTS, BTR, BTC (k = 0 to 3): carry gets the bit, then it is left, set, cleared or turned over.
    case 0xa3:
    case 0xab:
    case 0xb3:
    case 0xbb:
    case 0xba: {
        modrm();
        u32 n;
        int k;
        if (op == 0xba) {
            if (regf < 4) throw Fault{6, 0};
            k = regf & 3;
            n = fetch(1) & (8 * z - 1);
        } else {
            k = op >> 3 & 3;
            n = reg(regf, z);
            // With a bit number from a register the memory operand is a bit string: the number can lead far
            // away from the address, in both directions.
            if (mod != 3) {
                s32 d = sx(n, z) >> (z == 4 ? 5 : 4);
                eoff += d * z;
                if (!a32) eoff &= 0xffff;
            }
            n &= 8 * z - 1;
        }
        u32 v = ea(z);
        fl &= ~CF;
        if (v >> n & 1) fl |= CF;
        if (k == 1)
            setea(z, v | 1u << n);
        else if (k == 2)
            setea(z, v & ~(1u << n));
        else if (k == 3)
            setea(z, v ^ 1u << n);
        return;
    }
    // SHLD and SHRD: shift a and fill up with bits of c. The count is a byte or CL.
    case 0xa4:
    case 0xa5:
    case 0xac:
    case 0xad: {
        modrm();
        u32 a = ea(z), c = reg(regf, z);
        u32 n = (op & 1 ? b(1) : fetch(1)) & 31;
        if (!n) return;
        int bits = 8 * z;
        u32 v;
        bool cf;
        if (op < 0xa8) {
            u64 x = (u64)a << bits | c;
            // With 16 bits a count above 16 is undefined; a third copy of the operand fills up here.
            if (z == 2) x = x << 16 | a;
            int tot = z == 2 ? 48 : 64;
            cf = x >> (tot - n) & 1;
            v = (x << n) >> (tot - bits) & msk(z);
        } else {
            u64 x = (u64)c << bits | a;
            if (z == 2) x |= (u64)a << 32;
            cf = x >> (n - 1) & 1;
            v = x >> n & msk(z);
        }
        fl &= ~(CF | OF);
        if (cf) fl |= CF;
        if ((v ^ a) & top(z)) fl |= OF;
        szp(v, z);
        setea(z, v);
        return;
    }
    // IMUL register, operand
    case 0xaf: {
        modrm();
        s64 v = (s64)sx(reg(regf, z), z) * sx(ea(z), z);
        setreg(regf, z, v);
        fl &= ~(CF | OF | AF);
        szp((u32)v, z);
        if (v != sx((u32)v, z)) fl |= CF | OF;
        return;
    }
    // CMPXCHG
    case 0xb0:
    case 0xb1: {
        modrm();
        int y = op & 1 ? z : 1;
        u32 a = ea(y);
        alu(7, reg(AX, y), a, y);
        if (fl & ZF)
            setea(y, reg(regf, y));
        else
            setreg(AX, y, a);
        return;
    }
    // XADD
    case 0xc0:
    case 0xc1: {
        modrm();
        int y = op & 1 ? z : 1;
        u32 a = ea(y), v = alu(0, a, reg(regf, y), y);
        setea(y, v);
        setreg(regf, y, a);
        return;
    }
    // LSS, LFS and LGS. The segment is loaded first, because that can fault.
    case 0xb2:
    case 0xb4:
    case 0xb5: {
        modrm();
        if (mod == 3) throw Fault{6, 0};
        u32 o = rd(eseg, eoff, z);
        u16 q = rd(eseg, eoff + z, 2);
        loadSeg(op == 0xb2 ? SS : op == 0xb4 ? FS : GS, q);
        setreg(regf, z, o);
        return;
    }
    // MOVZX and MOVSX
    case 0xb6:
        modrm();
        setreg(regf, z, ea(1));
        return;
    case 0xb7:
        modrm();
        setreg(regf, z, ea(2));
        return;
    case 0xbe:
        modrm();
        setreg(regf, z, (s8)ea(1));
        return;
    case 0xbf:
        modrm();
        setreg(regf, z, (s16)ea(2));
        return;
    // BSF and BSR: lowest and highest bit that is set. ZF set means there was none, and the register stays.
    case 0xbc:
    case 0xbd: {
        modrm();
        u32 a = ea(z);
        fl &= ~ZF;
        if (!a) {
            fl |= ZF;
            return;
        }
        setreg(regf, z, op == 0xbc ? __builtin_ctz(a) : 31 - __builtin_clz(a));
        return;
    }
    // Not an instruction of the chip: our call to the host, with a number after it. It counts only in our own
    // segment at F0000h, because KRNL386 executes 0F FF on purpose and expects exception 6.
    case 0xff: {
        if (s[CS].base != 0xf0000) throw Fault{6, 0};
        u32 n = fetch(2);
        onHost(n);
        return;
    }
    }
    throw Fault{6, 0};
}

// ---- One instruction

// Decodes and executes the instruction at CS:eip. An exception leaves as a Fault.
void Cpu::step() {
    segov = -1;
    rep = 0;
    o32 = a32 = s[CS].big;
    int z;
    u32 op;
    // Prefixes, in any number and order. 66h and 67h switch to the other size than the segment's own; F0h
    // (LOCK) has no effect.
    for (;;) {
        op = fetch(1);
        switch (op) {
        case 0x26: segov = ES; continue;
        case 0x2e: segov = CS; continue;
        case 0x36: segov = SS; continue;
        case 0x3e: segov = DS; continue;
        case 0x64: segov = FS; continue;
        case 0x65: segov = GS; continue;
        case 0x66: o32 = !s[CS].big; continue;
        case 0x67: a32 = !s[CS].big; continue;
        case 0xf0: continue;
        case 0xf2:
        case 0xf3: rep = op; continue;
        }
        break;
    }
    // Bit 0 of most opcodes tells bytes (z = 1) from words. v is the size where there is no byte form.
    z = op & 1 ? (o32 ? 4 : 2) : 1;
    int v = o32 ? 4 : 2;
    // 00-3F: the eight operations of alu(), each as register to operand, operand to register, and constant to
    // AL or (E)AX. 7 is CMP, which stores nothing.
    if (op < 0x40 && (op & 7) < 6) {
        int k = op >> 3;
        u32 x;
        switch (op & 7) {
        case 0:
        case 1:
            modrm();
            x = alu(k, ea(z), reg(regf, z), z);
            if (k != 7) setea(z, x);
            return;
        case 2:
        case 3:
            modrm();
            x = alu(k, reg(regf, z), ea(z), z);
            if (k != 7) setreg(regf, z, x);
            return;
        default:
            x = alu(k, reg(AX, z), fetch(z), z);
            if (k != 7) setreg(AX, z, x);
            return;
        }
    }
    switch (op) {
    // PUSH and POP of ES, CS, SS and DS. The number of the register is in bits 3 and 4.
    case 0x06:
    case 0x0e:
    case 0x16:
    case 0x1e: push(v, s[op >> 3].sel); return;
    case 0x07:
    case 0x17:
    case 0x1f: {
        u32 x = peek(v, 0);
        int g = op >> 3;
        loadSeg(g, x);
        drop(v);
        shadow = g == SS;
        return;
    }
    case 0x0f: op0f(); return;
    // DAA and DAS: correct AL after adding or subtracting packed decimals.
    case 0x27:
    case 0x2f: {
        u8 a = b(0);
        bool c = fl & CF, h = fl & AF;
        u8 o = a;
        bool nc = c;
        if ((o & 15) > 9 || h) {
            a = op == 0x27 ? a + 6 : a - 6;
            fl |= AF;
            if (op == 0x2f && o < 6) nc = true;
        } else
            fl &= ~AF;
        if (o > 0x99 || c) {
            a = op == 0x27 ? a + 0x60 : a - 0x60;
            nc = true;
        }
        b(0) = a;
        fl = (fl & ~CF) | nc;
        szp(a, 1);
        return;
    }
    // AAA and AAS: the same for one decimal digit in AL, with AH as the next digit.
    case 0x37:
    case 0x3f:
        if ((b(0) & 15) > 9 || (fl & AF)) {
            if (op == 0x37) {
                b(0) += 6;
                b(4)++;
            } else {
                b(0) -= 6;
                b(4)--;
            }
            fl |= AF | CF;
        } else
            fl &= ~(AF | CF);
        b(0) &= 15;
        return;
    // PUSHA stores the SP from before; POPA skips it.
    case 0x60: {
        u32 sp = r[SP];
        for (int i = 0; i < 8; i++) push(v, i == SP ? sp : r[i]);
        return;
    }
    case 0x61:
        for (int i = 7; i >= 0; i--) {
            u32 x = pop(v);
            if (i != SP) setreg(i, v, x);
        }
        return;
    // BOUND: exception 5 if the index is outside the two limits in memory.
    case 0x62: {
        modrm();
        if (mod == 3) throw Fault{6, 0};
        s32 i = sx(reg(regf, v), v), l = sx(rd(eseg, eoff, v), v), h = sx(rd(eseg, eoff + v, v), v);
        if (i < l || i > h) throw Fault{5, 0};
        return;
    }
    // ARPL: raises the privilege bits of a selector to those of another.
    case 0x63: {
        modrm();
        u32 a = ea(2), c = reg(regf, 2);
        if ((a & 3) < (c & 3)) {
            setea(2, (a & ~3) | (c & 3));
            fl |= ZF;
        } else
            fl &= ~ZF;
        return;
    }
    // PUSH constant
    case 0x68: push(v, fetch(v)); return;
    case 0x6a: push(v, (s8)fetch(1)); return;
    // IMUL register, operand, constant
    case 0x69:
    case 0x6b: {
        modrm();
        s64 a = sx(ea(v), v);
        s64 c = op == 0x69 ? sx(fetch(v), v) : (s8)fetch(1);
        a *= c;
        setreg(regf, v, a);
        fl &= ~(CF | OF | AF);
        szp((u32)a, v);
        if (a != sx((u32)a, v)) fl |= CF | OF;
        return;
    }
    case 0x6c:
    case 0x6d:
    case 0x6e:
    case 0x6f:
    case 0xa4:
    case 0xa5:
    case 0xa6:
    case 0xa7:
    case 0xaa:
    case 0xab:
    case 0xac:
    case 0xad:
    case 0xae:
    case 0xaf: strop(op); return;
    // An operation of alu() with a constant. 83h extends a byte with its sign.
    case 0x80:
    case 0x81:
    case 0x82:
    case 0x83: {
        modrm();
        u32 a = ea(z), c = op == 0x81 ? fetch(z) : (u32)(s8)fetch(1);
        u32 x = alu(regf, a, c, z);
        if (regf != 7) setea(z, x);
        return;
    }
    // TEST, XCHG, MOV
    case 0x84:
    case 0x85:
        modrm();
        alu(4, ea(z), reg(regf, z), z);
        return;
    case 0x86:
    case 0x87: {
        modrm();
        u32 a = ea(z), c = reg(regf, z);
        setea(z, c);
        setreg(regf, z, a);
        return;
    }
    case 0x88:
    case 0x89:
        modrm();
        setea(z, reg(regf, z));
        return;
    case 0x8a:
    case 0x8b:
        modrm();
        setreg(regf, z, ea(z));
        return;
    // MOV from a segment register. In memory it is always a word, a 32-bit register is filled up with zeros.
    case 0x8c:
        modrm();
        if (regf > 5) throw Fault{6, 0};
        setea(mod == 3 ? v : 2, s[regf].sel);
        return;
    // LEA
    case 0x8d:
        modrm();
        if (mod == 3) throw Fault{6, 0};
        setreg(regf, v, eoff);
        return;
    // MOV to a segment register. After SS no interrupt may come before the next instruction, which sets SP.
    case 0x8e:
        modrm();
        if (regf > 5 || regf == CS) throw Fault{6, 0};
        loadSeg(regf, ea(2));
        shadow = regf == SS;
        return;
    // POP to an operand. An address with ESP counts from after the pop, so SP moves first.
    case 0x8f: {
        u32 x = peek(v, 0);
        u32 sp = r[SP];
        drop(v);
        modrm();
        (void)sp;
        setea(v, x);
        return;
    }
    // NOP
    case 0x90: return;
    // CBW, CWDE; CWD, CDQ
    case 0x98:
        if (o32)
            r[AX] = (s16)w(AX);
        else
            w(AX) = (s8)b(0);
        return;
    case 0x99:
        if (o32)
            r[DX] = (s32)r[AX] >> 31;
        else
            w(DX) = (s16)w(AX) >> 15;
        return;
    // CALL far
    case 0x9a: {
        u32 o = fetch(v);
        u16 q = fetch(2);
        Seg c = codeSeg(q);
        if (o > c.limit) throw Fault{13, 0};
        push(v, s[CS].sel);
        push(v, eip);
        s[CS] = c;
        eip = o;
        return;
    }
    // WAIT
    case 0x9b: return;
    // PUSHF, POPF, SAHF, LAHF. In protected mode the I/O privilege reads as 3. FD5h are the flags that a
    // program can change (0 to 11 without the reserved ones), D5h those of them in the lowest byte.
    case 0x9c: push(v, (fl & 0x7fff) | 2 | 0x3000 * pm); return;
    case 0x9d: setfl(pop(v), 0xfd5); return;
    case 0x9e: setfl(b(4), 0xd5); return;
    case 0x9f: b(4) = (fl & 0xd5) | 2; return;
    // MOV between AL or (E)AX and a plain address
    case 0xa0:
    case 0xa1: {
        u32 o = fetch(a32 ? 4 : 2);
        setreg(AX, z, rd(segov >= 0 ? segov : DS, o, z));
        return;
    }
    case 0xa2:
    case 0xa3: {
        u32 o = fetch(a32 ? 4 : 2);
        wr(segov >= 0 ? segov : DS, o, z, reg(AX, z));
        return;
    }
    // TEST with a constant
    case 0xa8:
    case 0xa9: alu(4, reg(AX, z), fetch(z), z); return;
    // Shifts by a constant, by 1 and by CL. With a count of 0 the operand is read but not written.
    case 0xc0:
    case 0xc1: {
        modrm();
        u32 a = ea(z);
        u32 n = fetch(1);
        u32 x = shift(regf, a, n, z);
        if (n & 31) setea(z, x);
        return;
    }
    case 0xd0:
    case 0xd1:
        modrm();
        setea(z, shift(regf, ea(z), 1, z));
        return;
    case 0xd2:
    case 0xd3: {
        modrm();
        u32 a = ea(z);
        u32 x = shift(regf, a, b(1), z);
        if (b(1) & 31) setea(z, x);
        return;
    }
    // RET, with n bytes of arguments to remove
    case 0xc2: {
        u32 n = fetch(2), ip = peek(v, 0);
        jump(ip);
        drop(v + n);
        return;
    }
    case 0xc3: {
        u32 ip = peek(v, 0);
        jump(ip);
        drop(v);
        return;
    }
    // LES and LDS
    case 0xc4:
    case 0xc5: {
        modrm();
        if (mod == 3) throw Fault{6, 0};
        u32 o = rd(eseg, eoff, v);
        u16 q = rd(eseg, eoff + v, 2);
        loadSeg(op == 0xc4 ? ES : DS, q);
        setreg(regf, v, o);
        return;
    }
    // MOV constant to operand
    case 0xc6:
    case 0xc7:
        modrm();
        setea(z, fetch(z));
        return;
    // ENTER: n bytes of local variables, l levels of nested frames
    case 0xc8: {
        u32 n = fetch(2), l = fetch(1) & 31;
        push(v, r[BP]);
        u32 fp = r[SP];
        u32 m = s[SS].big ? 0xffffffff : 0xffff;
        for (u32 i = 1; i < l; i++) {
            u32 bp = (r[BP] - v * i) & m;
            push(v, rd(SS, bp, v));
        }
        if (l) push(v, fp);
        setreg(BP, v, fp);
        r[SP] = (r[SP] & ~m) | ((r[SP] - n) & m);
        return;
    }
    // LEAVE. SP changes only after the read has succeeded.
    case 0xc9: {
        u32 m = s[SS].big ? 0xffffffff : 0xffff;
        u32 x = rd(SS, r[BP] & m, v);
        r[SP] = (r[SP] & ~m) | (r[BP] & m);
        drop(v);
        setreg(BP, v, x);
        return;
    }
    // RETF
    case 0xca:
    case 0xcb: {
        u32 n = op == 0xca ? fetch(2) : 0;
        u32 o = peek(v, 0);
        u16 q = peek(v, v);
        farJump(q, o);
        drop(2 * v + n);
        return;
    }
    // INT 3, INT n, INTO
    case 0xcc: onInt(3); return;
    case 0xcd: {
        u32 n = fetch(1);
        onInt(n);
        return;
    }
    case 0xce:
        if (fl & OF) onInt(4);
        return;
    // IRET
    case 0xcf: {
        u32 o = peek(v, 0);
        u16 q = peek(v, v);
        u32 f = peek(v, 2 * v);
        farJump(q, o);
        drop(3 * v);
        setfl(f, 0xfd5);
        return;
    }
    // AAM and AAD, with any base, not just 10
    case 0xd4: {
        u32 n = fetch(1);
        if (!n) throw Fault{0, 0};
        u8 a = b(0);
        b(4) = a / n;
        b(0) = a % n;
        szp(b(0), 1);
        return;
    }
    case 0xd5: {
        u32 n = fetch(1);
        b(0) = b(0) + b(4) * n;
        b(4) = 0;
        szp(b(0), 1);
        return;
    }
    // SALC, undocumented: AL becomes FFh if carry is set, else 0.
    case 0xd6: b(0) = fl & CF ? 255 : 0; return;
    // XLAT
    case 0xd7: {
        u32 o = (a32 ? r[BX] : w(BX)) + b(0);
        if (!a32) o &= 0xffff;
        b(0) = rd(segov >= 0 ? segov : DS, o, 1);
        return;
    }
    // LOOPNE, LOOPE, LOOP; then JCXZ
    case 0xe0:
    case 0xe1:
    case 0xe2: {
        s8 d = fetch(1);
        u32 m = a32 ? 0xffffffff : 0xffff;
        u32 c = (r[CX] - 1) & m;
        r[CX] = (r[CX] & ~m) | c;
        if (c && (op == 0xe2 || !!(fl & ZF) == (op == 0xe1))) jump(eip + d);
        return;
    }
    case 0xe3: {
        s8 d = fetch(1);
        if (!(a32 ? r[CX] : w(CX))) jump(eip + d);
        return;
    }
    // IN and OUT, with the port as a byte or in DX
    case 0xe4:
    case 0xe5: {
        u32 p = fetch(1);
        setreg(AX, z, in(p, z));
        return;
    }
    case 0xe6:
    case 0xe7: {
        u32 p = fetch(1);
        out(p, reg(AX, z), z);
        return;
    }
    case 0xec:
    case 0xed: setreg(AX, z, in(w(DX), z)); return;
    case 0xee:
    case 0xef: out(w(DX), reg(AX, z), z); return;
    // CALL near. The target is checked before the push, so a bad one leaves the stack alone.
    case 0xe8: {
        s32 d = sx(fetch(v), v);
        u32 ret = eip;
        u32 t = eip + d;
        if (!o32) t &= 0xffff;
        if (t > s[CS].limit) throw Fault{13, 0};
        push(v, ret);
        eip = t;
        return;
    }
    // JMP near, far, short
    case 0xe9: {
        s32 d = sx(fetch(v), v);
        jump(eip + d);
        return;
    }
    case 0xea: {
        u32 o = fetch(v);
        u16 q = fetch(2);
        farJump(q, o);
        return;
    }
    case 0xeb: {
        s8 d = fetch(1);
        jump(eip + d);
        return;
    }
    // HLT is for ring 0 only.
    case 0xf4: throw Fault{13, 0};
    // CMC, CLC, STC, CLI, STI, CLD, STD. CLI and STI are obeyed; the privilege level is not checked.
    case 0xf5: fl ^= CF; return;
    case 0xf8: fl &= ~CF; return;
    case 0xf9: fl |= CF; return;
    case 0xfa: fl &= ~IF; return;
    case 0xfb: fl |= IF; return;
    case 0xfc: fl &= ~DF; return;
    case 0xfd: fl |= DF; return;
    case 0xf6:
    case 0xf7: grp3(z); return;
    // /0 INC, /1 DEC; with FFh also /2 CALL near, /3 CALL far, /4 JMP near, /5 JMP far, /6 PUSH
    case 0xfe:
    case 0xff: {
        modrm();
        if (regf < 2) {
            setea(z, incdec(ea(z), z, regf));
            return;
        }
        if (op == 0xfe) throw Fault{6, 0};
        if (regf == 2) {
            u32 t = ea(v);
            if (t > s[CS].limit) throw Fault{13, 0};
            push(v, eip);
            eip = t;
            return;
        }
        if (regf == 4) {
            jump(ea(v));
            return;
        }
        if (regf == 6) {
            push(v, ea(v));
            return;
        }
        // The far forms need a pointer in memory: offset, then selector.
        if (regf == 7 || mod == 3) throw Fault{6, 0};
        if (mod == 3) throw Fault{6, 0};
        u32 o = rd(eseg, eoff, v);
        u16 q = rd(eseg, eoff + v, 2);
        if (regf == 5) {
            farJump(q, o);
            return;
        }
        Seg c = codeSeg(q);
        if (o > c.limit) throw Fault{13, 0};
        push(v, s[CS].sel);
        push(v, eip);
        s[CS] = c;
        eip = o;
        return;
    }
    }
    // INC and DEC of a register, then PUSH and POP
    if (op >= 0x40 && op < 0x50) {
        int i = op & 7;
        setreg(i, v, incdec(reg(i, v), v, op & 8));
        return;
    }
    if (op >= 0x50 && op < 0x58) {
        push(v, r[op & 7]);
        return;
    }
    if (op >= 0x58 && op < 0x60) {
        u32 x = pop(v);
        setreg(op & 7, v, x);
        return;
    }
    // Jcc with a short distance
    if (op >= 0x70 && op < 0x80) {
        s8 d = fetch(1);
        if (cond(op & 15)) jump(eip + d);
        return;
    }
    // XCHG with (E)AX
    if (op >= 0x91 && op < 0x98) {
        u32 a = reg(AX, v);
        setreg(AX, v, reg(op & 7, v));
        setreg(op & 7, v, a);
        return;
    }
    // MOV constant to register
    if (op >= 0xb0 && op < 0xb8) {
        b(op & 7) = fetch(1);
        return;
    }
    if (op >= 0xb8 && op < 0xc0) {
        setreg(op & 7, v, fetch(v));
        return;
    }
    // Coprocessor. There is none: either exception 7, or the instruction is read and does nothing. A memory
    // operand is not touched.
    if (op >= 0xd8 && op < 0xe0) {
        if (em) throw Fault{7, 0};
        modrm();
        return;
    }
    throw Fault{6, 0};
}

// Executes one instruction, and on a fault puts the state back to the snapshot. For a repeated string
// instruction strop() moves the snapshot on after each round, so the rounds already done stay done.
void Cpu::one() {
    snap();
    snapIp = eip;
    count++;
    try {
        step();
    } catch (Fault f) {
        memcpy(r, snapR, sizeof r);
        fl = snapFl;
        eip = snapIp;
        onFault(f.vec, f.err);
    }
}

// Executes n instructions, or until the host sets stop. An interrupt comes only between two instructions,
// with IF set, and not right after a load of SS.
void Cpu::run(u64 n) {
    if (jit) return runJit(n);
    while (n-- && !stop) {
        if (irq && (fl & IF) && !shadow) onIrq();
        shadow = false;
        one();
    }
}

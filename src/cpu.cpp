#include "cpu.h"

static inline u32 msk(int z) {
    return z == 4 ? 0xffffffffu : (1u << (8 * z)) - 1;
}

static inline u32 top(int z) {
    return 1u << (8 * z - 1);
}

static inline s32 sx(u32 v, int z) {
    return z == 1 ? (s8)v : z == 2 ? (s16)v : (s32)v;
}

bool Cpu::desc(u16 sel, u32 &lo, u32 &hi) {
    if (!(sel & 4)) { // the only GDT selector programs use: 40h, the BIOS data area
        if ((sel & ~7) != 0x40) return false;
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

void Cpu::unpack(u32 lo, u32 hi, Seg &o) {
    o.base = (lo >> 16) | (hi & 0xff) << 16 | (hi & 0xff000000);
    o.limit = (lo & 0xffff) | (hi & 0xf0000);
    if (hi & 0x800000) o.limit = o.limit << 12 | 0xfff;
    o.acc = hi >> 8;
    o.big = hi >> 22 & 1;
    o.ok = true;
}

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
    if (!(sel & ~3)) {
        if (g == SS) throw Fault{13, 0};
        s[g].sel = sel;
        s[g].ok = false;
        return;
    }
    u32 lo, hi, e = sel & ~3u;
    if (!desc(sel, lo, hi)) throw Fault{13, e};
    u8 a = hi >> 8;
    if (!(a & 0x10)) throw Fault{13, e};
    if (g == SS ? ((a & 8) || !(a & 2)) : ((a & 8) && !(a & 2))) throw Fault{13, e};
    if (!(a & 0x80)) throw Fault{g == SS ? 12 : 11, e};
    if ((sel & 4) && !(a & 1)) {
        mem[ldt + (sel & ~7u) + 5] |= 1;
        hi |= 0x100;
    }
    unpack(lo, hi, s[g]);
    s[g].sel = sel;
}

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
    o.sel = sel | 3;
    return o;
}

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

void Cpu::modrm() {
    u32 m = fetch(1);
    mod = m >> 6;
    regf = m >> 3 & 7;
    rm = m & 7;
    if (mod == 3) return;
    int g = DS;
    u32 o = 0;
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
        int base = rm;
        if (rm == 4) {
            u32 q = fetch(1);
            int sc = q >> 6, ix = q >> 3 & 7;
            base = q & 7;
            if (ix != 4) o += r[ix] << sc;
        }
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

void Cpu::szp(u32 v, int z) {
    fl &= ~(SF | ZF | PF);
    v &= msk(z);
    if (!v) fl |= ZF;
    if (v & top(z)) fl |= SF;
    if (!(__builtin_popcount(v & 255) & 1)) fl |= PF;
}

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
        if (~(a ^ b) & (a ^ v) & t) fl |= OF;
        if ((a ^ b ^ v) & 16) fl |= AF;
        break;
    }
    case 3: c = fl & CF; [[fallthrough]];
    case 5:
    case 7: {
        u64 y = (u64)b + c;
        v = (a - (u32)y) & m;
        fl &= ~(CF | OF | AF);
        if (a < y) fl |= CF;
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

u32 Cpu::incdec(u32 a, int z, bool dec) {
    u32 c = fl & CF;
    u32 v = alu(dec ? 5 : 0, a, 1, z);
    fl = (fl & ~CF) | c;
    return v;
}

u32 Cpu::shift(int op, u32 a, u32 n, int z) {
    n &= 31;
    if (!n) return a & msk(z);
    int bits = 8 * z;
    u32 m = msk(z), t = top(z);
    a &= m;
    u32 v = a;
    bool c = fl & CF, o = false;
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
    fl &= ~(CF | OF);
    if (c) fl |= CF;
    if (o) fl |= OF;
    if (op >= 4) {
        szp(v, z);
        fl &= ~AF;
    } // AF is undefined after shifts and products: always 0 here, so that both engines agree
    return v;
}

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

void Cpu::strop(int op) {
    int z = op & 1 ? (o32 ? 4 : 2) : 1;
    u32 am = a32 ? 0xffffffff : 0xffff;
    int src = segov >= 0 ? segov : DS;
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
        if (cmp && (rep == 0xf3) != !!(fl & ZF)) return;
        if (n > 65536) {
            eip = start;
            return;
        }
    }
}

void Cpu::grp3(int z) {
    modrm();
    u32 a = ea(z);
    switch (regf) {
    case 0:
    case 1: alu(4, a, fetch(z), z); break;
    case 2: setea(z, ~a); break;
    case 3: {
        u32 v = alu(5, 0, a, z);
        setea(z, v);
        break;
    }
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
        bool c = regf == 4 ? (v >> (8 * z)) != 0 && z != 4 ? ((v >> (8 * z)) & msk(z)) != 0
                                                           : (v >> 32) != 0 && z == 4
                           : (s64)v != (s64)sx((u32)v, z);
        fl &= ~(CF | OF | AF);
        szp((u32)v, z);
        if (c) fl |= CF | OF;
        break;
    }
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
    case 7: {
        s64 d = sx(a, z);
        if (!d) throw Fault{0, 0};
        s64 n = z == 1   ? (s16)w(AX)
                : z == 2 ? (s32)((u32)w(DX) << 16 | w(AX))
                         : (s64)((u64)r[DX] << 32 | r[AX]);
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

void Cpu::op0f() {
    int z = o32 ? 4 : 2;
    u32 op = fetch(1);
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
    case 0x06: throw Fault{13, 0};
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
    case 0xaf: {
        modrm();
        s64 v = (s64)sx(reg(regf, z), z) * sx(ea(z), z);
        setreg(regf, z, v);
        fl &= ~(CF | OF | AF);
        szp((u32)v, z);
        if (v != sx((u32)v, z)) fl |= CF | OF;
        return;
    }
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
    case 0xc0:
    case 0xc1: {
        modrm();
        int y = op & 1 ? z : 1;
        u32 a = ea(y), v = alu(0, a, reg(regf, y), y);
        setea(y, v);
        setreg(regf, y, a);
        return;
    }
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
    case 0xff: {
        if (s[CS].base != 0xf0000) throw Fault{6, 0};
        u32 n = fetch(2);
        onHost(n);
        return;
    }
    }
    throw Fault{6, 0};
}

void Cpu::step() {
    segov = -1;
    rep = 0;
    o32 = a32 = s[CS].big;
    int z;
    u32 op;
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
    z = op & 1 ? (o32 ? 4 : 2) : 1;
    int v = o32 ? 4 : 2;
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
    case 0x62: {
        modrm();
        if (mod == 3) throw Fault{6, 0};
        s32 i = sx(reg(regf, v), v), l = sx(rd(eseg, eoff, v), v), h = sx(rd(eseg, eoff + v, v), v);
        if (i < l || i > h) throw Fault{5, 0};
        return;
    }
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
    case 0x68: push(v, fetch(v)); return;
    case 0x6a: push(v, (s8)fetch(1)); return;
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
    case 0x8c:
        modrm();
        if (regf > 5) throw Fault{6, 0};
        setea(mod == 3 ? v : 2, s[regf].sel);
        return;
    case 0x8d:
        modrm();
        if (mod == 3) throw Fault{6, 0};
        setreg(regf, v, eoff);
        return;
    case 0x8e:
        modrm();
        if (regf > 5 || regf == CS) throw Fault{6, 0};
        loadSeg(regf, ea(2));
        shadow = regf == SS;
        return;
    case 0x8f: {
        u32 x = peek(v, 0);
        u32 sp = r[SP];
        drop(v);
        modrm();
        (void)sp;
        setea(v, x);
        return;
    }
    case 0x90: return;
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
    case 0x9b: return;
    case 0x9c: push(v, (fl & 0x7fff) | 2 | 0x3000 * pm); return;
    case 0x9d: setfl(pop(v), 0xfd5); return;
    case 0x9e: setfl(b(4), 0xd5); return;
    case 0x9f: b(4) = (fl & 0xd5) | 2; return;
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
    case 0xa8:
    case 0xa9: alu(4, reg(AX, z), fetch(z), z); return;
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
    case 0xc6:
    case 0xc7:
        modrm();
        setea(z, fetch(z));
        return;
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
    case 0xc9: {
        u32 m = s[SS].big ? 0xffffffff : 0xffff;
        u32 x = rd(SS, r[BP] & m, v);
        r[SP] = (r[SP] & ~m) | (r[BP] & m);
        drop(v);
        setreg(BP, v, x);
        return;
    }
    case 0xca:
    case 0xcb: {
        u32 n = op == 0xca ? fetch(2) : 0;
        u32 o = peek(v, 0);
        u16 q = peek(v, v);
        farJump(q, o);
        drop(2 * v + n);
        return;
    }
    case 0xcc: onInt(3); return;
    case 0xcd: {
        u32 n = fetch(1);
        onInt(n);
        return;
    }
    case 0xce:
        if (fl & OF) onInt(4);
        return;
    case 0xcf: {
        u32 o = peek(v, 0);
        u16 q = peek(v, v);
        u32 f = peek(v, 2 * v);
        farJump(q, o);
        drop(3 * v);
        setfl(f, 0xfd5);
        return;
    }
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
    case 0xd6: b(0) = fl & CF ? 255 : 0; return;
    case 0xd7: {
        u32 o = (a32 ? r[BX] : w(BX)) + b(0);
        if (!a32) o &= 0xffff;
        b(0) = rd(segov >= 0 ? segov : DS, o, 1);
        return;
    }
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
    case 0xf4: throw Fault{13, 0};
    case 0xf5: fl ^= CF; return;
    case 0xf8: fl &= ~CF; return;
    case 0xf9: fl |= CF; return;
    case 0xfa: fl &= ~IF; return;
    case 0xfb: fl |= IF; return;
    case 0xfc: fl &= ~DF; return;
    case 0xfd: fl |= DF; return;
    case 0xf6:
    case 0xf7: grp3(z); return;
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
    if (op >= 0x70 && op < 0x80) {
        s8 d = fetch(1);
        if (cond(op & 15)) jump(eip + d);
        return;
    }
    if (op >= 0x91 && op < 0x98) {
        u32 a = reg(AX, v);
        setreg(AX, v, reg(op & 7, v));
        setreg(op & 7, v, a);
        return;
    }
    if (op >= 0xb0 && op < 0xb8) {
        b(op & 7) = fetch(1);
        return;
    }
    if (op >= 0xb8 && op < 0xc0) {
        setreg(op & 7, v, fetch(v));
        return;
    }
    if (op >= 0xd8 && op < 0xe0) {
        if (em) throw Fault{7, 0};
        modrm();
        return;
    }
    throw Fault{6, 0};
}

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

void Cpu::run(u64 n) {
    if (jit) return runJit(n);
    while (n-- && !stop) {
        if (irq && (fl & IF) && !shadow) onIrq();
        shadow = false;
        one();
    }
}

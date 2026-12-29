// Random programs on the interpreter and on the translator: registers, flags, segments, memory, faults must be the same.
// build/fuzz seed seconds
#include "../src/cpu.h"
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>
using std::vector; enum { Size = 0x120000 };
static std::mt19937_64 rng; static u32 R(u32 n) { return rng() % n; }
struct Log { vector<u64> v; };
static void hook(Cpu &c, Log &l) {
    c.onInt = [&](int n) { l.v.push_back(0x100 + n); }; c.onFault = [&](int n, u32 e) { l.v.push_back(0x20000 + n * 256ull + ((u64)e << 32)); if (++c.eip > c.s[CS].limit || l.v.size() > 400) c.stop = true; }; c.onHost = [&](int n) { l.v.push_back(0x300000 + n); };
    c.onIrq = [] {}; c.in = [&](u16 p, int z) { l.v.push_back(0x400000 + p); return p * 0x01234567u + z; }; c.out = [&](u16 p, u32 v, int) { l.v.push_back(0x500000 + p + ((u64)v << 32)); };
    c.vrd = [&](u32 a) { l.v.push_back(0x600000 + a); return (u8)(a * 7); }; c.vwr = [&](u32 a, u8 v) { l.v.push_back(0x800000 + a + ((u64)v << 32)); }; }
struct St { u32 r[8], eip, fl; Seg s[6]; bool pm; vector<u8> mem; };
static void put(Cpu &c, const St &s, bool all) { memcpy(c.r, s.r, 32); c.eip = s.eip; c.fl = s.fl; for (int g = 0; g < 6; g++) c.s[g] = s.s[g]; c.pm = s.pm; c.stop = c.shadow = c.irq = false; if (all) memcpy(c.lin(0, Size), s.mem.data(), Size); }
static bool eq(const Seg &a, const Seg &b) { return a.sel == b.sel && a.base == b.base && a.limit == b.limit && a.acc == b.acc && a.big == b.big && a.ok == b.ok; }
static const char *diff(Cpu &a, Cpu &b, Log &x, Log &y) {
    static char t[200]; for (int k = 0; k < 8; k++) if (a.r[k] != b.r[k]) { snprintf(t, 200, "register %d: %x, translated %x", k, a.r[k], b.r[k]); return t; }
    if (a.fl != b.fl) { snprintf(t, 200, "flags %x, translated %x", a.fl, b.fl); return t; } if (a.eip != b.eip) { snprintf(t, 200, "eip %x, translated %x", a.eip, b.eip); return t; }
    if (a.count != b.count) { snprintf(t, 200, "count %llu, translated %llu", a.count, b.count); return t; } for (int g = 0; g < 6; g++) if (!eq(a.s[g], b.s[g])) return "segment";
    if (x.v != y.v) { int o = snprintf(t, 200, "host calls"); for (size_t k = 0; k < 4; k++) o += snprintf(t + o, 200 - o, " %llx/%llx", k < x.v.size() ? x.v[k] : 0, k < y.v.size() ? y.v[k] : 0); return t; } if (memcmp(a.mem.data(), b.mem.data(), Size)) { u32 k = 0; while (a.mem[k] == b.mem[k]) k++; snprintf(t, 200, "memory %x: %02x, translated %02x", k, a.mem[k], b.mem[k]); return t; } return nullptr; }
static u32 val() { static const u32 E[] = {0, 1, 2, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x10000, 0x7fffffff, 0x80000000, 0xffffffff, 0x1f, 0x20, 0x21, 0xfffe, 0xfffd}; switch (R(5)) { case 0: return rng(); case 1: return E[R(19)]; case 2: return R(65536); default: return R(4096); } }
static void code(vector<u8> &o) { // one instruction, usually one that the translator knows
    static const u8 P[] = {0x66, 0x66, 0x66, 0x67, 0x67, 0x26, 0x2e, 0x36, 0x3e, 0x64, 0x65, 0xf2, 0xf3, 0xf0};
    static const u8 J[] = {0xe2, 0xe3, 0xe8, 0xe9, 0xeb, 0xc2, 0xc3, 0xca, 0xcb, 0x9a, 0xe0, 0xe1, 0xcd, 0xf4, 0xcf, 0xea}; while (!R(6)) o.push_back(P[R(14)]);
    if (!R(12)) { static const u8 S[] = {0xa4, 0xa5, 0xaa, 0xab, 0xa6, 0xa7, 0xae, 0xaf, 0xac, 0xad}; if (R(3)) o.push_back(0xf2 + R(2)); o.push_back(S[R(10)]); return; }
    if (!R(40)) { if (R(2)) o.push_back(0x67); o.push_back(0x8f); o.push_back(R(2) * 64 + 4); o.push_back(R(2) ? 0x24 : R(256)); o.push_back(R(64)); return; }
    if (!R(40)) { if (R(2)) { o.push_back(0x17); return; } o.push_back(0x8e); o.push_back(0xd0 + R(8)); return; }
    int k = R(100); auto tail = [&](int n) { while (n--) o.push_back(R(3) ? R(256) : R(2) ? 0 : 0xff); };
    if (k < 25) { o.push_back(R(8) * 8 + R(6)); tail(1 + R(3)); } else if (k < 34) { o.push_back(0x40 + R(16)); } else if (k < 40) { o.push_back(0x50 + R(16)); }
    else if (k < 47) { o.push_back(0x70 + R(16)); o.push_back(R(24)); } else if (k < 57) { o.push_back(0x80 + R(16)); tail(2 + R(3)); } else if (k < 65) { static const u8 S[] = {0xc0, 0xc1, 0xd0, 0xd1, 0xd2, 0xd3}; o.push_back(S[R(6)]); tail(2); }
    else if (k < 72) { static const u8 S[] = {0xf6, 0xf7, 0xfe, 0xff}; o.push_back(S[R(4)]); tail(2 + R(2)); } else if (k < 76) { o.push_back(0xa0 + R(16)); tail(2); } else if (k < 80) { o.push_back(0xb0 + R(16)); tail(2); }
    else if (k < 84) { o.push_back(0xf5 + R(9)); } else if (k < 92) { o.push_back(0x0f); static const u8 S[] = {0xaf, 0xb6, 0xb7, 0xbe, 0xbf, 0xa0, 0xa8, 0xa1, 0xa9, 0xb4, 0xb5, 0xb2, 0xa4, 0xac, 0xa3, 0xab, 0xba, 0xbc, 0xbd}; int q = R(5); if (q < 2) { o.push_back(0x90 + R(16)); tail(1); } else if (q == 2) { o.push_back(0x80 + R(16)); o.push_back(R(16)); o.push_back(0); } else { o.push_back(S[R(19)]); tail(2); } }
    else if (k < 95) { u8 j = J[R(16)]; o.push_back(j); o.push_back(R(20)); if (j == 0xe8 || j == 0xe9 || j == 0xc2 || j == 0xca) o.push_back(0); if (j == 0x9a || j == 0xea) { o.push_back(R(2)); o.push_back(R(20) * 8 | 7); o.push_back(0); } }
    else if (k < 98) { static const u8 S[] = {0x69, 0x6b, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xd7, 0x68, 0x6a, 0x98, 0x99, 0x9c, 0x9d, 0x9e, 0x9f, 0x90, 0x60, 0x61}; o.push_back(S[R(20)]); tail(2 + R(2)); } else tail(1 + R(3)); }
int main(int n, char **a) {
    u64 seed = n > 1 ? atoll(a[1]) : 1; double sec = n > 2 ? atof(a[2]) : 10; rng.seed(seed); setenv("JITHOT", "2", 0); Cpu &A = *new Cpu(Size), &B = *new Cpu(Size); Log x, y; hook(A, x); hook(B, y); B.jitOn(false);
    St s; s.mem.resize(Size); for (auto &v : s.mem) v = R(3) ? rng() : 0; put(A, s, true); put(B, s, true); A.ldt = B.ldt = 0x2000; A.ldtLimit = B.ldtLimit = 0xff; u64 progs = 0, runs = 0, ins = 0; int bad = 0; time_t t0 = time(0); A.count = B.count = 0;
    while (time(0) - t0 < sec && bad < 6) { progs++; bool pm = R(4), big = pm && R(3) == 0; u32 cb = 0x10000 + R(0x60000) / 16 * 16; vector<u8> o; int len = 4 + R(30); for (int k = 0; k < len; k++) code(o); if (o.size() < 200) o.resize(200, 0x90);
        u8 ld[256] = {}; // descriptors: 1-19 of all kinds
        for (int k = 1; k < 20; k++) { u32 b = R(4) ? R(0x90000) : cb + R(64), l = R(3) ? 0xffff : R(4096); static const u8 T[] = {0xf2, 0xf2, 0xf2, 0xf3, 0xfa, 0xfb, 0xf0, 0xf6, 0x72, 0xf8, 0xfe}; u8 t = T[R(11)]; bool hb = !R(4), g = !R(8); if (k > 14) { t = 0xfa; b = cb; l = 0xffff; hb = big; g = false; }
            u8 d[8] = {(u8)l, (u8)(l >> 8), (u8)b, (u8)(b >> 8), (u8)(b >> 16), t, (u8)(hb << 6 | g << 7), 0}; memcpy(ld + 8 * k, d, 8); }
        bool two = pm && !big && !R(30); if (two) { // switches between a 16-bit and a 32-bit stack in one place
            static const u8 D1[16] = {0xff, 0xff, 0, 0, 1, 0xf2, 0, 0, 0xff, 0xff, 0, 0, 1, 0xf2, 0xcf, 0}; memcpy(ld + 8, D1, 16); static const u8 C[] = {0x8e, 0xd0, 0x51, 0x52, 0x5b, 0xc8, 4, 0, 0, 0xc9, 0x40, 0x75, 0xf6, 0xcd, 0x20}; o.assign(C, C + 15); o.resize(200, 0x90); }
        for (Cpu *c : {&A, &B}) { memcpy(c->lin(0x2000, 256), ld, 256); memcpy(c->lin(cb, o.size()), o.data(), o.size()); }
        for (int rep = 0; rep < 12 && bad < 6; rep++) { s.pm = pm; for (auto &q : s.r) q = val(); if (R(8)) s.r[SP] = (R(3) ? 0 : rng() << 16 & 0xffff0000) | (R(6) ? 0x800 + R(0x4000) : 0xffe0 + R(32)); s.eip = 0; s.fl = ((u32)rng() & 0xfd5 & ~TF) | 2;
            if (!R(3)) s.r[CX] = s.r[CX] & 0xffff0000 | R(40); if (!R(3)) s.r[DI] = s.r[SI] + R(20) - 10;
            if (rep % 4 == 0) for (int g = 0; g < 6; g++) { Seg q; q.sel = R(20) * 8 | 7; q.base = R(5) ? R(0x90000) : cb + R(300); q.limit = R(4) ? 0xffff : R(8192); q.acc = pm ? (R(10) ? 0xf3 : R(2) ? 0xfb : 0xf1) : 0x93; q.big = pm && !R(4); q.ok = R(30); if (q.big && R(2)) q.limit = 0xffffffff;
                if (!R(30)) q.base = 0x9ff00 + R(0x200); if (g == CS) { q.base = cb; q.limit = R(6) ? 0xffff : 40 + R(200); q.acc = 0xfb; q.big = big; q.ok = true; } if (pm && g != CS && g != SS && !R(12)) { q.acc = 0xf7; q.limit = R(3000); } s.s[g] = q; if (g == DS && R(2)) s.s[DS] = s.s[ES]; }
            if (R(2)) s.r[R(8)] = R(20) * 8 | 7;
            if (two) { s.r[AX] = (1 + R(2)) * 8 | 7; s.r[SP] = 0x10000 + 0x100 * R(200); }
            put(A, s, false); put(B, s, false); if (R(2)) for (int k = 0; k < 8; k++) if (R(2)) { u32 l = s.s[SS].base + (s.r[SP] & 0xffff) + 2 * k; u16 v = R(20) * 8 | 7; if (l < Size - 2) { memcpy(A.lin(l, 2), &v, 2); memcpy(B.lin(l, 2), &v, 2); } }
            s.mem = A.mem; u32 c = 1 + R(150); x.v.clear(); y.v.clear(); u64 c0 = A.count; A.run(c); B.run(c); runs++; ins += A.count - c0;
            if (const char *d = diff(A, B, x, y)) { bad++; printf("seed %llu program %llu run %d: %s\n", seed, progs, rep, d); u32 at = 0; const char *f = nullptr;
                for (u32 m = 1; m <= c && !f; m++) for (int q = 0; q < 9 && !f; q++) { put(A, s, true); if (q) put(B, s, B.mem != s.mem); else put(B, s, true); A.count = B.count = 0; x.v.clear(); y.v.clear(); A.run(m); B.run(m); f = diff(A, B, x, y); at = m; if (B.mem != s.mem && !f) break; }
                printf("  first after %u instructions: %s; pm %d big %d ss.big %d; fault/host %zu\n  path:", at, f ? f : "not repeated", pm, big, s.s[SS].big, x.v.size()); put(A, s, true); A.stop = false; for (u32 m = 0; m < at && !A.stop; m++) { u32 l = A.s[CS].base + A.eip; if (at - m <= 7) { printf(" %x[", A.eip); u32 l1 = l; for (int k = 0; k < 7 && l1 + k < Size; k++) printf("%02x", A.mem[l1 + k]); printf("]"); } A.run(1); } printf("\n"); fflush(stdout);
                s.mem = A.mem; put(A, s, true); put(B, s, true); A.count = B.count = 0; } } }
    printf("seed %llu: %llu programs, %llu runs, %llu million instructions, %d wrong\n", seed, progs, runs, ins / 1000000, bad); B.jitStats(); return bad != 0; }

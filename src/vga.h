// 640x480x16 VGA for Windows' own VGA.DRV: kept as the reference our display driver is compared with.
#pragma once
#include "cpu.h"

struct Vga {
    u8 plane[4][65536] = {}, latch[4] = {}, seq[8] = {0, 0, 15, 0, 6},
       gc[16] = {0, 0, 0, 0, 0, 0, 5, 15, 255}, crtc[32] = {}, attr[32] = {}, dac[256][3] = {};
    u8 si = 0, gi = 0, ci = 0, ai = 0, dr = 0, dw = 0, dc = 0, rc = 0, stat = 0;
    bool aff = false;
    u64 writes = 0;

    void mode12() {
        static const u8 p[16] = {0, 1, 2, 3, 4, 5, 0x14, 7, 0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f};
        memcpy(attr, p, 16);
        memset(plane, 0, sizeof plane);
        seq[2] = 15;
        memset(gc, 0, 16);
        gc[6] = 5;
        gc[7] = 15;
        gc[8] = 255;
        crtc[0x13] = 40;
        attr[0x12] = 15;
        for (int i = 0; i < 64; i++) {
            dac[i][0] = (i >> 2 & 1) * 42 + (i >> 5 & 1) * 21;
            dac[i][1] = (i >> 1 & 1) * 42 + (i >> 4 & 1) * 21;
            dac[i][2] = (i & 1) * 42 + (i >> 3 & 1) * 21;
        }
    }

    u8 rd(u32 a) {
        a &= 0xffff;
        for (int p = 0; p < 4; p++) latch[p] = plane[p][a];
        if (!(gc[5] & 8)) return latch[gc[4] & 3];
        u8 v = 255;
        for (int p = 0; p < 4; p++)
            if (gc[7] >> p & 1) v &= ~(latch[p] ^ (gc[2] >> p & 1 ? 255 : 0));
        return v;
    }

    void wr(u32 a, u8 v) {
        a &= 0xffff;
        writes++;
        int m = gc[5] & 3;
        int n = gc[3] & 7;
        u8 ro = n ? (v >> n | v << (8 - n)) : v;
        for (int p = 0; p < 4; p++) {
            if (!(seq[2] >> p & 1)) continue;
            u8 d, bm = gc[8];
            if (m == 1) {
                plane[p][a] = latch[p];
                continue;
            }
            if (m == 0)
                d = gc[1] >> p & 1 ? (gc[0] >> p & 1 ? 255 : 0) : ro;
            else if (m == 2)
                d = v >> p & 1 ? 255 : 0;
            else {
                d = gc[0] >> p & 1 ? 255 : 0;
                bm &= ro;
            }
            switch (gc[3] >> 3 & 3) {
            case 1: d &= latch[p]; break;
            case 2: d |= latch[p]; break;
            case 3: d ^= latch[p]; break;
            }
            plane[p][a] = (d & bm) | (latch[p] & ~bm);
        }
    }

    u8 in(u16 p) {
        switch (p) {
        case 0x3c0: return ai;
        case 0x3c1: return attr[ai & 31];
        case 0x3c4: return si;
        case 0x3c5: return seq[si & 7];
        case 0x3ce: return gi;
        case 0x3cf: return gc[gi & 15];
        case 0x3d4: return ci;
        case 0x3d5: return crtc[ci & 31];
        case 0x3cc: return 0xe3;
        case 0x3c7: return 3;
        case 0x3c8: return dw;
        case 0x3c9: {
            u8 v = dac[dr][rc];
            if (++rc == 3) rc = 0, dr++;
            return v;
        }
        case 0x3da: aff = false; return stat ^= 9;
        }
        return 255;
    }

    void out(u16 p, u8 v) {
        switch (p) {
        case 0x3c0:
            if (!aff)
                ai = v;
            else
                attr[ai & 31] = v;
            aff = !aff;
            break;
        case 0x3c4: si = v; break;
        case 0x3c5: seq[si & 7] = v; break;
        case 0x3ce: gi = v; break;
        case 0x3cf: gc[gi & 15] = v; break;
        case 0x3d4: ci = v; break;
        case 0x3d5: crtc[ci & 31] = v; break;
        case 0x3c7:
            dr = v;
            rc = 0;
            break;
        case 0x3c8:
            dw = v;
            dc = 0;
            break;
        case 0x3c9:
            dac[dw][dc] = v & 63;
            if (++dc == 3) dc = 0, dw++;
            break;
        }
    }

    void frame(u32 *o) {
        u32 st = crtc[12] << 8 | crtc[13], pal[16];
        for (int i = 0; i < 16; i++) {
            u8 *d = dac[attr[i] & 63];
            pal[i] = 0xff000000 | (d[0] * 255 / 63) << 16 | (d[1] * 255 / 63) << 8 | (d[2] * 255 / 63);
        }
        for (int i = 0; i < 38400; i++) {
            u32 a = (st + i) & 0xffff;
            for (int b = 0; b < 8; b++) {
                int c = 0;
                for (int p = 0; p < 4; p++) c |= (plane[p][a] >> (7 - b) & 1) << p;
                o[i * 8 + b] = pal[c];
            }
        }
    }
};

// sound.h: the native half of the sound drivers W31SND.DRV and W31MAP.DRV (src/drv/sound.s), for both modes.
//
// The 16-bit half passes on what MMSYSTEM asks: messages for wave output and MIDI
// output. devMsg() answers them with the mixer and the synthesizer of audio.h.
// Message numbers, structures and errors are those of Windows' driver kit.
//
// Included by host.cpp and core/media.h. It uses names that both have: the processor c, p16(), g16(), ent(),
// baseOf(), at(), host(), lg(), and for waking Windows inLock and inCv.
//
// The way back: a program wants to hear when a buffer has been played. finished() puts a Note in the list for
// it. The mixer calls sndWake() from its thread, which leads to an "interrupt" at sndSel:sndOff in the 16-bit
// half. That fetches the notes one by one (soundCall 3) and gives each to MMSYSTEM's DriverCallback.
//
// Sizes and offsets used below:
//   WAVEHDR        0 data, 4 length in bytes, 16 flags, 20 loops
//                  flags: 1 done, 2 prepared, 4 first and 8 last buffer of a loop, 10h waiting to be played
//   MIDIHDR        0 data, 4 length in bytes, 16 flags: 1 done, 2 prepared, 4 waiting
//   WAVEOPENDESC   0 handle, 2 format, 6 callback, 10 user data
//   MIDIOPENDESC   0 handle, 2 callback, 6 user data

#include "audio.h"

// The arguments of DriverCallback. cb: callback, fl: its
// kind, dev: handle, msg: message, user and p1, p2: data.
struct Note {
    u32 cb;
    u16 fl, dev, msg;
    u32 user, p1, p2;
};

// An open device. dev: handle in MMSYSTEM, s: stream in audio.h, ch: channels, bytes: per sample.
struct Snd {
    bool used = false, midi = false;
    u16 dev = 0, fl = 0;
    u32 cb = 0, user = 0;
    int s = -1, ch = 1, bytes = 1;
};

// The index in snd is what the driver gives MMSYSTEM as its own number for the device.
static Snd snd[32];
static std::deque<Note> notes;

// The procedure in the 16-bit half to call when notes are waiting, sndSel = 0 without one. sndNow: do it.
static u16 sndSel = 0, sndOff = 0;
static std::atomic<bool> sndNow{false};

// Volumes as Windows keeps them: left in the low word, right in the high word.
static u32 wVol = 0xffffffff, mVol = 0xffffffff;

// The MIDI file opened last has its music twice, see midiFile().
static bool midiTwice = false;

// Called by the mixer when a buffer is finished, from any thread. The lock makes sure that idle() in host.cpp
// is either before its check of sndNow or already waiting.
static void sndWake() {
    sndNow = true;
    { std::lock_guard<std::mutex> g(inLock); }
    inCv.notify_all();
}

// The linear address of a far pointer, 0 for NULL or a segment that is not in memory.
static u32 farLin(u32 p) {
    u8 *e = ent(p >> 16);
    return p >> 16 && e[5] & 0x80 ? baseOf(p >> 16) + (p & 0xffff) : 0;
}

// Changes the flags in a WAVEHDR or MIDIHDR at far pointer p.
static void hdrFlags(u32 p, u16 off, u16 on) {
    if (u32 a = farLin(p)) p16(a + 16, (g16(a + 16) & ~off) | on);
}

// Queues a message for the program, if it asked for any (bits 0 to 2 of the flags: the kind of callback).
static void note(Snd &d, u16 msg, u32 p1) {
    if (d.fl & 7) notes.push_back({d.cb, d.fl, d.dev, msg, d.user, p1, 0});
}

// Marks the headers of all played buffers as done and tells their programs. 3BDh: WOM_DONE.
static void finished() {
    int s;
    u32 id;
    while (waveDone(s, id))
        for (auto &d : snd)
            if (d.used && !d.midi && d.s == s) {
                hdrFlags(id, 0x10, 1);
                note(d, 0x3bd, id);
            }
}

// A volume of 16 bits as 0 to 1.
static float lvl(u16 v) {
    return v / 65535.f;
}

// Called for each file a program opens. A MIDI file with Microsoft's mark (FF 7F 03 00 00 41) has the music
// twice: channels 1 to 10 for a full synthesizer, 13 to 16 for a simple one. We then play only the first.
static void midiFile(const string &name) {
    size_t n = name.size();
    if (n < 4 || (strcasecmp(&name[n - 4], ".mid") && strcasecmp(&name[n - 4], ".rmi"))) return;
    string f;
    if (!host(name, f)) return;
    std::ifstream i(f, std::ios::binary);
    std::stringstream b;
    b << i.rdbuf();
    midiTwice = b.str().find(string("\xff\x7f\x03\0\0\x41", 6)) != string::npos;
}

// One message of MMSYSTEM. user: the device's number in snd (or where to store it when opening), p1 and p2:
// as the message has them. Returns 0 or an error:
//   4 already in use, 5 wrong handle, 8 not supported, 11 wrong parameter,
//   32 format not supported, 33 still playing, 34 (wave) and 64 (MIDI) header not prepared
static u32 devMsg(bool midi, u16 id, u16 msg, u32 user, u32 p1, u32 p2) {
    // The description of the device: 0 maker, 2 product, 4 version 3.10, 6 name. Then for MIDI 38 a
    // synthesizer, 40 voices, 42 notes, 44 all channels; for wave 38 all usual formats, 42 two channels.
    // Last: volume, left and right.
    auto caps = [&](u8 *q, u32 n) {
        memset(q, 0, n);
        p1 = farLin(p1);
        if (!p1) return 11u;
        q[0] = q[2] = 1;
        q[4] = 0x0a;
        q[5] = 3;
        strcpy((char *)q + 6, midi ? "Mac synthesizer" : "Mac sound");
        if (midi) {
            q[38] = 2;
            q[40] = 64;
            q[42] = 64;
            q[44] = q[45] = 255;
            q[46] = 3;
        } else {
            q[38] = 255;
            q[39] = 15;
            q[42] = 2;
            q[44] = 12;
        }
        n = std::min(n, p2);
        memcpy(c.lin(p1, n), q, n);
        return 0u;
    };
    // Finds a free entry in snd for p1, the ...OPENDESC. Returns its linear address, 0 if all are used.
    auto open = [&](Snd *&d) {
        for (auto &x : snd)
            if (!x.used) {
                d = &x;
                u32 a = farLin(p1);
                x = Snd();
                x.midi = midi;
                x.dev = g16(a);
                return a;
            }
        return 0u;
    };
    // First the messages that need no open device.
    u8 t[64];
    Snd *d = nullptr;
    if (msg == 100) return 0; // DRVM_INIT
    if (!midi) switch (msg) {
        // Wave: 3 number of devices, 4 description, 16 and 17 get and set the volume, 5 open.
        case 3: return 1;
        case 4: return caps(t, 48);
        case 16:
            if (u32 a = farLin(p1)) p32(a, wVol);
            return 0;
        case 17:
            wVol = p1;
            for (auto &x : snd)
                if (x.used && !x.midi) waveVolume(x.s, lvl(wVol), lvl(wVol >> 16));
            return 0;
        case 5: {
            u32 a = farLin(p1);
            if (!a) return 11;
            // The format: 0 kind (1 = PCM), 2 channels, 4 samples a second, 14 bits per sample.
            u32 f = farLin(g32(a + 2));
            if (!f) return 11;
            int ch = g16(f + 2), bits = g16(f + 14);
            u32 rate = g32(f + 4);
            if (g16(f) != 1 || ch < 1 || ch > 2 || (bits != 8 && bits != 16) || rate < 1000 || rate > 200000)
                return 32;
            // Bit 0: only a question whether the format is possible.
            if (p2 & 1) return 0;
            int s = waveNew(rate);
            if (s < 0) return 4;
            if (!open(d)) {
                waveFree(s);
                return 4;
            }
            d->cb = g32(a + 6);
            d->user = g32(a + 10);
            d->fl = p2 >> 16;
            d->s = s;
            d->ch = ch;
            d->bytes = bits / 8;
            d->used = true;
            waveVolume(s, lvl(wVol), lvl(wVol >> 16));
            if (u32 u = farLin(user)) p32(u, d - snd);
            audioUse(1);
            lg("sound: wave %u Hz, %d bits, %d channels", rate, bits, ch);
            note(*d, 0x3bb, 0);
            return 0;
        }
        }
    else
        // MIDI: 1 number of devices, 2 description, 10 and 11 get and set the volume, 3 open.
        switch (msg) {
        case 1: return 1;
        case 2: return caps(t, 50);
        case 10:
            if (u32 a = farLin(p1)) p32(a, mVol);
            return 0;
        case 11:
            mVol = p1;
            midiVolume(lvl(mVol), lvl(mVol >> 16));
            return 0;
        case 3: {
            u32 a = open(d);
            if (!a) return 4;
            d->cb = g32(a + 2);
            d->user = g32(a + 6);
            d->fl = p2 >> 16;
            d->used = true;
            if (u32 u = farLin(user)) p32(u, d - snd);
            midiReset();
            audioUse(1);
            lg("sound: MIDI%s", midiTwice ? ", channels 1 to 10" : "");
            note(*d, 0x3c7, 0);
            return 0;
        }
        }
    // "Not supported" is the right answer here: MMSYSTEM then prepares
    // the headers itself, and there are no patches to load.
    if (midi && (msg == 5 || msg == 6 || msg == 12 || msg == 13)) return 8;
    if (!midi && (msg == 7 || msg == 8)) return 8;
    if (user >= 32 || !snd[user].used || snd[user].midi != midi) return 5;
    d = &snd[user];
    // MIDI: 4 close, 7 a short message, 8 a long one, 9 reset.
    if (midi) switch (msg) {
        case 4:
            midiReset();
            note(*d, 0x3c8, 0);
            d->used = false;
            audioUse(-1);
            return 0;
        case 7: {
            // Status, then two data bytes. Without a status byte (below 80h) it is dropped.
            int s = p1 & 255;
            if (s < 0x80 || (midiTwice && s < 0xf0 && (s & 15) > 9)) return 0;
            if (s < 0xf0) midiSend(s, p1 >> 8 & 127, p1 >> 16 & 127);
            return 0;
        }
        case 8: {
            u32 a = farLin(p1);
            if (!a) return 11;
            u32 q = farLin(g32(a)), n = g32(a + 4);
            if (!(g16(a + 16) & 2)) return 64;
            // F0h: a system exclusive message.
            if (q && n < 65536 && c.lin(q, n)[0] == 0xf0) midiSysex(c.lin(q, n), n);
            hdrFlags(p1, 4, 1);
            note(*d, 0x3c9, p1);
            return 0;
        }
        case 9: midiReset(); return 0;
        }
    else
        // Wave: 6 close, 9 play a buffer, 10 pause, 11 go on, 12 stop
        // and return all buffers, 13 position, 20 end the loop.
        switch (msg) {
        case 6:
            finished();
            if (waveBusy(d->s)) return 33;
            note(*d, 0x3bc, 0);
            waveFree(d->s);
            d->used = false;
            audioUse(-1);
            return 0;
        case 9: {
            u32 a = farLin(p1);
            if (!a) return 11;
            u16 f = g16(a + 16);
            if (!(f & 2)) return 34;
            if (f & 0x10) return 33;
            u32 q = farLin(g32(a)), n = g32(a + 4) / (d->ch * d->bytes);
            if (!q) return 11;
            u8 *b = c.lin(q, n * d->ch * d->bytes);
            // To stereo samples from -1 to 1. 8 bits are unsigned with 128 as silence, 16 bits signed.
            std::vector<float> o(n * 2);
            for (u32 i = 0; i < n; i++)
                for (int k = 0; k < 2; k++) {
                    u32 j = i * d->ch + (d->ch == 2 ? k : 0);
                    o[i * 2 + k] = d->bytes == 1 ? (b[j] - 128) / 128.f
                                                 : (int16_t)(b[j * 2] | b[j * 2 + 1] << 8) / 32768.f;
                }
            hdrFlags(p1, 1, 0x10);
            waveAdd(d->s, std::move(o), p1, f & 4, f & 8, std::min(g32(a + 20), 0x7fffffffu));
            return 0;
        }
        case 10: wavePause(d->s, true); return 0;
        case 11: wavePause(d->s, false); return 0;
        // The played ones first, so that they are reported in order.
        case 12:
            finished();
            waveReset(d->s);
            finished();
            return 0;
        case 13: {
            u32 a = farLin(p1);
            if (!a) return 11;
            // The wanted unit: 2 samples, otherwise bytes (4).
            u16 k = g16(a);
            u32 p = wavePos(d->s);
            if (k == 2)
                p32(a + 2, p);
            else {
                p16(a, 4);
                p32(a + 2, p * d->ch * d->bytes);
            }
            return 0;
        }
        case 20:
            waveBreak(d->s);
            finished();
            return 0;
        }
    return 8;
}

// INT 2Fh AX=3134h. BX = 1 wave message, 2 MIDI message, 3
// next note, 4 and 5 set and clear the procedure to call.
static void soundCall() {
    u32 b = c.s[SS].base + c.w(BP);
    switch (c.w(BX)) {
    case 1:
    case 2: {
        u32 r = devMsg(c.w(BX) == 2, g16(b + 20), g16(b + 18), g32(b + 14), g32(b + 10), g32(b + 6));
        if (trace) lg("sound %s message %d: %u", c.w(BX) == 2 ? "MIDI" : "wave", g16(b + 18), r);
        c.w(AX) = r;
        c.w(DX) = r >> 16;
        break;
    }
    case 3: {
        finished();
        if (notes.empty()) {
            c.w(AX) = 0;
            break;
        }
        Note n = notes.front();
        notes.pop_front();
        // In the order DriverCallback expects them on the stack, the last argument first.
        u32 a = at(ES, c.w(DI));
        p32(a, n.p2);
        p32(a + 4, n.p1);
        p32(a + 8, n.user);
        p16(a + 12, n.msg);
        p16(a + 14, n.dev);
        p16(a + 16, n.fl);
        p32(a + 18, n.cb);
        c.w(AX) = 1;
        break;
    }
    case 4:
        sndOff = c.w(DI);
        sndSel = c.s[ES].sel;
        break;
    case 5:
        if (sndSel == c.s[ES].sel) sndSel = 0;
        break;
    }
}

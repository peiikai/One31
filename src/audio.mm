// audio.mm: the sound of both modes on the Mac, see audio.h.
//
// The way of the sound: the Mac's output device calls pull() when it needs samples, pull() calls render(),
// and that lets Apple's MIDI synthesizer play and adds the wave streams with mix(). Without a device, and in
// a test, audioTime() calls render() instead, so that buffers still end at the right time.
//
// Threads and locks: `mx` protects the lists (streams, finished buffers, MIDI events), `rx` allows one
// render() at a time and protects the synthesizer. Take rx before mx, as render() does.
//
// All samples inside are 32 bit floats from -1 to 1 at 48000 a second, left and right in arrays of their own.

#include "audio.h"
#include <AudioToolbox/AudioToolbox.h>
#include <QuartzCore/QuartzCore.h>
#include <algorithm>
#include <cmath>
#include <deque>
#include <mutex>
#include <atomic>

namespace {

// The filter that changes the sample rate: 32 samples long, for 1024 positions between two samples.
constexpr int Rate = 48000, Taps = 32, Phases = 1024;

// A queued buffer. d: samples left, right, left, right. first, last, loops: as in waveAdd().
struct Buf {
    std::vector<float> d;
    unsigned id;
    bool first, last;
    int loops;
};

// A wave stream. step: source samples for one output sample, frac: position between two of
// them, h: the filter. line: the last samples, each stored twice, so that Taps of them are
// always in one piece; at: where the next goes. quiet: silent samples since the last real
// one. q: the buffers, cur the one that plays, pos the frame in it. left: passes of the
// loop still to play, this one included, 0 outside a loop. vl, vr: volume.
struct Stream {
    bool used = false, paused = false;
    double step = 0, frac = 0;
    std::vector<float> h;
    float line[2][Taps * 2];
    int at = 0, quiet = Taps;
    std::deque<Buf> q;
    size_t cur = 0, pos = 0;
    int left = 0;
    unsigned long long played = 0;
    float vl = 1, vr = 1;
};

// A MIDI event. off: when it came, in samples since the device last asked for sound.
struct Ev {
    int st, a, b;
    double off;
};

Stream st[16];

// Finished buffers as stream and id, for waveDone().
std::deque<std::pair<int, unsigned>> done;
std::vector<Ev> ev;
std::mutex mx, rx;
bool live = false;
void (*wake)() = nullptr;

// The recording of a test (AUDIO=file.wav) and its length in frames.
FILE *rec = nullptr;
unsigned recN = 0;

// users: open devices. lastPull: when the device last asked
// for sound. lastTime: how far audioTime() has come.
std::atomic<int> users{0};
std::atomic<double> lastPull{0};
double lastTime = -1;

// Volume of the MIDI synthesizer.
float ml = 1, mr = 1;
AudioUnit synth = nullptr, out = nullptr;
double synthAt = 0;
dispatch_queue_t oq;
bool running = false;

// The next source frame of a stream, false if there is none. fin becomes true when a buffer is finished.
bool next(Stream &s, float &l, float &r, bool &fin) {
    while (s.cur < s.q.size()) {
        Buf &b = s.q[s.cur];
        if (b.first && s.pos == 0 && s.left == 0) s.left = std::max(1, b.loops);
        if (s.pos * 2 < b.d.size()) {
            l = b.d[s.pos * 2];
            r = b.d[s.pos * 2 + 1];
            s.pos++;
            s.played++;
            if (s.pos * 2 < b.d.size()) return true;
        } else if (!b.d.empty())
            return false; // not reached: a finished buffer is left at once
        // The buffer is at its end. In a loop it stays in the list until the last pass.
        bool got = !b.d.empty(), end = b.last;
        s.pos = 0;
        if (s.left > 1) {
            if (end) {
                s.left--;
                s.cur = 0;
            } else
                s.cur++;
        } else {
            done.push_back({int(&s - st), b.id});
            s.q.erase(s.q.begin() + s.cur);
            fin = true;
            if (end) s.left = 0;
        }
        if (got) return true;
    }
    return false;
}

// Adds all streams to L and R.
void mix(float *L, float *R, int n) {
    std::lock_guard<std::mutex> g(mx);
    bool fin = false;
    for (auto &s : st)
        // A stream without buffers goes on until the filter has let out its last samples.
        if (s.used && !s.paused && (!s.q.empty() || s.quiet < Taps))
            for (int i = 0; i < n; i++) {
                s.frac += s.step;
                // Fetch the source frames for this output sample, then weigh the last Taps of them.
                while (s.frac >= 1) {
                    s.frac -= 1;
                    float l = 0, r = 0;
                    if (next(s, l, r, fin))
                        s.quiet = 0;
                    else if (s.quiet < Taps)
                        s.quiet++;
                    s.line[0][s.at] = s.line[0][s.at + Taps] = l;
                    s.line[1][s.at] = s.line[1][s.at + Taps] = r;
                    s.at = (s.at + 1) % Taps;
                }
                const float *h = &s.h[int(s.frac * Phases) * Taps], *a = s.line[0] + s.at,
                            *b = s.line[1] + s.at;
                float l = 0, r = 0;
                for (int k = 0; k < Taps; k++) {
                    l += a[k] * h[k];
                    r += b[k] * h[k];
                }
                L[i] += l * s.vl;
                R[i] += r * s.vr;
            }
    if (fin && wake) wake();
}

// Makes n samples: MIDI first, then the streams, then limits the sum and records it.
void render(float *L, float *R, int n) {
    std::lock_guard<std::mutex> g(rx);
    memset(L, 0, n * 4);
    memset(R, 0, n * 4);
    // The events since the last time, each at its place in this piece.
    if (synth) {
        std::vector<Ev> e;
        {
            std::lock_guard<std::mutex> k(mx);
            e.swap(ev);
        }
        for (auto &x : e) MusicDeviceMIDIEvent(synth, x.st, x.a, x.b, (UInt32)std::clamp(x.off, 0., n - 1.));

        // An AudioBufferList with two buffers.
        struct {
            UInt32 n;
            AudioBuffer b[2];
        } l = {2, {{1, (UInt32)n * 4, L}, {1, (UInt32)n * 4, R}}};

        AudioUnitRenderActionFlags f = 0;
        AudioTimeStamp t = {};
        t.mFlags = kAudioTimeStampSampleTimeValid;
        t.mSampleTime = synthAt;
        synthAt += n;
        if (AudioUnitRender(synth, &f, &t, 0, n, (AudioBufferList *)&l)) {
            memset(L, 0, n * 4);
            memset(R, 0, n * 4);
        }
        for (int i = 0; i < n; i++) {
            L[i] *= ml;
            R[i] *= mr;
        }
    }
    mix(L, R, n);
    for (int i = 0; i < n; i++) {
        L[i] = std::clamp(L[i], -1.f, 1.f);
        R[i] = std::clamp(R[i], -1.f, 1.f);
    }
    if (rec) {
        std::vector<short> o(n * 2);
        for (int i = 0; i < n; i++) {
            o[i * 2] = lrintf(L[i] * 32767);
            o[i * 2 + 1] = lrintf(R[i] * 32767);
        }
        fwrite(o.data(), 4, n, rec);
        recN += n;
    }
}

// Called by the output device on its own thread. MUTE=1 makes everything as usual but plays silence.
OSStatus pull(
    void *, AudioUnitRenderActionFlags *, const AudioTimeStamp *, UInt32, UInt32 n, AudioBufferList *b) {
    static const bool mute = getenv("MUTE");
    lastPull = CACurrentMediaTime();
    float *L = (float *)b->mBuffers[0].mData, *R = (float *)b->mBuffers[1].mData;
    for (UInt32 i = 0; i < n; i += 512) render(L + i, R + i, std::min(512u, n - i));
    if (mute) {
        memset(L, 0, n * 4);
        memset(R, 0, n * 4);
    }
    return 0;
}

// Starts one of Apple's audio units with our format: the output device, or the synthesizer.
AudioUnit unit(OSType type, OSType sub) {
    AudioComponentDescription d = {type, sub, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent k = AudioComponentFindNext(nullptr, &d);
    AudioUnit u = nullptr;
    if (!k || AudioComponentInstanceNew(k, &u)) return nullptr;
    AudioStreamBasicDescription f = {Rate, kAudioFormatLinearPCM,
        kAudioFormatFlagIsFloat | kAudioFormatFlagIsNonInterleaved | kAudioFormatFlagIsPacked, 4, 1, 4, 2, 32,
        0};
    bool o = type == kAudioUnitType_Output;
    AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat,
        o ? kAudioUnitScope_Input : kAudioUnitScope_Output, 0, &f, sizeof f);
    if (o) {
        AURenderCallbackStruct c = {pull, nullptr};
        AudioUnitSetProperty(u, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &c, sizeof c);
    }
    if (OSStatus e = AudioUnitInitialize(u)) {
        fprintf(stderr, "sound: audio unit error %d\n", (int)e);
        AudioComponentInstanceDispose(u);
        return nullptr;
    }
    return u;
}

// Turns the output on or off, as `users` says. Runs on the queue oq.
void output() {
    bool want = users > 0;
    if (want == running) return;
    if (want) {
        if (!out) out = unit(kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput);
        lastPull = CACurrentMediaTime();
        OSStatus e = out ? AudioOutputUnitStart(out) : -1;
        fprintf(stderr, "sound: output %s\n", e ? "not available" : "on");
        running = !e;
    } else {
        AudioOutputUnitStop(out);
        running = false;
        fprintf(stderr, "sound: output off\n");
    }
}
} // namespace

void audioInit(bool lv, void (*w)()) {
    live = lv;
    wake = w;
    oq = dispatch_queue_create("sound", DISPATCH_QUEUE_SERIAL);
    // Leave room for the header, which audioEnd() writes.
    if (const char *f = live ? nullptr : getenv("AUDIO")) {
        rec = fopen(f, "wb");
        char z[44] = {};
        if (rec) fwrite(z, 1, 44, rec);
    }
}

// t: the guest's clock in seconds. Renders what has passed since the last call, if nobody else does.
void audioTime(double t) {
    if (lastTime < 0) lastTime = t;
    // In the app: the device plays, unless it has not asked for half a second.
    if (live) {
        double c = CACurrentMediaTime();
        if (users <= 0 || c - lastPull < .5) {
            lastTime = t;
            return;
        }
    } else if (!rec) {
        // In a test without a recording only the ends of the buffers matter.
        bool any = false;
        std::lock_guard<std::mutex> g(mx);
        for (auto &s : st) any |= !s.q.empty();
        if (!any) {
            lastTime = t;
            return;
        }
    }
    static float L[4096], R[4096];
    while (t > lastTime) {
        int n = std::min(4096., (t - lastTime) * Rate);
        if (n <= 0) break;
        render(L, R, n);
        lastTime += (double)n / Rate;
    }
}

void audioEnd() {
    if (out) AudioOutputUnitStop(out);
    if (!rec) return;
    // The header of a WAV file: stereo, 16 bits, 48000 a second.
    unsigned h[11] = {0x46464952, 36 + recN * 4, 0x45564157, 0x20746d66, 16, 0x20001, Rate, Rate * 4,
        0x100004, 0x61746164, recN * 4};
    fseek(rec, 0, SEEK_SET);
    fwrite(h, 4, 11, rec);
    fclose(rec);
    rec = nullptr;
}

void audioUse(int d) {
    users += d;
    if (!live) return;
    if (d > 0) {
        lastPull = CACurrentMediaTime();
        dispatch_async(oq, ^{ output(); });
    } else
        // Three seconds later, so that the last notes can ring out.
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), oq, ^{ output(); });
}

int waveNew(int rate) {
    std::lock_guard<std::mutex> g(mx);
    for (auto &s : st)
        if (!s.used) {
            s = Stream();
            memset(s.line, 0, sizeof s.line);
            s.step = (double)rate / Rate;
            s.h.resize((Phases + 1) * Taps);
            // The filter: a sinc with a Blackman window. Sounds with a higher rate
            // than ours lose what is above half of 48000 Hz (cut), otherwise it
            // would come back as noise. Each set of weights adds up to 1.
            double cut = std::min(1., 1 / s.step) * .94;
            for (int p = 0; p <= Phases; p++) {
                double sum = 0;
                float *h = &s.h[p * Taps];
                for (int k = 0; k < Taps; k++) {
                    double x = k - (Taps / 2 - 1) - (double)p / Phases, w = x / (Taps / 2),
                           v = std::abs(w) >= 1 ? 0
                                                : (x == 0 ? 1 : sin(M_PI * x * cut) / (M_PI * x * cut)) *
                                                      (.42 + .5 * cos(M_PI * w) + .08 * cos(2 * M_PI * w));
                    h[k] = v;
                    sum += v;
                }
                for (int k = 0; k < Taps; k++) h[k] /= sum;
            }
            s.used = true;
            return &s - st;
        }
    return -1;
}

void waveFree(int s) {
    std::lock_guard<std::mutex> g(mx);
    st[s].used = false;
    st[s].q.clear();
}

void waveAdd(int s, std::vector<float> d, unsigned id, bool a, bool b, int n) {
    std::lock_guard<std::mutex> g(mx);
    // An empty buffer gets one silent frame, so that it is finished like any other.
    if (d.empty()) d.resize(2);
    st[s].q.push_back({std::move(d), id, a, b, n});
}

void wavePause(int s, bool on) {
    std::lock_guard<std::mutex> g(mx);
    st[s].paused = on;
}

void waveReset(int s) {
    std::lock_guard<std::mutex> g(mx);
    Stream &x = st[s];
    for (auto &b : x.q) done.push_back({s, b.id});
    x.q.clear();
    x.cur = x.pos = x.left = 0;
    x.played = 0;
    x.paused = false;
}

// Ends the loop after this pass. Buffers of the loop that have been played in it are finished.
void waveBreak(int s) {
    std::lock_guard<std::mutex> g(mx);
    if (st[s].left > 1) {
        Stream &x = st[s];
        x.left = 1;
        while (x.cur) {
            done.push_back({s, x.q.front().id});
            x.q.pop_front();
            x.cur--;
        }
    }
}

void waveVolume(int s, float l, float r) {
    std::lock_guard<std::mutex> g(mx);
    st[s].vl = l;
    st[s].vr = r;
}

unsigned long long wavePos(int s) {
    std::lock_guard<std::mutex> g(mx);
    return st[s].played;
}

bool waveDone(int &s, unsigned &id) {
    std::lock_guard<std::mutex> g(mx);
    if (done.empty()) return false;
    s = done.front().first;
    id = done.front().second;
    done.pop_front();
    return true;
}

bool waveBusy(int s) {
    std::lock_guard<std::mutex> g(mx);
    return !st[s].q.empty();
}

// Starts the synthesizer when the first note comes. Not in a test without a recording.
static bool synthOn() {
    if (!live && !rec) return false;
    static bool tried = false;
    if (!tried) {
        tried = true;
        AudioUnit u = unit(kAudioUnitType_MusicDevice, kAudioUnitSubType_DLSSynth);
        std::lock_guard<std::mutex> g(rx);
        synth = u;
        fprintf(stderr, "sound: MIDI instruments %s\n", u ? "ready" : "not available");
    }
    return synth;
}

// TIMING=1 logs each note: time, channel, key.
void midiSend(int s, int a, int b) {
    static const bool tell = getenv("TIMING");
    if (tell && s >> 4 == 9 && b) fprintf(stderr, "note %.4f %d %d\n", CACurrentMediaTime(), (s & 15) + 1, a);
    if (!synthOn()) return;
    double off = live ? (CACurrentMediaTime() - lastPull) * Rate : 0;
    std::lock_guard<std::mutex> g(mx);
    ev.push_back({s, a, b, off});
}

void midiSysex(const unsigned char *p, int n) {
    if (!synthOn() || n < 2) return;
    std::lock_guard<std::mutex> g(rx);
    MusicDeviceSysEx(synth, p, n);
}

// For every channel: pedal up (64), all notes off (123), controllers back (121), pitch in the middle.
void midiReset() {
    for (int c = 0; c < 16; c++) {
        midiSend(0xb0 | c, 64, 0);
        midiSend(0xb0 | c, 123, 0);
        midiSend(0xb0 | c, 121, 0);
        midiSend(0xe0 | c, 0, 64);
    }
}

void midiVolume(float l, float r) {
    std::lock_guard<std::mutex> g(rx);
    ml = l;
    mr = r;
}

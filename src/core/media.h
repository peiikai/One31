// media.h: what multimedia programs need under them, for One31 Core. Included by kernel.cpp.
//
// MMSYSTEM.DLL and the sound drivers are the user's files (W31SND.DRV and W31MAP.DRV are ours) and run on the
// emulated processor. They rest on three things that are here:
//   - the service behind W31SND.DRV, INT 2Fh AX=3134h: ../sound.h, shared with the original core
//   - the timer driver TIMER.DRV, which calls programs back after some milliseconds
//   - USER's installable drivers: OpenDriver, SendDriverMessage and so on
//
// On a PC, sounds that have ended and timers are interrupts. Here mmPoll() takes their place. It is called
// between instructions of the program and while the core waits (rest), so a callback never runs in the middle
// of one of our functions, unless that function waits or calls the program.

void wakeInput();

// Reads a word at a linear address. sound.h uses it too.
static u16 g16(u32 a) {
    u16 v;
    memcpy(&v, c.lin(a, 2), 2);
    return v;
}

// sound.h was written for ../host.cpp and expects a lock and a condition variable for "there is news". Here
// news wakes the input queue in mac.mm, which is where the core sleeps.
static std::mutex inLock;

static struct {
    void notify_all() { wakeInput(); }
} inCv;

#include "../sound.h"

// ---- TIMER.DRV: its messages are 0x800 + 4 * n (MMDDK.H)

// A running timer. proc and user come from the program: what to call, and a value to give it. next: when it
// is due, in the milliseconds of msD().
struct MmTimer {
    u16 id;
    int ms;
    FP proc;
    u32 user;
    bool periodic;
    double next;
};

static vector<MmTimer> mmTimers;
static u16 mmId = 0;

// Milliseconds with fractions since the first call. msNow() counts whole ones from another start.
static double msD() {
    static const auto t0 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// The driver's only entry. a[2] is the message, a[3] and a[4] its two values.
API(TIMER, DriverProc, "lwwll") {
    switch (a[2]) {
    // Stop the timer with this number. 97: there is none.
    case 0x800:
        for (size_t i = 0; i < mmTimers.size(); i++)
            if (mmTimers[i].id == LO(a[3])) {
                mmTimers.erase(mmTimers.begin() + i);
                return 0;
            }
        return 97;
    // Start a timer. The structure at p: 0 delay, 2 accuracy (unused), 4 procedure, 8 value for it, 12 flags
    // (1 = again and again). The result is its number from 1 to 7FFFh, or 0 if there are too many.
    case 0x804: {
        FP p = a[3];
        int ms = std::max<int>(1, r16(p));
        if (!r32(p + 4) || mmTimers.size() > 63) return 0;
        do mmId = mmId % 0x7fff + 1;
        while (std::any_of(mmTimers.begin(), mmTimers.end(), [](auto &t) { return t.id == mmId; }));
        mmTimers.push_back({mmId, ms, r32(p + 4), r32(p + 8), (r16(p + 12) & 1) != 0, msD() + ms});
        return mmId;
    }
    // The time, and what the timer can do: delays from 1 to 65535 ms.
    case 0x808: return msNow();
    case 0x80c: {
        FP p = a[3];
        w16(p, 1);
        if (LO(a[4]) >= 4) w16(p + 2, 0xffff);
        return 0;
    }
    // Programs announce here how exact they need the timer. Ours is always as exact as it can be.
    case 0x810:
    case 0x814: return 0;
    // Load, enable, open, close, disable and free the driver: always fine.
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    case 6: return 1;
    }
    return 0;
}

// ---- "interrupts": finished buffers and timers

// Set while a callback runs: they do not interrupt each other.
static bool mmBusy = false;

// How long the core may sleep, in milliseconds, until the next timer. In a test without a window an open
// sound device is looked at every 5 ms.
int mmNext() {
    double d = 1000;
    for (auto &t : mmTimers) d = std::min(d, t.next - msD());
    if (headless)
        for (auto &s : snd)
            if (s.used) d = std::min(d, 5.);
    return std::max(0, (int)std::ceil(d));
}

// Runs what is due. Called often, so it returns at once when there is nothing.
static void mmPoll() {
    static double heard = 0;
    // Give the mixer the time, at most once per millisecond.
    double now = msD();
    if (now - heard >= 1) {
        heard = now;
        audioTime(now / 1000);
    }
    if (mmBusy) return;
    if (!sndNow && mmTimers.empty()) return;
    // As on the chip: no interrupt while the program has them off (IF clear) or right after a load of SS.
    if (c.shadow || !(c.fl & IF)) return;

    struct Busy {
        Busy() { mmBusy = true; }

        ~Busy() { mmBusy = false; }
    } b;

    u32 fl = c.fl;
    // The sound driver said where to call when buffers are finished (service BX=4). The program sees
    // interrupts off meanwhile.
    if (sndSel && sndNow.exchange(false)) {
        c.fl &= ~IF;
        callProc(mk(sndSel, sndOff), {}, 0);
        c.fl = fl;
    }
    // Timers, the one due first at first. The limit keeps a fast timer from holding up the program for ever.
    for (int guard = 0; guard < 64; guard++) {
        now = msD();
        int k = -1;
        for (size_t i = 0; i < mmTimers.size(); i++)
            if (mmTimers[i].next <= now && (k < 0 || mmTimers[i].next < mmTimers[k].next)) k = i;
        if (k < 0) break;
        // Set its next time or remove it before the call, because the callback may stop it or start others.
        // After a long pause, more than 250 ms, the missed beats are dropped.
        MmTimer t = mmTimers[k];
        if (t.periodic) {
            mmTimers[k].next += t.ms;
            if (now - mmTimers[k].next > 250) mmTimers[k].next = now + t.ms;
        } else
            mmTimers.erase(mmTimers.begin() + k);
        c.fl &= ~IF;
        // The arguments of a timeSetEvent callback: number, a reserved word, user value, two reserved longs.
        callProc(t.proc, {t.id, 0, HI(t.user), LO(t.user), 0, 0, 0, 0}, 0);
        c.fl = fl;
    }
    if (descDirty) fixSegs();
}

// Sleeps until there is input, a sound or a timer, at most ms milliseconds. Interrupts are on while it waits.
void rest(int ms) {
    c.fl |= IF;
    waitInput(std::min(ms, mmNext()));
    mmPoll();
}

// ---- USER: installable drivers

// An open driver. h: its handle, id: the value it returned when it was opened and gets with each message,
// alias: the name under which it was opened, such as "wave".
struct Drv {
    u16 h;
    Module *m;
    FP proc;
    u32 id;
    string alias;
};

static vector<Drv> drvs;

static Drv *drvOf(u16 h) {
    for (auto &d : drvs)
        if (d.h == h) return &d;
    return nullptr;
}

// Sends a message to the driver's DriverProc(id, handle, message, l1, l2).
static u32 drvCall(const Drv &d, u16 msg, u32 l1, u32 l2) {
    return callProc(d.proc, {HI(d.id), LO(d.id), d.h, msg, HI(l1), LO(l1), HI(l2), LO(l2)}, 0);
}

// Opens the driver n: a name in section `sec` of SYSTEM.INI, or a file. The line may have parameters after
// the file name, which the driver gets with the message "open". l2 is passed on. Returns the handle or 0.
static u16 openDriver(const string &n, const string &sec, u32 l2) {
    string v = iniGet("SYSTEM.INI", sec, n, "");
    if (v.empty()) v = n;
    while (!v.empty() && v[0] == ' ') v.erase(0, 1);
    size_t k = v.find(' ');
    string par = k == string::npos ? "" : v.substr(k + 1), f = v.substr(0, k);
    int err = 0;
    Module *m = load(f, err, true);
    if (!m) {
        lg("OpenDriver %s: no %s", n.c_str(), f.c_str());
        return 0;
    }
    FP p = procName(m, "DRIVERPROC", false);
    if (!p) return 0;
    // Only the first user of the file makes the driver load (1) and enable (2) itself.
    bool first = true;
    for (auto &d : drvs)
        if (d.m == m) first = false;
    static u16 nh = 0x3000;
    Drv d{nh += 4, m, p, 0, n};
    if (first) {
        if (!LO(drvCall(d, 1, 0, 0))) return 0;
        drvCall(d, 2, 0, 0);
    }
    drvs.push_back(d);
    // 3 is "open"; the parameters have to be in the program's memory for it. The driver may open others
    // meanwhile, so d is a copy and the entry in drvs is searched again.
    u16 g = galloc(2, par.size() + 2, 0xffff);
    FP q = glock(g);
    pstr(q, par);
    u32 id = drvCall(d, 3, q, l2);
    gfree(g);
    if (!id) {
        drvs.erase(std::find_if(drvs.begin(), drvs.end(), [&](Drv &x) { return x.h == d.h; }));
        lg("OpenDriver %s: refused", n.c_str());
        return 0;
    }
    if (Drv *x = drvOf(d.h)) x->id = id;
    return d.h;
}

API(USER, OpenDriver, "ppl") {
    return openDriver(gstr(a[0]), HI(a[1]) ? gstr(a[1]) : "drivers", a[2]);
}

API(USER, CloseDriver, "wll") {
    Drv *x = drvOf(a[0]);
    if (!x) return 0;
    // 4 is "close"; the driver can refuse. After the last user: disable (5) and free (6).
    Drv d = *x;
    if (!drvCall(d, 4, a[1], a[2])) return 0;
    drvs.erase(std::remove_if(drvs.begin(), drvs.end(), [&](Drv &y) { return y.h == d.h; }), drvs.end());
    for (auto &y : drvs)
        if (y.m == d.m) return 1;
    drvCall(d, 5, 0, 0);
    drvCall(d, 6, 0, 0);
    return 1;
}

API(USER, SendDriverMessage, "wwll") {
    Drv *x = drvOf(a[0]);
    if (!x) return 0;
    Drv d = *x;
    return drvCall(d, a[1], a[2], a[3]);
}

// The instance of the library, which is its data segment if it has one.
API(USER, GetDriverModuleHandle, "w") {
    Drv *x = drvOf(a[0]);
    return x ? (x->m->dgroup ? x->m->dgroup : x->m->h) : 0;
}

// What a driver does with messages it does not know: agree to load, enable, disable and free.
API(USER, DefDriverProc, "lwwll") {
    return a[2] == 1 || a[2] == 2 || a[2] == 5 || a[2] == 6;
}

// The handles one after the other; flag 2: backwards. a[0] = 0 asks for the first.
API(USER, GetNextDriver, "wl") {
    bool rev = a[1] & 2;
    if (drvs.empty()) return 0;
    if (!a[0]) return rev ? drvs.back().h : drvs[0].h;
    for (size_t i = 0; i < drvs.size(); i++)
        if (drvs[i].h == a[0]) {
            if (rev) return i ? drvs[i - 1].h : 0;
            return i + 1 < drvs.size() ? drvs[i + 1].h : 0;
        }
    return 0;
}

// The structure at a[1]: 0 size, 4 handle, 6 module, 8 alias.
API(USER, GetDriverInfo, "wp") {
    Drv *x = drvOf(a[0]);
    if (!x) return 0;
    w16(a[1] + 4, x->h);
    w16(a[1] + 6, x->m->dgroup ? x->m->dgroup : x->m->h);
    pstr(a[1] + 8, x->alias, 128);
    return 1;
}

// ---- the sounds of WIN.INI [sounds]

// Plays the sound for an event, for example "SystemExit". WIN.INI has "SystemExit=chimes.wav,Windows Exit";
// with nothing before the comma it has no sound. wait: return when it is over. False: MMSYSTEM did not play
// it, and the caller can beep.
bool sysSound(const char *name, bool wait) {
    Module *m = findModule("MMSYSTEM");
    if (!m || m->native || mmBusy) return false;
    string v = iniGet("WIN.INI", "sounds", name, "");
    if (v.empty() || v[0] == ',') return false;
    FP p = procName(m, "SNDPLAYSOUND", false);
    if (!p) return false;
    static u16 buf;
    if (!buf) buf = galloc(2, 64, 0xffff);
    FP q = glock(buf);
    pstr(q, name, 64);
    // sndPlaySound: 1 = return at once, 2 = no other sound if this one is missing.
    return LO(callProc(p, {HI(q), LO(q), (u16)(wait ? 2 : 3)}, 0));
}

// Starts the drivers in the line "drivers=" of SYSTEM.INI [boot], usually mmsystem.dll alone, which opens
// those of [drivers] itself.
static void soundStart() {
    audioInit(!headless, sndWake);
    string l = iniGet("SYSTEM.INI", "boot", "drivers", "mmsystem.dll") + " ";
    size_t i = 0, k;
    while ((k = l.find(' ', i)) != string::npos) {
        if (k > i) openDriver(l.substr(i, k - i), "drivers", 0);
        i = k + 1;
    }
}

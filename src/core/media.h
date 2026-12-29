// Sound: MMSYSTEM.DLL and the sound drivers are the user's files and run in the interpreter. Here are the parts under them: the service
// of W31SND.DRV (../sound.h, shared with the main project), the timer driver, and USER's installable drivers. Included by kernel.cpp.
void wakeInput();

static u16 g16(u32 a) {
    u16 v;
    memcpy(&v, c.lin(a, 2), 2);
    return v;
}

static std::mutex inLock;

static struct {
    void notify_all() { wakeInput(); }
} inCv;

#include "../sound.h"

// ---- TIMER.DRV: its messages are 0x800 + 4 * n (MMDDK.H)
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

static double msD() {
    static const auto t0 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

API(TIMER, DriverProc, "lwwll") {
    switch (a[2]) {
    case 0x800:
        for (size_t i = 0; i < mmTimers.size(); i++)
            if (mmTimers[i].id == LO(a[3])) {
                mmTimers.erase(mmTimers.begin() + i);
                return 0;
            }
        return 97;
    case 0x804: {
        FP p = a[3];
        int ms = std::max<int>(1, r16(p));
        if (!r32(p + 4) || mmTimers.size() > 63) return 0;
        do mmId = mmId % 0x7fff + 1;
        while (std::any_of(mmTimers.begin(), mmTimers.end(), [](auto &t) { return t.id == mmId; }));
        mmTimers.push_back({mmId, ms, r32(p + 4), r32(p + 8), (r16(p + 12) & 1) != 0, msD() + ms});
        return mmId;
    }
    case 0x808: return msNow();
    case 0x80c: {
        FP p = a[3];
        w16(p, 1);
        if (LO(a[4]) >= 4) w16(p + 2, 0xffff);
        return 0;
    }
    case 0x810:
    case 0x814: return 0;
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    case 6: return 1;
    }
    return 0;
}

// ---- "interrupts": finished buffers and timers, only between two instructions of a program or while it waits
static bool mmBusy = false;

int mmNext() {
    double d = 1000;
    for (auto &t : mmTimers) d = std::min(d, t.next - msD());
    if (headless)
        for (auto &s : snd)
            if (s.used) d = std::min(d, 5.);
    return std::max(0, (int)std::ceil(d));
}

static void mmPoll() {
    static double heard = 0;
    double now = msD();
    if (now - heard >= 1) {
        heard = now;
        audioTime(now / 1000);
    }
    if (mmBusy) return;
    if (!sndNow && mmTimers.empty()) return;
    if (c.shadow || !(c.fl & IF)) return;

    struct Busy {
        Busy() { mmBusy = true; }

        ~Busy() { mmBusy = false; }
    } b;

    u32 fl = c.fl;
    if (sndSel && sndNow.exchange(false)) {
        c.fl &= ~IF;
        callProc(mk(sndSel, sndOff), {}, 0);
        c.fl = fl;
    }
    for (int guard = 0; guard < 64; guard++) {
        now = msD();
        int k = -1;
        for (size_t i = 0; i < mmTimers.size(); i++)
            if (mmTimers[i].next <= now && (k < 0 || mmTimers[i].next < mmTimers[k].next)) k = i;
        if (k < 0) break;
        MmTimer t = mmTimers[k];
        if (t.periodic) {
            mmTimers[k].next += t.ms;
            if (now - mmTimers[k].next > 250) mmTimers[k].next = now + t.ms;
        } else
            mmTimers.erase(mmTimers.begin() + k);
        c.fl &= ~IF;
        callProc(t.proc, {t.id, 0, HI(t.user), LO(t.user), 0, 0, 0, 0}, 0);
        c.fl = fl;
    }
    if (descDirty) fixSegs();
}

void rest(int ms) {
    c.fl |= IF;
    waitInput(std::min(ms, mmNext()));
    mmPoll();
} // wait for input, a sound or a timer

// ---- USER: installable drivers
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

static u32 drvCall(const Drv &d, u16 msg, u32 l1, u32 l2) {
    return callProc(d.proc, {HI(d.id), LO(d.id), d.h, msg, HI(l1), LO(l1), HI(l2), LO(l2)}, 0);
}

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

API(USER, GetDriverModuleHandle, "w") {
    Drv *x = drvOf(a[0]);
    return x ? (x->m->dgroup ? x->m->dgroup : x->m->h) : 0;
}

API(USER, DefDriverProc, "lwwll") {
    return a[2] == 1 || a[2] == 2 || a[2] == 5 || a[2] == 6;
}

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

API(USER, GetDriverInfo, "wp") {
    Drv *x = drvOf(a[0]);
    if (!x) return 0;
    w16(a[1] + 4, x->h);
    w16(a[1] + 6, x->m->dgroup ? x->m->dgroup : x->m->h);
    pstr(a[1] + 8, x->alias, 128);
    return 1;
}

// ---- the sounds of WIN.INI [sounds]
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
    return LO(callProc(p, {HI(q), LO(q), (u16)(wait ? 2 : 3)}, 0));
}

static void soundStart() { // the drivers of SYSTEM.INI [boot]: mmsystem.dll, which opens those of [drivers]
    audioInit(!headless, sndWake);
    string l = iniGet("SYSTEM.INI", "boot", "drivers", "mmsystem.dll") + " ";
    size_t i = 0, k;
    while ((k = l.find(' ', i)) != string::npos) {
        if (k > i) openDriver(l.substr(i, k - i), "drivers", 0);
        i = k + 1;
    }
}

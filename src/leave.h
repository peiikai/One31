// leave.h: how the Mac asks Windows to exit, in both modes.
//
// Windows must end from the inside, so that every program can ask about its
// unsaved work. W31CTL.EXE (src/drv/control.s), which Program Manager
// loads, asks here twice a second and calls ExitWindows when told to.
//
//   1. The Mac side (shell.mm) sets leaveState = 1.
//   2. The next call of the helper takes the request and gets 1 as the answer: exit now.
//   3. Windows ends, or a program says no. Then the helper reports that, and leaveRefused becomes true.
//
// The variables are read and written by different threads.

#pragma once
#include <atomic>
#include <chrono>

// 0 nothing, 1 asked, 2 Windows is asking the programs.
inline std::atomic<int> leaveState{0};

// A program said no. The Mac side sets it back to false.
inline std::atomic<bool> leaveRefused{false};

// When the helper called last, in the milliseconds of leaveNow().
inline std::atomic<long long> leaveSeen{-1000000};

inline long long leaveNow() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Is the helper running? Without it Windows cannot be asked.
inline bool leaveReady() {
    return leaveNow() - leaveSeen < 4000;
}

// The helper's calls: INT 2Fh with AX=3133h and BX (register 3) = 3 or 4. c is the processor of either mode,
// w(0) AX, w(1) CX. False: BX is for somebody else, the Control Panel's settingsCall() in host.cpp.
template <class C> bool leaveCall(C &c) {
    // 3: shall Windows exit? AX = 1 yes, once. CX = 3133h tells the helper that it runs under One31.
    if (c.w(3) == 3) {
        leaveSeen = leaveNow();
        int one = 1;
        c.w(0) = leaveState.compare_exchange_strong(one, 2);
        c.w(1) = 0x3133;
        return true;
    }
    // 4: a program refused.
    if (c.w(3) == 4) {
        leaveState = 0;
        leaveRefused = true;
        return true;
    }
    return false;
}

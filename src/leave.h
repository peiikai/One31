// How the Mac asks Windows to exit: W31CTL.EXE (src/drv/control.s) looks here twice a second and calls ExitWindows. Used by both modes.
#pragma once
#include <atomic>
#include <chrono>
inline std::atomic<int> leaveState{0}; // 1 asked, 2 Windows is asking the programs
inline std::atomic<bool> leaveRefused{false}; // a program said no
inline std::atomic<long long> leaveSeen{-1000000};

inline long long leaveNow() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline bool leaveReady() {
    return leaveNow() - leaveSeen < 4000;
} // the helper runs

template <class C> bool leaveCall(C &c) { // INT 2Fh AX=3133h, BX=3 and 4. CX = 3133h: the host is there
    if (c.w(3) == 3) {
        leaveSeen = leaveNow();
        int one = 1;
        c.w(0) = leaveState.compare_exchange_strong(one, 2);
        c.w(1) = 0x3133;
        return true;
    }
    if (c.w(3) == 4) {
        leaveState = 0;
        leaveRefused = true;
        return true;
    }
    return false;
}

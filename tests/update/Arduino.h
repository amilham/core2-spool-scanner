// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
inline uint32_t fakeMillis = 100;
inline bool fakeLoopWatchdog = false;
inline uint32_t millis() { return fakeMillis; }
inline void delay(uint32_t amount) { fakeMillis += amount; }
inline void enableLoopWDT() { fakeLoopWatchdog = true; }
inline void disableLoopWDT() { fakeLoopWatchdog = false; }
struct FakeEsp {
    unsigned restarts = 0;
    void restart() { ++restarts; }
};
inline FakeEsp ESP;

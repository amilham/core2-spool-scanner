// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "SleepFake.h"
inline uint32_t millis() { return sleepFake.now; }
inline void delay(uint32_t amount) {
    sleepFake.now += amount;
    if (sleepFake.releaseAt && sleepFake.now >= sleepFake.releaseAt) {
        sleepFake.contacts = 0;
        sleepFake.irqHigh = true;
    }
}
struct FakeSerial {
    void println(const char*) { sleepFake.events.push_back("log"); }
    void flush() { sleepFake.events.push_back("flush"); }
};
inline FakeSerial Serial;

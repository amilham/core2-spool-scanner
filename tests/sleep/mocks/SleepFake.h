// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct EnteredDeepSleep {};
struct SleepFake {
    uint32_t now = 100;
    uint32_t releaseAt = 0;
    uint8_t contacts = 0;
    bool irqHigh = true;
    bool touchEnabled = true;
    bool i2cOk = true;
    bool postRailI2cOk = true;
    bool pmicI2cOk = true;
    bool postRailPmicI2cOk = true;
    uint8_t powerStatus = 0;
    uint32_t usbArrivesAt = 0;
    bool usbAfterRailOff = false;
    bool readerOk = true;
    bool railOffOk = true;
    bool railOn = true;
    bool displaySleeping = false;
    bool wakeArmed = false;
    int wakeError = 0;
    int wakePin = -1;
    int wakeLevel = -1;
    int restoredPin = -1;
    unsigned bluetoothCalls = 0;
    unsigned touchReads = 0;
    unsigned powerReads = 0;
    std::vector<std::string> events;
};
inline SleepFake sleepFake;

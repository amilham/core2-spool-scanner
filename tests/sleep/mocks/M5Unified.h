// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "SleepFake.h"
#include <cstddef>
#include <cstring>
namespace m5 {
enum class board_t { board_unknown, board_M5StackCore2 };
struct Power_Class {
    enum pmic_t { pmic_unknown, pmic_axp192, pmic_axp2101 };
    pmic_t type = pmic_axp192;
    pmic_t getType() const { return type; }
    void setVibration(unsigned) { sleepFake.events.push_back("vibration-off"); }
    bool setExtOutput(bool enabled) {
        sleepFake.events.push_back(enabled ? "rail-on" : "rail-off");
        if (!enabled && !sleepFake.railOffOk) return false;
        sleepFake.railOn = enabled;
        return true;
    }
};
}
struct FakeM5 {
    m5::board_t board = m5::board_t::board_M5StackCore2;
    m5::board_t getBoard() const { return board; }
    m5::Power_Class Power;
    struct TouchType { bool isEnabled() const { return sleepFake.touchEnabled; } } Touch;
    struct DisplayType {
        void waitDisplay() { sleepFake.events.push_back("display-wait"); }
        void sleep() { sleepFake.displaySleeping = true; sleepFake.events.push_back("display-sleep"); }
        void wakeup() { sleepFake.displaySleeping = false; sleepFake.events.push_back("display-wake"); }
    } Display;
    struct I2cType {
        bool readRegister(uint8_t address, uint8_t reg, uint8_t* data,
                          std::size_t length, uint32_t frequency) {
            if (address == 0x34) {
                ++sleepFake.powerReads;
                if (reg != 0 || length != 1 || frequency != 400000)
                    throw std::string("wrong PMIC status read");
                if (!sleepFake.pmicI2cOk || (!sleepFake.railOn && !sleepFake.postRailPmicI2cOk)) return false;
                data[0] = sleepFake.powerStatus;
                if ((sleepFake.usbArrivesAt && sleepFake.now >= sleepFake.usbArrivesAt) ||
                    (sleepFake.usbAfterRailOff && !sleepFake.railOn)) data[0] |= 0x20;
                return true;
            }
            ++sleepFake.touchReads;
            if (address != 0x38 || reg != 0x02 || length != 13 || frequency != 400000)
                throw std::string("wrong touch read");
            if (!sleepFake.i2cOk || (!sleepFake.railOn && !sleepFake.postRailI2cOk)) return false;
            std::memset(data, 0, length);
            data[0] = sleepFake.contacts;
            return true;
        }
    } In_I2C;
};
inline FakeM5 M5;

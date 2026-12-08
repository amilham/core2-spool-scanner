// SPDX-License-Identifier: GPL-3.0-only
#include "ScannerSleep.h"
#include "M5Unified.h"
#include "TagReader.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace {
unsigned checks = 0;
void check(bool value, const char* message) {
    ++checks;
    if (!value) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}
void reset() { sleepFake = SleepFake{}; M5 = FakeM5{}; }
bool stopBluetooth(std::string&) {
    ++sleepFake.bluetoothCalls;
    sleepFake.events.push_back("bluetooth-stop");
    return true;
}
bool run(std::string& error, bool& stopped,
         const std::function<bool(std::string&)>& stop = stopBluetooth,
         bool automaticSleep = false) {
    TagReader reader;
    return scanner_sleep::enterDeepSleep(reader, stop, error, stopped, automaticSleep);
}
void expectPreflightFailure(const char* message) {
    std::string error; bool stopped = true;
    check(!run(error, stopped), message);
    check(!error.empty(), "preflight explains failure");
    check(!stopped && sleepFake.bluetoothCalls == 0, "preflight keeps Bluetooth running");
    check(sleepFake.events.empty(), "preflight leaves hardware running");
}
bool enter(bool automaticSleep = false) {
    std::string error; bool stopped = false;
    try { run(error, stopped, stopBluetooth, automaticSleep); }
    catch (const EnteredDeepSleep&) { return stopped; }
    return false;
}
std::size_t event(const std::string& name) {
    return std::find(sleepFake.events.begin(), sleepFake.events.end(), name) - sleepFake.events.begin();
}
}

int main() {
    reset(); M5.board = m5::board_t::board_unknown;
    expectPreflightFailure("unsupported board refused");
    reset(); M5.Power.type = m5::Power_Class::pmic_unknown;
    expectPreflightFailure("unsupported PMIC refused");
    reset(); sleepFake.touchEnabled = false;
    expectPreflightFailure("missing touch refused");
    reset(); sleepFake.i2cOk = false;
    expectPreflightFailure("touch I2C fault refused");
    reset(); sleepFake.contacts = 3;
    expectPreflightFailure("invalid contact count refused");

    reset(); sleepFake.contacts = 1; sleepFake.irqHigh = false;
    expectPreflightFailure("held screen times out");
    check(sleepFake.now == 2100, "held screen timeout is bounded to two seconds");
    reset(); sleepFake.irqHigh = false;
    expectPreflightFailure("stuck wake IRQ times out");
    check(sleepFake.now == 2100, "stuck IRQ timeout is bounded");
    reset(); sleepFake.wakeError = -1;
    expectPreflightFailure("wake registration failure precedes shutdown");

    reset(); std::string error; bool stopped = true;
    check(!run(error, stopped, {}), "missing shutdown callback refused");
    check(!stopped && sleepFake.touchReads == 0, "missing callback is side-effect free");
    reset();
    const auto busy = [](std::string& reason) { reason = "connection arrived"; return false; };
    check(!run(error, stopped, busy), "late BLE connection refuses sleep");
    check(!stopped && error == "connection arrived", "BLE refusal preserved");
    check(!sleepFake.wakeArmed && sleepFake.events.empty(), "refusal disarms wake and preserves hardware");

    reset(); sleepFake.readerOk = false;
    check(!run(error, stopped), "reader shutdown failure returns");
    check(stopped && error == "reader failed", "late reader failure requests clean restart");
    check(!sleepFake.displaySleeping && sleepFake.railOn && !sleepFake.wakeArmed,
          "late failure restores visible powered state");
    reset(); sleepFake.railOffOk = false;
    check(!run(error, stopped), "rail shutdown failure returns");
    check(stopped && !sleepFake.displaySleeping && !sleepFake.wakeArmed,
          "rail failure stays visibly awake");
    reset(); sleepFake.postRailI2cOk = false;
    check(!run(error, stopped), "lost touch supply blocks sleep");
    check(stopped && sleepFake.railOn && !sleepFake.displaySleeping,
          "lost touch supply restores display and power");

    reset(); sleepFake.contacts = 1; sleepFake.irqHigh = false; sleepFake.releaseAt = 150;
    check(enter(), "released touch enters sleep");
    check(sleepFake.now >= 230 && sleepFake.now <= 240, "release has quiet debounce");
    check(sleepFake.wakeArmed && sleepFake.wakePin == 39 && sleepFake.wakeLevel == 0,
          "sleep uses Core2 active-low touch IRQ");
    check(sleepFake.displaySleeping && !sleepFake.railOn, "display and boost shut down");
    check(event("bluetooth-stop") < event("reader-suspend") &&
          event("reader-suspend") < event("rail-off") &&
          event("rail-off") < event("display-sleep") &&
          event("display-sleep") < event("deep-sleep"), "shutdown order is safe");

    reset(); sleepFake.now = std::numeric_limits<uint32_t>::max() - 30;
    check(enter(), "touch release timing works across millis rollover");
    check(sleepFake.now == 49, "rollover quiet interval is eighty milliseconds");
    reset(); M5.Power.type = m5::Power_Class::pmic_axp2101;
    check(enter(), "Core2 AXP2101 variant uses same touch wake path");

    reset();
    const auto racingTouch = [](std::string& reason) {
        stopBluetooth(reason); sleepFake.contacts = 1; sleepFake.irqHigh = false; return true;
    };
    try { run(error, stopped, racingTouch); check(false, "new touch sleep entry reached"); }
    catch (const EnteredDeepSleep&) {
        check(stopped && sleepFake.wakeArmed, "fresh touch race safely permits immediate wake");
    }
    reset(); scanner_sleep::restoreWakePin();
    check(sleepFake.restoredPin == 39, "wake pin restored from RTC to digital mode");

    reset();
    check(!scanner_sleep::externalPowerPresent(), "checked battery power status permits auto sleep");
    sleepFake.powerStatus = 0x20;
    check(scanner_sleep::externalPowerPresent(), "USB is present independent of battery charge or ADC state");
    M5.Power.type = m5::Power_Class::pmic_axp2101;
    check(scanner_sleep::externalPowerPresent(), "AXP2101 uses the same VBUS status bit");
    sleepFake.powerStatus = 0;
    check(!scanner_sleep::externalPowerPresent(), "AXP2101 battery power permits auto sleep");
    sleepFake.pmicI2cOk = false;
    check(scanner_sleep::externalPowerPresent(), "PMIC read failure conservatively preserves awake state");
    M5.Power.type = m5::Power_Class::pmic_unknown;
    const auto reads = sleepFake.powerReads;
    check(scanner_sleep::externalPowerPresent() && sleepFake.powerReads == reads,
          "unsupported PMIC counts as external power without a bus transaction");

    reset(); sleepFake.powerStatus = 0x20;
    check(!run(error, stopped, stopBluetooth, true), "automatic sleep refuses a full USB-powered device");
    check(!stopped && sleepFake.bluetoothCalls == 0 && sleepFake.events.empty(),
          "early USB refusal preserves all running hardware");
    check(!sleepFake.wakeArmed, "early USB refusal disarms the prepared wake source");
    reset(); sleepFake.pmicI2cOk = false;
    check(!run(error, stopped, stopBluetooth, true), "automatic sleep refuses unreadable power status");
    check(!stopped && sleepFake.events.empty(), "power status fault precedes Bluetooth shutdown");

    reset(); sleepFake.contacts = 1; sleepFake.irqHigh = false;
    sleepFake.releaseAt = 150; sleepFake.usbArrivesAt = 120;
    check(!run(error, stopped, stopBluetooth, true), "USB arrival during finger-release preflight blocks auto sleep");
    check(sleepFake.now >= 230 && !stopped && sleepFake.bluetoothCalls == 0,
          "post-preflight VBUS check catches newly attached USB");

    reset(); sleepFake.usbAfterRailOff = true;
    check(!run(error, stopped, stopBluetooth, true), "USB arriving after shutdown blocks auto sleep");
    check(stopped && sleepFake.powerReads == 2 && sleepFake.railOn && !sleepFake.displaySleeping,
          "late USB arrival restores power/display and requests clean reboot");
    check(!sleepFake.wakeArmed && event("deep-sleep") == sleepFake.events.size(),
          "late USB arrival prevents deep-sleep entry");
    reset(); sleepFake.postRailPmicI2cOk = false;
    check(!run(error, stopped, stopBluetooth, true), "late unreadable PMIC status blocks auto sleep");
    check(stopped && sleepFake.railOn && !sleepFake.displaySleeping,
          "late PMIC failure restores the visible scanner");

    reset();
    check(enter(true) && sleepFake.powerReads == 2, "normal battery automatic sleep checks both VBUS boundaries");
    reset(); sleepFake.powerStatus = 0x20;
    check(enter(false) && sleepFake.powerReads == 0, "explicit manual sleep stays available on USB");
    std::cout << checks << " sleep checks passed\n";
}

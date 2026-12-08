// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <functional>
#include <string>

class TagReader;

namespace scanner_sleep {

// Call before M5.begin() on every boot. EXT0 leaves its pin in RTC-IO mode
// after waking; the normal touch driver uses the digital GPIO peripheral.
void restoreWakePin();

// Checked PMIC VBUS-present status, independent of battery charge/ADC state.
// An unreadable or unsupported PMIC conservatively counts as externally powered
// so an automatic idle timeout keeps the device awake.
bool externalPowerPresent();

// Arduino loop task only, after the application has committed all file writes
// and excluded OTA trial boots, transfers, enrollment and destructive dialogs.
// Preflight leaves the running display, reader and Bluetooth intact. The
// callback must recheck connection/queued-work races and stop Bluetooth, or
// return false while leaving it usable. GPIO39 touch wake stays powered.
//
// A successful deep sleep never returns: touch wake starts a fresh boot.
// A false return always means awake/failure. bluetoothStopped reports whether
// the callback succeeded; restart the device on such a late failure to rebuild
// Bluetooth/I2C state. The helper restores the visible display on late failure.
// Automatic requests recheck external power after preflight and just before
// entering sleep. Explicit manual sleep remains available while USB is present.
bool enterDeepSleep(TagReader& reader,
                    const std::function<bool(std::string&)>& stopBluetooth,
                    std::string& error, bool& bluetoothStopped,
                    bool automaticSleep = false);

}  // namespace scanner_sleep

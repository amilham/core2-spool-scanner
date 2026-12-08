// SPDX-License-Identifier: GPL-3.0-only
#include "ScannerSleep.h"

#include "TagReader.h"
#include <Arduino.h>
#include <M5Unified.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>

namespace scanner_sleep {
namespace {
constexpr gpio_num_t kTouchIrq = GPIO_NUM_39;
constexpr uint8_t kTouchAddress = 0x38;
constexpr uint32_t kReleaseTimeoutMs = 2000;
constexpr uint32_t kReleaseQuietMs = 80;

bool readTouchStatus(uint8_t& contacts) {
    // TD_STATUS plus both FT6336 contact records. Reading consumes a pending
    // touch interrupt, while the checked I2C result distinguishes a bus fault
    // from an actual zero-contact sample. The touch's polling mode stays on.
    uint8_t frame[13]{};
    if (!M5.In_I2C.readRegister(kTouchAddress, 0x02, frame, sizeof(frame), 400000))
        return false;
    contacts = frame[0] & 0x0F;
    return contacts <= 2;
}

bool preflight(std::string& error) {
    const auto pmic = M5.Power.getType();
    if (M5.getBoard() != m5::board_t::board_M5StackCore2 ||
        (pmic != m5::Power_Class::pmic_axp192 &&
         pmic != m5::Power_Class::pmic_axp2101) ||
        !M5.Touch.isEnabled()) {
        error = "Sleep requires the Core2 touch/power hardware.";
        return false;
    }

    const uint32_t started = millis();
    uint32_t quietSince = started;
    bool quiet = false;
    while (millis() - started < kReleaseTimeoutMs) {
        uint8_t contacts = 0;
        if (!readTouchStatus(contacts)) {
            error = "Touch wake check failed. Restart the scanner.";
            return false;
        }
        if (contacts == 0 && gpio_get_level(kTouchIrq) != 0) {
            if (!quiet) quietSince = millis();
            quiet = true;
            if (millis() - quietSince >= kReleaseQuietMs) break;
        } else {
            quiet = false;
        }
        delay(10);
    }
    if (!quiet || millis() - quietSince < kReleaseQuietMs) {
        error = "Release the screen, then try Sleep again.";
        return false;
    }

    // GPIO39 is an RTC-capable input. Its board-level pull-up supplies the
    // idle level; ESP32 GPIO34-39 have no internal pull-up/down resistors.
    // Clear other wake sources so an old timer cannot cause a reboot loop.
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    if (esp_sleep_enable_ext0_wakeup(kTouchIrq, 0) != ESP_OK) {
        error = "Touch wake could not be armed. Restart the scanner.";
        return false;
    }
    return true;
}

bool lateFailure(const std::string& message, std::string& error) {
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    M5.Display.wakeup();
    M5.Power.setExtOutput(true);
    error = message;
    return false;
}
}  // namespace

void restoreWakePin() {
    rtc_gpio_deinit(kTouchIrq);
}

bool externalPowerPresent() {
    const auto pmic = M5.Power.getType();
    if (pmic != m5::Power_Class::pmic_axp192 &&
        pmic != m5::Power_Class::pmic_axp2101) return true;
    uint8_t status = 0;
    // Both pinned AXP192/AXP2101 drivers use REG00 bit 5 for VBUS presence.
    // Their convenience read can collapse an I2C failure to zero; preserve the
    // transaction result here so a fault cannot masquerade as battery power.
    if (!M5.In_I2C.readRegister(0x34, 0x00, &status, 1, 400000)) return true;
    return (status & 0x20) != 0;
}

bool enterDeepSleep(TagReader& reader,
                    const std::function<bool(std::string&)>& stopBluetooth,
                    std::string& error, bool& bluetoothStopped,
                    bool automaticSleep) {
    error.clear();
    bluetoothStopped = false;
    if (!stopBluetooth) {
        error = "Bluetooth shutdown is unavailable.";
        return false;
    }
    if (!preflight(error)) return false;
    if (automaticSleep && externalPowerPresent()) {
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
        error = "USB power or an unreadable power status paused automatic sleep.";
        return false;
    }

    // The callback closes the connection/queued-write race after the bounded
    // touch wait. File and application-state guards belong to the loop owner.
    if (!stopBluetooth(error)) {
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
        if (error.empty()) error = "Bluetooth is busy. Finish its connection first.";
        return false;
    }
    bluetoothStopped = true;

    if (!reader.suspend(error)) return lateFailure(error, error);
    M5.Power.setVibration(0);
    if (!M5.Power.setExtOutput(false))
        return lateFailure("External power shutdown failed. Restarting is required.", error);

    // M5GFX sleep only affects LCD/backlight. Do not call Touch.end(), the
    // touch driver's sleep(), or PMIC powerOff(): FT6336 must remain powered.
    M5.Display.waitDisplay();
    M5.Display.sleep();
    M5.Display.waitDisplay();
    uint8_t contacts = 0;
    if (!readTouchStatus(contacts))
        return lateFailure("Touch wake lost after shutdown. Restarting is required.", error);

    // A new touch arriving here may wake the ESP32 immediately. That is safe:
    // the next boot starts a fresh idle period and consumes its wake gesture.
    Serial.println("Sleeping; tap the screen to wake.");
    Serial.flush();
    // Plugging USB in while shutdown is underway should keep an automatic
    // sleep awake too. Main restarts after this late refusal to restore BLE.
    if (automaticSleep && externalPowerPresent())
        return lateFailure("USB power or unreadable power status interrupted automatic sleep.", error);
    esp_deep_sleep_start();
    return lateFailure("Deep sleep returned unexpectedly. Restarting is required.", error);
}
}  // namespace scanner_sleep

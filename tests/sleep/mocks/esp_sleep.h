// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "driver/gpio.h"
constexpr int ESP_OK = 0;
constexpr int ESP_SLEEP_WAKEUP_ALL = 1;
inline int esp_sleep_disable_wakeup_source(int) {
    sleepFake.wakeArmed = false;
    return 0;
}
inline int esp_sleep_enable_ext0_wakeup(gpio_num_t pin, int level) {
    sleepFake.wakePin = pin;
    sleepFake.wakeLevel = level;
    sleepFake.wakeArmed = sleepFake.wakeError == 0;
    return sleepFake.wakeError;
}
inline void esp_deep_sleep_start() {
    sleepFake.events.push_back("deep-sleep");
    throw EnteredDeepSleep{};
}

// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "SleepFake.h"
enum gpio_num_t { GPIO_NUM_39 = 39 };
inline int gpio_get_level(gpio_num_t pin) {
    if (pin != GPIO_NUM_39) throw std::string("wrong wake pin");
    return sleepFake.irqHigh ? 1 : 0;
}

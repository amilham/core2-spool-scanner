// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "gpio.h"
inline int rtc_gpio_deinit(gpio_num_t pin) { sleepFake.restoredPin = pin; return 0; }

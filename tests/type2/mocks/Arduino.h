// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
using byte = uint8_t;
inline uint32_t fake_millis = 1;
inline uint32_t millis() { return fake_millis; }
inline void delay(unsigned value) { fake_millis += value; }
inline void yield() { ++fake_millis; }
constexpr unsigned INPUT = 1;
inline unsigned fake_pin_inputs = 0;
inline void pinMode(unsigned, unsigned mode) { if (mode == INPUT) ++fake_pin_inputs; }

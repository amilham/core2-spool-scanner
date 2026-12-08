// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0;
constexpr esp_err_t ESP_FAIL = -1;
inline const char* esp_err_to_name(esp_err_t value) { return value ? "ESP_FAIL" : "ESP_OK"; }
inline void esp_fill_random(void* target, size_t length) {
    static uint8_t seed = 0;
    auto* bytes = static_cast<uint8_t*>(target);
    for (size_t i = 0; i != length; ++i) bytes[i] = ++seed;
}

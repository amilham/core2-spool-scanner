// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "esp_system.h"
#include <cstring>
#include <vector>
using nvs_handle_t = unsigned;
constexpr unsigned NVS_READWRITE = 1;
constexpr esp_err_t ESP_ERR_NVS_NOT_FOUND = 2;
inline std::vector<uint8_t> fakeOwnerKey;
inline std::vector<uint8_t> fakePendingOwner;
inline bool fakeNvsFailure = false;
inline bool fakeNvsCommitFailure = false;
inline esp_err_t nvs_open(const char*, unsigned, nvs_handle_t* handle) {
    *handle = 1; return fakeNvsFailure ? ESP_FAIL : ESP_OK;
}
inline void nvs_close(nvs_handle_t) {}
inline esp_err_t nvs_get_blob(nvs_handle_t, const char*, void* output, size_t* length) {
    if (fakeOwnerKey.empty()) return ESP_ERR_NVS_NOT_FOUND;
    if (output && *length < fakeOwnerKey.size()) return ESP_FAIL;
    if (output) std::memcpy(output, fakeOwnerKey.data(), fakeOwnerKey.size());
    *length = fakeOwnerKey.size(); return ESP_OK;
}
inline esp_err_t nvs_set_blob(nvs_handle_t, const char*, const void* input, size_t length) {
    auto* data = static_cast<const uint8_t*>(input);
    fakePendingOwner.assign(data, data + length); return ESP_OK;
}
inline esp_err_t nvs_erase_key(nvs_handle_t, const char*) { fakePendingOwner.clear(); return ESP_OK; }
inline esp_err_t nvs_commit(nvs_handle_t) {
    if (fakeNvsCommitFailure) return ESP_FAIL;
    fakeOwnerKey = fakePendingOwner; return ESP_OK;
}

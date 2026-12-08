// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "esp_system.h"
#include <vector>
#include <cstring>
using esp_ota_handle_t = unsigned;
enum esp_ota_img_states_t { ESP_OTA_IMG_UNDEFINED, ESP_OTA_IMG_PENDING_VERIFY, ESP_OTA_IMG_VALID };
struct esp_partition_t { uint32_t address; uint32_t size; };
inline esp_partition_t fakeRunning{0x10000, 0x300000};
inline esp_partition_t fakeInactive{0x310000, 0x300000};
inline esp_ota_img_states_t fakeImageState = ESP_OTA_IMG_UNDEFINED;
inline std::vector<uint8_t> fakeFirmware;
inline bool fakeOtaActive = false;
inline unsigned fakeOtaAborts = 0;
inline unsigned fakeOtaSelections = 0;
inline unsigned fakeOtaConfirmed = 0;
inline unsigned fakeOtaRolledBack = 0;
inline bool fakeOtaEndFailure = false;
inline bool fakeFlashReadFailure = false;
inline bool fakeFlashReadCorruption = false;
inline bool fakeRollbackFailure = false;
inline const esp_partition_t* esp_ota_get_running_partition() { return &fakeRunning; }
inline const esp_partition_t* esp_ota_get_next_update_partition(const esp_partition_t*) { return &fakeInactive; }
inline esp_err_t esp_ota_get_state_partition(const esp_partition_t*, esp_ota_img_states_t* value) {
    *value = fakeImageState; return ESP_OK;
}
inline esp_err_t esp_ota_begin(const esp_partition_t* target, size_t length, esp_ota_handle_t* handle) {
    if (target != &fakeInactive || length > target->size) return ESP_FAIL;
    fakeFirmware.clear(); fakeOtaActive = true; *handle = 1; return ESP_OK;
}
inline esp_err_t esp_ota_write(esp_ota_handle_t, const void* input, size_t length) {
    if (!fakeOtaActive) return ESP_FAIL;
    auto* bytes = static_cast<const uint8_t*>(input);
    fakeFirmware.insert(fakeFirmware.end(), bytes, bytes + length); return ESP_OK;
}
inline esp_err_t esp_ota_abort(esp_ota_handle_t) { fakeOtaActive = false; ++fakeOtaAborts; return ESP_OK; }
inline esp_err_t esp_ota_end(esp_ota_handle_t) { fakeOtaActive = false; return fakeOtaEndFailure ? ESP_FAIL : ESP_OK; }
inline esp_err_t esp_ota_set_boot_partition(const esp_partition_t* target) {
    if (target != &fakeInactive) return ESP_FAIL;
    ++fakeOtaSelections; return ESP_OK;
}
inline esp_err_t esp_partition_read(const esp_partition_t* target, size_t offset, void* output, size_t length) {
    if (target != &fakeInactive || fakeFlashReadFailure || offset > fakeFirmware.size() ||
        length > fakeFirmware.size() - offset) return ESP_FAIL;
    std::memcpy(output, fakeFirmware.data() + offset, length);
    if (fakeFlashReadCorruption && length) static_cast<uint8_t*>(output)[0] ^= 1;
    return ESP_OK;
}
inline esp_err_t esp_ota_mark_app_valid_cancel_rollback() { ++fakeOtaConfirmed; return ESP_OK; }
inline esp_err_t esp_ota_mark_app_invalid_rollback_and_reboot() {
    ++fakeOtaRolledBack; return fakeRollbackFailure ? ESP_FAIL : ESP_OK;
}

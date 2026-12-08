// SPDX-License-Identifier: GPL-3.0-only
#include "UpdateManager.h"
#include "UpdateProtocol.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/sha256.h>
#include <nvs.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>
#include <vector>

// Arduino 2.0.17 otherwise accepts an OTA image before setup() runs. Keep its
// trial state until the application has rendered and exercised its main loop.
extern "C" bool verifyRollbackLater(void) { return true; }

namespace {
using namespace scanner_update;
constexpr char kHardware[] = "m5stack-core2-rfid2";
constexpr char kOwnerNamespace[] = "bambu-owner";
constexpr char kOwnerKey[] = "public-key";
constexpr char kStagedPath[] = "/scanner-update.tmp";
constexpr uint32_t kCatalogLimit = 256U * 1024U;
constexpr uint32_t kRegistrationLimit = 8U * 1024U;
constexpr uint32_t kFirmwareLimit = 3U * 1024U * 1024U;
constexpr uint32_t kInactivityMs = 45000;
constexpr uint32_t kTrialTimeoutMs = 30000;
constexpr size_t kEnvelopeLimit = 2048;
constexpr size_t kManifestLimit = 1024;

struct State {
    UpdateManager::CatalogCommit catalogCommit;
    UpdateManager::RegistrationCommit registrationCommit;
    UpdateManager::CatalogVersion catalogVersion;
    bool initialized = false;
    bool ownerStorageReady = false;
    bool ownerPresent = false;
    std::array<uint8_t, 65> owner{};
    std::array<uint8_t, 65> pending{};
    std::string fingerprint;
    std::string pendingFingerprint;
    std::string nonce;
    std::string firmwareVersion = scanner::kFirmwareVersion;
    std::string status = "Open Updates on the scanner to begin";
    Phase phase = Phase::Idle;
    Code code = Code::Ok;
    Operation request = Operation::Status;
    uint32_t responseSession = 0;
    uint32_t activeSession = 0;
    uint32_t finishedSession = 0;
    Operation finishedOperation = Operation::Status;
    uint32_t revision = 1;
    uint32_t windowUntil = 0;
    uint32_t lastActivity = 0;
    uint32_t rebootAt = 0;
    bool trial = false;
    bool trialChecked = false;
    bool trialRecoveryFailed = false;
    uint32_t trialStarted = 0;
    ChunkCursor cursor;
    uint32_t envelopeSize = 0;
    std::string envelope;
    std::string manifest;
    std::string kind;
    std::string version;
    uint32_t payloadSize = 0;
    std::array<uint8_t, 32> expectedHash{};
    mbedtls_sha256_context sha{};
    bool hashing = false;
    File file;
    bool stagedFile = false;
    esp_ota_handle_t ota = 0;
    bool otaActive = false;
    const esp_partition_t* partition = nullptr;
} state;

void monitorTrial() {
    if (state.trialChecked) return;
    state.trialChecked = true;
    esp_ota_img_states_t imageState;
    const esp_partition_t* running = esp_ota_get_running_partition();
    state.trial = running && esp_ota_get_state_partition(running, &imageState) == ESP_OK &&
                  imageState == ESP_OTA_IMG_PENDING_VERIFY;
    if (state.trial) {
        state.trialStarted = millis();
        enableLoopWDT();
    }
}

std::string hex(const uint8_t* bytes, size_t length, bool upper = false) {
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string result(length * 2, '0');
    for (size_t i = 0; i < length; ++i) {
        result[2 * i] = digits[bytes[i] >> 4];
        result[2 * i + 1] = digits[bytes[i] & 15];
    }
    return result;
}
int nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
bool unhex(const std::string& text, uint8_t* output, size_t length) {
    if (text.size() != length * 2) return false;
    for (size_t i = 0; i < length; ++i) {
        const int a = nibble(text[2 * i]), b = nibble(text[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        output[i] = static_cast<uint8_t>((a << 4) | b);
    }
    return true;
}
std::string textValue(JsonVariantConst value) {
    const char* text = value.as<const char*>();
    return text ? std::string(text) : std::string();
}
bool validVersion(const std::string& value) {
    return !value.empty() && value.size() <= 32 &&
        std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        });
}
void newNonce() {
    uint8_t bytes[16];
    esp_fill_random(bytes, sizeof(bytes));
    state.nonce = hex(bytes, sizeof(bytes));
}
void report(Code code, const std::string& message = {}) {
    state.code = code;
    if (!message.empty()) state.status = message;
    ++state.revision;
}
bool transferBusy() {
    return state.phase == Phase::Key || state.phase == Phase::ConfirmKey ||
           state.phase == Phase::Manifest || state.phase == Phase::Payload;
}
bool windowOpen() {
    return state.windowUntil && static_cast<int32_t>(millis() - state.windowUntil) < 0;
}
bool validPublicKey(const uint8_t key[65]) {
    if (key[0] != 4) return false;
    mbedtls_ecdsa_context context;
    mbedtls_ecdsa_init(&context);
    const bool valid = mbedtls_ecp_group_load(&context.grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_ecp_point_read_binary(&context.grp, &context.Q, key, 65) == 0 &&
        mbedtls_ecp_check_pubkey(&context.grp, &context.Q) == 0;
    mbedtls_ecdsa_free(&context);
    return valid;
}
std::string fingerprint(const uint8_t key[65]) {
    uint8_t digest[32];
    if (mbedtls_sha256_ret(key, 65, digest, 0) != 0) return {};
    return hex(digest, sizeof(digest), true);
}
bool signatureMatches(const std::string& manifest, const std::string& signatureHex) {
    if (signatureHex.size() < 16 || signatureHex.size() > 144 || (signatureHex.size() & 1)) return false;
    std::vector<uint8_t> signature(signatureHex.size() / 2);
    uint8_t digest[32];
    if (!unhex(signatureHex, signature.data(), signature.size()) ||
        mbedtls_sha256_ret(reinterpret_cast<const uint8_t*>(manifest.data()), manifest.size(), digest, 0) != 0)
        return false;
    mbedtls_ecdsa_context context;
    mbedtls_ecdsa_init(&context);
    const bool valid = mbedtls_ecp_group_load(&context.grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_ecp_point_read_binary(&context.grp, &context.Q, state.owner.data(), state.owner.size()) == 0 &&
        mbedtls_ecdsa_read_signature(&context, digest, sizeof(digest), signature.data(), signature.size()) == 0;
    mbedtls_ecdsa_free(&context);
    return valid;
}
void cleanupSink() {
    if (state.otaActive) esp_ota_abort(state.ota);
    state.otaActive = false;
    state.partition = nullptr;
    if (state.file) state.file.close();
    if (state.stagedFile) LittleFS.remove(kStagedPath);
    state.stagedFile = false;
    state.hashing = false;
}
void clearActive() {
    cleanupSink();
    state.activeSession = 0;
    state.pending.fill(0);
    state.pendingFingerprint.clear();
    state.envelope.clear();
    state.manifest.clear();
    state.envelopeSize = 0;
    state.kind.clear();
    state.version.clear();
    state.payloadSize = 0;
}
void fail(Code code, const std::string& message) {
    clearActive();
    state.phase = Phase::Error;
    report(code, message);
}
bool ownerRead(std::string& error) {
    nvs_handle_t handle;
    esp_err_t result = nvs_open(kOwnerNamespace, NVS_READWRITE, &handle);
    if (result != ESP_OK) { error = "Owner-key storage could not be opened"; return false; }
    size_t length = 0;
    result = nvs_get_blob(handle, kOwnerKey, nullptr, &length);
    if (result == ESP_ERR_NVS_NOT_FOUND) { nvs_close(handle); state.ownerPresent = false; return true; }
    if (result == ESP_OK && length == state.owner.size()) {
        result = nvs_get_blob(handle, kOwnerKey, state.owner.data(), &length);
    } else result = ESP_FAIL;
    nvs_close(handle);
    if (result != ESP_OK || !validPublicKey(state.owner.data())) {
        error = "Saved owner key needs local recovery"; return false;
    }
    state.ownerPresent = true;
    state.fingerprint = fingerprint(state.owner.data());
    if (state.fingerprint.empty()) { error = "Owner fingerprint could not be calculated"; return false; }
    return true;
}
bool writeOwner(const uint8_t* key, std::string& error) {
    nvs_handle_t handle;
    esp_err_t result = nvs_open(kOwnerNamespace, NVS_READWRITE, &handle);
    if (result != ESP_OK) { error = "Owner-key storage could not be opened"; return false; }
    result = key ? nvs_set_blob(handle, kOwnerKey, key, 65) : nvs_erase_key(handle, kOwnerKey);
    if (!key && result == ESP_ERR_NVS_NOT_FOUND) result = ESP_OK;
    if (result == ESP_OK) result = nvs_commit(handle);
    if (result == ESP_OK && key) {
        std::array<uint8_t, 65> check{};
        size_t length = check.size();
        result = nvs_get_blob(handle, kOwnerKey, check.data(), &length);
        if (result == ESP_OK && (length != check.size() || std::memcmp(key, check.data(), check.size()) != 0))
            result = ESP_FAIL;
    }
    nvs_close(handle);
    if (result != ESP_OK) { error = "Owner-key storage verification failed"; return false; }
    return true;
}
bool prepareSink(std::string& error) {
    if (state.kind == "firmware") {
        state.partition = esp_ota_get_next_update_partition(nullptr);
        const esp_partition_t* running = esp_ota_get_running_partition();
        if (!state.partition || !running || state.partition->address == running->address ||
            state.payloadSize > state.partition->size) {
            error = "Firmware exceeds the inactive application slot"; return false;
        }
        const esp_err_t result = esp_ota_begin(state.partition, state.payloadSize, &state.ota);
        if (result != ESP_OK) { error = std::string("Firmware staging failed: ") + esp_err_to_name(result); return false; }
        state.otaActive = true;
    } else {
        const size_t total = LittleFS.totalBytes(), used = LittleFS.usedBytes();
        if (used > total || total - used < static_cast<size_t>(state.payloadSize) + 16384) {
            error = "Storage needs room for a complete staged update"; return false;
        }
        state.file = LittleFS.open(kStagedPath, FILE_WRITE);
        if (!state.file) { error = "Update staging file could not be opened"; return false; }
        state.stagedFile = true;
    }
    if (mbedtls_sha256_starts_ret(&state.sha, 0) != 0) { error = "Update hash initialization failed"; return false; }
    state.hashing = true;
    return true;
}
bool validateManifest(Code& code, std::string& error) {
    code = Code::Malformed;
    JsonDocument envelope;
    if (deserializeJson(envelope, state.envelope, DeserializationOption::NestingLimit(3))) {
        error = "Signed manifest envelope is invalid JSON"; return false;
    }
    state.manifest = textValue(envelope["manifest"]);
    if (state.manifest.empty() || state.manifest.size() > kManifestLimit ||
        !envelope["signature"].is<const char*>()) {
        error = "Signed manifest length or signature is invalid"; return false;
    }
    if (!signatureMatches(state.manifest, textValue(envelope["signature"]))) {
        code = Code::Signature; error = "Owner signature verification failed"; return false;
    }
    JsonDocument manifest;
    if (deserializeJson(manifest, state.manifest, DeserializationOption::NestingLimit(3)) ||
        !manifest.is<JsonObject>() || manifest.size() != 7 ||
        !manifest["schema_version"].is<unsigned>() || manifest["schema_version"].as<unsigned>() != 1 ||
        !manifest["size"].is<uint32_t>()) {
        error = "Manifest schema or fields are invalid"; return false;
    }
    code = Code::Incompatible;
    if (textValue(manifest["hardware"]) != kHardware) { error = "Update targets a different scanner"; return false; }
    if (state.nonce.empty() || textValue(manifest["nonce"]) != state.nonce) {
        code = Code::Signature; error = "Update session changed; sign a fresh manifest"; return false;
    }
    state.kind = textValue(manifest["kind"]);
    state.version = textValue(manifest["version"]);
    state.payloadSize = manifest["size"].as<uint32_t>();
    if (!validVersion(state.version) || !unhex(textValue(manifest["sha256"]), state.expectedHash.data(), state.expectedHash.size())) {
        code = Code::Malformed; error = "Manifest version or SHA-256 is invalid"; return false;
    }
    const uint32_t maximum = state.kind == "firmware" ? kFirmwareLimit :
        state.kind == "catalog" ? kCatalogLimit : state.kind == "registration" ? kRegistrationLimit : 0;
    if (!maximum || !state.payloadSize || state.payloadSize > maximum) {
        error = "Update kind or payload size is unsupported"; return false;
    }
    if ((state.kind == "catalog" && !state.catalogCommit) ||
        (state.kind == "registration" && !state.registrationCommit)) {
        error = "This update type is unavailable"; return false;
    }
    return true;
}
bool verifyStagedFile(std::string& error) {
    state.file.flush();
    state.file.close();
    File file = LittleFS.open(kStagedPath, FILE_READ);
    if (!file || file.size() != state.payloadSize) { error = "Staged update length verification failed"; return false; }
    mbedtls_sha256_context check;
    mbedtls_sha256_init(&check);
    bool good = mbedtls_sha256_starts_ret(&check, 0) == 0;
    uint8_t bytes[512], digest[32];
    size_t remaining = state.payloadSize;
    while (good && remaining) {
        const size_t wanted = std::min(remaining, sizeof(bytes));
        const size_t received = file.read(bytes, wanted);
        good = received == wanted && mbedtls_sha256_update_ret(&check, bytes, received) == 0;
        remaining -= received;
    }
    good = good && mbedtls_sha256_finish_ret(&check, digest) == 0 &&
           std::memcmp(digest, state.expectedHash.data(), sizeof(digest)) == 0;
    mbedtls_sha256_free(&check);
    file.close();
    if (!good) { error = "Staged update readback verification failed"; return false; }
    return true;
}
bool verifyStagedFirmware(std::string& error) {
    mbedtls_sha256_context check;
    mbedtls_sha256_init(&check);
    bool good = state.partition && mbedtls_sha256_starts_ret(&check, 0) == 0;
    uint8_t bytes[512], digest[32];
    for (uint32_t offset = 0; good && offset < state.payloadSize;) {
        const size_t length = std::min<size_t>(sizeof(bytes), state.payloadSize - offset);
        good = esp_partition_read(state.partition, offset, bytes, length) == ESP_OK &&
               mbedtls_sha256_update_ret(&check, bytes, length) == 0;
        offset += length;
        if ((offset & 0x3FFFU) == 0) delay(1);
    }
    good = good && mbedtls_sha256_finish_ret(&check, digest) == 0 &&
           std::memcmp(digest, state.expectedHash.data(), sizeof(digest)) == 0;
    mbedtls_sha256_free(&check);
    if (!good) error = "Written firmware SHA-256 readback verification failed";
    return good;
}
bool commitData(std::string& error) {
    if (!verifyStagedFile(error)) return false;
    if (state.kind == "catalog") {
        // Bind the catalog's own version to the signed version without keeping
        // the complete catalog document in this component's RAM.
        File file = LittleFS.open(kStagedPath, FILE_READ);
        JsonDocument filter, metadata;
        filter["schema_version"] = true;
        filter["version"] = true;
        struct FileReader {
            File& file;
            int read() { uint8_t byte; return file.read(&byte, 1) == 1 ? byte : -1; }
            size_t readBytes(char* bytes, size_t length) {
                return file.read(reinterpret_cast<uint8_t*>(bytes), length);
            }
        } input{file};
        const auto result = deserializeJson(metadata, input, DeserializationOption::Filter(filter),
                                            DeserializationOption::NestingLimit(8));
        file.close();
        if (result || metadata["schema_version"].as<unsigned>() != 1 ||
            textValue(metadata["version"]) != state.version) {
            error = "Catalog version or schema differs from its signed manifest"; return false;
        }
        return state.catalogCommit(kStagedPath, error);
    }
    File file = LittleFS.open(kStagedPath, FILE_READ);
    std::string json(state.payloadSize, '\0');
    const size_t received = file ? file.read(reinterpret_cast<uint8_t*>(&json[0]), json.size()) : 0;
    if (file) file.close();
    if (received != json.size()) { error = "Registration readback failed"; return false; }
    return state.registrationCommit(json, error);
}
void completed(Operation operation, const std::string& message) {
    const uint32_t session = state.activeSession;
    clearActive();
    state.finishedSession = session;
    state.finishedOperation = operation;
    state.phase = Phase::Complete;
    newNonce();
    report(Code::Ok, message);
}
}  // namespace

void UpdateManager::begin(CatalogCommit catalog, RegistrationCommit registration,
                          CatalogVersion catalogVersion, const std::string& firmwareVersion) {
    if (state.initialized) return;
    state.catalogCommit = std::move(catalog);
    state.registrationCommit = std::move(registration);
    state.catalogVersion = std::move(catalogVersion);
    if (validVersion(firmwareVersion)) state.firmwareVersion = firmwareVersion;
    mbedtls_sha256_init(&state.sha);
    state.initialized = true;
    std::string error;
    state.ownerStorageReady = ownerRead(error);
    if (!state.ownerStorageReady) report(Code::Storage, error);
    monitorTrial();
}
bool UpdateManager::openWindow(std::string& error, uint32_t seconds) {
    error.clear();
    if (!state.initialized || !state.ownerStorageReady) { error = "Owner-key storage needs local recovery"; return false; }
    if (busy()) { error = "Finish or cancel the current update first"; return false; }
    clearActive();
    state.phase = Phase::Idle;
    state.cursor.reset(0);
    state.finishedSession = 0;
    state.windowUntil = millis() + std::min<uint32_t>(1800, std::max<uint32_t>(30, seconds)) * 1000U;
    newNonce();
    report(Code::Ok, state.ownerPresent ? "Update session open" : "Ready to enroll this computer's owner key");
    return true;
}
void UpdateManager::closeWindow() {
    state.windowUntil = 0;
    state.nonce.clear();
    if (state.rebootAt) return;
    const bool committed = state.phase == Phase::Complete && state.finishedSession;
    clearActive();
    if (!committed) { state.phase = Phase::Idle; state.cursor.reset(0); }
    report(committed ? Code::Ok : Code::Cancelled, "Update session closed");
}
bool UpdateManager::isWindowOpen() const { return windowOpen(); }
bool UpdateManager::busy() const { return transferBusy() || state.rebootAt != 0; }
bool UpdateManager::hasOwnerKey() const { return state.ownerPresent; }
bool UpdateManager::hasPendingKey() const { return state.phase == Phase::ConfirmKey; }
std::string UpdateManager::pendingFingerprint() const { return state.pendingFingerprint; }
std::string UpdateManager::ownerFingerprint() const { return state.fingerprint; }
bool UpdateManager::confirmPendingKey(std::string& error) {
    error.clear();
    if (!windowOpen() || !hasPendingKey() || state.ownerPresent) {
        error = "Owner enrollment is no longer pending"; return false;
    }
    if (!writeOwner(state.pending.data(), error)) {
        state.ownerStorageReady = false; state.windowUntil = 0; state.nonce.clear();
        fail(Code::Storage, error); return false;
    }
    state.owner = state.pending;
    state.ownerPresent = true;
    state.fingerprint = state.pendingFingerprint;
    completed(Operation::EnrollCommit, "Owner key enrolled on this scanner");
    return true;
}
void UpdateManager::rejectPendingKey() {
    if (!hasPendingKey()) return;
    fail(Code::Cancelled, "Owner enrollment declined on scanner");
    newNonce();
}
bool UpdateManager::forgetOwnerKey(std::string& error) {
    error.clear();
    if (busy()) { error = "Close the active update before clearing ownership"; return false; }
    if (!writeOwner(nullptr, error)) {
        state.ownerStorageReady = false; state.windowUntil = 0; state.nonce.clear();
        report(Code::Storage, error); return false;
    }
    state.owner.fill(0);
    state.ownerPresent = false;
    state.ownerStorageReady = true;
    state.fingerprint.clear();
    closeWindow();
    report(Code::Ok, "Owner key cleared locally; enroll a new computer");
    return true;
}
std::string UpdateManager::status() const { return state.status; }
unsigned UpdateManager::progressPercent() const {
    return state.cursor.total() ? static_cast<unsigned>(uint64_t(state.cursor.next()) * 100 / state.cursor.total()) : 0;
}
void UpdateManager::tick() {
    monitorTrial();
    const uint32_t now = millis();
    if (state.trial && !state.trialRecoveryFailed && now - state.trialStarted >= kTrialTimeoutMs) {
        const esp_err_t result = esp_ota_mark_app_invalid_rollback_and_reboot();
        // Successful rollback restarts inside the SDK. Returning here means
        // recovery needs attention; the current image was never accepted.
        state.trialRecoveryFailed = true;
        disableLoopWDT();
        report(Code::Storage, std::string("Firmware health check needs USB recovery: ") + esp_err_to_name(result));
    }
    if (!state.initialized) return;
    if (state.rebootAt && static_cast<int32_t>(now - state.rebootAt) >= 0) ESP.restart();
    if (state.windowUntil && static_cast<int32_t>(now - state.windowUntil) >= 0) {
        state.windowUntil = 0;
        state.nonce.clear();
        if (transferBusy()) fail(Code::Timeout, "Update session expired; open it again");
        else report(Code::Closed, "Update session expired");
    }
    if (transferBusy() && state.phase != Phase::ConfirmKey && now - state.lastActivity >= kInactivityMs)
        fail(Code::Timeout, "Update transfer timed out; start it again");
}
bool UpdateManager::isTrialBoot() const { return state.trial; }
bool UpdateManager::confirmHealthyBoot(std::string& error) {
    error.clear();
    monitorTrial();
    if (!state.trial) return true;
    if (state.trialRecoveryFailed) { error = "Firmware trial failed; USB recovery is required"; return false; }
    if (!state.initialized || !state.ownerStorageReady) { error = "Owner-key storage needs recovery before firmware confirmation"; return false; }
    const esp_err_t result = esp_ota_mark_app_valid_cancel_rollback();
    if (result != ESP_OK) { error = std::string("Firmware confirmation failed: ") + esp_err_to_name(result); return false; }
    state.trial = false;
    disableLoopWDT();
    report(Code::Ok, "Updated firmware startup confirmed");
    return true;
}
void UpdateManager::connectionChanged() {
    if (state.rebootAt) return;
    const bool interrupted = transferBusy();
    clearActive();
    state.phase = Phase::Idle;
    state.cursor.reset(0);
    state.finishedSession = 0;
    if (windowOpen()) newNonce();
    report(interrupted ? Code::Cancelled : Code::Ok,
           interrupted ? "Connection changed; start the update again" :
           windowOpen() ? "Update session open" : "Open Updates on the scanner to begin");
}

void UpdateManager::receive(const uint8_t* bytes, size_t length, bool exportBusy) {
    Frame frame;
    if (!parseFrame(bytes, length, frame)) { report(Code::Malformed, "Malformed update command"); return; }
    state.request = frame.operation;
    state.responseSession = frame.session;
    if (frame.operation == Operation::Status) { report(Code::Ok); return; }
    // The acknowledgement of a committed mutation is safe to repeat, including
    // after nonce rotation and without running its callback a second time.
    if (frame.session == state.finishedSession && frame.operation == state.finishedOperation &&
        frame.offset == state.cursor.total() && state.phase == Phase::Complete) {
        report(Code::Ok); return;
    }
    if (frame.operation == Operation::Cancel) {
        if (state.rebootAt) { report(Code::Busy, "Verified firmware is restarting"); return; }
        if (state.activeSession && frame.session != state.activeSession) { report(Code::Sequence); return; }
        clearActive(); state.phase = Phase::Idle; state.cursor.reset(0);
        if (windowOpen()) newNonce();
        report(Code::Cancelled, "Update cancelled"); return;
    }
    if (!windowOpen()) { report(Code::Closed, "Open Updates on the scanner first"); return; }
    if (state.rebootAt) { report(Code::Busy, "Verified firmware is restarting"); return; }
    if (state.activeSession && state.activeSession != frame.session) {
        report(Code::Busy, "A different update transfer is active"); return;
    }
    if (!state.activeSession && exportBusy) { report(Code::Busy, "Wait for the inventory export to finish"); return; }
    if (frame.operation == Operation::EnrollData) {
        if (state.ownerPresent) { report(Code::Incompatible, "An owner key is already enrolled"); return; }
        if (!state.activeSession) {
            if (frame.offset != 0) { report(Code::Sequence); return; }
            clearActive(); state.activeSession = frame.session; state.phase = Phase::Key;
            state.cursor.reset(65); state.pending.fill(0); state.finishedSession = 0;
        }
        if (state.phase != Phase::Key) { report(Code::Sequence); return; }
    } else if (frame.operation == Operation::EnrollCommit) {
        if (state.phase == Phase::ConfirmKey && frame.offset == 65) { report(Code::Ok); return; }
        if (state.phase != Phase::Key || !state.cursor.complete() || frame.offset != 65) {
            report(Code::Sequence); return;
        }
        if (!validPublicKey(state.pending.data())) { fail(Code::Malformed, "Owner public key is invalid"); return; }
        state.pendingFingerprint = fingerprint(state.pending.data());
        if (state.pendingFingerprint.empty()) { fail(Code::Hash, "Owner fingerprint could not be calculated"); return; }
        state.phase = Phase::ConfirmKey;
        report(Code::Ok, "Compare fingerprints, then confirm on the scanner"); return;
    } else if (frame.operation == Operation::ManifestBegin) {
        if (!state.ownerPresent) { report(Code::OwnerRequired, "Enroll the owner key on the scanner first"); return; }
        if (state.activeSession) {
            if ((state.phase == Phase::Manifest || state.phase == Phase::Payload) && frame.offset == state.envelopeSize)
                report(Code::Ok);
            else report(Code::Sequence);
            return;
        }
        if (!frame.offset || frame.offset > kEnvelopeLimit) { report(Code::Malformed, "Manifest envelope exceeds its size limit"); return; }
        clearActive(); state.activeSession = frame.session; state.phase = Phase::Manifest;
        state.envelopeSize = frame.offset; state.envelope.reserve(frame.offset);
        state.cursor.reset(frame.offset); state.lastActivity = millis(); state.finishedSession = 0;
        report(Code::Ok, "Receiving signed update manifest"); return;
    } else if (frame.operation == Operation::ManifestCommit) {
        if (state.phase == Phase::Payload && frame.offset == state.envelopeSize) { report(Code::Ok); return; }
        if (state.phase != Phase::Manifest || !state.cursor.complete() || frame.offset != state.envelopeSize) {
            report(Code::Sequence); return;
        }
        Code code;
        std::string error;
        if (!validateManifest(code, error)) { fail(code, error); return; }
        if (!prepareSink(error)) { fail(Code::Storage, error); return; }
        state.phase = Phase::Payload; state.cursor.reset(state.payloadSize);
        state.lastActivity = millis();
        report(Code::Ok, "Receiving verified-owner " + state.kind + " payload"); return;
    } else if (frame.operation == Operation::Commit) {
        if (state.phase != Phase::Payload || !state.cursor.complete() || frame.offset != state.payloadSize) {
            report(Code::Sequence); return;
        }
        uint8_t digest[32];
        if (!state.hashing || mbedtls_sha256_finish_ret(&state.sha, digest) != 0 ||
            std::memcmp(digest, state.expectedHash.data(), sizeof(digest)) != 0) {
            fail(Code::Hash, "Payload SHA-256 verification failed"); return;
        }
        state.hashing = false;
        if (state.kind == "firmware") {
            // esp_ota_end verifies the image before the boot selection changes.
            const esp_err_t result = esp_ota_end(state.ota);
            state.otaActive = false;
            if (result != ESP_OK) { fail(Code::Storage, std::string("Firmware image verification failed: ") + esp_err_to_name(result)); return; }
            std::string error;
            if (!verifyStagedFirmware(error)) { fail(Code::Hash, error); return; }
            const esp_err_t selected = esp_ota_set_boot_partition(state.partition);
            if (selected != ESP_OK) { fail(Code::Storage, "Verified firmware could not be selected for boot"); return; }
            completed(Operation::Commit, "Firmware verified; restarting for health checks");
            state.rebootAt = millis() + 1500;
            return;
        }
        std::string error;
        const std::string kind = state.kind;
        if (!commitData(error)) { fail(Code::Storage, error.empty() ? "Verified payload could not be installed" : error); return; }
        completed(Operation::Commit, kind == "catalog" ? "Catalog installed" : "Spool registration saved");
        return;
    } else if (frame.operation == Operation::ManifestData) {
        if (state.phase != Phase::Manifest) { report(Code::Sequence); return; }
    } else if (frame.operation == Operation::Data) {
        if (state.phase != Phase::Payload) { report(Code::Sequence); return; }
    } else { report(Code::Malformed); return; }

    const auto result = state.cursor.classify(frame.offset, frame.payload, frame.length);
    if (result == ChunkCursor::Result::Duplicate) { state.lastActivity = millis(); report(Code::Ok); return; }
    if (result != ChunkCursor::Result::Append) { report(Code::Sequence, "Send the next acknowledged payload offset"); return; }
    if (state.phase == Phase::Key) {
        std::copy_n(frame.payload, frame.length, state.pending.data() + frame.offset);
    } else if (state.phase == Phase::Manifest) {
        state.envelope.append(reinterpret_cast<const char*>(frame.payload), frame.length);
    } else {
        const bool written = state.otaActive ? esp_ota_write(state.ota, frame.payload, frame.length) == ESP_OK :
                             state.file && state.file.write(frame.payload, frame.length) == frame.length;
        if (!written || mbedtls_sha256_update_ret(&state.sha, frame.payload, frame.length) != 0) {
            fail(Code::Storage, "Payload staging failed; the previous version remains active"); return;
        }
    }
    state.cursor.accepted(frame.payload, frame.length);
    state.lastActivity = millis();
    report(Code::Ok);
}

uint32_t UpdateManager::statusRevision() const { return state.revision; }
std::string UpdateManager::statusJson() const {
    JsonDocument document;
    document["protocol"] = 1;
    document["phase"] = static_cast<unsigned>(state.phase);
    document["session"] = state.responseSession;
    document["next_offset"] = state.cursor.next();
    document["size"] = state.cursor.total();
    document["request"] = static_cast<unsigned>(state.request);
    document["code"] = static_cast<unsigned>(state.code);
    document["window_open"] = windowOpen();
    document["has_owner"] = state.ownerPresent;
    document["fingerprint"] = hasPendingKey() ? state.pendingFingerprint : state.fingerprint;
    document["nonce"] = state.nonce;
    document["firmware"] = state.firmwareVersion;
    document["trial_boot"] = state.trial;
    document["catalog"] = state.catalogVersion ? state.catalogVersion().substr(0, 32) : "builtin";
    document["status"] = state.status.substr(0, 72);
    std::string json;
    serializeJson(document, json);
    // Keep reads within one BLE attribute's maximum length, including future
    // version text. The full local UI status remains available via status().
    if (json.size() > 500) {
        document["status"] = state.status.substr(0, 16);
        json.clear(); serializeJson(document, json);
    }
    return json;
}
void UpdateManager::statusPacket(uint8_t output[20]) const {
    std::fill_n(output, 20, 0);
    output[0] = kStatusMagic;
    output[1] = 1;
    output[2] = static_cast<uint8_t>(state.phase);
    output[3] = static_cast<uint8_t>(state.code);
    put32(output + 4, state.responseSession);
    put32(output + 8, state.cursor.next());
    put32(output + 12, state.cursor.total());
    output[16] = static_cast<uint8_t>(state.request);
}

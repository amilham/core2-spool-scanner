// SPDX-License-Identifier: GPL-3.0-only
// Runs the production UpdateManager with a real SHA-256 / P-256 host adapter,
// a fault-injectable filesystem, and an explicit model of the ESP OTA boundary.
#include "UpdateManager.h"
#include "UpdateProtocol.h"
#include <Arduino.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <esp_ota_ops.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/sha256.h>
#include <nvs.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

LittleFSClass LittleFS;
using scanner_update::Operation;
using scanner_update::Phase;
using scanner_update::Code;
static unsigned checks = 0;
static unsigned catalogCommits = 0, registrationCommits = 0;
static bool rejectRegistration = false;
static UpdateManager manager;
static EC_KEY* owner = nullptr;
static EC_KEY* stranger = nullptr;
static uint32_t session = 100;

static void check(bool valid, const char* message) {
    ++checks;
    if (!valid) throw std::runtime_error(message);
}
static std::string hex(const uint8_t* bytes, size_t length) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (size_t i = 0; i < length; ++i) { text += digits[bytes[i] >> 4]; text += digits[bytes[i] & 15]; }
    return text;
}
static std::string hash(const std::string& data) {
    uint8_t digest[32];
    check(mbedtls_sha256_ret(reinterpret_cast<const uint8_t*>(data.data()), data.size(), digest, 0) == 0, "host SHA-256");
    return hex(digest, sizeof(digest));
}
static JsonDocument status() {
    JsonDocument document;
    const std::string json = manager.statusJson();
    check(json.size() <= 512 && !deserializeJson(document, json), "bounded valid status JSON");
    uint8_t packet[20]; manager.statusPacket(packet);
    check(packet[0] == 0xB3 && packet[1] == 1 && packet[2] == document["phase"].as<unsigned>() &&
          packet[3] == document["code"].as<unsigned>() &&
          scanner_update::get32(packet + 4) == document["session"].as<uint32_t>() &&
          scanner_update::get32(packet + 8) == document["next_offset"].as<uint32_t>(), "status ACK matches snapshot");
    return document;
}
static JsonDocument send(Operation operation, uint32_t transfer, uint32_t offset, const std::string& data = {}, bool exporting = false) {
    std::vector<uint8_t> frame(10 + data.size());
    frame[0] = 0xB2; frame[1] = static_cast<uint8_t>(operation);
    scanner_update::put32(frame.data() + 2, transfer);
    scanner_update::put32(frame.data() + 6, offset);
    std::copy(data.begin(), data.end(), frame.begin() + 10);
    manager.receive(frame.data(), frame.size(), exporting);
    return status();
}
static bool code(const JsonDocument& reply, Code value) { return reply["code"].as<unsigned>() == static_cast<unsigned>(value); }
static bool phase(const JsonDocument& reply, Phase value) { return reply["phase"].as<unsigned>() == static_cast<unsigned>(value); }
static void freshWindow() {
    manager.closeWindow();
    std::string error;
    check(manager.openWindow(error), "open physical update window");
    ++session;
    send(Operation::Status, session, 0);
}
static std::string publicKey(EC_KEY* key) {
    std::string bytes(65, '\0');
    auto* output = reinterpret_cast<unsigned char*>(&bytes[0]);
    check(i2o_ECPublicKey(key, &output) == 65, "uncompressed SEC1 public key");
    return bytes;
}
static void chunks(Operation operation, uint32_t transfer, const std::string& payload, size_t chunk = 97) {
    for (size_t offset = 0; offset < payload.size(); offset += chunk) {
        const auto reply = send(operation, transfer, offset, payload.substr(offset, chunk));
        check(code(reply, Code::Ok), "ordered chunk accepted");
    }
}
static void enroll(bool confirm = true) {
    freshWindow();
    const std::string key = publicKey(owner);
    chunks(Operation::EnrollData, session, key, 13);
    check(!manager.hasOwnerKey(), "wire enrollment alone never installs ownership");
    check(phase(send(Operation::EnrollCommit, session, 65), Phase::ConfirmKey), "physical confirmation is pending");
    check(phase(send(Operation::EnrollCommit, session, 65), Phase::ConfirmKey), "enrollment commit retry is idempotent");
    std::string expected = hash(key);
    std::transform(expected.begin(), expected.end(), expected.begin(), [](unsigned char c) { return std::toupper(c); });
    check(manager.pendingFingerprint() == expected, "fingerprint hashes exact SEC1 bytes");
    if (confirm) {
        std::string error;
        check(manager.confirmPendingKey(error) && manager.hasOwnerKey() && fakeOwnerKey.size() == 65, "physical confirmation durably installs owner");
        check(phase(send(Operation::EnrollCommit, session, 65), Phase::Complete), "confirmed enrollment commit retry");
    }
}
static std::string envelope(const std::string& kind, const std::string& payload, const std::string& version,
                            EC_KEY* signer = nullptr, const std::string& nonce = {},
                            const std::string& digest = {}, const std::string& hardware = "m5stack-core2-rfid2") {
    JsonDocument manifest;
    manifest["schema_version"] = 1;
    manifest["kind"] = kind;
    manifest["hardware"] = hardware;
    manifest["version"] = version;
    manifest["size"] = payload.size();
    manifest["sha256"] = digest.empty() ? hash(payload) : digest;
    manifest["nonce"] = nonce.empty() ? status()["nonce"].as<std::string>() : nonce;
    std::string exact; serializeJson(manifest, exact);
    uint8_t hashed[32], signature[80]; unsigned length = sizeof(signature);
    check(mbedtls_sha256_ret(reinterpret_cast<const uint8_t*>(exact.data()), exact.size(), hashed, 0) == 0 &&
          ECDSA_sign(0, hashed, sizeof(hashed), signature, &length, signer ? signer : owner) == 1, "sign exact manifest bytes");
    JsonDocument bundle; bundle["manifest"] = exact; bundle["signature"] = hex(signature, length);
    std::string result; serializeJson(bundle, result); return result;
}
static JsonDocument manifest(const std::string& bundle) {
    check(phase(send(Operation::ManifestBegin, session, bundle.size()), Phase::Manifest), "start bounded manifest");
    check(phase(send(Operation::ManifestBegin, session, bundle.size()), Phase::Manifest), "manifest begin retry");
    chunks(Operation::ManifestData, session, bundle);
    return send(Operation::ManifestCommit, session, bundle.size());
}
static std::string start(const std::string& kind, const std::string& payload, const std::string& version) {
    freshWindow();
    std::string bundle = envelope(kind, payload, version);
    check(phase(manifest(bundle), Phase::Payload), "owner-authorized manifest opens payload sink");
    const auto duplicate = send(Operation::ManifestCommit, session, bundle.size());
    check(phase(duplicate, Phase::Payload) && duplicate["next_offset"].as<unsigned>() == 0, "manifest commit retry preserves payload cursor");
    return bundle;
}
static void setup(const std::filesystem::path& path) {
    LittleFS.root = path;
    LittleFS.format(); LittleFS.begin(false, "/littlefs", 8, "spiffs");
    std::filesystem::create_directories(path / "spools");
    std::ofstream(path / "spools" / "KEEP.json") << "saved inventory";
    manager.begin([](const std::string& staged, std::string&) {
        ++catalogCommits;
        std::filesystem::copy_file(LittleFS.resolve(staged.c_str()), LittleFS.root / "catalog-active.json",
                                   std::filesystem::copy_options::overwrite_existing);
        return true;
    }, [](const std::string& json, std::string& error) {
        if (rejectRegistration) { error = "Registration candidate expired"; return false; }
        JsonDocument value;
        if (deserializeJson(value, json) || value["schema_version"].as<unsigned>() != 1) return false;
        ++registrationCommits; return true;
    }, [] { return "2026.11.22"; });
}
static void protocolChecks() {
    scanner_update::ChunkCursor cursor;
    cursor.reset(20);
    const uint8_t first[] = {1, 2, 3}, changed[] = {1, 2, 4};
    using Result = scanner_update::ChunkCursor::Result;
    check(cursor.classify(0, first, 3) == Result::Append, "initial contiguous chunk");
    cursor.accepted(first, 3);
    check(cursor.classify(0, first, 3) == Result::Duplicate, "exact retransmission recognized");
    check(cursor.classify(0, changed, 3) == Result::OutOfOrder, "different retransmission rejected");
    check(cursor.classify(UINT32_MAX, first, 3) == Result::Invalid, "offset overflow rejected");
    check(cursor.classify(19, first, 3) == Result::Invalid, "chunk overrun rejected");
    check(cursor.classify(3, first, 0) == Result::Invalid, "empty chunk rejected");
    uint8_t frame[10] = {0xB2, 1};
    scanner_update::Frame parsed;
    check(!scanner_update::parseFrame(frame, sizeof(frame), parsed), "zero session rejected");
    scanner_update::put32(frame + 2, 1);
    check(scanner_update::parseFrame(frame, sizeof(frame), parsed), "minimum STATUS frame accepted");
    scanner_update::put32(frame + 6, 1);
    check(!scanner_update::parseFrame(frame, sizeof(frame), parsed), "STATUS offset rejected");
}

int main(int argc, char** argv) {
    try {
        check(argc >= 3, "test arguments");
        owner = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
        stranger = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
        check(owner && stranger && EC_KEY_generate_key(owner) == 1 && EC_KEY_generate_key(stranger) == 1, "generate ephemeral test keys");
        const std::string mode = argv[1];
        if (mode == "trial-before-begin") {
            fakeImageState = ESP_OTA_IMG_PENDING_VERIFY;
            manager.tick();
            check(manager.isTrialBoot() && fakeLoopWatchdog, "trial monitor starts before storage/NVS init");
            fakeMillis += 30001; manager.tick();
            check(fakeOtaRolledBack == 1, "unhealthy pre-begin trial rolls back");
        } else if (mode == "trial-rollback-failure") {
            fakeImageState = ESP_OTA_IMG_PENDING_VERIFY;
            fakeRollbackFailure = true;
            setup(argv[2]);
            fakeMillis += 30001; manager.tick();
            check(fakeOtaRolledBack == 1 && manager.isTrialBoot() && status()["trial_boot"].as<bool>(),
                  "failed rollback retains unconfirmed trial status");
            std::string error;
            check(!manager.confirmHealthyBoot(error) && fakeOtaConfirmed == 0, "failed trial cannot report accepted startup");
            manager.tick();
            check(fakeOtaRolledBack == 1, "failed rollback is attempted once");
        } else if (mode == "trial-confirm") {
            fakeImageState = ESP_OTA_IMG_PENDING_VERIFY;
            setup(argv[2]);
            check(status()["trial_boot"].as<bool>(), "OTA status identifies pending trial");
            std::string error;
            check(manager.confirmHealthyBoot(error) && fakeOtaConfirmed == 1 && !fakeLoopWatchdog, "healthy trial accepted once");
            check(manager.confirmHealthyBoot(error) && fakeOtaConfirmed == 1, "health confirmation idempotent");
        } else if (mode == "corrupt-owner") {
            fakeOwnerKey = {4, 1};
            setup(argv[2]);
            std::string error;
            check(!manager.openWindow(error) && !error.empty(), "corrupt saved owner fails closed");
        } else if (mode == "owner-commit-failure") {
            setup(argv[2]); enroll(false);
            fakeNvsCommitFailure = true;
            std::string error;
            check(!manager.confirmPendingKey(error) && !manager.isWindowOpen(), "failed owner commit closes update window");
            check(!manager.openWindow(error), "uncertain owner storage prevents another enrollment");
        } else {
            setup(argv[2]); protocolChecks();
            const std::string key = publicKey(owner);
            check(code(send(Operation::EnrollData, session, 0, key.substr(0, 10)), Code::Closed), "physical window gates ownership");
            freshWindow();
            const std::string invalidKey = std::string(1, char(4)) + std::string(64, '\0');
            chunks(Operation::EnrollData, session, invalidKey);
            check(code(send(Operation::EnrollCommit, session, 65), Code::Malformed) && !manager.hasOwnerKey(), "invalid curve point cannot enroll");
            enroll(false);
            const std::string oldNonce = status()["nonce"].as<std::string>();
            manager.connectionChanged();
            check(!manager.hasPendingKey() && !manager.hasOwnerKey() && status()["nonce"].as<std::string>() != oldNonce,
                  "disconnect cancels pending enrollment and rotates nonce");
            enroll();
            check(code(send(Operation::EnrollData, session + 1, 0, key.substr(0, 10)), Code::Incompatible), "wire cannot replace existing owner");

            const std::string catalog = "{\"schema_version\":1,\"version\":\"test-1\",\"entries\":[]}";
            freshWindow();
            check(code(manifest(envelope("catalog", catalog, "test-1", stranger)), Code::Signature), "foreign signature rejected before staging");
            check(!LittleFS.exists("/scanner-update.tmp"), "unauthorized manifest creates no payload file");
            freshWindow();
            check(code(manifest(envelope("catalog", catalog, "test-1", nullptr, oldNonce)), Code::Signature), "old session nonce rejected");
            freshWindow();
            check(code(manifest(envelope("catalog", catalog, "test-1", nullptr, {}, {}, "other-board")), Code::Incompatible), "wrong hardware rejected");
            freshWindow();
            check(code(manifest(envelope("catalog", std::string(256 * 1024 + 1, 'x'), "too-large")), Code::Incompatible), "catalog payload size bound enforced");
            freshWindow();
            check(code(manifest(envelope("registration", std::string(8 * 1024 + 1, 'x'), "too-large")), Code::Incompatible), "registration payload size bound enforced");
            freshWindow();
            check(code(manifest(envelope("filesystem", catalog, "test-1")), Code::Incompatible), "arbitrary filesystem image kind rejected");
            freshWindow();
            check(code(send(Operation::ManifestBegin, session, 2049), Code::Malformed), "manifest bound enforced");
            check(code(send(Operation::ManifestBegin, session, 200, {}, true), Code::Busy), "export blocks new mutating transfer");

            const std::string bundle = start("catalog", catalog, "test-1");
            check(code(send(Operation::Data, session + 1, 0, catalog.substr(0, 10)), Code::Busy), "foreign transfer session rejected");
            check(code(send(Operation::Commit, session, catalog.size()), Code::Sequence), "premature commit rejected");
            send(Operation::Data, session, 0, catalog.substr(0, 10));
            const auto retry = send(Operation::Data, session, 0, catalog.substr(0, 10));
            check(code(retry, Code::Ok) && retry["next_offset"].as<unsigned>() == 10, "lost DATA ACK retry never writes twice");
            check(code(send(Operation::Data, session, 0, std::string(10, 'X')), Code::Sequence), "altered duplicate rejected");
            check(send(Operation::ManifestCommit, session, bundle.size())["next_offset"].as<unsigned>() == 10, "late manifest commit retry preserves payload bytes");
            send(Operation::Data, session, 10, catalog.substr(10));
            const std::string beforeCommitNonce = status()["nonce"].as<std::string>();
            check(phase(send(Operation::Commit, session, catalog.size()), Phase::Complete) && catalogCommits == 1, "verified catalog commits once");
            check(phase(send(Operation::Commit, session, catalog.size()), Phase::Complete) && catalogCommits == 1, "lost final ACK retry is idempotent");
            check(status()["nonce"].as<std::string>() != beforeCommitNonce, "successful mutation consumes nonce");
            manager.closeWindow();
            check(phase(send(Operation::Commit, session, catalog.size()), Phase::Complete) && catalogCommits == 1, "final ACK retry survives physical window close");

            freshWindow();
            check(phase(manifest(envelope("catalog", catalog, "test-1", nullptr, {}, std::string(64, '0'))), Phase::Payload), "signed expected digest accepted");
            chunks(Operation::Data, session, catalog);
            check(code(send(Operation::Commit, session, catalog.size()), Code::Hash) && catalogCommits == 1 &&
                  !LittleFS.exists("/scanner-update.tmp"), "wrong payload hash retains installed catalog");
            start("catalog", catalog, "test-1");
            LittleFS.failNextWrite = true;
            check(code(send(Operation::Data, session, 0, catalog), Code::Storage) && !LittleFS.exists("/scanner-update.tmp"), "short staging write aborts cleanly");
            start("catalog", catalog, "test-1"); chunks(Operation::Data, session, catalog);
            LittleFS.failNextFlush = true;
            check(code(send(Operation::Commit, session, catalog.size()), Code::Storage) && catalogCommits == 1, "failed flush detected by readback");
            start("catalog", catalog, "test-1"); chunks(Operation::Data, session, catalog);
            LittleFS.failNextRead = true;
            check(code(send(Operation::Commit, session, catalog.size()), Code::Storage) && catalogCommits == 1, "readback failure prevents activation");
            start("catalog", catalog, "different-version"); chunks(Operation::Data, session, catalog);
            check(code(send(Operation::Commit, session, catalog.size()), Code::Storage) && catalogCommits == 1, "catalog version bound to manifest");
            start("catalog", catalog, "test-1"); send(Operation::Data, session, 0, catalog.substr(0, 10));
            manager.connectionChanged();
            check(!manager.busy() && !LittleFS.exists("/scanner-update.tmp") && manager.hasOwnerKey(), "disconnect aborts staging and retains ownership");
            start("catalog", catalog, "test-1");
            fakeMillis += 45001; manager.tick();
            check(!manager.busy() && code(status(), Code::Timeout) && !LittleFS.exists("/scanner-update.tmp"), "inactivity timeout removes staging");
            start("catalog", catalog, "test-1");
            send(Operation::Cancel, session, 0);
            check(!manager.busy() && !LittleFS.exists("/scanner-update.tmp"), "explicit cancel removes staging");
            manager.closeWindow();
            std::string windowError;
            check(manager.openWindow(windowError, 30), "short physical update window");
            ++session;
            check(phase(manifest(envelope("catalog", catalog, "test-1")), Phase::Payload), "transfer inside physical window");
            fakeMillis += 30001; manager.tick();
            check(!manager.isWindowOpen() && !manager.busy() && code(status(), Code::Timeout), "physical expiry cancels active transfer");
            const std::string registration = "{\"schema_version\":1,\"tag_uid\":\"01020304050607\",\"brand\":\"Example\"}";
            start("registration", registration, "registration-1"); chunks(Operation::Data, session, registration);
            check(phase(send(Operation::Commit, session, registration.size()), Phase::Complete) && registrationCommits == 1, "signed registration callback");
            rejectRegistration = true;
            start("registration", registration, "registration-2"); chunks(Operation::Data, session, registration);
            check(code(send(Operation::Commit, session, registration.size()), Code::Storage) && registrationCommits == 1, "registration validation failure stays uncommitted");

            const std::string firmware = std::string(1, char(0xE9)) + std::string(700, 'F');
            start("firmware", firmware, "0.3.0"); chunks(Operation::Data, session, firmware);
            fakeOtaEndFailure = true;
            check(code(send(Operation::Commit, session, firmware.size()), Code::Storage) && !fakeOtaSelections, "invalid image never changes boot slot");
            fakeOtaEndFailure = false;
            start("firmware", firmware, "0.3.0"); chunks(Operation::Data, session, firmware);
            fakeFlashReadCorruption = true;
            check(code(send(Operation::Commit, session, firmware.size()), Code::Hash) && !fakeOtaSelections, "flash readback corruption prevents boot selection");
            fakeFlashReadCorruption = false;
            start("firmware", firmware, "0.3.0"); send(Operation::Data, session, 0, firmware.substr(0, 10));
            const unsigned aborts = fakeOtaAborts;
            manager.connectionChanged();
            check(fakeOtaAborts == aborts + 1 && !fakeOtaActive && !fakeOtaSelections, "interrupted OTA aborts inactive slot only");
            start("firmware", firmware, "0.3.0"); chunks(Operation::Data, session, firmware);
            check(!fakeOtaSelections, "active boot slot retained until final commit");
            check(phase(send(Operation::Commit, session, firmware.size()), Phase::Complete) && fakeOtaSelections == 1, "verified image selects inactive slot");
            check(phase(send(Operation::Commit, session, firmware.size()), Phase::Complete) && fakeOtaSelections == 1, "firmware commit retry never selects twice");
            fakeMillis += 1501; manager.tick();
            check(ESP.restarts == 1, "verified firmware schedules restart after ACK interval");
            std::ifstream keep(LittleFS.root / "spools" / "KEEP.json");
            std::string saved((std::istreambuf_iterator<char>(keep)), std::istreambuf_iterator<char>());
            check(saved == "saved inventory", "all update paths preserve saved inventory");
        }
        EC_KEY_free(owner); EC_KEY_free(stranger);
        std::cout << mode << ": " << checks << " update checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "UPDATE TEST FAILED: " << error.what() << '\n';
        return 1;
    }
}

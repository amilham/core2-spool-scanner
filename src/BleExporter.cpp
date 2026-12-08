// SPDX-License-Identifier: GPL-3.0-only
#include "BleExporter.h"
#include "UpdateManager.h"
#include "UpdateProtocol.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <NimBLEDevice.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>

namespace {
// This application has one exporter and one GATT server. All transfer state and
// inventory callbacks belong to tick(); BLE callbacks only copy small events.
constexpr char kDeviceName[] = "Bambu Spool Scanner";
constexpr char kServiceUuid[] = "40e15a10-60a2-4b73-9e10-cd781f3c7ad0";
constexpr char kControlUuid[] = "40e15a11-60a2-4b73-9e10-cd781f3c7ad0";
constexpr char kDataUuid[] = "40e15a12-60a2-4b73-9e10-cd781f3c7ad0";
constexpr char kUpdateUuid[] = "40e15a13-60a2-4b73-9e10-cd781f3c7ad0";
constexpr char kUpdateStatusUuid[] = "40e15a14-60a2-4b73-9e10-cd781f3c7ad0";
constexpr uint8_t kMagic = 0xB1;
constexpr uint8_t kFirst = 0x10;
constexpr uint8_t kLast = 0x20;
constexpr size_t kHeaderSize = 10;
constexpr size_t kMaxPacketSize = 244;  // Preferred ATT MTU 247, minus ATT header.
constexpr size_t kMaxRecords = 1000;
constexpr size_t kMaxRecordBytes = 32768;
constexpr uint32_t kAckTimeoutMs = 1500;
constexpr uint32_t kNotifyRetryMs = 200;
constexpr uint32_t kTransferTimeoutMs = 30UL * 60UL * 1000UL;
constexpr unsigned kMaxAttempts = 6;  // Initial notification plus five retries.
constexpr uint16_t kNoConnection = BLE_HS_CONN_HANDLE_NONE;

enum class CommandType : uint8_t { Export = 1, List = 2, Ack = 3, Cancel = 4, Inspect = 5 };
enum class Kind : uint8_t { Begin = 1, Record = 2, Id = 3, End = 4, Error = 5 };
enum class Stage : uint8_t { Idle, Begin, Record, End, Error };

struct Command {
    uint32_t generation;
    uint16_t connection;
    uint8_t length;
    uint8_t data[10];
};

struct UpdateCommand {
    uint32_t generation;
    uint16_t connection;
    uint16_t length;
    uint8_t data[scanner_update::kPacketBytes];
};

struct State {
    BleExporter::ListIds listIds;
    BleExporter::ReadRecord readRecord;
    BleExporter::InspectCandidate inspect;
    UpdateManager* updates = nullptr;
    NimBLEServer* server = nullptr;
    NimBLECharacteristic* data = nullptr;
    NimBLECharacteristic* updateStatus = nullptr;
    QueueHandle_t commands = nullptr;
    QueueHandle_t updateCommands = nullptr;
    std::atomic<uint16_t> connection{kNoConnection};
    std::atomic<uint16_t> mtu{23};
    std::atomic<uint32_t> generation{0};
    std::atomic<bool> subscribed{false};
    std::atomic<bool> callbackError{false};
    std::atomic<bool> updateSubscribed{false};
    std::atomic<bool> updateCallbackError{false};
    std::atomic<bool> exporting{false};
    std::atomic<bool> sleeping{false};
    bool initialized = false;
    uint32_t seenGeneration = 0;
    uint32_t updateRevision = 0;
    uint32_t session = 0;
    uint32_t finishedSession = 0;
    uint32_t sequence = 0;
    uint32_t startedAt = 0;
    uint32_t sentAt = 0;
    uint32_t retryAfter = kAckTimeoutMs;
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t totalBytes = 0;
    unsigned attempts = 0;
    CommandType mode = CommandType::Export;
    Stage stage = Stage::Idle;
    Kind kind = Kind::Begin;
    std::vector<std::string> ids;
    size_t recordIndex = 0;
    std::string message;
    std::string inspectedRecord;
    size_t offset = 0;
    size_t nextOffset = 0;
    uint8_t packet[kMaxPacketSize]{};
    size_t packetLength = 0;
    bool sendNow = false;
    std::string error;
    std::string status = "Bluetooth starting";
} state;

uint32_t get32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void put32(uint8_t* p, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
}

void crcUpdate(const uint8_t* data, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        state.crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            state.crc = (state.crc >> 1) ^ (0xEDB88320U & (0U - (state.crc & 1U)));
        }
    }
}

std::string quoted(const std::string& text) {
    std::string result = "\"";
    for (unsigned char ch : text) {
        if (ch == '"' || ch == '\\') {
            result += '\\';
            result += static_cast<char>(ch);
        } else if (ch < 0x20) {
            char escaped[7];
            snprintf(escaped, sizeof(escaped), "\\u%04x", ch);
            result += escaped;
        } else {
            result += static_cast<char>(ch);
        }
    }
    return result + '"';
}

void clearTransfer(const std::string& status) {
    state.exporting.store(false);
    state.stage = Stage::Idle;
    state.packetLength = 0;
    state.sendNow = false;
    state.message.clear();
    state.inspectedRecord.clear();
    state.ids.clear();
    state.offset = state.nextOffset = 0;
    state.status = status;
}

void fail(const std::string& error) {
    state.error = error.substr(0, 160);
    state.stage = Stage::Error;
    state.message.clear();
    state.offset = 0;
    state.packetLength = 0;
    state.status = "Export error: " + state.error;
}

void disconnectAfterFailure(const std::string& message) {
    clearTransfer(message);
    const uint16_t handle = state.connection.load();
    if (handle != kNoConnection) state.server->disconnect(handle);
}

void startTransfer(uint32_t session, CommandType mode) {
    if (!session || !state.subscribed.load()) return;
    if (state.stage != Stage::Idle) {
        // A retried start is idempotent; it never takes another inventory snapshot.
        if (session == state.session && mode == state.mode && state.packetLength) {
            state.sendNow = true;
        }
        return;
    }
    if (session == state.finishedSession) return;
    state.exporting.store(true);  // Pause main's scans before touching storage.
    state.session = session;
    state.mode = mode;
    state.sequence = 0;
    state.recordIndex = 0;
    state.totalBytes = 0;
    state.crc = 0xFFFFFFFFU;
    state.startedAt = millis();
    state.message.clear();
    state.packetLength = 0;
    state.offset = 0;
    state.error.clear();
    state.stage = Stage::Begin;
    state.status = "Preparing spool export";
    state.ids.clear();
    std::string error;
    if (state.updates && state.updates->busy()) {
        fail("Finish or cancel the scanner update before exporting");
        return;
    }
    if (mode == CommandType::Inspect) {
        if (!state.inspect || !state.inspect(state.inspectedRecord, error)) {
            fail(error.empty() ? "Scan a tag to inspect first" : error);
            return;
        }
        JsonDocument candidate;
        if (deserializeJson(candidate, state.inspectedRecord) || !candidate.is<JsonObject>()) {
            fail("Captured tag metadata is invalid");
            return;
        }
        if (!candidate["spool_id"].is<const char*>() ||
            std::strlen(candidate["spool_id"].as<const char*>()) == 0) {
            const char* uid = candidate["tag_uid"] | "";
            if (!*uid) { fail("Captured tag needs a tag UID"); return; }
            candidate["spool_id"] = std::string("UID_") + uid;
        }
        state.inspectedRecord.clear(); serializeJson(candidate, state.inspectedRecord);
        state.ids.push_back(candidate["spool_id"].as<std::string>());
        return;
    }
    if (!state.listIds(state.ids, error)) {
        fail(error.empty() ? "Unable to enumerate inventory" : error);
        return;
    }
    if (state.ids.size() > kMaxRecords) fail("Inventory exceeds 1000 records");
}

void acknowledge(uint32_t session, uint32_t sequence) {
    if (state.stage == Stage::Idle || session != state.session ||
        !state.packetLength || sequence != state.sequence) return;
    state.offset = state.nextOffset;
    state.packetLength = 0;
    ++state.sequence;
    if (state.offset < state.message.size()) return;
    state.message.clear();
    state.offset = 0;
    switch (state.stage) {
        case Stage::Begin:
            state.stage = state.ids.empty() ? Stage::End : Stage::Record;
            break;
        case Stage::Record:
            ++state.recordIndex;
            state.stage = state.recordIndex == state.ids.size() ? Stage::End : Stage::Record;
            break;
        case Stage::End: {
            state.finishedSession = state.session;
            const std::string result = state.mode == CommandType::Inspect ? "Tag inspection complete" :
                "Exported " + std::to_string(state.ids.size()) + " spools";
            clearTransfer(result);
            break;
        }
        case Stage::Error:
            state.finishedSession = state.session;
            clearTransfer("Export error: " + state.error);
            break;
        case Stage::Idle:
            break;
    }
}

void prepareMessage() {
    if (!state.message.empty()) return;
    switch (state.stage) {
        case Stage::Begin:
            state.kind = Kind::Begin;
            state.message = "{\"protocol\":1,\"mode\":\"";
            state.message += state.mode == CommandType::Export ? "export" :
                             state.mode == CommandType::Inspect ? "inspect" : "list";
            state.message += "\",\"count\":" + std::to_string(state.ids.size()) +
                             ",\"max_record_bytes\":32768}";
            break;
        case Stage::Record: {
            state.status = "Exporting " + std::to_string(state.recordIndex + 1) + "/" +
                           std::to_string(state.ids.size());
            if (state.mode == CommandType::List) {
                state.kind = Kind::Id;
                state.message = "{\"spool_id\":" + quoted(state.ids[state.recordIndex]) + "}";
            } else if (state.mode == CommandType::Inspect) {
                state.kind = Kind::Record;
                state.message = state.inspectedRecord;
            } else {
                state.kind = Kind::Record;
                std::string error;
                if (!state.readRecord(state.ids[state.recordIndex], state.message, error)) {
                    fail(error.empty() ? "Unable to read inventory record" : error);
                    break;
                }
            }
            if (state.message.empty() || state.message.size() > kMaxRecordBytes) {
                fail("Inventory record size is invalid");
                break;
            }
            uint8_t length[4];
            put32(length, static_cast<uint32_t>(state.message.size()));
            crcUpdate(length, sizeof(length));
            crcUpdate(reinterpret_cast<const uint8_t*>(state.message.data()), state.message.size());
            state.totalBytes += state.message.size();
            break;
        }
        case Stage::End: {
            state.kind = Kind::End;
            char crc[9];
            snprintf(crc, sizeof(crc), "%08lx", static_cast<unsigned long>(state.crc ^ 0xFFFFFFFFU));
            state.message = "{\"count\":" + std::to_string(state.ids.size()) +
                            ",\"bytes\":" + std::to_string(state.totalBytes) +
                            ",\"crc32\":\"" + crc + "\"}";
            break;
        }
        case Stage::Error:
            break;
        case Stage::Idle:
            return;
    }
    if (state.stage == Stage::Error) {
        state.kind = Kind::Error;
        state.message = "{\"error\":" + quoted(state.error) + "}";
    }
}

void preparePacket() {
    prepareMessage();
    if (state.message.empty()) return;
    const size_t maxValue = std::min<size_t>(kMaxPacketSize, std::max<uint16_t>(23, state.mtu.load()) - 3);
    const size_t chunk = std::min(maxValue - kHeaderSize, state.message.size() - state.offset);
    state.nextOffset = state.offset + chunk;
    state.packet[0] = kMagic;
    state.packet[1] = static_cast<uint8_t>(state.kind) |
                      (state.offset == 0 ? kFirst : 0) |
                      (state.nextOffset == state.message.size() ? kLast : 0);
    put32(state.packet + 2, state.session);
    put32(state.packet + 6, state.sequence);
    std::copy_n(reinterpret_cast<const uint8_t*>(state.message.data()) + state.offset,
                chunk, state.packet + kHeaderSize);
    state.packetLength = kHeaderSize + chunk;
    state.attempts = 0;
    state.sendNow = true;
}

class ServerCallbacks final : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* server, NimBLEConnInfo& connection) override {
        if (state.sleeping.load()) {
            server->disconnect(connection.getConnHandle());
            return;
        }
        uint16_t expected = kNoConnection;
        if (!state.connection.compare_exchange_strong(expected, connection.getConnHandle())) {
            server->disconnect(connection.getConnHandle());
            return;
        }
        state.mtu.store(connection.getMTU());
        state.subscribed.store(false);
        state.callbackError.store(false);
        state.updateSubscribed.store(false);
        state.updateCallbackError.store(false);
        state.generation.fetch_add(1);
        server->updateConnParams(connection.getConnHandle(), 12, 24, 0, 600);
    }

    void onDisconnect(NimBLEServer*, NimBLEConnInfo& connection, int) override {
        if (state.connection.load() != connection.getConnHandle()) return;
        state.subscribed.store(false);
        state.updateSubscribed.store(false);
        state.exporting.store(false);
        state.connection.store(kNoConnection);
        state.generation.fetch_add(1);
        // Advertising restarts in tick(), so callbacks never own application state.
    }

    void onMTUChange(uint16_t mtu, NimBLEConnInfo& connection) override {
        if (state.connection.load() == connection.getConnHandle()) state.mtu.store(mtu);
    }
} serverCallbacks;

class ControlCallbacks final : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* characteristic, NimBLEConnInfo& connection) override {
        if (state.sleeping.load()) return;
        if (state.connection.load() != connection.getConnHandle()) return;
        const auto value = characteristic->getValue();
        if (value.size() != 6 && value.size() != 10) {
            state.callbackError.store(true);
            return;
        }
        Command command{};
        command.generation = state.generation.load();
        command.connection = connection.getConnHandle();
        command.length = value.size();
        std::copy_n(value.data(), command.length, command.data);
        if (xQueueSend(state.commands, &command, 0) != pdTRUE) state.callbackError.store(true);
    }
} controlCallbacks;

class DataCallbacks final : public NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo& connection, uint16_t subscription) override {
        if (state.connection.load() == connection.getConnHandle()) {
            state.subscribed.store((subscription & 1U) != 0);
        }
    }
} dataCallbacks;

class UpdateCallbacks final : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* characteristic, NimBLEConnInfo& connection) override {
        if (state.sleeping.load()) return;
        if (state.connection.load() != connection.getConnHandle()) return;
        const auto value = characteristic->getValue();
        if (value.size() < scanner_update::kHeaderBytes || value.size() > scanner_update::kPacketBytes) {
            state.updateCallbackError.store(true);
            return;
        }
        UpdateCommand command{};
        command.generation = state.generation.load();
        command.connection = connection.getConnHandle();
        command.length = value.size();
        std::copy_n(value.data(), command.length, command.data);
        if (xQueueSend(state.updateCommands, &command, 0) != pdTRUE) state.updateCallbackError.store(true);
    }
} updateCallbacks;

class UpdateStatusCallbacks final : public NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo& connection, uint16_t subscription) override {
        if (state.connection.load() == connection.getConnHandle())
            state.updateSubscribed.store((subscription & 1U) != 0);
    }
} updateStatusCallbacks;

void publishUpdateStatus() {
    if (!state.updates || !state.updateStatus) return;
    const uint32_t revision = state.updates->statusRevision();
    if (revision == state.updateRevision) return;
    state.updateRevision = revision;
    const std::string json = state.updates->statusJson();
    state.updateStatus->setValue(reinterpret_cast<const uint8_t*>(json.data()), json.size());
    if (state.updateSubscribed.load() && state.connection.load() != kNoConnection &&
        state.seenGeneration == state.generation.load()) {
        uint8_t packet[scanner_update::kStatusBytes];
        state.updates->statusPacket(packet);
        // Reads retain the JSON snapshot; only the notification is binary.
        state.updateStatus->notify(packet, sizeof(packet), state.connection.load());
    }
}
}  // namespace

void BleExporter::begin(ListIds listIds, ReadRecord readRecord, UpdateManager* updates,
                        InspectCandidate inspect) {
    if (state.initialized) return;
    state.listIds = std::move(listIds);
    state.readRecord = std::move(readRecord);
    state.inspect = std::move(inspect);
    state.updates = updates;
    state.commands = xQueueCreate(32, sizeof(Command));
    if (state.updates) state.updateCommands = xQueueCreate(8, sizeof(UpdateCommand));
    if (!state.commands || !state.listIds || !state.readRecord || (state.updates && !state.updateCommands)) {
        state.status = "Bluetooth initialization failed";
        return;
    }
    if (!NimBLEDevice::init(kDeviceName)) {
        state.status = "Bluetooth initialization failed";
        return;
    }
    NimBLEDevice::setMTU(247);
    state.server = NimBLEDevice::createServer();
    if (!state.server) {
        state.status = "Bluetooth server unavailable";
        return;
    }
    state.server->setCallbacks(&serverCallbacks, false);
    state.server->advertiseOnDisconnect(false);
    auto* service = state.server->createService(kServiceUuid);
    if (!service) {
        state.status = "Bluetooth service unavailable";
        return;
    }
    auto* control = service->createCharacteristic(kControlUuid, NIMBLE_PROPERTY::WRITE, 10);
    state.data = service->createCharacteristic(kDataUuid, NIMBLE_PROPERTY::NOTIFY, kMaxPacketSize);
    if (!control || !state.data) {
        state.status = "Bluetooth characteristics unavailable";
        return;
    }
    control->setCallbacks(&controlCallbacks);
    state.data->setCallbacks(&dataCallbacks);
    if (state.updates) {
        auto* update = service->createCharacteristic(kUpdateUuid, NIMBLE_PROPERTY::WRITE,
                                                      scanner_update::kPacketBytes);
        state.updateStatus = service->createCharacteristic(kUpdateStatusUuid,
            NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY, 512);
        if (!update || !state.updateStatus) { state.status = "Bluetooth update service unavailable"; return; }
        update->setCallbacks(&updateCallbacks);
        state.updateStatus->setCallbacks(&updateStatusCallbacks);
        publishUpdateStatus();
    }
    if (!state.server->start()) {
        state.status = "Bluetooth service failed";
        return;
    }
    NimBLEAdvertisementData advertisement;
    advertisement.setFlags(0x06);
    advertisement.addServiceUUID(kServiceUuid);
    NimBLEAdvertisementData scanResponse;
    scanResponse.setName(kDeviceName);
    auto* advertising = NimBLEDevice::getAdvertising();
    advertising->setAdvertisementData(advertisement);
    advertising->setScanResponseData(scanResponse);
    advertising->enableScanResponse(true);
    state.initialized = true;
    state.status = advertising->start() ? "Bluetooth ready" : "Bluetooth advertising failed";
}

void BleExporter::tick() {
    if (!state.initialized) return;
    const uint32_t generation = state.generation.load();
    if (generation != state.seenGeneration) {
        state.seenGeneration = generation;
        state.finishedSession = 0;
        clearTransfer(isConnected() ? "Bluetooth connected" : "Bluetooth ready");
        if (state.updates) state.updates->connectionChanged();
        if (!isConnected()) NimBLEDevice::getAdvertising()->start();
    }
    if (state.callbackError.exchange(false)) {
        disconnectAfterFailure("Bluetooth command error; reconnect");
        return;
    }
    if (state.updateCallbackError.exchange(false)) {
        if (state.updates) state.updates->connectionChanged();
        disconnectAfterFailure("Bluetooth update queue error; reconnect");
        return;
    }
    Command command{};
    for (unsigned i = 0; i < 32 && xQueueReceive(state.commands, &command, 0) == pdTRUE; ++i) {
        if (command.generation != state.seenGeneration ||
            command.generation != state.generation.load() ||
            command.connection != state.connection.load()) continue;
        const auto type = static_cast<CommandType>(command.data[1]);
        const bool validLength = type == CommandType::Ack ? command.length == 10 : command.length == 6;
        if (command.data[0] != kMagic || !validLength ||
            type < CommandType::Export || type > CommandType::Inspect) {
            disconnectAfterFailure("Unsupported Bluetooth command");
            return;
        }
        const uint32_t session = get32(command.data + 2);
        if (type == CommandType::Export || type == CommandType::List || type == CommandType::Inspect) {
            startTransfer(session, type);
        } else if (type == CommandType::Ack) {
            acknowledge(session, get32(command.data + 6));
        } else if (session == state.session && state.stage != Stage::Idle) {
            clearTransfer("Export cancelled");
        }
    }
    if (state.updates) {
        UpdateCommand update{};
        for (unsigned i = 0; i < 8 && xQueueReceive(state.updateCommands, &update, 0) == pdTRUE; ++i) {
            if (update.generation != state.seenGeneration || update.generation != state.generation.load() ||
                update.connection != state.connection.load()) continue;
            state.updates->receive(update.data, update.length, state.exporting.load());
            publishUpdateStatus();
        }
        publishUpdateStatus();
    }
    if (state.stage == Stage::Idle || !isConnected() || state.seenGeneration != state.generation.load()) return;
    if (!state.subscribed.load()) {
        clearTransfer("Export stopped: notifications disabled");
        return;
    }
    if (static_cast<uint32_t>(millis() - state.startedAt) >= kTransferTimeoutMs) {
        disconnectAfterFailure("Export timed out; reconnect");
        return;
    }
    if (!state.packetLength) preparePacket();
    if (!state.packetLength || state.seenGeneration != state.generation.load()) return;
    const uint32_t now = millis();
    if (state.sendNow || static_cast<uint32_t>(now - state.sentAt) >= state.retryAfter) {
        if (state.attempts >= kMaxAttempts) {
            disconnectAfterFailure("Export ACK timed out; reconnect");
            return;
        }
        ++state.attempts;
        state.sentAt = now;
        state.sendNow = false;
        const uint16_t handle = state.connection.load();
        if (handle == kNoConnection || state.seenGeneration != state.generation.load()) return;
        const bool sent = state.data->notify(state.packet, state.packetLength, handle);
        state.retryAfter = sent ? kAckTimeoutMs : kNotifyRetryMs;
    }
}

bool BleExporter::ready() const {
    return state.initialized && (isConnected() || NimBLEDevice::getAdvertising()->isAdvertising());
}
bool BleExporter::isConnected() const { return state.connection.load() != kNoConnection; }
bool BleExporter::isExporting() const { return state.exporting.load(); }
std::string BleExporter::status() const { return state.status; }

bool BleExporter::stopForSleep(std::string& error, bool& restartRequired) {
    error.clear();
    restartRequired = false;
    const auto workPending = []() {
        return state.connection.load() != kNoConnection || state.exporting.load() ||
            (state.commands && uxQueueMessagesWaiting(state.commands)) ||
            (state.updateCommands && uxQueueMessagesWaiting(state.updateCommands)) ||
            (state.updates && (state.updates->busy() || state.updates->hasPendingKey() ||
                               state.updates->isTrialBoot()));
    };
    if (workPending()) {
        error = "Finish the Mac connection before sleeping.";
        return false;
    }
    // Close advertising before checking again. New connection callbacks are
    // rejected at this boundary, before an application operation can begin.
    state.sleeping.store(true);
    if (NimBLEDevice::isInitialized()) {
        if (!NimBLEDevice::stopAdvertising()) {
            state.sleeping.store(false);
            error = "Bluetooth needs another moment before sleep.";
            return false;
        }
        if (workPending() || (state.server && state.server->getConnectedCount())) {
            state.sleeping.store(false);
            if (!isConnected() && !NimBLEDevice::startAdvertising()) restartRequired = true;
            error = "A Mac connected. Finish that connection before sleeping.";
            return false;
        }
        // Retain objects until reset. Clearing objects after a partial host-stop
        // failure could invalidate a callback still running in the BLE task.
        restartRequired = true;
        if (!NimBLEDevice::deinit(false)) {
            error = "Bluetooth shutdown needs a restart.";
            return false;
        }
    }
    state.initialized = false;
    clearTransfer("Sleeping");
    return true;
}

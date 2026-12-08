// SPDX-License-Identifier: GPL-3.0-only
#include "TagReader.h"

#include <Arduino.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace {
constexpr uint32_t kPollIntervalMs = 120;
constexpr uint32_t kRemovalDebounceMs = 450;
constexpr uint32_t kReadBudgetMs = 4000;
constexpr uint64_t kDataBlocks = UINT64_C(0x7777777777777777);

class CardCleanup {
public:
    explicit CardCleanup(MFRC522_I2C& reader) : reader_(reader) {}
    ~CardCleanup() { finish(); }
    void finish() {
        if (finished_) return;
        // Halt while the selected card still shares the active Crypto1 session.
        reader_.PICC_HaltA();
        reader_.PCD_StopCrypto1();
        finished_ = true;
    }
private:
    MFRC522_I2C& reader_;
    bool finished_ = false;
};
}  // namespace

bool TagReader::responds() {
    Wire.beginTransmission(0x28);
    return Wire.endTransmission() == 0;
}

bool TagReader::begin(std::string& error) {
    ready_ = false;
    error.clear();
    if (!wire_started_) {
        // Core2: Wire/controller 0 is external Port A. M5Unified owns controller 1
        // for the separate internal touch/RTC/power bus on GPIO21/GPIO22.
        wire_started_ = Wire.begin(32, 33, 400000);
        Wire.setTimeOut(20);
    }
    if (!wire_started_ || !responds()) {
        error = "Connect RFID2 to Port A (I2C 0x28).";
        return false;
    }

    // The pinned library's PCD_Reset() contains an unbounded polling loop.
    // Reproduce its PCD_Init register setup with a bounded software reset here.
    reader_.PCD_WriteRegister(MFRC522_I2C::CommandReg, MFRC522_I2C::PCD_SoftReset);
    delay(50);
    const uint32_t reset_start = millis();
    while (reader_.PCD_ReadRegister(MFRC522_I2C::CommandReg) & 0x10) {
        if (millis() - reset_start > 150 || !responds()) {
            error = "RFID2 reset timed out. Reconnect the reader.";
            return false;
        }
        delay(1);
    }
    version_ = reader_.PCD_ReadRegister(MFRC522_I2C::VersionReg);
    if (version_ == 0x00 || version_ == 0xFF || !responds()) {
        error = "RFID2 register check failed. Check the Grove cable.";
        return false;
    }

    reader_.PCD_WriteRegister(MFRC522_I2C::TModeReg, 0x80);
    reader_.PCD_WriteRegister(MFRC522_I2C::TPrescalerReg, 0xA9);
    reader_.PCD_WriteRegister(MFRC522_I2C::TReloadRegH, 0x03);
    reader_.PCD_WriteRegister(MFRC522_I2C::TReloadRegL, 0xE8);  // 25 ms RF timer
    reader_.PCD_WriteRegister(MFRC522_I2C::TxASKReg, 0x40);
    reader_.PCD_WriteRegister(MFRC522_I2C::ModeReg, 0x3D);
    reader_.PCD_AntennaOn();
    reader_.PCD_StopCrypto1();
    allowRescan();
    ready_ = true;
    return true;
}

void TagReader::allowRescan() {
    last_uid_length_ = 0;
    next_poll_ms_ = millis();
    last_presence_ms_ = millis();
}

bool TagReader::suspend(std::string& error) {
    error.clear();
    const bool wasReady = ready_;
    ready_ = false;
    if (wire_started_ && responds()) {
        // No HALT/transceive polling here: the scan's CardCleanup has already
        // ended its transaction. These bounded register operations also stop
        // RF when USB continues to supply Grove power after boost shutdown.
        reader_.PCD_StopCrypto1();
        reader_.PCD_AntennaOff();
        reader_.PCD_WriteRegister(MFRC522_I2C::CommandReg, 0x10);
        delay(2);
        const uint8_t tx = reader_.PCD_ReadRegister(MFRC522_I2C::TxControlReg);
        const uint8_t command = reader_.PCD_ReadRegister(MFRC522_I2C::CommandReg);
        if (!responds() || (tx & 0x03) != 0 || (command & 0x10) == 0) {
            error = "RFID2 power-down check failed. Restart the scanner.";
            return false;
        }
    } else if (wasReady) {
        error = "RFID2 disconnected before sleep. Restart the scanner.";
        return false;
    }
    if (wire_started_) Wire.end();
    wire_started_ = false;
    // Avoid back-powering a reader whose external supply is about to fall.
    pinMode(32, INPUT);
    pinMode(33, INPUT);
    return true;
}

bool TagReader::selectCard() {
    reader_.PCD_StopCrypto1();
    byte atqa[2];
    byte size = sizeof(atqa);
    const byte status = reader_.PICC_WakeupA(atqa, &size);
    if (status != MFRC522_I2C::STATUS_OK && status != MFRC522_I2C::STATUS_COLLISION)
        return false;
    if (reader_.PICC_ReadCardSerial()) return true;
    reader_.PICC_HaltA();
    reader_.PCD_StopCrypto1();
    return false;
}

bool TagReader::reselect(const bambu::TagDump& dump) {
    reader_.PICC_HaltA();
    reader_.PCD_StopCrypto1();
    // A failed Classic authentication can leave a card in HALT. A short RF reset
    // also recovers cards that did not finish that transition cleanly.
    reader_.PCD_AntennaOff();
    delay(3);
    reader_.PCD_AntennaOn();
    delay(5);
    return selectCard() && reader_.uid.size == dump.uid_length &&
           std::memcmp(reader_.uid.uidByte, dump.uid, dump.uid_length) == 0;
}

bool TagReader::readType2(type2::Dump& dump, uint32_t started,
                         std::string& warning, std::string& error) {
    // The selected UID has already been checked by poll()/writeBlankOpenSpool().
    dump.uid_length = reader_.uid.size;
    std::memcpy(dump.uid, reader_.uid.uidByte, dump.uid_length);
    byte data[18]{};
    byte size = sizeof(data);
    if (reader_.MIFARE_Read(0, data, &size) != MFRC522_I2C::STATUS_OK || size != 18) {
        warning = "Type 2 system pages could not be read; UID captured.";
        return true;
    }
    for (unsigned page = 0; page < 4; ++page) {
        std::memcpy(dump.pages[page], data + page * 4, 4);
        dump.page_read[page] = true;
    }

    // GET_VERSION is a read-only NTAG command. Older Ultralights can NAK it;
    // recover selection, then use only their CC-advertised memory bound.
    byte command[3] = {0x60, 0, 0};
    byte version[10]{};
    byte version_size = sizeof(version);
    byte status = reader_.PCD_CalculateCRC(command, 1, command + 1);
    if (status == MFRC522_I2C::STATUS_OK)
        status = reader_.PCD_TransceiveData(command, sizeof(command), version,
            &version_size, nullptr, 0, true);
    if (status == MFRC522_I2C::STATUS_OK && version_size == 10) {
        std::memcpy(dump.version, version, 8);
        dump.version_read = true;
    } else {
        bambu::TagDump identity;
        identity.uid_length = dump.uid_length;
        std::memcpy(identity.uid, dump.uid, dump.uid_length);
        if (!reselect(identity)) {
            warning = "Tag moved after identification; capture is partial.";
            return true;
        }
    }
    const type2::MemoryLayout memory = type2::memoryLayout(dump);
    dump.user_pages = memory.user_pages;
    dump.capacity_capped = memory.capacity_capped;
    if (memory.capacity_capped) warning = "Type 2 memory exceeds the supported capture bound.";
    for (const uint8_t first_page : type2::readPlan(dump.user_pages)) {
        if (millis() - started >= kReadBudgetMs) {
            warning = "Read time limit reached; capture is partial.";
            break;
        }
        if (!responds()) {
            ready_ = false;
            error = "RFID2 disconnected during read. Reconnect the cable.";
            return false;
        }
        byte buffer[18]{};
        byte buffer_size = sizeof(buffer);
        if (reader_.MIFARE_Read(first_page, buffer, &buffer_size) != MFRC522_I2C::STATUS_OK ||
            buffer_size != 18) {
            warning = "A Type 2 page read failed; capture is partial.";
            break;
        }
        for (unsigned offset = 0; offset < 4; ++offset) {
            const unsigned page = first_page + offset;
            if (page >= type2::kMaxPages || page >= 4u + dump.user_pages) break;
            std::memcpy(dump.pages[page], buffer + offset * 4, 4);
            dump.page_read[page] = true;
        }
        yield();
    }
    return true;
}

bool TagReader::writeBlankOpenSpool(const std::string& expected_uid,
                                   const std::string& ndef_json, std::string& error) {
    error.clear();
    if (!ready_ || !responds()) { error = "Connect RFID2 before writing a label."; return false; }
    if (expected_uid.empty() || expected_uid != type2::hex(last_uid_, last_uid_length_)) {
        error = "Scan the intended blank tag immediately before registration.";
        return false;
    }
    if (!selectCard()) { error = "Hold the registered blank tag on the reader."; return false; }
    CardCleanup cleanup(reader_);
    if (reader_.uid.size > sizeof(last_uid_) ||
        type2::hex(reader_.uid.uidByte, reader_.uid.size) != expected_uid ||
        reader_.PICC_GetType(reader_.uid.sak) != MFRC522_I2C::PICC_TYPE_MIFARE_UL) {
        error = "The selected tag differs from the registered Type 2 UID.";
        return false;
    }
    type2::Dump before;
    std::string warning;
    if (!readType2(before, millis(), warning, error)) return false;
    if (!type2::writableBlank(before)) {
        error = "Writing requires a fully read, writable blank NTAG215 or NTAG216.";
        return false;
    }
    const type2::MemoryLayout memory = type2::memoryLayout(before);
    std::vector<uint8_t> bytes;
    if (!type2::encodeOpenSpool(ndef_json, memory.ndef_bytes, bytes, error)) return false;

    // Clear the NDEF length before changing the body. A removed tag/power loss
    // leaves an empty record until every body page has passed readback. Only
    // user pages are written; CC, locks, authentication and config are untouched.
    uint8_t empty[4] = {0x03, 0x00, 0xFE, 0x00};
    auto write = [&](uint8_t page, uint8_t* value) {
        if (!responds()) { ready_ = false; error = "RFID2 disconnected during label write."; return false; }
        if (reader_.MIFARE_Ultralight_Write(page, value, 4) != MFRC522_I2C::STATUS_OK) {
            error = "Tag write failed. Keep the tag in place and inspect it before retrying.";
            return false;
        }
        return true;
    };
    if (!write(4, empty)) return false;
    for (size_t pos = 4; pos < bytes.size(); pos += 4) {
        if (!write(static_cast<uint8_t>(4 + pos / 4), bytes.data() + pos)) return false;
        yield();
    }
    // Verify the staged body while its NDEF length remains zero.
    for (const uint8_t page : type2::readPlan(static_cast<uint16_t>(bytes.size() / 4))) {
        byte check[18]{};
        byte n = sizeof(check);
        if (reader_.MIFARE_Read(page, check, &n) != MFRC522_I2C::STATUS_OK || n != 18) {
            error = "Staged label readback failed; NDEF remains empty."; return false;
        }
        for (size_t i = 0; i < 16; ++i) {
            const size_t absolute = size_t(page) * 4 + i;
            if (absolute < 20) continue;
            const size_t offset = absolute - 16;
            if (offset < bytes.size() && check[i] != bytes[offset]) {
                error = "Staged label readback differs; NDEF remains empty."; return false;
            }
        }
    }
    if (!write(4, bytes.data())) return false; // publish the complete NDEF length
    byte verify[18]{};
    byte verify_size = sizeof(verify);
    if (reader_.MIFARE_Read(4, verify, &verify_size) != MFRC522_I2C::STATUS_OK ||
        verify_size != 18 || std::memcmp(verify, bytes.data(), std::min<size_t>(16, bytes.size())) != 0) {
        error = "Label was written; final readback needs a fresh scan.";
        return false;
    }
    allowRescan();
    return true;
}

bool TagReader::poll(ScanResult& result,
                     const std::function<void()>& on_read_started) {
    if (!ready_ || static_cast<int32_t>(millis() - next_poll_ms_) < 0) return false;
    next_poll_ms_ = millis() + kPollIntervalMs;
    result = ScanResult{};
    if (!responds()) {
        ready_ = false;
        result.error = "RFID2 disconnected. Check the Grove cable.";
        return true;
    }
    if (!selectCard()) {
        if (millis() - last_presence_ms_ >= kRemovalDebounceMs) last_uid_length_ = 0;
        return false;
    }

    CardCleanup cleanup(reader_);
    last_presence_ms_ = millis();
    if (reader_.uid.size == last_uid_length_ &&
        std::memcmp(reader_.uid.uidByte, last_uid_, last_uid_length_) == 0) {
        return false;  // A held tag stays quiet until it is removed or Scan is tapped.
    }
    const uint32_t started = millis();
    auto finish = [&]() {
        cleanup.finish();
        result.elapsed_ms = millis() - started;
        next_poll_ms_ = millis() + kPollIntervalMs;
        return true;
    };
    if (reader_.uid.size == 0 || reader_.uid.size > sizeof(result.dump.uid)) {
        result.error = "Unsupported NFC UID length.";
        return finish();
    }
    result.dump.uid_length = reader_.uid.size;
    std::memcpy(result.dump.uid, reader_.uid.uidByte, reader_.uid.size);
    result.tag_uid = type2::hex(result.dump.uid, result.dump.uid_length);
    last_uid_length_ = reader_.uid.size;
    std::memcpy(last_uid_, reader_.uid.uidByte, last_uid_length_);
    if (on_read_started) on_read_started();

    const auto card_type = reader_.PICC_GetType(reader_.uid.sak);
    if (card_type == MFRC522_I2C::PICC_TYPE_MIFARE_UL) {
        type2::Dump dump;
        if (!readType2(dump, started, result.warning, result.error)) return finish();
        type2::Decoded decoded;
        if (!type2::decode(dump, decoded)) {
            result.error = decoded.error;
            return finish();
        }
        result.json = std::move(decoded.json);
        result.format = std::move(decoded.format);
        result.needs_registration = decoded.needs_registration;
        if (!decoded.warning.empty()) {
            if (!result.warning.empty()) result.warning += " ";
            result.warning += decoded.warning;
        }
        for (size_t page = 4; page < 4 + size_t(dump.user_pages); ++page)
            if (dump.page_read[page]) ++result.pages_read;
        return finish();
    }
    if (card_type != MFRC522_I2C::PICC_TYPE_MIFARE_1K) {
        result.error = "Present a Bambu MIFARE Classic 1K tag.";
        return finish();
    }
    result.format = "bambu";
    uint8_t keys[16][6]{};
    if (!bambu::deriveKeys(result.dump.uid, result.dump.uid_length, keys)) {
        result.error = "Key derivation failed for this UID.";
        return finish();
    }

    bool selected = true;
    for (uint8_t sector = 0; sector < 16; ++sector) {
        if (millis() - started >= kReadBudgetMs) {
            result.warning = "Read time limit reached; capture is partial.";
            break;
        }
        if (!responds()) {
            ready_ = false;
            result.error = "RFID2 disconnected during read. Reconnect the cable.";
            break;
        }
        if (!selected && !reselect(result.dump)) {
            if (!responds()) {
                ready_ = false;
                result.error = "RFID2 disconnected during read. Reconnect the cable.";
            } else {
                result.warning = "Tag moved during read; capture is partial.";
            }
            break;
        }
        MFRC522_I2C::MIFARE_Key key;
        std::memcpy(key.keyByte, keys[sector], sizeof(key.keyByte));
        const uint8_t first_block = sector * 4;
        const byte auth = reader_.PCD_Authenticate(
            MFRC522_I2C::PICC_CMD_MF_AUTH_KEY_A, first_block + 3,
            &key, &reader_.uid);
        if (auth != MFRC522_I2C::STATUS_OK) {
            selected = false;
            continue;
        }
        selected = true;
        // Each sector has three data blocks. Sector trailers/keys/access bits
        // are deliberately excluded. This firmware never sends a tag write.
        for (uint8_t offset = 0; offset < 3; ++offset) {
            if (millis() - started >= kReadBudgetMs) break;
            if (!responds()) {
                ready_ = false;
                result.error = "RFID2 disconnected during read. Reconnect the cable.";
                break;
            }
            const uint8_t block = first_block + offset;
            byte data[18]{};
            byte size = sizeof(data);
            const byte status = reader_.MIFARE_Read(block, data, &size);
            if (status == MFRC522_I2C::STATUS_OK && size >= 16) {
                std::memcpy(result.dump.blocks[block], data, 16);
                result.dump.read_mask |= UINT64_C(1) << block;
                ++result.blocks_read;
            } else {
                selected = false;
                break;
            }
        }
        if (!result.error.empty()) break;
        yield();
    }
    std::memset(keys, 0, sizeof(keys));
    if (result.error.empty() && result.dump.read_mask == 0) {
        result.error = "Tag authentication/read failed. Lift and try again.";
    } else if (result.dump.read_mask != kDataBlocks && result.warning.empty()) {
        result.warning = "Some blocks could not be read; capture is partial.";
    }
    return finish();
}

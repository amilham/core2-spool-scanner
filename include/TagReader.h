// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <BambuCore.h>
#include <Type2Tags.h>
#include <Wire.h>
#include <MFRC522_I2C.h>
#include <functional>
#include <string>

struct ScanResult {
    bambu::TagDump dump;
    uint32_t elapsed_ms = 0;
    unsigned blocks_read = 0;
    unsigned pages_read = 0;
    // Bambu leaves json empty for the existing BambuCore decoder. Type 2 tags
    // return normalized schema-2 JSON, including unknown/blank-tag diagnostics.
    std::string json;
    bool needs_registration = false;
    std::string tag_uid;
    std::string format;
    std::string error;
    std::string warning;
};

// The reader and Wire are used only from the Arduino loop task.
class TagReader {
public:
    bool begin(std::string& error);
    bool ready() const { return ready_; }
    uint8_t version() const { return version_; }
    bool poll(ScanResult& result,
              const std::function<void()>& on_read_started = {});
    void allowRescan();
    // Loop task only, between completed transactions. Stops the RF field and
    // puts an attached reader in software power-down, then releases Port A's
    // I2C pins. A normal begin() after a fresh boot restores the reader.
    bool suspend(std::string& error);
    // Owner-authorized enrollment only; caller provides the UID captured for
    // enrollment. Rechecks that exact, currently present NTAG215/216 and its
    // blank user memory before writing an OpenSpool NDEF record.
    bool writeBlankOpenSpool(const std::string& expected_uid,
                            const std::string& ndef_json, std::string& error);

private:
    MFRC522_I2C reader_{0x28, -1, &Wire};
    bool ready_ = false;
    bool wire_started_ = false;
    uint8_t version_ = 0;
    uint32_t next_poll_ms_ = 0;
    uint32_t last_presence_ms_ = 0;
    uint8_t last_uid_[10]{};
    uint8_t last_uid_length_ = 0;

    bool responds();
    bool selectCard();
    bool reselect(const bambu::TagDump& dump);
    bool readType2(type2::Dump& dump, uint32_t started,
                   std::string& warning, std::string& error);
};

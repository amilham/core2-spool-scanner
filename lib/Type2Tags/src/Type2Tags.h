// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace type2 {

// NTAG216 is the largest chip this reader captures. Configuration, passwords,
// dynamic lock pages and counters are outside this buffer and are never read.
constexpr size_t kFirstUserPage = 4;
constexpr size_t kMaxUserPages = 222;
constexpr size_t kMaxPages = kFirstUserPage + kMaxUserPages;

struct Dump {
    uint8_t uid[10]{};
    uint8_t uid_length = 0;
    uint8_t pages[kMaxPages][4]{};
    bool page_read[kMaxPages]{};
    uint8_t version[8]{};
    bool version_read = false;
    uint16_t user_pages = 0;
    bool capacity_capped = false;
};

struct MemoryLayout {
    uint16_t user_pages = 0;
    uint16_t ndef_bytes = 0;
    bool known_ntag = false;
    bool writable_cc = false;
    bool capacity_capped = false;
    const char* model = "Unknown Type 2";
    const char* source = "unknown";
};

struct Decoded {
    std::string json;
    std::string format = "unknown";
    std::string warning;
    std::string error;
    bool needs_registration = true;
};

std::string hex(const uint8_t* bytes, size_t size);
MemoryLayout memoryLayout(const Dump& dump);
// READ returns four pages. The final request overlaps earlier user pages so it
// ends at the last user page, never at a lock/configuration page.
std::vector<uint8_t> readPlan(uint16_t user_pages);
bool captureComplete(const Dump& dump);
bool blankUserMemory(const Dump& dump);
bool writableBlank(const Dump& dump);
bool decode(const Dump& dump, Decoded& result);

// Encode a single MIME application/json NDEF record in a Type 2 NDEF TLV.
// Validates the OpenSpool envelope, preserves owner extension fields, and pads
// to whole pages. capacity_bytes is the CC-advertised writable NDEF space.
bool encodeOpenSpool(const std::string& json, size_t capacity_bytes,
                     std::vector<uint8_t>& bytes, std::string& error);

}  // namespace type2

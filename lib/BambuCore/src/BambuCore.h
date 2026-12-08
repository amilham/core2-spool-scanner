#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace bambu {
struct TagDump {
    uint8_t uid[10]{};
    uint8_t uid_length = 0;
    uint8_t blocks[64][16]{};
    uint64_t read_mask = 0;
};

// HKDF-SHA256 Bambu sector-A keys, in sector order. UID bytes retain RF order.
// Accepts ISO 14443-A UID lengths 4, 7 and 10; clears keys on invalid input.
bool deriveKeys(const uint8_t* uid, size_t uid_length, uint8_t keys[16][6]);

// Decode known fields and retain every successfully read block as JSON.
// Blocks 1, 2, 4 and 5 are required. Other fields may be null. This is a format
// plausibility check, not an RSA authenticity check. Clears json on failure.
bool decodeTag(const TagDump& dump, std::string& json, std::string& error);
}  // namespace bambu

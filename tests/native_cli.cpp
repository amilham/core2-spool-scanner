// SPDX-License-Identifier: GPL-3.0-only
// Small host adapter: exercises the same parser/key code used by the device.
#include "BambuCore.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

int nibble(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

bool byte(const std::string& text, uint8_t& result) {
    if (text.size() != 2 || nibble(text[0]) < 0 || nibble(text[1]) < 0) return false;
    result = static_cast<uint8_t>((nibble(text[0]) << 4) | nibble(text[1]));
    return true;
}

bool uidHex(const std::string& text, bambu::TagDump& dump) {
    if (text.size() % 2 || text.size() > sizeof(dump.uid) * 2) return false;
    dump.uid_length = static_cast<uint8_t>(text.size() / 2);
    for (size_t i = 0; i < dump.uid_length; ++i) {
        if (!byte(text.substr(2 * i, 2), dump.uid[i])) return false;
    }
    return true;
}

bool loadDump(const char* path, bambu::TagDump& dump, std::string& error) {
    std::ifstream input(path);
    if (!input) { error = "Could not open fixture"; return false; }
    std::string line;
    bool foundType = false, foundUid = false;
    while (std::getline(input, line)) {
        if (!line.empty() && line[line.size() - 1] == '\r') line.pop_back();
        if (line == "Mifare Classic type: 1K") foundType = true;
        if (line.compare(0, 4, "UID:") == 0) {
            std::istringstream stream(line.substr(4));
            std::string token, joined;
            while (stream >> token) joined += token;
            foundUid = uidHex(joined, dump);
        }
        if (line.compare(0, 6, "Block ") == 0) {
            const size_t colon = line.find(':');
            if (colon == std::string::npos) { error = "Malformed block line"; return false; }
            char* end = NULL;
            const std::string blockText = line.substr(6, colon - 6);
            const long block = std::strtol(blockText.c_str(), &end, 10);
            if (!end || *end || block < 0 || block >= 64) {
                error = "Invalid block number"; return false;
            }
            std::istringstream stream(line.substr(colon + 1));
            std::string token;
            bool known = true;
            size_t count = 0;
            while (stream >> token) {
                if (count >= 16) { error = "Oversized block"; return false; }
                if (token == "??") {
                    known = false;
                    dump.blocks[block][count] = 0;
                } else if (!byte(token, dump.blocks[block][count])) {
                    error = "Invalid hex byte"; return false;
                }
                ++count;
            }
            if (count != 16) { error = "Truncated block"; return false; }
            const uint64_t bit = UINT64_C(1) << block;
            if (known) dump.read_mask |= bit;
            else dump.read_mask &= ~bit;
        }
    }
    if (!foundType || !foundUid) { error = "Fixture needs a 1K type and UID"; return false; }
    return true;
}

std::string hex(const uint8_t* bytes, size_t length) {
    const char* digits = "0123456789ABCDEF";
    std::string result;
    for (size_t i = 0; i < length; ++i) {
        result += digits[bytes[i] >> 4]; result += digits[bytes[i] & 15];
    }
    return result;
}

bool apiContract() {
    uint8_t uid[10] = {0xf5, 0x81, 0x20, 0xa3};
    uint8_t keys[16][6];
    std::memset(keys, 0xcc, sizeof(keys));
    if (bambu::deriveKeys(NULL, 4, keys)) return false;
    for (size_t i = 0; i < sizeof(keys); ++i) if (reinterpret_cast<uint8_t*>(keys)[i]) return false;
    if (bambu::deriveKeys(uid, 4, NULL)) return false;
    const size_t badLengths[] = {0, 1, 2, 3, 5, 6, 8, 9, 11, 255};
    for (size_t i = 0; i < sizeof(badLengths) / sizeof(badLengths[0]); ++i) {
        std::memset(keys, 0xcc, sizeof(keys));
        if (bambu::deriveKeys(uid, badLengths[i], keys)) return false;
        for (size_t j = 0; j < sizeof(keys); ++j) if (reinterpret_cast<uint8_t*>(keys)[j]) return false;
    }
    uint8_t expected[16][6];
    if (!bambu::deriveKeys(uid, 4, expected)) return false;
    std::memcpy(keys, uid, 4);
    if (!bambu::deriveKeys(&keys[0][0], 4, keys)) return false;
    if (std::memcmp(keys, expected, sizeof(keys))) return false;

    bambu::TagDump dump;
    std::string json = "stale record", error = "stale error";
    if (bambu::decodeTag(dump, json, error) || !json.empty() || error.empty()) return false;
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "api-contract") {
        if (!apiContract()) { std::cerr << "API contract failed\n"; return 2; }
        std::cout << "OK\n"; return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "keys") {
        bambu::TagDump dump;
        uint8_t keys[16][6];
        if (!uidHex(argv[2], dump) || !bambu::deriveKeys(dump.uid, dump.uid_length, keys)) {
            std::cerr << "Invalid UID\n"; return 2;
        }
        std::cout << hex(&keys[0][0], sizeof(keys)) << '\n';
        return 0;
    }
    if (argc >= 3 && std::string(argv[1]) == "decode") {
        bambu::TagDump dump;
        std::string error, json;
        if (!loadDump(argv[2], dump, error)) { std::cerr << error << '\n'; return 2; }
        for (int i = 3; i < argc; ++i) {
            if (std::string(argv[i]) == "--mask" && i + 1 < argc) {
                char* end = NULL;
                dump.read_mask = std::strtoull(argv[++i], &end, 16);
                if (!end || *end) { std::cerr << "Invalid mask\n"; return 2; }
            } else if (std::string(argv[i]) == "--uid" && i + 1 < argc) {
                if (!uidHex(argv[++i], dump)) { std::cerr << "Invalid UID\n"; return 2; }
            } else {
                std::cerr << "Unknown argument\n"; return 2;
            }
        }
        json = "stale record";
        error = "stale error";
        if (!bambu::decodeTag(dump, json, error)) {
            if (!json.empty()) { std::cerr << "Decoder kept stale JSON\n"; return 3; }
            std::cerr << error << '\n'; return 2;
        }
        if (!error.empty()) { std::cerr << "Decoder kept stale error\n"; return 3; }
        std::cout << json << '\n';
        return 0;
    }
    std::cerr << "Usage: native_cli decode FILE [--mask HEX] [--uid HEX] | keys UIDHEX | api-contract\n";
    return 2;
}

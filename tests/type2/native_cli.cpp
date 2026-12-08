// SPDX-License-Identifier: GPL-3.0-only
#include <Type2Tags.h>
#include <ArduinoJson.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <vector>

static std::vector<uint8_t> unhex(const std::string& s) {
    std::vector<uint8_t> out;
    for (size_t i = 0; i + 1 < s.size(); i += 2)
        out.push_back(static_cast<uint8_t>(std::strtoul(s.substr(i, 2).c_str(), nullptr, 16)));
    return out;
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const std::string mode = argv[1];
    JsonDocument envelope;
    if (mode == "plan") {
        JsonArray a = envelope["plan"].to<JsonArray>();
        for (uint8_t p : type2::readPlan(static_cast<uint16_t>(std::atoi(argv[2])))) a.add(p);
    } else {
        std::ifstream input(argv[2], std::ios::binary);
        if (!input) return 3;
        const std::string data((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        if (mode == "encode") {
            if (argc < 4) return 2;
            std::vector<uint8_t> bytes;
            std::string error;
            const bool ok = type2::encodeOpenSpool(data, static_cast<size_t>(std::atoi(argv[3])), bytes, error);
            envelope["ok"] = ok;
            envelope["hex"] = type2::hex(bytes.data(), bytes.size());
            envelope["error"] = error;
        } else {
            type2::Dump dump;
            if (data.size() >= 16) {
                for (size_t i = 0; i < 4; ++i) {
                    std::memcpy(dump.pages[i], data.data() + i * 4, 4);
                    dump.page_read[i] = true;
                }
                dump.uid_length = 7;
                std::memcpy(dump.uid, data.data(), 3);
                std::memcpy(dump.uid + 3, data.data() + 4, 4);
            }
            if (data.size() == 180 || data.size() == 540 || data.size() == 924) {
                const uint8_t version[] = {0,4,4,2,1,0,0x0F,3};
                std::memcpy(dump.version, version, 8);
                dump.version[6] = data.size() == 180 ? 0x0F : data.size() == 540 ? 0x11 : 0x13;
                dump.version_read = true;
            }
            for (int i = 3; i < argc; ++i) {
                const std::string option = argv[i];
                if (option == "--no-version") dump.version_read = false;
                else if (option == "--uid" && i + 1 < argc) {
                    const auto uid = unhex(argv[++i]);
                    dump.uid_length = static_cast<uint8_t>(uid.size());
                    std::copy_n(uid.begin(), std::min(uid.size(), sizeof(dump.uid)), dump.uid);
                }
            }
            const type2::MemoryLayout layout = type2::memoryLayout(dump);
            dump.user_pages = layout.user_pages;
            dump.capacity_capped = layout.capacity_capped;
            for (size_t p = 4; p < 4 + size_t(dump.user_pages) && p * 4 + 4 <= data.size(); ++p) {
                std::memcpy(dump.pages[p], data.data() + p * 4, 4);
                dump.page_read[p] = true;
            }
            for (int i = 3; i < argc; ++i) {
                const std::string option = argv[i];
                if (option == "--omit" && i + 1 < argc) {
                    std::istringstream ss(argv[++i]);
                    std::string part;
                    while (std::getline(ss, part, ',')) {
                        const unsigned p = static_cast<unsigned>(std::strtoul(part.c_str(), nullptr, 10));
                        if (p < type2::kMaxPages) dump.page_read[p] = false;
                    }
                } else if (option == "--user-pages" && i + 1 < argc)
                    dump.user_pages = static_cast<uint16_t>(std::atoi(argv[++i]));
            }
            type2::Decoded decoded;
            envelope["ok"] = type2::decode(dump, decoded);
            envelope["error"] = decoded.error;
            envelope["warning"] = decoded.warning;
            envelope["needs_registration"] = decoded.needs_registration;
            if (!decoded.json.empty()) {
                JsonDocument body;
                if (deserializeJson(body, decoded.json)) return 4;
                envelope["record"].set(body);
            }
            envelope["ndef_capacity"] = layout.ndef_bytes;
        }
    }
    serializeJson(envelope, std::cout);
    std::cout << '\n';
    return 0;
}

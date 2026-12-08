// SPDX-License-Identifier: GPL-3.0-only
// Field decoding adapted from amilham/flipper-bambu, U-Zyn Chua.
// Pinned source and format references: vendor/flipper-bambu/UPSTREAM.md.
#include "BambuCore.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#include "bambu_filaments.h"

namespace bambu {
namespace {

const uint64_t kRequiredBlocks = (UINT64_C(1) << 1) | (UINT64_C(1) << 2) |
                                 (UINT64_C(1) << 4) | (UINT64_C(1) << 5);
const uint64_t kAllDataBlocks = UINT64_C(0x7777777777777777);
const char kHex[] = "0123456789ABCDEF";

bool hasBlock(const TagDump& dump, unsigned block) {
    return (dump.read_mask & (UINT64_C(1) << block)) != 0;
}

uint16_t readU16(const uint8_t* bytes) {
    return static_cast<uint16_t>(static_cast<uint16_t>(bytes[0]) |
                                 (static_cast<uint16_t>(bytes[1]) << 8));
}

float readFloat(const uint8_t* bytes) {
    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559,
                  "Bambu format requires an IEEE-754 binary32 float");
    const uint32_t bits = static_cast<uint32_t>(bytes[0]) |
                          (static_cast<uint32_t>(bytes[1]) << 8) |
                          (static_cast<uint32_t>(bytes[2]) << 16) |
                          (static_cast<uint32_t>(bytes[3]) << 24);
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

std::string hexBytes(const uint8_t* bytes, size_t length) {
    std::string result;
    result.reserve(length * 2);
    for (size_t i = 0; i < length; ++i) {
        result += kHex[bytes[i] >> 4];
        result += kHex[bytes[i] & 15];
    }
    return result;
}

std::string maskHex(uint64_t mask) {
    std::string result(16, '0');
    for (size_t i = 0; i < 16; ++i) {
        result[15 - i] = kHex[mask & 15];
        mask >>= 4;
    }
    return result;
}

// ASCII text may fill the entire field; shorter text must have NUL padding.
bool readText(const uint8_t* bytes, size_t length, std::string& result) {
    result.clear();
    bool padding = false;
    bool visible = false;
    for (size_t i = 0; i < length; ++i) {
        if (bytes[i] == 0) {
            padding = true;
        } else {
            if (padding || bytes[i] < 0x20 || bytes[i] > 0x7e) {
                result.clear();
                return false;
            }
            result += static_cast<char>(bytes[i]);
            visible = visible || bytes[i] != ' ';
        }
    }
    return visible;
}

bool validTrayId(const uint8_t* bytes) {
    bool allZero = true, allFF = true;
    for (size_t i = 0; i < 16; ++i) {
        allZero = allZero && bytes[i] == 0;
        allFF = allFF && bytes[i] == 0xff;
    }
    return !allZero && !allFF;
}

std::string quote(const std::string& text) {
    std::string result;
    result.reserve(text.size() + 2);
    result += '"';
    for (size_t i = 0; i < text.size(); ++i) {
        const uint8_t value = static_cast<uint8_t>(text[i]);
        if (value == '"' || value == '\\') {
            result += '\\';
            result += static_cast<char>(value);
        } else if (value < 0x20 || value >= 0x7f) {
            result += "\\u00";
            result += kHex[value >> 4];
            result += kHex[value & 15];
        } else {
            result += static_cast<char>(value);
        }
    }
    result += '"';
    return result;
}

std::string uintNumber(unsigned value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%u", value);
    return buffer;
}

std::string floatNumber(float value) {
    if (!std::isfinite(value)) return "null";
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%.6f", static_cast<double>(value));
    std::string result(buffer);
    // JSON always uses a dot, including on hosts with a comma decimal locale.
    const size_t comma = result.find(',');
    if (comma != std::string::npos) result[comma] = '.';
    while (!result.empty() && result[result.size() - 1] == '0') result.pop_back();
    if (!result.empty() && result[result.size() - 1] == '.') result.pop_back();
    if (result == "-0") result = "0";
    return result;
}

struct JsonObject {
    std::string value;
    bool first;
    JsonObject() : value("{"), first(true) { value.reserve(4096); }
    void raw(const char* name, const std::string& json) {
        if (!first) value += ',';
        first = false;
        value += quote(name);
        value += ':';
        value += json;
    }
    void text(const char* name, const std::string& text) { raw(name, quote(text)); }
    void nullableText(const char* name, bool present, const std::string& text) {
        raw(name, present ? quote(text) : "null");
    }
    void optionalU16(const char* name, const TagDump& dump, unsigned block,
                     unsigned offset) {
        raw(name, hasBlock(dump, block) ? uintNumber(readU16(dump.blocks[block] + offset))
                                      : "null");
    }
    std::string finish() { return value + '}'; }
};

int decimal(const std::string& text, size_t start, size_t length) {
    int result = 0;
    for (size_t i = start; i < start + length; ++i) {
        if (text[i] < '0' || text[i] > '9') return -1;
        result = result * 10 + text[i] - '0';
    }
    return result;
}

bool formatDate(const std::string& raw, std::string& formatted) {
    if (raw.size() != 16 || raw[4] != '_' || raw[7] != '_' ||
        raw[10] != '_' || raw[13] != '_') return false;
    const int year = decimal(raw, 0, 4), month = decimal(raw, 5, 2);
    const int day = decimal(raw, 8, 2), hour = decimal(raw, 11, 2);
    const int minute = decimal(raw, 14, 2);
    if (year < 1 || month < 1 || month > 12 || day < 1 || hour < 0 ||
        hour > 23 || minute < 0 || minute > 59) return false;
    static const int days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    const int maxDay = days[month - 1] + ((month == 2 && leap) ? 1 : 0);
    if (day > maxDay) return false;
    formatted = raw;
    formatted[4] = '-';
    formatted[7] = '-';
    formatted[10] = 'T';
    formatted[13] = ':';
    return true;
}

}  // namespace

bool decodeTag(const TagDump& dump, std::string& json, std::string& error) {
    json.clear();
    error.clear();
    if (dump.uid_length != 4 && dump.uid_length != 7 && dump.uid_length != 10) {
        error = "Unsupported UID length; expected 4, 7 or 10 bytes";
        return false;
    }
    if ((dump.read_mask & kRequiredBlocks) != kRequiredBlocks) {
        error = "Incomplete metadata: required blocks 1, 2, 4 and 5 must be read";
        return false;
    }

    std::string materialId, variantId, materialType, detailedType;
    if (!readText(dump.blocks[1] + 8, 8, materialId) || materialId.size() < 3 ||
        materialId[0] != 'G' || materialId[1] != 'F' ||
        !readText(dump.blocks[1], 8, variantId) ||
        !readText(dump.blocks[2], 16, materialType) ||
        !readText(dump.blocks[4], 16, detailedType)) {
        error = "Unrecognized Bambu metadata: expected GF material ID and printable text";
        return false;
    }
    const float diameter = readFloat(dump.blocks[5] + 8);
    if (!std::isfinite(diameter) ||
        !((diameter >= 1.6f && diameter <= 2.0f) ||
          (diameter >= 2.7f && diameter <= 3.0f))) {
        error = "Implausible or non-finite filament diameter";
        return false;
    }

    const std::string uid = hexBytes(dump.uid, dump.uid_length);
    const bool hasTray = hasBlock(dump, 9) && validTrayId(dump.blocks[9]);
    const std::string tray = hasTray ? hexBytes(dump.blocks[9], 16) : "";
    const BambuFilamentInfo* catalog = bambu_lookup_filament(variantId.c_str());
    std::string productionRaw, productionDate, productionCode;
    const bool hasProductionRaw = hasBlock(dump, 12) &&
                                  readText(dump.blocks[12], 16, productionRaw);
    const bool hasProductionDate = hasProductionRaw && formatDate(productionRaw, productionDate);
    const bool hasProductionCode = hasBlock(dump, 13) &&
                                   readText(dump.blocks[13], 16, productionCode);

    JsonObject record;
    record.raw("schema_version", "1");
    record.text("decoder_version", "0.2.0");
    record.text("brand", "Bambu Lab");
    record.text("format", "bambu_mifare_classic");
    record.text("spool_id", hasTray ? tray : "UID_" + uid);
    record.text("identity_source", hasTray ? "tray_id" : "tag_uid");
    record.nullableText("tray_id", hasTray, tray);
    record.raw("tag_uids", "[" + quote(uid) + "]");
    record.text("material_id", materialId);
    record.text("variant_id", variantId);
    record.text("material_type", materialType);
    record.text("detailed_type", detailedType);
    record.nullableText("color_name", catalog != NULL, catalog ? catalog->color_name : "");
    record.nullableText("filament_code", catalog != NULL, catalog ? catalog->filament_code : "");
    record.text("color_rgba", "#" + hexBytes(dump.blocks[5], 4));
    record.raw("nominal_weight_g", uintNumber(readU16(dump.blocks[5] + 4)));
    record.raw("remaining_weight_g", "null");
    record.raw("diameter_mm", floatNumber(diameter));
    record.nullableText("production_date", hasProductionDate, productionDate);
    record.nullableText("production_date_raw", hasProductionRaw, productionRaw);
    record.nullableText("production_code", hasProductionCode, productionCode);
    record.optionalU16("drying_temperature_c", dump, 6, 0);
    record.optionalU16("drying_hours", dump, 6, 2);
    record.optionalU16("hotend_min_c", dump, 6, 10);
    record.optionalU16("hotend_max_c", dump, 6, 8);

    const bool colorInfo = hasBlock(dump, 16) && readU16(dump.blocks[16]) == 2;
    record.raw("color_count", colorInfo ? uintNumber(readU16(dump.blocks[16] + 2)) : "null");
    const bool secondColor = colorInfo && readU16(dump.blocks[16] + 2) >= 2;
    const uint8_t secondary[4] = {dump.blocks[16][7], dump.blocks[16][6],
                                   dump.blocks[16][5], dump.blocks[16][4]};
    record.nullableText("secondary_color_rgba", secondColor, "#" + hexBytes(secondary, 4));

    JsonObject experimental;
    experimental.text("interpretation", "Community-decoded fields; meanings may change");
    const float nozzle = hasBlock(dump, 8) ? readFloat(dump.blocks[8] + 12) : 0.0f;
    const bool nozzlePlausible = hasBlock(dump, 8) && std::isfinite(nozzle) &&
                                 nozzle > 0.0f && nozzle <= 5.0f;
    experimental.raw("nozzle_diameter_mm", nozzlePlausible ? floatNumber(nozzle) : "null");
    experimental.nullableText("nozzle_diameter_raw_hex", hasBlock(dump, 8),
                              hexBytes(dump.blocks[8] + 12, 4));
    experimental.raw("spool_width_mm", hasBlock(dump, 10)
        ? floatNumber(static_cast<float>(readU16(dump.blocks[10] + 4)) / 100.0f) : "null");
    experimental.optionalU16("spool_width_raw", dump, 10, 4);
    experimental.optionalU16("filament_length_m", dump, 14, 4);
    experimental.optionalU16("bed_temperature_type", dump, 6, 4);
    experimental.optionalU16("bed_temperature_c", dump, 6, 6);
    experimental.raw("source_blocks", "{\"nozzle_diameter_mm\":8,\"spool_width_mm\":10,"
                     "\"filament_length_m\":14,\"bed_temperature_c\":6}");
    record.raw("experimental", experimental.finish());

    std::string rawBlocks = "[";
    rawBlocks.reserve(2400);
    for (unsigned block = 0; block < 64; ++block) {
        if (block) rawBlocks += ',';
        rawBlocks += hasBlock(dump, block) ? quote(hexBytes(dump.blocks[block], 16)) : "null";
    }
    rawBlocks += ']';
    record.raw("raw_blocks", rawBlocks);
    record.text("block_read_mask", maskHex(dump.read_mask));
    record.raw("capture_complete", (dump.read_mask & kAllDataBlocks) == kAllDataBlocks
                                   ? "true" : "false");
    json = record.finish();
    return true;
}

}  // namespace bambu

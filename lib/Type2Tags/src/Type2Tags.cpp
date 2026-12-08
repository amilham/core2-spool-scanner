// SPDX-License-Identifier: GPL-3.0-only
// ELEGOO layout: OpenRFID and DnG-Crafts/ELG-RFID; TigerTag: TigerSystem.
// Source revisions and fixture licenses: docs/TYPE2-PROVENANCE.md.
#include "Type2Tags.h"

#include <ArduinoJson.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace type2 {
namespace {
#include "TigerRegistry.inc"

bool rangeRead(const Dump& d, size_t offset, size_t count) {
    if (count == 0) return true;
    const size_t limit = (kFirstUserPage + d.user_pages) * 4;
    if (offset > limit || count > limit - offset || limit > kMaxPages * 4) return false;
    for (size_t p = offset / 4; p <= (offset + count - 1) / 4; ++p)
        if (!d.page_read[p]) return false;
    return true;
}

uint8_t at(const Dump& d, size_t offset) { return d.pages[offset / 4][offset % 4]; }
uint16_t be16(const Dump& d, size_t offset) {
    return static_cast<uint16_t>((uint16_t(at(d, offset)) << 8) | at(d, offset + 1));
}
uint32_t be24(const Dump& d, size_t offset) {
    return (uint32_t(at(d, offset)) << 16) | (uint32_t(at(d, offset + 1)) << 8) |
           at(d, offset + 2);
}
uint32_t be32(const Dump& d, size_t offset) {
    return (uint32_t(at(d, offset)) << 24) | (uint32_t(at(d, offset + 1)) << 16) |
           (uint32_t(at(d, offset + 2)) << 8) | at(d, offset + 3);
}
std::string rangeHex(const Dump& d, size_t offset, size_t count) {
    std::string s;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t b = at(d, offset + i);
        s += hex(&b, 1);
    }
    return s;
}
void warn(std::string& warning, const std::string& message) {
    if (!warning.empty()) warning += " ";
    warning += message;
}

template<size_t N>
const char* lookup(const Ref (&table)[N], uint32_t id) {
    for (const Ref& r : table) if (r.id == id) return r.name;
    return nullptr;
}
const MaterialRef* material(uint32_t id) {
    for (const MaterialRef& r : kMaterials) if (r.id == id) return &r;
    return nullptr;
}

// Validate complete UTF-8 sequences, including overlong forms and surrogates.
// Radio data is untrusted; JSON text must remain valid Unicode.
bool utf8(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        const uint8_t first = static_cast<uint8_t>(s[i++]);
        if (first < 0x80) continue;
        uint32_t cp = 0, minimum = 0;
        unsigned continuation = 0;
        if (first >= 0xC2 && first <= 0xDF) { cp = first & 31; minimum = 0x80; continuation = 1; }
        else if (first >= 0xE0 && first <= 0xEF) { cp = first & 15; minimum = 0x800; continuation = 2; }
        else if (first >= 0xF0 && first <= 0xF4) { cp = first & 7; minimum = 0x10000; continuation = 3; }
        else return false;
        if (continuation > s.size() - i) return false;
        while (continuation--) {
            const uint8_t b = static_cast<uint8_t>(s[i++]);
            if ((b & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (b & 63);
        }
        if (cp < minimum || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
    }
    return true;
}

bool textValue(JsonVariantConst value, std::string& out, size_t max_size) {
    out.clear();
    if (!value.is<const char*>()) return false;
    const JsonString s = value.as<JsonString>();
    if (!s.c_str() || s.size() == 0 || s.size() > max_size) return false;
    out.assign(s.c_str(), s.size());
    return out.find('\0') == std::string::npos && utf8(out);
}

bool numberValue(JsonVariantConst value, double& out) {
    if (value.is<bool>() || value.isNull()) return false;
    if (value.is<double>()) {
        out = value.as<double>();
    } else if (value.is<const char*>()) {
        std::string s;
        if (!textValue(value, s, 24)) return false;
        char* end = nullptr;
        out = std::strtod(s.c_str(), &end);
        if (end != s.c_str() + s.size() || end == s.c_str()) return false;
    } else return false;
    return std::isfinite(out);
}

void optionalText(JsonObject out, JsonObjectConst in, const char* from,
                  const char* to, size_t max_size = 128) {
    std::string value;
    if (textValue(in[from], value, max_size)) out[to] = value;
}
void optionalNumber(JsonObject out, JsonObjectConst in, const char* from,
                    const char* to, double min, double max) {
    double value = 0;
    if (numberValue(in[from], value) && value >= min && value <= max) out[to] = value;
}

bool colorValue(JsonVariantConst value, std::string& out) {
    std::string s;
    if (!textValue(value, s, 9)) return false;
    if (s[0] == '#') s.erase(0, 1);
    if (s.size() != 6 && s.size() != 8) return false;
    for (char& c : s) {
        if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) return false;
    }
    if (s.size() == 6) s += "FF";
    out = "#" + s;
    return true;
}

bool openSpoolObject(const std::string& payload, JsonDocument& doc, std::string& error) {
    if (payload.empty() || payload.size() > kMaxUserPages * 4 ||
        payload.find('\0') != std::string::npos || !utf8(payload)) {
        error = "OpenSpool JSON has invalid text or size.";
        return false;
    }
    struct Input {
        const std::string& text;
        size_t position = 0;
        int read() { return position < text.size() ? static_cast<uint8_t>(text[position++]) : -1; }
        size_t readBytes(char* out, size_t count) {
            const size_t n = std::min(count, text.size() - position);
            std::memcpy(out, text.data() + position, n); position += n; return n;
        }
    } input{payload, 0};
    const DeserializationError e = deserializeJson(doc, input,
        DeserializationOption::NestingLimit(6));
    if (e || !doc.is<JsonObject>()) {
        error = "OpenSpool JSON is malformed.";
        return false;
    }
    std::string protocol, version, type, color;
    if (!textValue(doc["protocol"], protocol, 20) || protocol != "openspool" ||
        !textValue(doc["version"], version, 16) || version != "1.0") {
        error = "OpenSpool protocol/version is unsupported.";
        return false;
    }
    if (!textValue(doc["type"], type, 64) || !colorValue(doc["color_hex"], color)) {
        error = "OpenSpool material type or color is invalid.";
        return false;
    }
    // Require one complete document; ArduinoJson otherwise permits trailing
    // bytes (including a second object) after the first closing brace.
    if (payload.find_first_not_of(" \t\r\n", input.position) != std::string::npos) {
        error = "OpenSpool JSON has trailing data."; return false;
    }
    return true;
}

void common(JsonDocument& doc, const Dump& d) {
    const std::string uid = hex(d.uid, d.uid_length);
    doc["schema_version"] = 2;
    doc["decoder_version"] = "0.2.0";
    doc["spool_id"] = "UID_" + uid;
    doc["identity_source"] = "tag_uid";
    doc["tag_uid"] = uid;
    doc["tag_uids"].to<JsonArray>().add(uid);
    doc["transport"] = "nfc_type2";
    for (const char* key : {"brand", "name", "material_id", "variant_id", "material_type",
             "detailed_type", "color_name", "color_rgba", "filament_code", "weight_g",
             "nominal_weight_g", "remaining_weight_g", "diameter_mm", "production_date",
             "production_date_raw", "production_code", "manufacturer_serial", "manufacturer_batch",
             "manufacturer_product_id", "manufacturer_sku", "verification_code", "batch",
             "external_spool_id", "hotend_min_c", "hotend_max_c", "drying_temperature_c",
             "drying_hours", "bed_min_c", "bed_max_c"}) doc[key] = nullptr;
    const MemoryLayout memory = memoryLayout(d);
    doc["tag_model"] = memory.model;
    doc["memory_capacity_source"] = memory.source;
    doc["user_memory_bytes"] = static_cast<unsigned>(d.user_pages) * 4;
    doc["memory_capacity_capped"] = d.capacity_capped;
    doc["capture_complete"] = captureComplete(d);
    doc["raw_page_start"] = 4;
    JsonArray raw = doc["raw_pages"].to<JsonArray>();
    unsigned pages_read = 0;
    for (size_t p = 4; p < 4 + static_cast<size_t>(d.user_pages); ++p) {
        if (d.page_read[p]) { raw.add(hex(d.pages[p], 4)); ++pages_read; }
        else raw.add(nullptr);
    }
    doc["pages_read"] = pages_read;
    JsonArray system = doc["raw_system_pages"].to<JsonArray>();
    for (size_t p = 0; p < 4; ++p) {
        if (d.page_read[p]) system.add(hex(d.pages[p], 4));
        else system.add(nullptr);
    }
    if (d.page_read[3]) doc["raw_cc"] = hex(d.pages[3], 4);
    else doc["raw_cc"] = nullptr;
    if (d.version_read) doc["raw_version"] = hex(d.version, 8);
    else doc["raw_version"] = nullptr;
    doc["tag_blank"] = blankUserMemory(d);
    doc["writable_blank"] = writableBlank(d);
}

std::string elegooType(const Dump& d) {
    std::string value;
    for (size_t i = 0x48; i < 0x4C; ++i) {
        const uint8_t b = at(d, i);
        if (b == 0) continue;
        if ((b >> 4) > 9 || (b & 15) > 9) return {};
        const unsigned ascii = (b >> 4) * 10 + (b & 15);
        if (ascii < 32 || ascii > 126) return {};
        value += static_cast<char>(ascii);
    }
    while (!value.empty() && value.back() == ' ') value.pop_back();
    return value;
}

const char* elegooModifier(uint8_t family, uint8_t modifier) {
    static const char* const pla[] = {"", "+", "Pro", "Silk", "CF", "Carbon", "Matte", "Fluo",
                                      "Wood", "Basic", "RAPID +", "Marble", "Galaxy", "Red Copper", "Sparkle"};
    static const char* const petg[] = {"", "CF", "GF", "Pro", "Translucent", "RAPID"};
    if (family == 0 && modifier < sizeof(pla) / sizeof(pla[0])) return pla[modifier];
    if (family == 1 && modifier < sizeof(petg) / sizeof(petg[0])) return petg[modifier];
    if (modifier == 0) return "";
    if (family == 2 && modifier == 1) return "GF";
    if (family == 3 && modifier <= 2) return modifier == 1 ? "95A" : "RAPID 95A";
    if (family == 4) {
        switch (modifier) {
            case 1: return "CF"; case 3: return "HT CF"; case 4: return "6";
            case 5: return "6 CF"; case 6: return "12"; case 7: return "12 CF";
        }
    }
    if (family == 6 && modifier <= 2) return modifier == 1 ? "TG" : "FR";
    if ((family == 12 || family == 13) && modifier <= 2) return modifier == 1 ? "CF" : "GF";
    if (family == 14 && modifier == 2) return "CF";
    return nullptr;
}

bool decodeElegoo(const Dump& d, JsonDocument& out, Decoded& result) {
    if (!rangeRead(d, 0x40, 5) || at(d, 0x40) != 0x36 || be32(d, 0x41) != 0xEEEEEEEE)
        return false;
    result.format = "elegoo_canvas";
    // The current factory layout is established by actual scans. The initial
    // manufacturer's EPC proposal has different offsets and a different date.
    if (!rangeRead(d, 0x40, 0x20)) {
        warn(result.warning, "ELEGOO metadata pages are incomplete; rescan the tag.");
        return true;
    }
    const std::string type = elegooType(d);
    const double diameter = be16(d, 0x5C) / 100.0;
    const unsigned weight = be16(d, 0x5E);
    if (type.empty() || diameter < 0.5 || diameter > 4.0 || weight == 0 || weight > 50000) {
        warn(result.warning, "ELEGOO core fields need review; raw pages are retained.");
        return true;
    }
    result.needs_registration = false;
    out["brand"] = "ELEGOO";
    out["material_type"] = type;
    out["material_id"] = rangeHex(d, 0x4C, 1);
    out["variant_id"] = rangeHex(d, 0x4C, 2);
    const char* modifier = elegooModifier(at(d, 0x4C), at(d, 0x4D));
    std::string detailed = type;
    if (modifier && *modifier) detailed += " " + std::string(modifier);
    out["detailed_type"] = detailed;
    out["color_rgba"] = "#" + rangeHex(d, 0x50, 4);
    out["weight_g"] = weight;
    out["nominal_weight_g"] = weight;
    out["diameter_mm"] = diameter;
    const unsigned min_temp = be16(d, 0x54), max_temp = be16(d, 0x56);
    if (min_temp > 0 && min_temp <= max_temp && max_temp <= 500) {
        out["hotend_min_c"] = min_temp;
        out["hotend_max_c"] = max_temp;
    }
    JsonObject details = out["elegoo"].to<JsonObject>();
    details["manufacturer_code"] = "EEEEEEEE";
    details["material_name_encoding"] = "packed_decimal_ascii";
    details["material_name_raw"] = rangeHex(d, 0x48, 4);
    details["subtype_code"] = be16(d, 0x4C);
    details["reserved_header_hex"] = rangeHex(d, 0x45, 3);
    if (rangeRead(d, 0x60, 4)) {
        details["production_field_raw"] = rangeHex(d, 0x60, 4);
        details["production_field_interpretation"] = "unconfirmed";
        out["production_date_raw"] = rangeHex(d, 0x60, 4);
    }
    return true;
}

std::string timestamp2000(uint32_t value) {
    if (!value) return {};
    uint32_t days = value / 86400;
    unsigned year = 2000;
    auto leap = [](unsigned y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); };
    while (days >= (leap(year) ? 366u : 365u)) days -= leap(year++) ? 366 : 365;
    static const unsigned months[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    unsigned month = 0;
    while (month < 11) {
        const unsigned n = months[month] + (month == 1 && leap(year) ? 1 : 0);
        if (days < n) break;
        days -= n; ++month;
    }
    const unsigned seconds = value % 86400;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02uZ", year,
        month + 1, static_cast<unsigned>(days) + 1, seconds / 3600, (seconds / 60) % 60, seconds % 60);
    return buf;
}

double grams(uint32_t quantity, uint8_t unit) {
    if (unit == 21) return quantity;
    if (unit == 35) return quantity * 1000.0;
    if (unit == 10) return quantity / 1000.0;
    return -1;
}

bool decodeTiger(const Dump& d, JsonDocument& out, Decoded& result) {
    if (!rangeRead(d, 0x10, 4)) return false;
    const uint32_t tag_id = be32(d, 0x10);
    if (tag_id != 0x5BF59264 && tag_id != 0xBC0FCB97) return false;
    result.format = tag_id == 0xBC0FCB97 ? "tigertag_plus" : "tigertag";
    if (!rangeRead(d, 0x10, 36)) {
        warn(result.warning, "TigerTag metadata pages are incomplete; rescan the tag.");
        return true;
    }
    // Type 142 is filament. Resin reuses these bytes for curing/mixing fields.
    const uint8_t type_id = at(d, 0x1C);
    if (type_id != 142) {
        warn(result.warning, "TigerTag contains a non-filament product; registration needs review.");
        out["tigertag"]["type_id"] = type_id;
        return true;
    }
    const uint16_t mat_id = be16(d, 0x18), brand_id = be16(d, 0x1E);
    const uint32_t product_id = be32(d, 0x14);
    const uint8_t diameter_id = at(d, 0x1D), unit_id = at(d, 0x27);
    const uint8_t aspect1 = at(d, 0x1A), aspect2 = at(d, 0x1B);
    const MaterialRef* mat = material(mat_id);
    result.needs_registration = false;
    out["material_id"] = rangeHex(d, 0x18, 2);
    out["variant_id"] = rangeHex(d, 0x14, 4);
    if (product_id != 0 && product_id != 0xFFFFFFFF) out["manufacturer_product_id"] = rangeHex(d, 0x14, 4);
    const char* brand = lookup(kBrands, brand_id);
    if (brand) out["brand"] = brand;
    std::string detailed;
    if (mat) { out["material_type"] = mat->type; detailed = mat->label; }
    JsonArray aspects = out["material_aspects"].to<JsonArray>();
    for (uint8_t id : {aspect1, aspect2}) {
        const char* aspect = lookup(kAspects, id);
        if (id != 0 && id != 255 && aspect) {
            aspects.add(aspect);
            if (!detailed.empty() && detailed.find(aspect) == std::string::npos) detailed += " " + std::string(aspect);
        }
    }
    if (!detailed.empty()) out["detailed_type"] = detailed;
    out["color_rgba"] = "#" + rangeHex(d, 0x20, 4);
    if (diameter_id == 56) out["diameter_mm"] = 1.75;
    else if (diameter_id == 221) out["diameter_mm"] = 2.85;
    const uint32_t quantity = be24(d, 0x24);
    const double weight = grams(quantity, unit_id);
    if (weight > 0 && weight <= 1000000) { out["weight_g"] = weight; out["nominal_weight_g"] = weight; }
    const unsigned min_temp = be16(d, 0x28), max_temp = be16(d, 0x2A);
    if (min_temp > 0 && min_temp <= max_temp && max_temp <= 500) {
        out["hotend_min_c"] = min_temp; out["hotend_max_c"] = max_temp;
    }
    if (at(d, 0x2C)) out["drying_temperature_c"] = at(d, 0x2C);
    if (at(d, 0x2D)) out["drying_hours"] = at(d, 0x2D);
    if (at(d, 0x2E) && at(d, 0x2E) <= at(d, 0x2F)) {
        out["bed_min_c"] = at(d, 0x2E); out["bed_max_c"] = at(d, 0x2F);
    }
    const uint32_t timestamp = be32(d, 0x30);
    out["production_date_raw"] = rangeHex(d, 0x30, 4);
    if (timestamp) out["production_date"] = timestamp2000(timestamp);
    JsonObject details = out["tigertag"].to<JsonObject>();
    details["format_id"] = tag_id;
    details["product_id"] = product_id;
    details["material_id"] = mat_id;
    details["brand_id"] = brand_id;
    details["type_id"] = type_id;
    details["diameter_id"] = diameter_id;
    details["aspect1_id"] = aspect1;
    details["aspect2_id"] = aspect2;
    details["measure_value"] = quantity;
    details["unit_id"] = unit_id;
    const char* unit = lookup(kUnits, unit_id);
    if (unit) details["unit"] = unit; else details["unit"] = nullptr;
    details["timestamp_seconds_since_2000"] = timestamp;
    details["pairing_timestamp_hex"] = rangeHex(d, 0x30, 4);
    details["registry_revision"] = "ef799d7e29edc2537379d661a123a10f37b41e46";
    if (rangeRead(d, 0x34, 12)) {
        details["secondary_color_rgb"] = "#" + rangeHex(d, 0x34, 3);
        details["tertiary_color_rgb"] = "#" + rangeHex(d, 0x38, 3);
        details["tag_index"] = at(d, 0x37) >> 4;
        details["tag_count"] = at(d, 0x37) & 15;
        const unsigned td = be16(d, 0x3C);
        if (td > 0 && td <= 1000) details["transmission_distance_mm"] = td / 10.0;
        else details["transmission_distance_mm"] = nullptr;
    }
    if (rangeRead(d, 0x40, 28)) {
        std::string message;
        for (size_t i = 0x40; i < 0x5C && at(d, i); ++i) message += static_cast<char>(at(d, i));
        if (utf8(message)) details["message"] = message;
        else details["message"] = nullptr;
    }
    if (rangeRead(d, 0x5C, 4)) {
        const uint32_t remaining = be24(d, 0x5C);
        details["measure_available_raw"] = remaining;
        const double value = grams(remaining, unit_id);
        // Older tags leave this field zero. Keep it separate from measured
        // current inventory mass, including when a later writer populated it.
        if (value > 0) details["reported_remaining_weight_g"] = value;
        else details["reported_remaining_weight_g"] = nullptr;
    }
    if (rangeRead(d, 0x60, 64)) {
        bool nonzero = false;
        for (size_t i = 0x60; i < 0xA0; ++i) nonzero |= at(d, i) != 0;
        details["signature_status"] = nonzero ? "present_unverified" : "absent";
    } else details["signature_status"] = "unread";
    if (!mat || !brand) warn(result.warning, "TigerTag includes registry IDs absent from this firmware; raw IDs are retained.");
    return true;
}

bool parseNdef(const Dump& d, size_t begin, size_t length,
               JsonDocument& payload, std::string& error) {
    if (!rangeRead(d, begin, length)) { error = "NDEF pages are incomplete."; return false; }
    size_t pos = begin, end = begin + length;
    bool first = true, ended = false, found = false;
    while (pos < end) {
        if (end - pos < 3) { error = "NDEF record header is truncated."; return false; }
        const uint8_t flags = at(d, pos++), type_length = at(d, pos++);
        const bool mb = (flags & 0x80) != 0, me = (flags & 0x40) != 0;
        const bool chunk = (flags & 0x20) != 0, short_record = (flags & 0x10) != 0;
        const bool has_id = (flags & 0x08) != 0;
        if (mb != first || chunk || ended) { error = "NDEF record sequence is unsupported."; return false; }
        first = false;
        uint32_t payload_length = 0;
        if (short_record) payload_length = at(d, pos++);
        else {
            if (end - pos < 4) { error = "NDEF length is truncated."; return false; }
            payload_length = be32(d, pos); pos += 4;
        }
        uint8_t id_length = 0;
        if (has_id) {
            if (pos == end) { error = "NDEF ID length is truncated."; return false; }
            id_length = at(d, pos++);
        }
        const size_t header_remaining = size_t(type_length) + id_length;
        if (header_remaining > end - pos || payload_length > end - pos - header_remaining) {
            error = "NDEF record exceeds captured user memory."; return false;
        }
        std::string type;
        for (size_t i = 0; i < type_length; ++i) type += static_cast<char>(at(d, pos + i));
        pos += header_remaining;
        if ((flags & 7) == 2 && type == "application/json") {
            std::string raw;
            for (uint32_t i = 0; i < payload_length; ++i) raw += static_cast<char>(at(d, pos + i));
            JsonDocument candidate;
            std::string reason;
            if (openSpoolObject(raw, candidate, reason)) {
                if (found) { error = "NDEF contains multiple OpenSpool records."; return false; }
                payload.set(candidate); found = true;
            } else if (raw.find("openspool") != std::string::npos) {
                error = reason; return false;
            }
        }
        pos += payload_length;
        if (me) { ended = true; break; }
    }
    if (!ended || pos != end) { error = "NDEF message length/end flag is inconsistent."; return false; }
    return found;
}

bool decodeOpenSpool(const Dump& d, JsonDocument& out, Decoded& result) {
    size_t pos = 16, end = (4 + size_t(d.user_pages)) * 4;
    JsonDocument payload;
    while (pos < end) {
        if (!rangeRead(d, pos, 1)) break;
        const uint8_t type = at(d, pos++);
        if (type == 0) continue;
        if (type == 0xFE) break;
        if (!rangeRead(d, pos, 1)) break;
        uint32_t size = at(d, pos++);
        if (size == 255) {
            if (!rangeRead(d, pos, 2)) break;
            size = be16(d, pos); pos += 2;
        }
        if (size > end - pos) { warn(result.warning, "Type 2 TLV length exceeds user memory."); break; }
        if (type == 3 && size) {
            std::string reason;
            if (parseNdef(d, pos, size, payload, reason)) {
                result.format = "openspool";
                result.needs_registration = false;
                JsonObjectConst object = payload.as<JsonObjectConst>();
                std::string value;
                textValue(object["type"], value, 64);
                out["material_type"] = value;
                out["detailed_type"] = value;
                colorValue(object["color_hex"], value);
                out["color_rgba"] = value;
                JsonObject root = out.as<JsonObject>();
                optionalText(root, object, "brand", "brand", 80);
                optionalText(root, object, "name", "name");
                optionalText(root, object, "detailed_type", "detailed_type");
                optionalText(root, object, "color_name", "color_name", 80);
                optionalText(root, object, "material_id", "material_id", 80);
                optionalText(root, object, "variant_id", "variant_id", 80);
                optionalText(root, object, "spool_id", "external_spool_id");
                optionalText(root, object, "manufacturer_serial", "manufacturer_serial");
                optionalText(root, object, "batch", "batch");
                optionalText(root, object, "batch", "manufacturer_batch");
                optionalText(root, object, "verification_code", "verification_code", 160);
                optionalText(root, object, "manufacturer_sku", "manufacturer_sku");
                optionalNumber(root, object, "min_temp", "hotend_min_c", 1, 500);
                optionalNumber(root, object, "max_temp", "hotend_max_c", 1, 500);
                optionalNumber(root, object, "weight_g", "weight_g", 1, 1000000);
                optionalNumber(root, object, "weight_g", "nominal_weight_g", 1, 1000000);
                if (root["nominal_weight_g"].isNull()) {
                    optionalNumber(root, object, "nominal_weight_g", "nominal_weight_g", 1, 1000000);
                    optionalNumber(root, object, "nominal_weight_g", "weight_g", 1, 1000000);
                }
                optionalNumber(root, object, "diameter_mm", "diameter_mm", 0.5, 4);
                out["openspool"].set(object);
                return true;
            }
            if (!reason.empty()) warn(result.warning, reason);
        }
        pos += size;
    }
    return false;
}
}  // namespace

std::string hex(const uint8_t* bytes, size_t size) {
    static const char digits[] = "0123456789ABCDEF";
    std::string s;
    s.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) { s += digits[bytes[i] >> 4]; s += digits[bytes[i] & 15]; }
    return s;
}

MemoryLayout memoryLayout(const Dump& d) {
    MemoryLayout m;
    if (d.version_read && d.version[0] == 0 && d.version[1] == 4 && d.version[2] == 4 &&
        d.version[3] == 2 && d.version[4] == 1 && d.version[7] == 3) {
        switch (d.version[6]) {
            case 0x0F: m.user_pages = 36; m.model = "NTAG213"; break;
            case 0x11: m.user_pages = 126; m.model = "NTAG215"; break;
            case 0x13: m.user_pages = 222; m.model = "NTAG216"; break;
        }
        if (m.user_pages) { m.known_ntag = true; m.source = "get_version"; }
    }
    const uint8_t* cc = d.pages[3];
    if (d.page_read[3] && cc[0] == 0xE1 && (cc[1] >> 4) == 1 && cc[2] > 0 && (cc[3] >> 4) == 0) {
        const unsigned bytes = unsigned(cc[2]) * 8;
        if (!m.known_ntag) {
            m.user_pages = static_cast<uint16_t>(std::min<unsigned>(bytes / 4, kMaxUserPages));
            m.capacity_capped = bytes / 4 > kMaxUserPages;
            m.model = "Type 2 (CC)";
            m.source = "capability_container";
        }
        m.ndef_bytes = static_cast<uint16_t>(std::min<unsigned>(bytes, unsigned(m.user_pages) * 4));
        m.writable_cc = (cc[3] & 15) == 0 && bytes <= unsigned(m.user_pages) * 4;
    }
    return m;
}

std::vector<uint8_t> readPlan(uint16_t user_pages) {
    std::vector<uint8_t> result;
    if (user_pages == 0 || user_pages > kMaxUserPages) return result;
    const unsigned end = 4 + user_pages; // exclusive
    unsigned next = 4;
    while (next < end) {
        const unsigned start = std::min(next, end - 4);
        result.push_back(static_cast<uint8_t>(start));
        next = start + 4;
    }
    return result;
}

bool captureComplete(const Dump& d) {
    if (d.user_pages == 0 || d.user_pages > kMaxUserPages || d.capacity_capped) return false;
    for (size_t i = 4; i < 4 + size_t(d.user_pages); ++i) if (!d.page_read[i]) return false;
    return true;
}

bool blankUserMemory(const Dump& d) {
    if (!captureComplete(d)) return false;
    const size_t end = (4 + size_t(d.user_pages)) * 4;
    bool all_zero = true;
    for (size_t i = 16; i < end; ++i) all_zero &= at(d, i) == 0;
    if (all_zero) return true;
    // Accept only a standard empty NDEF TLV followed by a terminator and zeros.
    // URLs, lock-control TLVs, proprietary fields and hidden tails are preserved.
    if (end < 20 || at(d, 16) != 3 || at(d, 17) != 0 || at(d, 18) != 0xFE) return false;
    for (size_t i = 19; i < end; ++i) if (at(d, i) != 0) return false;
    return true;
}

bool writableBlank(const Dump& d) {
    const MemoryLayout m = memoryLayout(d);
    return m.known_ntag && (m.user_pages == 126 || m.user_pages == 222) &&
           d.user_pages == m.user_pages && m.writable_cc && d.page_read[2] &&
           d.pages[2][2] == 0 && d.pages[2][3] == 0 && blankUserMemory(d);
}

bool decode(const Dump& d, Decoded& result) {
    result = Decoded{};
    if ((d.uid_length != 4 && d.uid_length != 7 && d.uid_length != 10) || d.user_pages > kMaxUserPages) {
        result.error = "Type 2 UID length or memory bounds are invalid.";
        return false;
    }
    JsonDocument doc;
    common(doc, d);
    if (!decodeElegoo(d, doc, result) && !decodeTiger(d, doc, result)) decodeOpenSpool(d, doc, result);
    if (!captureComplete(d)) warn(result.warning, "Type 2 capture is partial.");
    if (d.user_pages == 0) warn(result.warning, "User-memory size is unknown; only system pages were captured.");
    doc["format"] = result.format;
    doc["needs_registration"] = result.needs_registration;
    if (!result.warning.empty()) doc["decode_warning"] = result.warning;
    if (doc.overflowed()) { result.error = "Type 2 decoding ran out of memory."; return false; }
    serializeJson(doc, result.json);
    return true;
}

bool encodeOpenSpool(const std::string& json, size_t capacity_bytes,
                     std::vector<uint8_t>& bytes, std::string& error) {
    bytes.clear(); error.clear();
    JsonDocument parsed;
    if (!openSpoolObject(json, parsed, error)) return false;
    std::string payload;
    serializeJson(parsed, payload);
    constexpr char mime[] = "application/json";
    const size_t mime_length = sizeof(mime) - 1;
    const bool short_record = payload.size() <= 255;
    std::vector<uint8_t> ndef;
    ndef.push_back(short_record ? 0xD2 : 0xC2); // MB | ME | MIME; optional SR
    ndef.push_back(static_cast<uint8_t>(mime_length));
    if (short_record) ndef.push_back(static_cast<uint8_t>(payload.size()));
    else for (int shift = 24; shift >= 0; shift -= 8) ndef.push_back(static_cast<uint8_t>(payload.size() >> shift));
    ndef.insert(ndef.end(), mime, mime + mime_length);
    ndef.insert(ndef.end(), payload.begin(), payload.end());
    bytes.push_back(3);
    if (ndef.size() < 255) bytes.push_back(static_cast<uint8_t>(ndef.size()));
    else { bytes.push_back(255); bytes.push_back(static_cast<uint8_t>(ndef.size() >> 8)); bytes.push_back(static_cast<uint8_t>(ndef.size())); }
    bytes.insert(bytes.end(), ndef.begin(), ndef.end());
    bytes.push_back(0xFE);
    while (bytes.size() % 4) bytes.push_back(0);
    if (bytes.size() > capacity_bytes || capacity_bytes > kMaxUserPages * 4) {
        bytes.clear(); error = "OpenSpool record exceeds the tag's writable NDEF capacity."; return false;
    }
    return true;
}
}  // namespace type2

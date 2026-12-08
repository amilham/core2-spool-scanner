// SPDX-License-Identifier: GPL-3.0-only
#include "Registration.h"

#include <ArduinoJson.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
bool text(JsonVariantConst value, size_t maximum, bool required = false) {
    if (value.isNull()) return !required;
    if (!value.is<const char*>()) return false;
    const std::string s = value.as<std::string>();
    return (!required || !s.empty()) && s.size() <= maximum &&
        std::all_of(s.begin(), s.end(), [](unsigned char c) { return c >= 32 && c != 127; });
}
bool number(JsonVariantConst value, double low, double high) {
    if (value.isNull()) return true;
    if (!value.is<double>() || value.is<bool>()) return false;
    const double n = value.as<double>();
    return std::isfinite(n) && n >= low && n <= high;
}
bool hex(const std::string& s) {
    return std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); });
}
}

bool prepareRegistration(const std::string& capture, const std::string& payload,
                         std::string& record, std::string& openSpoolJson,
                         bool& writeTag, std::string& error) {
    record.clear(); openSpoolJson.clear(); error.clear(); writeTag = false;
    JsonDocument observed, registration;
    if (capture.empty() || capture.size() > 16384 || payload.empty() || payload.size() > 8192 ||
        deserializeJson(observed, capture) || deserializeJson(registration, payload) ||
        !registration.is<JsonObject>() || registration["schema_version"].as<int>() != 1 ||
        observed["schema_version"].as<int>() != 2 || std::strcmp(observed["transport"] | "", "nfc_type2") != 0) {
        error = "Registration needs schema 1 details and a recent Type 2 tag capture."; return false;
    }
    const char* allowed[] = {"schema_version", "tag_uid", "brand", "name", "material_type", "color_name", "color_rgba",
        "nominal_weight_g", "diameter_mm", "manufacturer_serial", "manufacturer_sku", "batch", "verification_code",
        "hotend_min_c", "hotend_max_c", "write_tag"};
    for (JsonPairConst pair : registration.as<JsonObjectConst>()) {
        bool found = false;
        for (const char* key : allowed) if (std::strcmp(key, pair.key().c_str()) == 0) { found = true; break; }
        if (!found) { error = std::string("Registration field needs correction: ") + pair.key().c_str(); return false; }
    }
    const std::string uid = registration["tag_uid"] | "";
    if ((uid.size() != 8 && uid.size() != 14 && uid.size() != 20) || !hex(uid) ||
        uid != (observed["tag_uid"] | "") || ("UID_" + uid) != (observed["spool_id"] | "") ||
        observed["tag_uids"].size() != 1 || uid != (observed["tag_uids"][0] | "")) {
        error = "Registration UID must match the most recently captured tag."; return false;
    }
    if (!(observed["capture_complete"] | false) && !observed["registration"].is<JsonObject>()) {
        error = "Lift and rescan the sticker to complete its capture before registration."; return false;
    }
    const std::string format = observed["format"] | "unknown";
    if (format != "unknown" && (observed["needs_registration"] | false) && !observed["registration"].is<JsonObject>()) {
        error = "This manufacturer format needs a complete valid rescan before registration."; return false;
    }
    if (!text(registration["brand"], 48, true) || !text(registration["name"], 100, true) ||
        !text(registration["material_type"], 40, true) || !text(registration["color_name"], 80) ||
        !text(registration["manufacturer_serial"], 100) || !text(registration["manufacturer_sku"], 100) ||
        !text(registration["batch"], 100) || !text(registration["verification_code"], 160) ||
        !number(registration["nominal_weight_g"], 1, 100000) || !number(registration["diameter_mm"], 0.5, 4.0) ||
        !number(registration["hotend_min_c"], 0, 500) || !number(registration["hotend_max_c"], 0, 500) ||
        (!registration["write_tag"].isNull() && !registration["write_tag"].is<bool>())) {
        error = "Check the registration's names, numbers and field lengths."; return false;
    }
    if (!registration["hotend_min_c"].isNull() && !registration["hotend_max_c"].isNull() &&
        registration["hotend_min_c"].as<double>() > registration["hotend_max_c"].as<double>()) {
        error = "The nozzle temperature range needs a minimum at or below its maximum."; return false;
    }
    if (!registration["color_rgba"].isNull()) {
        const std::string color = registration["color_rgba"] | "";
        if ((color.size() != 7 && color.size() != 9) || color[0] != '#' || !hex(color.substr(1))) {
            error = "Color must use uppercase #RRGGBB or #RRGGBBAA."; return false;
        }
        if (color.size() == 7) registration["color_rgba"] = color + "FF";
    }
    writeTag = registration["write_tag"] | false;
    registration.remove("write_tag");
    observed.remove("candidate_age_ms");
    observed.remove("can_register");
    observed["registration"].set(registration.as<JsonObjectConst>());
    for (JsonPairConst pair : registration.as<JsonObjectConst>()) {
        const std::string key = pair.key().c_str();
        if (key == "schema_version" || key == "tag_uid") continue;
        observed[key].set(pair.value());
    }
    observed["detailed_type"].set(registration["name"]);
    observed["metadata_source"] = "owner_registration";
    observed["needs_registration"] = false;
    if (!registration["nominal_weight_g"].isNull()) observed["weight_g"].set(registration["nominal_weight_g"]);
    if (!registration["batch"].isNull()) observed["manufacturer_batch"].set(registration["batch"]);
    observed["remaining_weight_g"] = nullptr;
    if (observed.overflowed()) { error = "Registration exceeds available memory."; return false; }
    serializeJson(observed, record);
    if (record.size() > 16384) { error = "Registered record exceeds the storage limit."; return false; }
    if (writeTag) {
        JsonDocument ndef;
        ndef["protocol"] = "openspool";
        ndef["version"] = "1.0";
        ndef["type"].set(registration["material_type"]);
        ndef["brand"].set(registration["brand"]);
        ndef["name"].set(registration["name"]);
        ndef["spool_id"] = "UID_" + uid;
        const std::string color = registration["color_rgba"] | "";
        if (!color.empty()) ndef["color_hex"] = color.substr(1, 6);
        for (const char* key : {"manufacturer_serial", "manufacturer_sku", "batch", "verification_code", "color_name", "nominal_weight_g", "diameter_mm"})
            if (!registration[key].isNull()) ndef[key].set(registration[key]);
        if (!registration["hotend_min_c"].isNull()) ndef["min_temp"] = std::to_string(registration["hotend_min_c"].as<int>());
        if (!registration["hotend_max_c"].isNull()) ndef["max_temp"] = std::to_string(registration["hotend_max_c"].as<int>());
        serializeJson(ndef, openSpoolJson);
    }
    return true;
}

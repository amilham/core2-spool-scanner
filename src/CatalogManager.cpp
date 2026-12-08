// SPDX-License-Identifier: GPL-3.0-only
#include "CatalogManager.h"

#include <LittleFS.h>
#include <bambu_filaments.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>

#if defined(ARDUINO_ARCH_ESP32)
#include <esp_heap_caps.h>
#include <mbedtls/sha256.h>
#else
#include <openssl/sha.h>
#endif

void* CatalogAllocator::allocate(size_t size) {
#if defined(ARDUINO_ARCH_ESP32)
    if (void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) return p;
#endif
    return std::malloc(size);
}
void CatalogAllocator::deallocate(void* pointer) { std::free(pointer); }
void* CatalogAllocator::reallocate(void* pointer, size_t size) {
    if (size == 0) { std::free(pointer); return nullptr; }
#if defined(ARDUINO_ARCH_ESP32)
    if (void* p = heap_caps_realloc(pointer, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) return p;
#endif
    return std::realloc(pointer, size);
}

namespace {
constexpr const char* kDirectory = "/catalog";
const char* kDataPaths[] = {"/catalog/a.json", "/catalog/b.json"};
const char* kCommitPaths[] = {"/catalog/a.commit", "/catalog/b.commit"};
struct NativeColor {
    const char* brand;
    const char* material;
    const char* variant;
    const char* rgba;
    const char* color;
};
// Exact identifiers/colors from the pinned OpenRFID fixture corpus. Matching
// includes RGBA because ELEGOO's family/subtype codes span several colors.
constexpr NativeColor kNativeColors[] = {
    {"ELEGOO", "00", "0000", "#747C7EFF", "Grey"},
    {"ELEGOO", "00", "0000", "#FF0000FF", "Red"},
    {"ELEGOO", "00", "0000", "#106DD7FF", "Dark Blue"},
    {"SUNLU", "954B", "E945086E", "#3E2B2EFF", "Roasted Chestnut"},
    {"ELEGOO", "954B", "FFFFFFFF", "#BCBCBCFF", "Grey"},
};

std::string str(JsonVariantConst value) {
    return value.is<const char*>() ? value.as<std::string>() : std::string();
}
bool textField(JsonVariantConst value, size_t maximum, bool required = true) {
    if (value.isNull()) return !required;
    if (!value.is<const char*>()) return false;
    const std::string text = value.as<std::string>();
    if ((required && text.empty()) || text.size() > maximum) return false;
    return std::all_of(text.begin(), text.end(), [](unsigned char c) { return c >= 32 && c != 127; });
}
bool validVersion(const std::string& text) {
    return !text.empty() && text.size() <= 32 &&
        std::all_of(text.begin(), text.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        });
}
bool validColor(JsonVariantConst value) {
    if (value.isNull()) return true;
    const std::string color = str(value);
    return color.size() == 9 && color[0] == '#' && std::all_of(color.begin() + 1, color.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F');
    });
}
bool validate(JsonDocument& document, std::string& error) {
    if (!document.is<JsonObject>() || !document["schema_version"].is<unsigned>() ||
        document["schema_version"].as<unsigned>() != 1 || !validVersion(str(document["version"])) ||
        !document["entries"].is<JsonArray>() || document["entries"].size() > CatalogManager::kMaxEntries) {
        error = "Catalog requires schema 1, a version and at most 2,048 entries."; return false;
    }
    size_t index = 0;
    for (JsonVariantConst value : document["entries"].as<JsonArrayConst>()) {
        if (!value.is<JsonObjectConst>() || !textField(value["brand"], 48) ||
            !textField(value["material_id"], 48) || !textField(value["variant_id"], 64) ||
            !textField(value["color_name"], 80, false) || !textField(value["filament_code"], 40, false) ||
            !textField(value["product_name"], 100, false) || !textField(value["source"], 240, false) || !validColor(value["color_rgba"]) ||
            (str(value["color_name"]).empty() && str(value["filament_code"]).empty() && str(value["product_name"]).empty())) {
            error = "Catalog entry has invalid identifiers or descriptive fields."; return false;
        }
        // Bounded pairwise comparison avoids a second heap-heavy index during
        // validation. Runtime documents live in PSRAM on the Core2.
        size_t priorIndex = 0;
        for (JsonObjectConst prior : document["entries"].as<JsonArrayConst>()) {
            if (priorIndex++ == index) break;
            if (std::strcmp(prior["brand"] | "", value["brand"] | "") == 0 &&
                std::strcmp(prior["material_id"] | "", value["material_id"] | "") == 0 &&
                std::strcmp(prior["variant_id"] | "", value["variant_id"] | "") == 0 &&
                std::strcmp(prior["color_rgba"] | "", value["color_rgba"] | "") == 0) {
                error = "Catalog contains a duplicate brand/material/variant/color key."; return false;
            }
        }
        ++index;
    }
    if (document.overflowed()) { error = "Catalog exceeds available memory."; return false; }
    return true;
}
std::string digest(const std::string& bytes) {
    uint8_t hash[32];
#if defined(ARDUINO_ARCH_ESP32)
    if (mbedtls_sha256_ret(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), hash, 0) != 0) return {};
#else
    if (!SHA256(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), hash)) return {};
#endif
    const char* digits = "0123456789abcdef";
    std::string hex(64, '0');
    for (size_t i = 0; i < sizeof(hash); ++i) { hex[2 * i] = digits[hash[i] >> 4]; hex[2 * i + 1] = digits[hash[i] & 15]; }
    return hex;
}
bool readFile(const char* path, size_t maximum, std::string& bytes) {
    bytes.clear();
    File file = LittleFS.open(path, FILE_READ);
    if (!file || file.size() == 0 || file.size() > maximum) { file.close(); return false; }
    bytes.resize(file.size());
    const size_t count = file.read(reinterpret_cast<uint8_t*>(&bytes[0]), bytes.size());
    file.close();
    if (count != bytes.size()) { bytes.clear(); return false; }
    return true;
}
bool atomicWrite(const char* path, const std::string& bytes, std::string& error) {
    const std::string temporary = std::string(path) + ".tmp";
    const size_t total = LittleFS.totalBytes(), used = LittleFS.usedBytes();
    if (used > total || total - used < bytes.size() + 8192) {
        error = "Storage needs free space for a catalog update."; return false;
    }
    File file = LittleFS.open(temporary.c_str(), FILE_WRITE);
    if (!file) { error = "Catalog temporary file could not be opened."; return false; }
    const size_t written = file.write(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    file.flush(); file.close();
    std::string check;
    if (written != bytes.size() || !readFile(temporary.c_str(), CatalogManager::kMaxBytes, check) || check != bytes) {
        LittleFS.remove(temporary.c_str()); error = "Catalog write verification failed; the active catalog is retained."; return false;
    }
    if (!LittleFS.rename(temporary.c_str(), path)) {
        LittleFS.remove(temporary.c_str()); error = "Catalog activation needs retry; the active catalog is retained."; return false;
    }
    return true;
}
}  // namespace

CatalogManager::CatalogManager() : active_(&allocator_) {}

bool CatalogManager::begin(std::string& warning) {
    warning.clear(); active_.clear(); active_slot_ = -1; generation_ = 0; active_hash_.clear();
    if (!LittleFS.exists(kDirectory) && !LittleFS.mkdir(kDirectory)) {
        warning = "Catalog storage needs attention; using the embedded catalog."; return true;
    }
    bool invalidSlot = false;
    for (int slot = 0; slot < 2; ++slot) {
        if (!LittleFS.exists(kCommitPaths[slot])) continue;
        std::string commitBytes, dataBytes, validation;
        JsonDocument commit, candidate(&allocator_);
        if (!readFile(kCommitPaths[slot], 1024, commitBytes) || deserializeJson(commit, commitBytes) ||
            !commit["generation"].is<uint32_t>() || commit["generation"].as<uint32_t>() == 0 ||
            !readFile(kDataPaths[slot], kMaxBytes, dataBytes) || str(commit["sha256"]) != digest(dataBytes) ||
            deserializeJson(candidate, dataBytes) || !validate(candidate, validation) ||
            str(commit["version"]) != str(candidate["version"])) {
            invalidSlot = true; continue;
        }
        const uint32_t generation = commit["generation"];
        if (generation > generation_) {
            swap(active_, candidate); active_slot_ = slot; generation_ = generation; active_hash_ = str(commit["sha256"]);
        }
    }
    if (invalidSlot) warning = "Recovered the last valid catalog; incomplete or damaged slot ignored.";
    return true;
}

bool CatalogManager::install(const std::string& stagedPath, std::string& error) {
    error.clear();
    std::string bytes;
    JsonDocument candidate(&allocator_);
    if (!readFile(stagedPath.c_str(), kMaxBytes, bytes) || deserializeJson(candidate, bytes) || !validate(candidate, error)) {
        if (error.empty()) error = "Catalog payload is incomplete or malformed.";
        return false;
    }
    const std::string hash = digest(bytes);
    if (hash.empty()) { error = "Catalog hash calculation failed."; return false; }
    if (active_slot_ >= 0 && hash == active_hash_) return true;
    if (active_slot_ >= 0 && str(candidate["version"]) == version()) {
        error = "Changed catalog contents need a new version."; return false;
    }
    if (generation_ == std::numeric_limits<uint32_t>::max()) { error = "Catalog generation limit reached."; return false; }
    if (!LittleFS.exists(kDirectory) && !LittleFS.mkdir(kDirectory)) { error = "Catalog storage needs attention."; return false; }
    const int target = active_slot_ == 0 ? 1 : 0;
    if (!atomicWrite(kDataPaths[target], bytes, error)) return false;
    JsonDocument commit;
    commit["generation"] = generation_ + 1;
    commit["version"].set(candidate["version"]);
    commit["sha256"] = hash;
    std::string commitBytes; serializeJson(commit, commitBytes);
    if (!atomicWrite(kCommitPaths[target], commitBytes, error)) return false;
    swap(active_, candidate); active_slot_ = target; ++generation_; active_hash_ = hash;
    return true;
}

std::string CatalogManager::version() const {
    return active_slot_ >= 0 ? str(active_["version"]) : kEmbeddedVersion;
}
size_t CatalogManager::entryCount() const {
    return active_slot_ >= 0 ? active_["entries"].size() :
        sizeof(bambu_filament_table) / sizeof(bambu_filament_table[0]) + sizeof(kNativeColors) / sizeof(kNativeColors[0]);
}

bool CatalogManager::enrich(std::string& record, std::string& error) const {
    error.clear();
    JsonDocument document;
    if (record.size() > 32768 || deserializeJson(document, record) || !document.is<JsonObject>()) {
        error = "Spool metadata could not be read."; return false;
    }
    const bool bambu = document["schema_version"].as<unsigned>() == 1;
    if (bambu) document["brand"] = "Bambu Lab";
    const std::string brand = str(document["brand"]), material = str(document["material_id"]), variant = str(document["variant_id"]);
    document["catalog_release_version"] = version();
    document["catalog_version"] = nullptr;
    document["catalog_source"] = nullptr;
    document.remove("catalog_product_name");
    document.remove("catalog_provenance");
    // Registered descriptions are explicitly supplied by the owner and remain
    // independent of catalog interpretations of native manufacturer formats.
    if (document["registration"].is<JsonObject>()) {
        document["catalog_source"] = "owner_registration";
    } else {
        if (bambu) {
            document["color_name"] = nullptr; document["filament_code"] = nullptr;
            if (const BambuFilamentInfo* match = bambu_lookup_filament(variant.c_str())) {
                document["color_name"] = match->color_name;
                document["filament_code"] = match->filament_code;
                document["catalog_version"] = kEmbeddedVersion;
                document["catalog_source"] = "embedded";
            }
        }
        for (const NativeColor& native : kNativeColors) {
            if (brand == native.brand && material == native.material && variant == native.variant && str(document["color_rgba"]) == native.rgba) {
                document["color_name"] = native.color;
                document["catalog_source"] = "embedded";
                document["catalog_version"] = kEmbeddedVersion;
                break;
            }
        }
        JsonObjectConst selected;
        for (JsonObjectConst entry : active_["entries"].as<JsonArrayConst>()) {
            if (str(entry["brand"]) != brand || str(entry["material_id"]) != material || str(entry["variant_id"]) != variant) continue;
            if (!entry["color_rgba"].isNull() && str(entry["color_rgba"]) != str(document["color_rgba"])) continue;
            if (selected.isNull() || !entry["color_rgba"].isNull()) selected = entry;
        }
        if (!selected.isNull()) {
            const JsonObjectConst entry = selected;
            for (const char* field : {"color_name", "filament_code"}) {
                for (JsonPairConst pair : entry) if (std::strcmp(pair.key().c_str(), field) == 0) document[field].set(pair.value());
            }
            if (!entry["product_name"].isNull()) document["catalog_product_name"].set(entry["product_name"]);
            if (!entry["source"].isNull()) document["catalog_provenance"].set(entry["source"]);
            document["catalog_version"] = version();
            document["catalog_source"] = "runtime";
        }
    }
    if (document.overflowed()) { error = "Memory is low while resolving spool metadata."; return false; }
    record.clear(); serializeJson(document, record);
    if (record.size() > 32768) { error = "Enriched spool record exceeds the export limit."; return false; }
    return true;
}

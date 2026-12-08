// SPDX-License-Identifier: GPL-3.0-only
#include "Inventory.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>

namespace {
constexpr size_t kMaxSpools = 1000;
constexpr size_t kMaxRecordBytes = 16384;
constexpr const char* kDirectory = "/spools";

bool isHex(const std::string& value) {
    return !value.empty() && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F');
    });
}
bool validUid(const std::string& uid) {
    return (uid.size() == 8 || uid.size() == 14 || uid.size() == 20) && isHex(uid);
}
bool provisionalId(const std::string& id) { return id.compare(0, 4, "UID_") == 0; }
bool validId(const std::string& id) {
    return (id.size() == 32 && isHex(id)) || (provisionalId(id) && validUid(id.substr(4)));
}
std::string pathFor(const std::string& id) { return std::string(kDirectory) + "/" + id + ".json"; }
std::string jsonString(JsonVariantConst value) {
    const char* text = value.as<const char*>();
    return text ? std::string(text) : std::string();
}
void appendUid(std::vector<std::string>& values, const std::string& uid) {
    if (validUid(uid) && std::find(values.begin(), values.end(), uid) == values.end()) values.push_back(uid);
}
void collectUids(JsonVariantConst value, std::vector<std::string>& values) {
    for (JsonVariantConst uid : value.as<JsonArrayConst>()) appendUid(values, jsonString(uid));
}
uint32_t scanCount(JsonVariantConst value) { return value.is<uint32_t>() ? value.as<uint32_t>() : 0; }
uint32_t addScans(uint32_t a, uint32_t b) {
    const uint64_t sum = static_cast<uint64_t>(a) + b;
    return sum > std::numeric_limits<uint32_t>::max() ? std::numeric_limits<uint32_t>::max() : static_cast<uint32_t>(sum);
}
bool maskOf(JsonVariantConst value, uint64_t& mask) {
    const std::string text = jsonString(value);
    if (text.size() != 16 || !isHex(text)) return false;
    mask = 0;
    for (char c : text) mask = (mask << 4) | static_cast<unsigned>(c <= '9' ? c - '0' : c - 'A' + 10);
    return true;
}

// One directory open; an I/O failure remains distinct from an empty inventory.
bool physicalIds(std::vector<std::string>& ids, std::string& error) {
    ids.clear();
    File directory = LittleFS.open(kDirectory);
    if (!directory || !directory.isDirectory()) { error = "Storage folder could not be opened."; return false; }
    for (;;) {
        errno = 0;
        File entry = directory.openNextFile();
        const int enumerationError = errno;
        if (!entry) {
            if (enumerationError != 0) {
                directory.close(); ids.clear(); error = "Storage folder enumeration was interrupted."; return false;
            }
            break;
        }
        if (!entry.isDirectory()) {
            std::string name(entry.name());
            const size_t slash = name.find_last_of('/');
            if (slash != std::string::npos) name.erase(0, slash + 1);
            if (name.size() > 5 && name.compare(name.size() - 5, 5, ".json") == 0) {
                name.resize(name.size() - 5);
                if (validId(name)) ids.push_back(name);
            }
        }
        entry.close();
    }
    directory.close();
    std::sort(ids.begin(), ids.end());
    return true;
}

int fieldBlock(const std::string& path) {
    if (path == "material_id" || path == "variant_id" || path == "color_name" || path == "filament_code") return 1;
    if (path == "material_type") return 2;
    if (path == "detailed_type") return 4;
    if (path == "color_rgba" || path == "nominal_weight_g" || path == "diameter_mm") return 5;
    if (path == "drying_temperature_c" || path == "drying_hours" || path == "hotend_min_c" || path == "hotend_max_c" ||
        path == "experimental.bed_temperature_type" || path == "experimental.bed_temperature_c") return 6;
    if (path == "experimental.nozzle_diameter_mm" || path == "experimental.nozzle_diameter_raw_hex") return 8;
    if (path == "tray_id") return 9;
    if (path == "experimental.spool_width_mm" || path == "experimental.spool_width_raw") return 10;
    if (path == "production_date" || path == "production_date_raw") return 12;
    if (path == "production_code") return 13;
    if (path == "experimental.filament_length_m") return 14;
    if (path == "color_count" || path == "secondary_color_rgba") return 16;
    return -1;
}
bool managedField(const std::string& path) {
    return path == "scan_count" || path == "observed_complete_once" || path == "merged_provisionals" ||
           path == "metadata_sources" || path == "raw_blocks_uid" || path == "inventory_version" ||
           path == "retained_provisional_ids";
}

// Retain the block that supplied decoded metadata independently of the latest
// raw capture. Opposite-side tags and partial reads keep explicit provenance.
void seedSources(JsonDocument& document, const std::string& uid) {
    uint64_t mask = 0;
    if (!maskOf(document["block_read_mask"], mask)) return;
    const unsigned blocks[] = {1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, 16};
    for (unsigned block : blocks) {
        if (!(mask & (UINT64_C(1) << block))) continue;
        if (block == 9 && document["tray_id"].isNull()) continue;
        const std::string key = std::to_string(block);
        if (document["metadata_sources"][key].is<JsonObject>()) continue;
        const std::string raw = jsonString(document["raw_blocks"][block]);
        if (raw.size() != 32 || !isHex(raw)) continue;
        JsonObject source = document["metadata_sources"][key].to<JsonObject>();
        source["tag_uid"] = uid;
        source["block_hex"] = raw;
        if (!document["decoder_version"].isNull()) source["decoder_version"].set(document["decoder_version"]);
    }
}

// Current read: overwrite interpretations, including null, when their block was
// read. Historical enrichment: canonical values and known blocks take priority.
void mergeObject(JsonObject destination, JsonObjectConst source, uint64_t mask,
                 bool historical, JsonObjectConst existingSources, const std::string& prefix = "") {
    for (JsonPairConst item : source) {
        const std::string path = prefix + item.key().c_str();
        if (managedField(path)) continue;
        const int block = fieldBlock(path);
        if (historical) {
            if (block >= 0 && existingSources[std::to_string(block)].is<JsonObjectConst>()) continue;
            if (!item.value().is<JsonObjectConst>() && !destination[item.key()].isNull()) continue;
        } else if (block >= 0 && !(mask & (UINT64_C(1) << block))) {
            if (destination[item.key()].isNull()) destination[item.key()] = nullptr;
            continue;
        }
        if (item.value().is<JsonObjectConst>()) {
            JsonObject child = destination[item.key()].is<JsonObject>()
                ? destination[item.key()].as<JsonObject>() : destination[item.key()].to<JsonObject>();
            mergeObject(child, item.value().as<JsonObjectConst>(), mask, historical, existingSources, path + ".");
        } else destination[item.key()].set(item.value());
    }
}
void copySources(JsonDocument& destination, JsonDocument& source, bool historical) {
    for (JsonPairConst item : source["metadata_sources"].as<JsonObjectConst>()) {
        if (historical && destination["metadata_sources"][item.key()].is<JsonObject>()) continue;
        destination["metadata_sources"][item.key()].set(item.value());
    }
}
void setAliases(JsonDocument& document, const std::vector<std::string>& uids) {
    JsonArray aliases = document["tag_uids"].to<JsonArray>();
    for (const std::string& uid : uids) aliases.add(uid);
}

bool commitRecord(const std::string& id, JsonDocument& document, std::string& error) {
    document.remove("retained_provisional_ids"); // Computed from current filesystem state.
    if (document.overflowed()) { error = "Memory is low. Restart the scanner and retry."; return false; }
    std::string encoded;
    serializeJson(document, encoded);
    const size_t total = LittleFS.totalBytes(), used = LittleFS.usedBytes();
    if (encoded.empty() || encoded.size() > kMaxRecordBytes || used > total || total - used < encoded.size() + 8192) {
        error = "Storage needs free space for a complete saved record."; return false;
    }
    const std::string finalPath = pathFor(id), temporaryPath = finalPath + ".tmp";
    File file = LittleFS.open(temporaryPath.c_str(), FILE_WRITE);
    if (!file) { error = "Storage could not open a temporary record."; return false; }
    const size_t written = file.write(reinterpret_cast<const uint8_t*>(encoded.data()), encoded.size());
    file.flush(); file.close();
    bool verified = written == encoded.size();
    // Arduino flush/close expose no status: reopen and verify before replacement.
    File check = LittleFS.open(temporaryPath.c_str(), FILE_READ);
    verified = verified && check && check.size() == encoded.size();
    uint8_t buffer[128];
    for (size_t offset = 0; verified && offset < encoded.size();) {
        const size_t chunk = std::min(sizeof(buffer), encoded.size() - offset);
        const size_t received = check.read(buffer, chunk);
        verified = received == chunk && std::memcmp(buffer, encoded.data() + offset, chunk) == 0;
        offset += chunk;
    }
    check.close();
    if (!verified) {
        LittleFS.remove(temporaryPath.c_str());
        error = "Storage write verification failed. The earlier record is retained."; return false;
    }
    // LittleFS rename replaces the destination as one filesystem operation.
    if (!LittleFS.rename(temporaryPath.c_str(), finalPath.c_str())) {
        LittleFS.remove(temporaryPath.c_str());
        error = "Storage could not commit the record. The earlier record is retained."; return false;
    }
    return true;
}

struct ProvisionalOwner {
    std::string canonical;
    bool imported = false;
    uint32_t importedScans = 0;
};
// Usual case: no UID_ records, so no JSON payloads are read by this function.
bool findOwners(const Inventory& inventory, const std::vector<std::string>& ids,
                std::map<std::string, ProvisionalOwner>& owners, std::string& error) {
    owners.clear();
    for (const std::string& id : ids) if (provisionalId(id)) owners.emplace(id, ProvisionalOwner{});
    if (owners.empty()) return true;
    for (const std::string& id : ids) {
        if (provisionalId(id)) continue;
        std::string json;
        if (!inventory.readRecord(id, json, error)) return false;
        JsonDocument record;
        if (deserializeJson(record, json)) { error = "Saved identity needs recovery."; return false; }
        std::vector<std::string> uids;
        collectUids(record["tag_uids"], uids);
        for (const std::string& uid : uids) {
            auto found = owners.find("UID_" + uid);
            if (found == owners.end()) continue;
            // Type 2 records have permanent UID identity and never participate
            // in Bambu's provisional-to-tray promotion.
            std::string provisionalJson;
            if (!inventory.readRecord(found->first, provisionalJson, error)) return false;
            JsonDocument provisional;
            if (deserializeJson(provisional, provisionalJson)) { error = "Saved identity needs recovery."; return false; }
            if (provisional["schema_version"].as<int>() != 1) continue;
            ProvisionalOwner& owner = found->second;
            if (!owner.canonical.empty() && owner.canonical != id) {
                error = "A provisional tag UID matches multiple tray identities. Rescan with the tray ID readable."; return false;
            }
            owner.canonical = id;
            JsonVariantConst imported = record["merged_provisionals"][found->first];
            owner.imported = imported.is<uint32_t>();
            owner.importedScans = scanCount(imported);
        }
    }
    return true;
}

bool importProvisionals(const Inventory& inventory, JsonDocument& record,
                        std::vector<std::string>& uids, std::vector<std::string>& retired,
                        bool& changed, std::string& error) {
    changed = false;
    if (!record.is<JsonObject>()) record.to<JsonObject>();
    const std::string previousUid = jsonString(record["raw_blocks_uid"]);
    if (!previousUid.empty()) seedSources(record, previousUid);
    for (size_t index = 0; index < uids.size(); ++index) {
        if (uids.size() > 32) { error = "Spool record exceeds the supported tag-alias count."; return false; }
        const std::string id = "UID_" + uids[index];
        if (!LittleFS.exists(pathFor(id).c_str())) continue;
        std::string json;
        if (!inventory.readRecord(id, json, error)) return false;
        JsonDocument provisional;
        if (deserializeJson(provisional, json)) { error = "Provisional record needs recovery."; return false; }
        if (provisional["schema_version"].as<int>() != 1) continue;
        const size_t aliasCount = uids.size();
        collectUids(provisional["tag_uids"], uids);
        changed = changed || uids.size() != aliasCount;
        const uint32_t scans = scanCount(provisional["scan_count"]);
        JsonVariantConst marker = record["merged_provisionals"][id];
        const uint32_t imported = scanCount(marker);
        if (!marker.is<uint32_t>() || scans > imported) {
            std::string sourceUid = jsonString(provisional["raw_blocks_uid"]);
            if (sourceUid.empty()) sourceUid = id.substr(4);
            seedSources(provisional, sourceUid);
            mergeObject(record.as<JsonObject>(), provisional.as<JsonObjectConst>(), 0, true,
                        record["metadata_sources"].as<JsonObjectConst>());
            copySources(record, provisional, true);
            record["scan_count"] = addScans(scanCount(record["scan_count"]), scans > imported ? scans - imported : 0);
            record["observed_complete_once"] = (record["observed_complete_once"] | false) ||
                (provisional["observed_complete_once"] | false) || (provisional["capture_complete"] | false);
            record["merged_provisionals"][id] = std::max(scans, imported);
            changed = true;
        }
        retired.push_back(id);
    }
    if (uids.size() > 32 || record.overflowed()) { error = "Spool history exceeds memory or the tag-alias limit."; return false; }
    return true;
}
void cleanupImported(const std::vector<std::string>& retired) {
    // Failed removals remain covered by committed import tombstones. Snapshots
    // suppress those duplicates; readRecord reports retained_provisional_ids.
    for (const std::string& id : retired) LittleFS.remove(pathFor(id).c_str());
}
}  // namespace

bool Inventory::begin(std::string& error) {
    error.clear(); ready_ = false; count_ = 0;
    if (!LittleFS.begin(false, "/littlefs", 8, "spiffs")) {
        error = "Storage needs setup or recovery. Use the on-screen setup action."; return false;
    }
    if (!LittleFS.exists(kDirectory) && !LittleFS.mkdir(kDirectory)) { error = "Storage folder creation failed."; return false; }
    ready_ = true;
    if (!reconcilePromotions(error) || !recount(error)) { ready_ = false; return false; }
    return true;
}
bool Inventory::format(std::string& error) {
    error.clear(); ready_ = false; count_ = 0;
    LittleFS.end();
    if (!LittleFS.format()) { error = "Storage setup failed."; return false; }
    return begin(error);
}

bool Inventory::clear(std::string& error) {
    error.clear();
    if (!ready_) { error = "Complete storage setup before clearing inventory."; return false; }
    File directory = LittleFS.open(kDirectory);
    if (!directory || !directory.isDirectory()) { error = "Inventory folder needs recovery."; return false; }
    std::vector<std::string> paths;
    for (;;) {
        errno = 0;
        File entry = directory.openNextFile();
        const int ioError = errno;
        if (!entry) {
            if (ioError) { directory.close(); error = "Inventory enumeration needs retry."; return false; }
            break;
        }
        if (!entry.isDirectory()) {
            std::string name(entry.name());
            const size_t slash = name.find_last_of('/');
            if (slash != std::string::npos) name.erase(0, slash + 1);
            // Limit the operation to files in the inventory directory.
            if (!name.empty() && name.find('/') == std::string::npos) paths.push_back(std::string(kDirectory) + "/" + name);
        }
        entry.close();
    }
    directory.close();
    bool complete = true;
    for (const auto& path : paths) if (!LittleFS.remove(path.c_str())) complete = false;
    std::string recountError;
    const bool counted = recount(recountError);
    if (!complete || !counted) {
        error = "Inventory clearing was interrupted. Retry to clear the remaining records.";
        return false;
    }
    return true;
}

bool Inventory::snapshotIds(std::vector<std::string>& ids, std::string& error) const {
    ids.clear(); error.clear();
    if (!ready_) { error = "Storage is unavailable."; return false; }
    std::vector<std::string> physical;
    if (!physicalIds(physical, error)) return false;
    std::map<std::string, ProvisionalOwner> owners;
    if (!findOwners(*this, physical, owners, error)) return false;
    for (const std::string& id : physical) {
        const auto found = owners.find(id);
        if (found == owners.end() || found->second.canonical.empty()) { ids.push_back(id); continue; }
        std::string json;
        if (!readRecord(id, json, error)) { ids.clear(); return false; }
        JsonDocument provisional;
        if (deserializeJson(provisional, json) || !found->second.imported ||
            found->second.importedScans < scanCount(provisional["scan_count"])) {
            ids.clear(); error = "An unfinished spool promotion needs recovery. Restart or retry storage."; return false;
        }
        // This physical file was already imported into one canonical record.
    }
    return true;
}
std::vector<std::string> Inventory::listIds() const {
    std::vector<std::string> ids; std::string error;
    snapshotIds(ids, error);
    return ids;
}
bool Inventory::recount(std::string& error) {
    std::vector<std::string> ids;
    if (!snapshotIds(ids, error)) return false;
    count_ = ids.size();
    return true;
}
bool Inventory::reconcilePromotions(std::string& error) {
    std::vector<std::string> ids;
    if (!physicalIds(ids, error)) return false;
    std::map<std::string, ProvisionalOwner> owners;
    if (!findOwners(*this, ids, owners, error)) return false;
    std::vector<std::string> canonicals;
    for (const auto& entry : owners) {
        const std::string& id = entry.second.canonical;
        if (!id.empty() && std::find(canonicals.begin(), canonicals.end(), id) == canonicals.end()) canonicals.push_back(id);
    }
    for (const std::string& id : canonicals) {
        std::string json;
        if (!readRecord(id, json, error)) return false;
        JsonDocument record;
        if (deserializeJson(record, json)) { error = "Canonical spool record needs recovery."; return false; }
        std::vector<std::string> uids, retired;
        collectUids(record["tag_uids"], uids);
        bool changed = false;
        if (!importProvisionals(*this, record, uids, retired, changed, error)) return false;
        if (changed) {
            setAliases(record, uids);
            record["spool_id"] = id; record["tray_id"] = id; record["identity_source"] = "tray_id";
            if (!commitRecord(id, record, error)) return false;
        }
        cleanupImported(retired);
    }
    return true;
}

bool Inventory::readRecord(const std::string& id, std::string& json, std::string& error) const {
    json.clear(); error.clear();
    if (!ready_ || !validId(id)) { error = "Storage or spool identity is unavailable."; return false; }
    File file = LittleFS.open(pathFor(id).c_str(), FILE_READ);
    if (!file || file.size() == 0 || file.size() > kMaxRecordBytes) {
        error = "Saved spool record could not be opened: " + id; return false;
    }
    json.resize(file.size());
    const size_t received = file.read(reinterpret_cast<uint8_t*>(&json[0]), json.size());
    file.close();
    if (received != json.size()) { json.clear(); error = "Saved spool record read was incomplete: " + id; return false; }
    JsonDocument check;
    if (deserializeJson(check, json) || jsonString(check["spool_id"]) != id ||
        (check["schema_version"].as<int>() != 1 && check["schema_version"].as<int>() != 2)) {
        json.clear(); error = "Saved spool record needs recovery: " + id; return false;
    }
    check.remove("retained_provisional_ids");
    for (JsonPairConst item : check["merged_provisionals"].as<JsonObjectConst>()) {
        const std::string provisional = item.key().c_str();
        if (validId(provisional) && provisionalId(provisional) && LittleFS.exists(pathFor(provisional).c_str()))
            check["retained_provisional_ids"].add(provisional);
    }
    if (check.overflowed()) { json.clear(); error = "Memory is low while reading spool history."; return false; }
    json.clear(); serializeJson(check, json);
    if (json.size() > kMaxRecordBytes) { json.clear(); error = "Spool history exceeds the record size limit."; return false; }
    return true;
}

bool Inventory::save(const std::string& json, bool& added, std::string& error) {
    added = false; error.clear();
    if (!ready_) { error = "Complete storage setup before scanning."; return false; }
    JsonDocument incoming;
    if (json.empty() || json.size() > kMaxRecordBytes || deserializeJson(incoming, json)) {
        error = "Decoded spool record is invalid."; return false;
    }
    if (incoming["schema_version"].as<int>() == 2) return saveType2(json, true, added, error);
    std::string id = jsonString(incoming["spool_id"]);
    uint64_t mask = 0;
    if (!validId(id) || incoming["schema_version"].as<int>() != 1 || !maskOf(incoming["block_read_mask"], mask)) {
        error = "Decoded spool identity, schema or capture mask is invalid."; return false;
    }
    std::vector<std::string> uids;
    collectUids(incoming["tag_uids"], uids);
    if (uids.empty() || uids.size() > 32 || (provisionalId(id) && id != "UID_" + uids.front())) {
        error = "Decoded spool record needs a consistent tag UID."; return false;
    }
    const std::string capturedUid = uids.front();
    if (provisionalId(id)) {
        std::vector<std::string> candidates;
        if (!snapshotIds(candidates, error)) return false;
        std::string match;
        for (const std::string& candidate : candidates) {
            if (provisionalId(candidate)) continue;
            std::string candidateJson;
            if (!readRecord(candidate, candidateJson, error)) return false;
            JsonDocument saved;
            if (deserializeJson(saved, candidateJson)) { error = "Saved identity needs recovery."; return false; }
            std::vector<std::string> known;
            collectUids(saved["tag_uids"], known);
            if (std::find(known.begin(), known.end(), capturedUid) != known.end()) {
                if (!match.empty() && match != candidate) { error = "Tag UID matches multiple trays. Scan again with the tray ID readable."; return false; }
                match = candidate;
            }
        }
        if (!match.empty()) id = match;
    }
    const bool existed = LittleFS.exists(pathFor(id).c_str());
    JsonDocument previous;
    if (existed) {
        std::string oldJson;
        if (!readRecord(id, oldJson, error) || deserializeJson(previous, oldJson)) {
            if (error.empty()) error = "Saved spool record needs recovery.";
            return false;
        }
        if (previous["schema_version"].as<int>() != 1) {
            error = "This UID already belongs to a different tag format."; return false;
        }
        collectUids(previous["tag_uids"], uids);
        seedSources(previous, jsonString(previous["raw_blocks_uid"]));
    }
    std::vector<std::string> retired;
    bool imported = false;
    if (!provisionalId(id) && !importProvisionals(*this, previous, uids, retired, imported, error)) return false;
    if (uids.size() > 32) { error = "Spool record exceeds the supported tag-alias count."; return false; }
    if (!existed && retired.empty() && count_ >= kMaxSpools) {
        error = "Inventory is full (1,000 spools). Export before starting a new inventory."; return false;
    }
    const uint32_t oldScans = scanCount(previous["scan_count"]);
    const bool completeOnce = (previous["observed_complete_once"] | false) ||
        (previous["capture_complete"] | false) || (incoming["capture_complete"] | false);
    incoming.remove("metadata_sources");
    seedSources(incoming, capturedUid);
    JsonDocument merged;
    merged.set(previous.as<JsonVariantConst>());
    if (!merged.is<JsonObject>()) merged.to<JsonObject>();
    mergeObject(merged.as<JsonObject>(), incoming.as<JsonObjectConst>(), mask, false, JsonObjectConst());
    copySources(merged, incoming, false);
    merged["spool_id"] = id;
    merged["identity_source"] = provisionalId(id) ? "tag_uid" : "tray_id";
    if (provisionalId(id)) merged["tray_id"] = nullptr;
    else merged["tray_id"] = id;
    merged["scan_count"] = addScans(oldScans, 1);
    merged["observed_complete_once"] = completeOnce;
    merged["raw_blocks_uid"] = capturedUid;
    merged["inventory_version"] = 1;
    setAliases(merged, uids);
    if (!commitRecord(id, merged, error)) return false;
    cleanupImported(retired);
    added = !existed && retired.empty();
    if (!recount(error)) { error = "Spool saved; " + error; return false; }
    return true;
}

bool Inventory::registerTag(const std::string& json, bool& added, std::string& error) {
    return saveType2(json, false, added, error);
}

bool Inventory::saveType2(const std::string& json, bool countScan, bool& added, std::string& error) {
    added = false; error.clear();
    JsonDocument incoming;
    if (!ready_ || json.empty() || json.size() > kMaxRecordBytes || deserializeJson(incoming, json) ||
        incoming["schema_version"].as<int>() != 2) { error = "Type 2 spool record needs valid storage and schema 2."; return false; }
    const std::string id = jsonString(incoming["spool_id"]);
    std::vector<std::string> uids;
    collectUids(incoming["tag_uids"], uids);
    if (!validId(id) || !provisionalId(id) || uids.size() != 1 || id != "UID_" + uids.front()) {
        error = "Type 2 spool identity must match its physical tag UID."; return false;
    }
    const bool existed = LittleFS.exists(pathFor(id).c_str());
    JsonDocument previous;
    if (existed) {
        std::string old;
        if (!readRecord(id, old, error) || deserializeJson(previous, old)) return false;
        if (previous["schema_version"].as<int>() != 2) { error = "This UID already belongs to a different tag format."; return false; }
    } else if (count_ >= kMaxSpools) { error = "Inventory is full (1,000 spools). Export before starting a new inventory."; return false; }
    if (!countScan && !incoming["registration"].is<JsonObject>()) {
        error = "A registration needs owner-supplied spool details."; return false;
    }
    // Preserve known decoded metadata across partial captures while retaining
    // the latest raw pages and explicit completeness status.
    JsonDocument merged;
    merged.set(previous.as<JsonVariantConst>());
    if (!merged.is<JsonObject>()) merged.to<JsonObject>();
    for (JsonPairConst pair : incoming.as<JsonObjectConst>()) {
        const std::string key = pair.key().c_str();
        if (managedField(key)) continue;
        const bool captureFact = key.compare(0, 4, "raw_") == 0 || key == "capture_complete" ||
            key == "pages_read" || key == "tag_model" || key == "memory_capacity_source" ||
            key == "user_memory_bytes" || key == "needs_registration";
        if (!captureFact && pair.value().isNull() && !(incoming["capture_complete"] | false) && !merged[key].isNull()) continue;
        merged[key].set(pair.value());
    }
    if (countScan && previous["registration"].is<JsonObject>()) merged["registration"].set(previous["registration"]);
    if (merged["registration"].is<JsonObject>()) {
        JsonObjectConst registration = merged["registration"];
        for (const char* field : {"brand", "name", "material_type", "color_name", "color_rgba", "nominal_weight_g",
                                  "diameter_mm", "manufacturer_serial", "manufacturer_sku", "batch", "verification_code",
                                  "hotend_min_c", "hotend_max_c"}) {
            if (!registration[field].isNull()) merged[field].set(registration[field]);
        }
        if (!registration["name"].isNull()) merged["detailed_type"].set(registration["name"]);
        if (!registration["nominal_weight_g"].isNull()) merged["weight_g"].set(registration["nominal_weight_g"]);
        if (!registration["batch"].isNull()) merged["manufacturer_batch"].set(registration["batch"]);
        merged["metadata_source"] = "owner_registration";
        merged["needs_registration"] = false;
    }
    merged["spool_id"] = id;
    merged["tag_uid"] = uids.front();
    merged["identity_source"] = "tag_uid";
    merged["tray_id"] = nullptr;
    const uint32_t oldScans = scanCount(previous["scan_count"]);
    merged["scan_count"] = existed ? (countScan ? addScans(oldScans, 1) : oldScans) : 1;
    merged["observed_complete_once"] = (previous["observed_complete_once"] | false) ||
                                      (previous["capture_complete"] | false) || (incoming["capture_complete"] | false);
    merged["inventory_version"] = 2;
    if (countScan) merged["raw_capture_phase"] = "scan";
    setAliases(merged, uids);
    if (!commitRecord(id, merged, error)) return false;
    added = !existed;
    if (!recount(error)) { error = "Spool saved; " + error; return false; }
    return true;
}

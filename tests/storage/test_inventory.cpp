// SPDX-License-Identifier: GPL-3.0-only
#include "Inventory.h"
#include "LittleFS.h"
#include <ArduinoJson.h>
#include <iostream>
#include <cmath>
#include <limits>
#include <stdexcept>

LittleFSClass LittleFS;
static unsigned checks = 0;
static void require(bool value, const char* message) {
    ++checks;
    if (!value) throw std::runtime_error(message);
}

static std::string record(const std::string& id, const std::string& uid, bool complete = true) {
    JsonDocument doc;
    doc["schema_version"] = 1;
    doc["spool_id"] = id;
    doc["identity_source"] = id.rfind("UID_", 0) == 0 ? "tag_uid" : "tray_id";
    if (id.rfind("UID_", 0) == 0) doc["tray_id"] = nullptr;
    else doc["tray_id"] = id;
    doc["decoder_version"] = "0.1.0";
    doc["tag_uids"].to<JsonArray>().add(uid);
    doc["material_id"] = "GFA00";
    doc["variant_id"] = "A00-R3";
    doc["color_name"] = "Hot Pink";
    if (complete) doc["production_code"] = "20250721";
    else doc["production_code"] = nullptr;
    doc["capture_complete"] = complete;
    doc["nominal_weight_g"] = 1000;
    doc["remaining_weight_g"] = nullptr;
    const uint64_t mask = complete ? UINT64_C(0x7777777777777777) : UINT64_C(0x36);
    doc["block_read_mask"] = complete ? "7777777777777777" : "0000000000000036";
    JsonArray raw = doc["raw_blocks"].to<JsonArray>();
    for (unsigned block = 0; block < 64; ++block) {
        if (mask & (UINT64_C(1) << block)) {
            raw.add(block == 9 && id.size() == 32 ? id : "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
        } else raw.add(nullptr);
    }
    std::string out;
    serializeJson(doc, out);
    return out;
}

static JsonDocument read(Inventory& inventory, const std::string& id) {
    std::string output, error;
    require(inventory.readRecord(id, output, error), "readRecord failed");
    JsonDocument result;
    require(!deserializeJson(result, output), "saved JSON malformed");
    return result;
}

static std::string encode(JsonDocument& document) {
    std::string output;
    serializeJson(document, output);
    return output;
}

static JsonDocument capture(const std::string& id, const std::string& uid, uint64_t mask) {
    JsonDocument document;
    require(!deserializeJson(document, record(id, uid)), "capture fixture parse");
    const char* digits = "0123456789ABCDEF";
    std::string hex(16, '0');
    uint64_t remaining = mask;
    for (size_t i = 0; i < 16; ++i) { hex[15 - i] = digits[remaining & 15]; remaining >>= 4; }
    document["block_read_mask"] = hex;
    document["capture_complete"] = (mask & UINT64_C(0x7777777777777777)) == UINT64_C(0x7777777777777777);
    JsonArray raw = document["raw_blocks"].to<JsonArray>();
    for (unsigned block = 0; block < 64; ++block) {
        if (mask & (UINT64_C(1) << block)) raw.add(block == 9 && id.size() == 32 ? id : "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
        else raw.add(nullptr);
    }
    if (!(mask & (UINT64_C(1) << 13))) document["production_code"] = nullptr;
    return document;
}

static Inventory fresh(const std::filesystem::path& root) {
    static_cast<FsFaults&>(LittleFS) = FsFaults{};
    LittleFS.root = root;
    LittleFS.end();
    Inventory inventory;
    std::string error;
    require(inventory.format(error), "regression storage setup");
    return inventory;
}

static void regressions(const std::filesystem::path& root) {
    const uint64_t required = UINT64_C(0x36), trayMask = required | (UINT64_C(1) << 9);
    const uint64_t all = UINT64_C(0x7777777777777777);
    const std::string tray = "9C0DD508634743EA9EAF252E44358938";
    const std::string secondTray = "AEE8CB9EE9F54728934214526C535A70";
    const std::string thirdTray = "D185CD49F5B04C87AB4F1637A6C61399";
    const std::string a = "AAAAAAAA", b = "BBBBBBBB";
    std::string error, before, after;
    bool added = false;

    // A richer provisional capture enriches an existing canonical record.
    Inventory inventory = fresh(root / "promotion");
    JsonDocument canonical = capture(tray, b, trayMask);
    require(inventory.save(encode(canonical), added, error), "canonical partial save");
    JsonDocument provisional = capture("UID_" + a, a, all & ~(UINT64_C(1) << 9));
    provisional["production_code"] = "RICH-ONLY";
    provisional["experimental"]["nozzle_diameter_mm"] = 0.4;
    provisional["experimental"]["nozzle_diameter_raw_hex"] = "CDCCCC3E";
    require(inventory.save(encode(provisional), added, error), "richer provisional save");
    JsonDocument current = capture(tray, a, trayMask);
    require(inventory.save(encode(current), added, error) && !added, "existing canonical promotion");
    JsonDocument saved = read(inventory, tray);
    require(saved["production_code"].as<std::string>() == "RICH-ONLY", "promotion retains richer provisional text");
    require(std::abs(saved["experimental"]["nozzle_diameter_mm"].as<double>() - 0.4) < 0.000001, "promotion retains provisional nested data");
    require(saved["scan_count"].as<int>() == 3, "promotion sums separate scan histories");
    require(saved["merged_provisionals"]["UID_AAAAAAAA"].as<int>() == 1, "promotion import tombstone");
    require(saved["metadata_sources"]["13"]["tag_uid"].as<std::string>() == a, "retained metadata source UID");
    require(saved["raw_blocks"][13].isNull(), "latest partial raw block remains null");
    require(inventory.count() == 1, "promoted inventory logical count");
    require(inventory.save(encode(current), added, error), "repeat canonical save");
    require(read(inventory, tray)["scan_count"].as<int>() == 4, "retired history counted once");

    // Two provisional histories merge without resetting the accumulator.
    inventory = fresh(root / "two-provisionals");
    JsonDocument first = capture("UID_" + a, a, required | (UINT64_C(1) << 13));
    first["production_code"] = "FIRST-HISTORY";
    require(inventory.save(encode(first), added, error), "first provisional history");
    JsonDocument other = capture("UID_" + b, b, required | (UINT64_C(1) << 8));
    other["experimental"]["nozzle_diameter_mm"] = 0.6;
    other["experimental"]["nozzle_diameter_raw_hex"] = "9A99193F";
    require(inventory.save(encode(other), added, error), "second provisional history");
    current = capture(tray, a, trayMask);
    current["tag_uids"].add(b); // Synthetic combined alias observation exercises both imports.
    require(inventory.save(encode(current), added, error), "two provisional promotion");
    saved = read(inventory, tray);
    require(saved["production_code"].as<std::string>() == "FIRST-HISTORY", "first import survives second import");
    require(std::abs(saved["experimental"]["nozzle_diameter_mm"].as<double>() - 0.6) < 0.000001, "second import fills another block");
    require(saved["scan_count"].as<int>() == 3 && saved["merged_provisionals"].size() == 2, "two histories counted once each");
    require(inventory.count() == 1, "two provisional rows become one spool");

    // A known canonical source block wins over older provisional information.
    inventory = fresh(root / "canonical-priority");
    canonical = capture(tray, b, trayMask | (UINT64_C(1) << 13));
    canonical["production_code"] = "CANONICAL";
    require(inventory.save(encode(canonical), added, error), "canonical known field");
    require(inventory.save(encode(first), added, error), "conflicting older provisional field");
    current = capture(tray, a, trayMask);
    require(inventory.save(encode(current), added, error), "canonical-precedence promotion");
    saved = read(inventory, tray);
    require(saved["production_code"].as<std::string>() == "CANONICAL", "canonical field precedence");
    require(saved["metadata_sources"]["13"]["tag_uid"].as<std::string>() == b, "canonical provenance retained");

    // Null means unavailable when a block was missed, and a fresh result when read.
    inventory = fresh(root / "null-semantics");
    canonical = capture(tray, a, all);
    canonical["production_date"] = "2025-07-21T14:17";
    canonical["production_date_raw"] = "2025_07_21_14_17";
    canonical["color_count"] = 2;
    canonical["secondary_color_rgba"] = "#11223380";
    canonical["filament_code"] = "10204";
    canonical["experimental"]["nozzle_diameter_mm"] = 0.2;
    canonical["experimental"]["nozzle_diameter_raw_hex"] = "CDCC4C3E";
    canonical["raw_blocks"][8] = "000000000000000000000000CDCC4C3E";
    require(inventory.save(encode(canonical), added, error), "known optional fields");
    current = capture(tray, b, trayMask);
    current["production_date"] = nullptr;
    current["production_date_raw"] = nullptr;
    current["color_count"] = nullptr;
    current["secondary_color_rgba"] = nullptr;
    current["experimental"]["nozzle_diameter_mm"] = nullptr;
    current["experimental"]["nozzle_diameter_raw_hex"] = nullptr;
    require(inventory.save(encode(current), added, error), "missed optional blocks");
    saved = read(inventory, tray);
    require(std::abs(saved["experimental"]["nozzle_diameter_mm"].as<double>() - 0.2) < 0.000001, "unread nozzle retained");
    require(saved["production_date"].as<std::string>() == "2025-07-21T14:17", "unread date retained");
    require(saved["metadata_sources"]["8"]["tag_uid"].as<std::string>() == a, "retained block source remains prior tag");
    require(saved["metadata_sources"]["8"]["block_hex"].as<std::string>() == "000000000000000000000000CDCC4C3E", "retained source bytes");
    require(saved["raw_blocks_uid"].as<std::string>() == b && saved["raw_blocks"][8].isNull(), "latest raw capture stays separate");
    current = capture(tray, b, trayMask | (UINT64_C(1) << 8) | (UINT64_C(1) << 12) | (UINT64_C(1) << 16));
    current["experimental"]["nozzle_diameter_mm"] = nullptr;
    current["experimental"]["nozzle_diameter_raw_hex"] = "0000C07F";
    current["raw_blocks"][8] = "0000000000000000000000000000C07F";
    current["production_date"] = nullptr;
    current["production_date_raw"] = "2025_02_30_12_30";
    current["color_count"] = 1;
    current["secondary_color_rgba"] = nullptr;
    current["color_name"] = nullptr;
    current["filament_code"] = nullptr;
    require(inventory.save(encode(current), added, error), "observed null optional interpretations");
    saved = read(inventory, tray);
    require(saved["experimental"]["nozzle_diameter_mm"].isNull(), "NaN read clears stale nozzle interpretation");
    require(saved["experimental"]["nozzle_diameter_raw_hex"].as<std::string>() == "0000C07F", "new nozzle raw bytes retained");
    require(saved["production_date"].isNull() && saved["production_date_raw"].as<std::string>() == "2025_02_30_12_30", "invalid new date clears old formatted date");
    require(saved["color_count"].as<int>() == 1 && saved["secondary_color_rgba"].isNull(), "single-color capture clears previous second color");
    require(saved["color_name"].isNull() && saved["filament_code"].isNull(), "current catalog miss clears earlier enrichment");
    require(saved["metadata_sources"]["8"]["tag_uid"].as<std::string>() == b, "new nullable result has new block provenance");

    // Cleanup failure and a reset after canonical commit remain idempotent.
    inventory = fresh(root / "interrupted-cleanup");
    provisional = capture("UID_" + a, a, required | (UINT64_C(1) << 13));
    provisional["production_code"] = "PROVISIONAL";
    require(inventory.save(encode(provisional), added, error), "provisional before interrupted cleanup");
    require(inventory.save(encode(provisional), added, error), "second provisional observation");
    LittleFS.failRemovePaths.insert("/spools/UID_AAAAAAAA.json");
    current = capture(tray, a, trayMask);
    require(inventory.save(encode(current), added, error), "promotion with cleanup failure commits canonical");
    saved = read(inventory, tray);
    require(saved["scan_count"].as<int>() == 3 && saved["merged_provisionals"]["UID_AAAAAAAA"].as<int>() == 2, "import counter committed atomically");
    require(saved["retained_provisional_ids"][0].as<std::string>() == "UID_AAAAAAAA", "cleanup failure exported as metadata");
    require(inventory.count() == 1 && inventory.listIds().size() == 1, "retained provisional suppressed from logical inventory");
    Inventory reboot;
    require(reboot.begin(error) && reboot.count() == 1, "reboot tolerates retained imported provisional");
    require(read(reboot, tray)["scan_count"].as<int>() == 3, "reboot avoids recounting imported scans");
    require(reboot.save(encode(current), added, error), "next scan with retained provisional");
    require(read(reboot, tray)["scan_count"].as<int>() == 4, "next scan adds exactly one observation");
    JsonDocument retained = read(reboot, "UID_" + a);
    retained["scan_count"] = 3; // Simulate additional provisional history from an interrupted old version.
    { std::ofstream file(LittleFS.root / "spools" / "UID_AAAAAAAA.json"); file << encode(retained); }
    std::vector<std::string> ids{"stale"};
    require(!reboot.snapshotIds(ids, error) && ids.empty(), "unimported newer history blocks ambiguous snapshot");
    Inventory recover;
    require(recover.begin(error) && recover.count() == 1, "recovery imports only missing history delta");
    saved = read(recover, tray);
    require(saved["scan_count"].as<int>() == 5 && saved["merged_provisionals"]["UID_AAAAAAAA"].as<int>() == 3, "recovery delta and updated tombstone");
    Inventory again;
    require(again.begin(error) && read(again, tray)["scan_count"].as<int>() == 5, "repeated recovery is idempotent");
    LittleFS.failRemovePaths.clear();
    Inventory cleanup;
    require(cleanup.begin(error), "deferred cleanup retry");
    require(!LittleFS.exists("/spools/UID_AAAAAAAA.json"), "deferred provisional cleanup completes");
    require(read(cleanup, tray)["retained_provisional_ids"].isNull(), "cleanup metadata follows actual filesystem");

    // Older interrupted promotion with no marker is recovered at mount.
    inventory = fresh(root / "unmarked-promotion");
    current = capture(tray, a, trayMask);
    require(inventory.save(encode(current), added, error), "canonical before legacy interrupted promotion");
    provisional = capture("UID_" + a, a, required | (UINT64_C(1) << 13));
    provisional["production_code"] = "RECOVERED";
    provisional["scan_count"] = 4;
    { std::ofstream file(LittleFS.root / "spools" / "UID_AAAAAAAA.json"); file << encode(provisional); }
    require(!inventory.snapshotIds(ids, error), "unmarked promotion requests reconciliation");
    Inventory legacyRecovery;
    require(legacyRecovery.begin(error) && legacyRecovery.count() == 1, "unmarked promotion recovered");
    saved = read(legacyRecovery, tray);
    require(saved["scan_count"].as<int>() == 5 && saved["production_code"].as<std::string>() == "RECOVERED", "legacy recovery preserves history and richer field");

    // Directory errors never become a successful zero-record export.
    inventory = fresh(root / "io-failures");
    require(inventory.save(record(tray, a), added, error), "I/O baseline save");
    LittleFS.failNextDirectoryOpen = true;
    ids = {"stale"};
    require(!inventory.snapshotIds(ids, error) && ids.empty() && !error.empty(), "directory open failure is explicit");
    require(inventory.count() == 1, "snapshot failure preserves last known count");
    LittleFS.failNextDirectoryRead = true;
    require(!inventory.snapshotIds(ids, error) && ids.empty() && !error.empty(), "directory enumeration failure is explicit");
    require(inventory.readRecord(tray, before, error), "read before failed buffered write");
    LittleFS.failNextFlush = true;
    require(!inventory.save(record(tray, a), added, error), "buffered write loss detected before rename");
    require(inventory.readRecord(tray, after, error) && before == after, "failed flush retains earlier committed record");
    LittleFS.failNextRead = true;
    require(!inventory.save(record(secondTray, b), added, error), "temporary verification short read fails closed");
    require(!LittleFS.exists(("/spools/" + secondTray + ".json").c_str()), "unverified new record stays uncommitted");
    LittleFS.reportedTotal = 100;
    LittleFS.reportedUsed = 101;
    require(!inventory.save(record(secondTray, b), added, error), "inconsistent capacity avoids unsigned underflow");
    LittleFS.reportedTotal = 10 * 1024 * 1024;
    LittleFS.reportedUsed = std::numeric_limits<size_t>::max();
    LittleFS.failNextDirectoryOpen = true;
    require(!inventory.save(record(secondTray, b), added, error) && error.find("Spool saved;") == 0, "postcommit recount failure reports commit state");
    require(inventory.count() == 1, "failed recount preserves prior count");
    require(inventory.readRecord(secondTray, after, error), "committed record survives recount failure");
    Inventory afterError;
    require(afterError.begin(error) && afterError.count() == 2, "restart reconstructs count after recount failure");
    require(!afterError.save(record("UID_AAAAAAAA", b, false), added, error), "fallback identity must match captured UID");

    // Ordinary boot/snapshot enumerate names without reading complete JSON files.
    LittleFS.readCalls = 0;
    Inventory fastBoot;
    require(fastBoot.begin(error) && fastBoot.count() == 2, "fast boot succeeds");
    require(LittleFS.readCalls == 0, "normal boot reads no JSON payloads");
    require(fastBoot.snapshotIds(ids, error) && ids.size() == 2, "fast checked snapshot");
    require(LittleFS.readCalls == 0, "normal snapshot reads no JSON payloads");
    require(fastBoot.save(record(thirdTray, "CCCCCCCC"), added, error), "save after error recovery");
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    LittleFS.root = argv[1];
    const std::string tray1 = "9C0DD508634743EA9EAF252E44358938";
    const std::string tray2 = "AEE8CB9EE9F54728934214526C535A70";
    const std::string tray3 = "D185CD49F5B04C87AB4F1637A6C61399";
    std::string error;
    bool added = false;
    try {
        Inventory inventory;
        require(!inventory.begin(error), "first boot should require explicit setup");
        require(!LittleFS.formatted, "mount failure must preserve storage");
        require(inventory.format(error) && inventory.ready(), "explicit setup failed");
        require(inventory.count() == 0, "new inventory count");

        require(inventory.save(record(tray1, "F58120A3"), added, error) && added, "first save");
        require(inventory.count() == 1, "first count");
        require(inventory.save(record(tray1, "F58120A3"), added, error) && !added, "repeat dedup");
        require(inventory.count() == 1, "repeat count");
        require(inventory.save(record(tray1, "12345678"), added, error) && !added, "opposite-tag dedup");
        JsonDocument one = read(inventory, tray1);
        require(one["tag_uids"].size() == 2, "UID alias retention");
        require(one["scan_count"].as<int>() == 3, "scan counter");
        require(one["raw_blocks_uid"].as<std::string>() == "12345678", "raw capture UID");

        require(inventory.save(record(tray2, "97EF5001"), added, error) && added, "same SKU separate spool");
        require(inventory.count() == 2, "separate spool count");
        require(!inventory.save(record("../escaped", "F58120A3"), added, error), "path validation");

        JsonDocument partial;
        deserializeJson(partial, record(tray1, "F58120A3", false));
        partial["production_code"] = nullptr;
        std::string partialJson;
        serializeJson(partial, partialJson);
        require(inventory.save(partialJson, added, error), "partial enrichment");
        one = read(inventory, tray1);
        require(one["production_code"].as<std::string>() == "20250721", "retained known field");
        require(!one["capture_complete"].as<bool>(), "latest completeness");
        require(one["observed_complete_once"].as<bool>(), "historical completeness");
        require(one["raw_blocks"][0].isNull(), "latest raw capture replaces earlier raw data");

        require(inventory.save(record("UID_37E42B2A", "37E42B2A", false), added, error) && added, "provisional save");
        require(inventory.count() == 3, "provisional count");
        require(inventory.save(record(tray3, "37E42B2A"), added, error) && !added, "provisional promotion");
        require(inventory.count() == 3, "promotion count");
        std::string scratch;
        require(!inventory.readRecord("UID_37E42B2A", scratch, error), "retired provisional record");
        require(inventory.save(record("UID_37E42B2A", "37E42B2A", false), added, error) && !added, "partial UID alias match");
        require(inventory.count() == 3, "partial UID alias count");
        require(read(inventory, tray3)["identity_source"].as<std::string>() == "tray_id", "canonical identity retention");

        std::string before, after;
        require(inventory.readRecord(tray1, before, error), "read before failed commit");
        LittleFS.failNextRename = true;
        require(!inventory.save(record(tray1, "F58120A3"), added, error), "simulated rename failure");
        require(inventory.readRecord(tray1, after, error) && after == before, "rename failure retains record");
        LittleFS.failNextWrite = true;
        require(!inventory.save(record(tray1, "F58120A3"), added, error), "simulated partial write");
        require(inventory.readRecord(tray1, after, error) && after == before, "partial write retains record");

        // An interrupted temporary write is ignored by startup and enumeration.
        const auto orphan = LittleFS.root / "spools" / (tray1 + ".json.tmp");
        { std::ofstream file(orphan); file << "{incomplete"; }
        Inventory reboot;
        require(reboot.begin(error) && reboot.count() == 3, "persisted count after restart");
        require(reboot.readRecord(tray1, after, error) && after == before, "persisted content after restart");
        require(reboot.listIds().size() == 3, "orphan temporary file ignored");

        { std::ofstream file(LittleFS.root / "spools" / (tray2 + ".json")); file << "{bad"; }
        require(!reboot.save(record(tray2, "97EF5001"), added, error), "corrupt existing record retained for recovery");
        require(!reboot.readRecord(tray2, after, error), "corrupt export rejected");
        regressions(std::filesystem::path(argv[1]) / "regressions");
        std::cout << "Storage integration: " << checks << " assertions passed (host filesystem adapter).\n";
    } catch (const std::exception& exception) {
        std::cerr << "FAILED after " << checks << " assertions: " << exception.what() << '\n';
        return 1;
    }
    return 0;
}

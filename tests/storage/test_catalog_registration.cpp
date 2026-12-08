// SPDX-License-Identifier: GPL-3.0-only
#include "CatalogManager.h"
#include "Inventory.h"
#include "Registration.h"
#include "LittleFS.h"
#include <ArduinoJson.h>
#include <fstream>
#include <iostream>
#include <stdexcept>

LittleFSClass LittleFS;
unsigned checks = 0;
void require(bool value, const char* why) { ++checks; if (!value) throw std::runtime_error(why); }
void write(const std::string& path, const std::string& bytes) {
    std::ofstream file(LittleFS.resolve(path.c_str()), std::ios::binary); file << bytes;
}
std::string catalog(const std::string& version, const std::string& name = "Cyan Updated") {
    return "{\"schema_version\":1,\"version\":\"" + version + "\",\"entries\":[{\"brand\":\"Bambu Lab\",\"material_id\":\"GFA00\",\"variant_id\":\"A00-B08\",\"color_name\":\"" + name + "\",\"filament_code\":\"10603\"}]}";
}
JsonDocument parse(const std::string& json) {
    JsonDocument d; require(!deserializeJson(d, json), "JSON parse"); return d;
}
std::string encode(const JsonDocument& doc) { std::string s; serializeJson(doc, s); return s; }
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    LittleFS.root = argv[1];
    std::string error;
    try {
        Inventory inventory;
        require(inventory.format(error), "format host filesystem");
        CatalogManager manager;
        require(manager.begin(error), "embedded catalog boot");
        require(!manager.hasRuntimeCatalog() && manager.entryCount() == 199, "factory entries");
        const std::string original = R"({"schema_version":1,"spool_id":"ABCDEF","tag_uids":["12345678"],"material_id":"GFA00","variant_id":"A00-B08","color_rgba":"#0086D6FF","scan_count":3,"raw_blocks":["FACTS"],"decoder_version":"0.1.1"})";
        std::string enriched = original;
        require(manager.enrich(enriched, error), "embedded enrichment");
        require(parse(enriched)["color_name"].as<std::string>() == "Cyan", "Cyan embedded alias");
        write("/stage.json", catalog("2026.11.22.2"));
        require(manager.install("/stage.json", error), "install runtime catalog");
        require(manager.hasRuntimeCatalog() && manager.version() == "2026.11.22.2", "runtime version");
        require(manager.install("/stage.json", error), "same exact catalog install is idempotent");
        enriched = original;
        require(manager.enrich(enriched, error), "existing scan re-enriched");
        JsonDocument d = parse(enriched);
        require(d["color_name"].as<std::string>() == "Cyan Updated" && d["catalog_source"].as<std::string>() == "runtime", "new metadata active");
        require(d["scan_count"].as<int>() == 3 && d["color_rgba"].as<std::string>() == "#0086D6FF" &&
                d["raw_blocks"][0].as<std::string>() == "FACTS" && d["decoder_version"].as<std::string>() == "0.1.1", "tag facts and count preserved");
        write("/stage.json", catalog("2026.11.22.2", "Changed without version"));
        require(!manager.install("/stage.json", error), "ambiguous version rejected");
        write("/stage.json", catalog("2026.11.22.3", "Newest"));
        LittleFS.failNextWrite = true;
        require(!manager.install("/stage.json", error) && manager.version() == "2026.11.22.2", "partial write retains active");
        LittleFS.failNextFlush = true;
        require(!manager.install("/stage.json", error) && manager.version() == "2026.11.22.2", "flush loss retains active");
        LittleFS.failNextRename = true;
        require(!manager.install("/stage.json", error) && manager.version() == "2026.11.22.2", "failed activation retains active");
        require(manager.install("/stage.json", error), "valid retry succeeds");
        // Simulate power loss after overwriting inactive data, before its commit.
        write("/catalog/a.json", catalog("2026.11.22.4", "Uncommitted"));
        CatalogManager reboot;
        require(reboot.begin(error) && reboot.version() == "2026.11.22.3", "interrupted inactive update is ignored at boot");
        // Restore a valid previous slot, then corrupt the newest committed bytes.
        write("/catalog/a.json", catalog("2026.11.22.2"));
        write("/catalog/b.json", catalog("2026.11.22.3", "Tampered"));
        require(reboot.begin(error) && reboot.version() == "2026.11.22.2", "bad newest digest falls back to previous");
        JsonDocument invalid = parse(catalog("2026.11.23.1"));
        JsonDocument entry; entry.set(invalid["entries"][0]);
        invalid["entries"].add(entry.as<JsonVariantConst>());
        write("/stage.json", encode(invalid));
        require(!reboot.install("/stage.json", error), "duplicate lookup key rejected");
        write("/stage.json", "{broken");
        require(!reboot.install("/stage.json", error), "malformed JSON rejected");
        write("/stage.json", std::string(CatalogManager::kMaxBytes + 1, ' '));
        require(!reboot.install("/stage.json", error), "oversized snapshot rejected");
        // Matching by manufacturer subtype alone is insufficient for ELEGOO.
        const std::string colors = R"({"schema_version":1,"version":"2026.11.24.1","entries":[{"brand":"ELEGOO","material_id":"00","variant_id":"0000","color_name":"Generic"},{"brand":"ELEGOO","material_id":"00","variant_id":"0000","color_rgba":"#747C7EFF","color_name":"Grey"}]})";
        write("/stage.json", colors); require(reboot.install("/stage.json", error), "color-qualified catalog");
        enriched = R"({"schema_version":2,"brand":"ELEGOO","material_id":"00","variant_id":"0000","color_rgba":"#747C7EFF"})";
        require(reboot.enrich(enriched, error) && parse(enriched)["color_name"].as<std::string>() == "Grey", "exact color outranks broad entry");

        const std::string capture = R"({"schema_version":2,"transport":"nfc_type2","format":"unknown","tag_uid":"041234567890AB","tag_uids":["041234567890AB"],"spool_id":"UID_041234567890AB","capture_complete":true,"raw_pages":["00000000"],"needs_registration":true,"manufacturer_serial":null})";
        const std::string details = R"({"schema_version":1,"tag_uid":"041234567890AB","brand":"Polymaker","name":"PolyTerra PLA","material_type":"PLA","color_name":"Owner named teal","color_rgba":"#008899","nominal_weight_g":1000,"diameter_mm":1.75,"batch":"BATCH-EXAMPLE","write_tag":true})";
        std::string registered, ndef;
        bool writeTag = false, added = false;
        require(prepareRegistration(capture, details, registered, ndef, writeTag, error) && writeTag, "valid registration");
        d = parse(registered);
        require(d["schema_version"].as<int>() == 2 && d["color_rgba"].as<std::string>() == "#008899FF", "registration normalization");
        require(d["manufacturer_serial"].isNull() && d["batch"].as<std::string>() == "BATCH-EXAMPLE", "serial and batch stay distinct");
        require(d["weight_g"].as<int>() == 1000 && d["manufacturer_batch"].as<std::string>() == "BATCH-EXAMPLE", "registration aliases are consistent");
        require(parse(ndef)["protocol"].as<std::string>() == "openspool" && parse(ndef)["color_hex"].as<std::string>() == "008899", "portable NDEF payload");
        require(inventory.registerTag(registered, added, error) && added && inventory.count() == 1, "register pending scan once");
        std::string saved;
        require(inventory.readRecord("UID_041234567890AB", saved, error), "registered read");
        require(parse(saved)["scan_count"].as<int>() == 1, "initial registration scan count");
        require(inventory.registerTag(registered, added, error) && !added, "registration editing");
        require(inventory.readRecord("UID_041234567890AB", saved, error) && parse(saved)["scan_count"].as<int>() == 1, "editing preserves physical scan count");
        require(inventory.save(capture, added, error) && !added, "blank registered sticker rescan");
        require(inventory.readRecord("UID_041234567890AB", saved, error), "rescan read");
        d = parse(saved);
        require(d["scan_count"].as<int>() == 2 && d["brand"].as<std::string>() == "Polymaker" &&
                d["color_name"].as<std::string>() == "Owner named teal" && !(d["needs_registration"] | true), "registration retained on raw rescan");
        require(d["weight_g"].as<int>() == 1000 && d["manufacturer_batch"].as<std::string>() == "BATCH-EXAMPLE", "rescan aliases remain consistent");
        require(reboot.enrich(saved, error) && parse(saved)["color_name"].as<std::string>() == "Owner named teal", "owner names preserved through catalog enrichment");
        JsonDocument provenance = parse(saved);
        provenance["raw_cc"] = "E1103E00";
        provenance["raw_version"] = "0004040201001103";
        provenance["raw_capture_phase"] = "before_owner_write";
        require(inventory.registerTag(encode(provenance), added, error), "pre-write provenance baseline");
        provenance = parse(capture);
        provenance["capture_complete"] = false;
        provenance["raw_cc"] = nullptr;
        provenance["raw_version"] = nullptr;
        require(inventory.save(encode(provenance), added, error), "registered partial scan");
        require(inventory.readRecord("UID_041234567890AB", saved, error), "partial registered record read");
        provenance = parse(saved);
        require(provenance["raw_cc"].isNull() && provenance["raw_version"].isNull() &&
                provenance["raw_capture_phase"].as<std::string>() == "scan", "latest capture provenance stays factual");
        JsonDocument wrong = parse(details); wrong["tag_uid"] = "04AABBCCDDEEFF";
        require(!prepareRegistration(capture, encode(wrong), registered, ndef, writeTag, error), "mismatched physical UID rejected");
        wrong = parse(details); wrong["nominal_weight_g"] = -1;
        require(!prepareRegistration(capture, encode(wrong), registered, ndef, writeTag, error), "invalid weight rejected");
        wrong = parse(details); wrong["scan_count"] = 100;
        require(!prepareRegistration(capture, encode(wrong), registered, ndef, writeTag, error), "inventory-managed field rejected");
        wrong = parse(capture); wrong["capture_complete"] = false;
        require(!prepareRegistration(encode(wrong), details, registered, ndef, writeTag, error), "incomplete initial capture needs rescan");
        wrong = parse(capture); wrong["tag_uid"] = "04AABBCCDDEEFF"; wrong["tag_uids"][0] = "04AABBCCDDEEFF";
        wrong["spool_id"] = "UID_04AABBCCDDEEFF";
        JsonDocument secondDetails = parse(details); secondDetails["tag_uid"] = "04AABBCCDDEEFF";
        require(prepareRegistration(encode(wrong), encode(secondDetails), registered, ndef, writeTag, error), "identical product on another sticker");
        require(inventory.registerTag(registered, added, error) && added && inventory.count() == 2, "different UID remains a separate spool");
        require(inventory.clear(error) && inventory.count() == 0, "inventory-only clear");
        require(reboot.begin(error) && reboot.version() == "2026.11.24.1", "clear preserves catalog");
        std::cout << checks << " catalog/registration/storage checks passed.\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAILED after " << checks << ": " << e.what() << '\n'; return 1; }
}

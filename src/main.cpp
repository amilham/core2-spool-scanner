// SPDX-License-Identifier: GPL-3.0-only
#include <Arduino.h>
#include <ArduinoJson.h>
#include <M5Unified.h>
#include <esp_sleep.h>

#include "BleExporter.h"
#include "CatalogManager.h"
#include "FirmwareVersion.h"
#include "Inventory.h"
#include "Registration.h"
#include "ScannerPower.h"
#include "ScannerSleep.h"
#include "TagReader.h"
#include "UpdateManager.h"

#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace {
constexpr int kWidth = 320;
constexpr int kHeight = 240;
constexpr int kNavY = 207;
constexpr uint16_t kBackground = 0x0883;
constexpr uint16_t kPanel = 0x1926;
constexpr uint16_t kText = 0xF7DE;
constexpr uint16_t kMuted = 0x9D55;
constexpr uint16_t kAccent = 0x5E98;
constexpr uint16_t kWarning = 0xFD68;
constexpr uint32_t kSetupHoldMs = 3000;
constexpr uint8_t kAwakeBrightness = 145;
constexpr uint8_t kDimBrightness = 24;
constexpr int kSleepButtonX = 202;
constexpr int kSleepButtonWidth = 52;

enum class Page { Scan, List, Sync, Update, ConfirmOwner, Settings, ConfirmOwnerReset, Storage, ConfirmErase };

Inventory inventory;
CatalogManager catalog;
UpdateManager updates;
scanner_power::Policy power_policy;
BleExporter ble;
TagReader reader;
M5Canvas canvas(&M5.Display);
bool canvas_ready = false;
bool ble_started = false;
bool external_power_ok = false;
bool dirty = true;
bool reading = false;
bool confirmation_armed = false;
bool catalog_ready = false;
bool boot_confirmed = false;
bool display_dimmed = false;
bool usb_connected = true;
bool power_activity = false;
bool manual_sleep_pending = false;
Page page = Page::Scan;
std::string storage_error;
std::string reader_error;
std::string banner = "Ready to scan";
bool banner_error = false;
std::string ble_status = "Storage setup required";
int battery_percent = -1;
uint32_t hold_started_ms = 0;
uint32_t next_hardware_retry_ms = 0;
uint32_t next_status_ms = 0;
uint32_t vibration_until_ms = 0;
uint32_t last_read_ms = 0;
unsigned last_blocks_read = 0;
unsigned last_pages_read = 0;
bool last_type2 = false;
std::string last_capture_json;
uint32_t last_capture_ms = 0;
// The spool saved by the last read of any tag type. Factory (MIFARE) reads leave no Type 2
// capture, so BLE inspect falls back to this record; see inspectLastScan().
std::string last_saved_id;
uint32_t last_saved_ms = 0;
std::string update_status;
uint32_t healthy_since_ms = 0;
uint32_t power_notice_until_ms = 0;
std::string power_notice;
size_t list_page = 0;
std::vector<std::string> list_ids;

struct SpoolView {
    std::string material;
    std::string color;
    std::string id;
    std::string weight;
    uint16_t swatch = kMuted;
    bool complete = false;
};
SpoolView latest;
std::vector<SpoolView> list_rows;

bool sleepBlocked() {
    return reading || (ble_started && (ble.isConnected() || ble.isExporting())) ||
        updates.busy() || updates.hasPendingKey() || updates.isTrialBoot() ||
        page == Page::ConfirmOwner || page == Page::ConfirmOwnerReset ||
        page == Page::ConfirmErase;
}

bool screenContactActive() {
    return M5.Touch.getDetail().isPressed() || M5.BtnA.isPressed() ||
        M5.BtnB.isPressed() || M5.BtnC.isPressed();
}

bool usbPowerPresent() {
    return scanner_sleep::externalPowerPresent();
}

void noteActivity() {
    power_activity = true;
    if (display_dimmed) {
        display_dimmed = false;
        M5.Display.setBrightness(kAwakeBrightness);
    }
}

void powerNotice(const std::string& text) {
    power_notice = text;
    power_notice_until_ms = millis() + 3500;
    noteActivity();
    dirty = true;
}

void queueManualSleep() {
    if (sleepBlocked()) {
        powerNotice(ble_started && ble.isConnected()
            ? "Finish the Mac connection to sleep."
            : "Finish the current task to sleep.");
        return;
    }
    manual_sleep_pending = true;
    powerNotice("Release to sleep. Tap screen to wake.");
}

scanner_power::Decision updatePowerPolicy(bool manualRequest = false) {
    scanner_power::Input input;
    input.nowMs = millis();
    input.usbConnected = usb_connected;
    input.busy = sleepBlocked();
    input.keepAwake = updates.isWindowOpen();
    input.activity = power_activity || M5.BtnPWR.isPressed() || M5.BtnPWR.wasClicked();
    input.touchActive = screenContactActive();
    input.manualSleepRequested = manualRequest;
    power_activity = false;
    const auto decision = power_policy.update(input);
    if (display_dimmed != decision.dimmed) {
        display_dimmed = decision.dimmed;
        M5.Display.setBrightness(display_dimmed ? kDimBrightness : kAwakeBrightness);
    }
    return decision;
}

lgfx::LGFXBase& gfx() {
    return canvas_ready ? static_cast<lgfx::LGFXBase&>(canvas)
                        : static_cast<lgfx::LGFXBase&>(M5.Display);
}

std::string fit(const std::string& text, int width) {
    if (gfx().textWidth(text.c_str()) <= width) return text;
    std::string shortened = text;
    while (!shortened.empty() && gfx().textWidth((shortened + "...").c_str()) > width)
        shortened.pop_back();
    return shortened + "...";
}

void label(const std::string& text, int x, int y, uint16_t color = kText,
           int max_width = 296) {
    auto& g = gfx();
    g.setTextColor(color, kBackground);
    g.drawString(fit(text, max_width).c_str(), x, y);
}

void wrapped(const std::string& text, int x, int y, int max_lines = 4,
             uint16_t color = kMuted) {
    std::istringstream stream(text);
    std::string word, line;
    int line_number = 0;
    while (stream >> word) {
        const std::string candidate = line.empty() ? word : line + " " + word;
        if (!line.empty() && gfx().textWidth(candidate.c_str()) > kWidth - 2 * x) {
            label(line, x, y + line_number * 19, color, kWidth - 2 * x);
            line = word;
            if (++line_number >= max_lines) return;
        } else {
            line = candidate;
        }
    }
    if (!line.empty() && line_number < max_lines)
        label(line, x, y + line_number * 19, color, kWidth - 2 * x);
}

uint16_t color565(const char* value) {
    if (!value || value[0] != '#' || std::strlen(value) < 7) return kMuted;
    const std::string rgb(value + 1, 6);
    const uint32_t number = std::strtoul(rgb.c_str(), nullptr, 16);
    return static_cast<uint16_t>(((number >> 19) & 0x1F) << 11 |
                                 ((number >> 10) & 0x3F) << 5 |
                                 ((number >> 3) & 0x1F));
}

SpoolView viewOf(const std::string& json) {
    SpoolView result;
    JsonDocument document;
    std::string enriched = json, error;
    if (!catalog.enrich(enriched, error) || deserializeJson(document, enriched)) {
        result.material = "Record decode error";
        return result;
    }
    result.material = document["detailed_type"] | "";
    if (result.material.empty()) result.material = document["material_type"] | "Filament spool";
    const std::string brand = document["brand"] | "";
    if (!brand.empty() && brand != "Bambu Lab") result.material = brand + " " + result.material;
    result.color = document["color_name"] | "";
    if (result.color.empty()) result.color = document["color_rgba"] | "Color unavailable";
    result.id = document["spool_id"] | "";
    result.swatch = color565(document["color_rgba"] | "");
    result.complete = document["capture_complete"] | false;
    if (!document["nominal_weight_g"].isNull())
        result.weight = std::to_string(document["nominal_weight_g"].as<int>()) + " g nominal";
    return result;
}

void reloadList() {
    list_ids = inventory.listIds();
    const size_t page_count = std::max<size_t>(1, (list_ids.size() + 3) / 4);
    list_page %= page_count;
    list_rows.clear();
    for (size_t i = list_page * 4; i < list_ids.size() && i < list_page * 4 + 4; ++i) {
        std::string json, error;
        if (inventory.readRecord(list_ids[i], json, error)) {
            list_rows.push_back(viewOf(json));
        } else {
            SpoolView row;
            row.material = "Record needs attention";
            row.color = error;
            row.id = list_ids[i];
            list_rows.push_back(row);
        }
    }
}

void navButton(int index, const char* text, bool active = false,
               bool warning = false) {
    auto& g = gfx();
    const int x = index * 107;
    g.fillRoundRect(x + 3, kNavY, 101, 29, 6, active ? kAccent : kPanel);
    g.setFont(&fonts::Font2);
    g.setTextColor(active ? kBackground : (warning ? kWarning : kText),
                   active ? kAccent : kPanel);
    const int text_width = g.textWidth(text);
    g.drawString(text, x + 53 - text_width / 2, kNavY + 6);
}

void render() {
    auto& g = gfx();
    g.fillScreen(kBackground);
    g.setTextWrap(false);
    g.setFont(&fonts::Font2);
    label("SPOOL SCANNER", 12, 9, kAccent);
    g.fillRoundRect(kSleepButtonX, 5, kSleepButtonWidth, 23, 4, kPanel);
    g.setFont(&fonts::Font0);
    label("SLEEP", kSleepButtonX + 11, 12, sleepBlocked() ? kMuted : kAccent, 40);
    g.setFont(&fonts::Font2);
    const std::string battery = battery_percent >= 0 ? std::to_string(battery_percent) + "%" : "--%";
    label(battery, 264, 9, usb_connected ? kAccent : kMuted, 52);
    g.drawFastHLine(12, 34, 296, kPanel);

    if (page == Page::Scan) {
        g.setFont(&fonts::Font4);
        const std::string heading = reading ? "Reading spool..." :
            (ble_started && ble.isExporting() ? "Export in progress" :
             (!reader.ready() ? "Reader setup" : banner));
        label(heading, 12, 44, banner_error ? kWarning : kText);
        g.setFont(&fonts::Font2);
        if (!reader.ready()) {
            wrapped(reader_error, 12, 84, 4, kWarning);
        } else if (!latest.material.empty()) {
            g.fillRoundRect(12, 85, 32, 32, 6, latest.swatch);
            g.drawRoundRect(12, 85, 32, 32, 6, kMuted);
            label(latest.material, 54, 82, kText, 252);
            label(latest.color, 54, 102, kMuted, 252);
            label(latest.weight, 12, 131, kMuted);
            g.setFont(&fonts::Font0);
            label(latest.id, 12, 157, kMuted);
            g.setFont(&fonts::Font2);
            label((last_type2 ? std::to_string(last_pages_read) + " pages | " : std::to_string(last_blocks_read) + "/48 blocks | ") +
                  std::to_string(last_read_ms) + " ms" +
                  (latest.complete ? "" : " | partial"), 12, 175, kMuted);
        } else {
            wrapped("Hold the spool tag close to the RFID2 face. Remove it after the saved confirmation.",
                    12, 85, 4);
        }
        g.setFont(&fonts::Font0);
        label(std::to_string(inventory.count()) + " saved spools  |  " +
              (ble_started && ble.isConnected() ? "BLE connected" : "BLE ready"), 12, 196, kAccent);
        navButton(0, "SCAN", true);
        navButton(1, "LIST");
        navButton(2, "SYNC");
    } else if (page == Page::List) {
        label(std::to_string(inventory.count()) + " saved spools", 12, 44);
        label("Page " + std::to_string(list_page + 1), 231, 44, kMuted, 78);
        if (list_rows.empty()) {
            wrapped("Scan a spool to start your inventory.", 12, 87);
        } else {
            for (size_t i = 0; i < list_rows.size(); ++i) {
                const int y = 70 + static_cast<int>(i) * 32;
                g.fillRoundRect(12, y + 4, 19, 19, 4, list_rows[i].swatch);
                label(list_rows[i].material, 41, y, kText, 265);
                g.setFont(&fonts::Font0);
                label(list_rows[i].color, 41, y + 18, kMuted, 265);
                g.setFont(&fonts::Font2);
            }
        }
        navButton(0, "SCAN");
        navButton(1, "NEXT", true);
        navButton(2, "SYNC");
    } else if (page == Page::Sync) {
        g.setFont(&fonts::Font4);
        label("Bluetooth sync", 12, 44);
        g.setFont(&fonts::Font2);
        wrapped(ble_status, 12, 82, 2, kAccent);
        label(std::string("Firmware ") + scanner::kFirmwareVersion, 12, 123);
        label("Catalog " + catalog.version(), 12, 145, kMuted);
        wrapped("Run scanner.command on your Mac.", 12, 171, 1);
        navButton(0, "SCAN");
        navButton(1, "UPDATE");
        navButton(2, "SETTINGS");
    } else if (page == Page::Update) {
        g.setFont(&fonts::Font4);
        label(reading ? "Reading sticker..." : "Wireless updates", 12, 44);
        g.setFont(&fonts::Font2);
        wrapped(updates.status(), 12, 80, 3, kAccent);
        if (updates.busy()) {
            g.fillRoundRect(12, 148, 296, 12, 5, kPanel);
            const int progress = static_cast<int>(std::min(100u, updates.progressPercent()) * 296 / 100);
            if (progress) g.fillRoundRect(12, 148, progress, 12, 5, kAccent);
            label(std::to_string(updates.progressPercent()) + "% received", 12, 171, kMuted);
        } else {
            label(updates.hasOwnerKey() ? "Your paired Mac can send updates." : "Run Pair on your Mac to begin.", 12, 143, kMuted);
            if (!last_capture_json.empty()) {
                JsonDocument candidate;
                if (!deserializeJson(candidate, last_capture_json)) {
                    g.setFont(&fonts::Font0);
                    label(std::string("Tag: ") + (candidate["tag_uid"] | ""), 12, 170, kText);
                    g.setFont(&fonts::Font2);
                    label(millis() - last_capture_ms < 60000 ? "Tag ready for registration" : "Lift and rescan the sticker", 12, 183, kMuted);
                }
            } else wrapped("Hold a blank sticker here to register a spool.", 12, 166, 2);
        }
        navButton(0, updates.busy() ? "CANCEL" : "DONE");
        navButton(1, "RESCAN");
        navButton(2, "");
    } else if (page == Page::ConfirmOwner) {
        g.setFont(&fonts::Font4);
        label("Trust this Mac?", 12, 44);
        g.setFont(&fonts::Font2);
        label("Match this fingerprint on your Mac:", 12, 77, kMuted);
        const std::string fingerprint = updates.pendingFingerprint();
        for (unsigned line = 0; line < 4; ++line)
            label(fingerprint.substr(std::min<size_t>(line * 16, fingerprint.size()), 16), 75, 100 + line * 20, kAccent);
        navButton(0, "CANCEL");
        navButton(1, "");
        navButton(2, confirmation_armed ? "TRUST" : "RELEASE");
    } else if (page == Page::Settings) {
        g.setFont(&fonts::Font4);
        label("Scanner settings", 12, 44);
        g.setFont(&fonts::Font2);
        label(std::string("Firmware ") + scanner::kFirmwareVersion, 12, 78);
        label("Catalog " + catalog.version(), 12, 100, kMuted);
        label(std::to_string(catalog.entryCount()) + " catalog definitions", 12, 122, kMuted);
        g.setFont(&fonts::Font0);
        label("Dim after 30s | Battery sleep after 3m", 12, 149, kAccent);
        label(usb_connected ? "USB power: automatic sleep paused" : "Tap SLEEP or click power; tap screen to wake", 12, 163, kMuted);
        label("Hold PAIR or CLEAR for 3s, then confirm.", 12, 185, kMuted);
        navButton(0, "BACK");
        navButton(1, "HOLD PAIR", false, true);
        navButton(2, "HOLD CLEAR", false, true);
    } else if (page == Page::ConfirmOwnerReset) {
        g.setFont(&fonts::Font4);
        label("Reset updater trust?", 12, 44, kWarning);
        g.setFont(&fonts::Font2);
        wrapped("Pair a Mac again after this reset. Saved spools and catalog definitions stay available.", 12, 87, 4);
        navButton(0, "CANCEL");
        navButton(1, "");
        navButton(2, confirmation_armed ? "RESET PAIR" : "RELEASE", false, true);
    } else if (page == Page::Storage) {
        g.setFont(&fonts::Font4);
        label("Storage setup", 12, 44, kWarning);
        g.setFont(&fonts::Font2);
        wrapped(storage_error, 12, 82, 3, kMuted);
        wrapped("Hold SETUP for 3 seconds to create or reset scanner storage.", 12, 148, 2);
        navButton(0, "RETRY");
        navButton(1, "");
        navButton(2, "HOLD SETUP", false, true);
    } else if (page == Page::ConfirmErase) {
        g.setFont(&fonts::Font4);
        label("Erase saved spools?", 12, 44, kWarning);
        g.setFont(&fonts::Font2);
        wrapped(inventory.ready() ? "This clears saved spools. Catalog definitions and updater pairing stay available." :
                "This creates fresh scanner storage and erases any contents in the storage partition.", 12, 87, 3);
        label(confirmation_armed ? "Tap ERASE to confirm." : "Release the button to continue.",
              12, 161, kWarning);
        navButton(0, "CANCEL");
        navButton(1, "");
        navButton(2, "ERASE", false, true);
    }
    if (hold_started_ms && (page == Page::Settings || page == Page::Storage)) {
        const uint32_t held = std::min<uint32_t>(kSetupHoldMs, millis() - hold_started_ms);
        g.fillRect(12, 201, static_cast<int>(held * 296 / kSetupHoldMs), 3, kWarning);
    }
    if (!power_notice.empty()) {
        g.fillRoundRect(8, 173, 304, 29, 5, kPanel);
        g.setFont(&fonts::Font0);
        label(power_notice, 16, 184, kAccent, 288);
    }
    if (canvas_ready) canvas.pushSprite(0, 0);
    dirty = false;
}

bool inspectCandidate(std::string& json, std::string& error) {
    error.clear(); json.clear();
    if (last_capture_json.empty() || millis() - last_capture_ms >= 60000) {
        error = "Hold a sticker near the RFID2, then run this action within 60 seconds."; return false;
    }
    JsonDocument candidate;
    if (deserializeJson(candidate, last_capture_json)) { error = "Lift and rescan the sticker."; return false; }
    candidate["candidate_age_ms"] = millis() - last_capture_ms;
    const bool ownerRegistered = candidate["registration"].is<JsonObject>();
    const std::string format = candidate["format"] | "unknown";
    candidate["can_register"] = ownerRegistered ||
        ((candidate["capture_complete"] | false) && (format == "unknown" || !(candidate["needs_registration"] | false)));
    serializeJson(candidate, json);
    return true;
}

// BLE inspect: the fresh sticker capture when there is one, otherwise the spool saved by the
// last read of any tag type within the same 60 seconds. Registration keeps using
// inspectCandidate(), so a factory-tag record is reported with can_register = false.
bool inspectLastScan(std::string& json, std::string& error) {
    if (inspectCandidate(json, error)) return true;
    if (last_saved_id.empty() || millis() - last_saved_ms >= 60000) {
        error = "Scan a spool, then run this action within 60 seconds."; return false;
    }
    std::string record;
    if (!inventory.readRecord(last_saved_id, record, error) || !catalog.enrich(record, error)) {
        if (error.empty()) error = "Lift and rescan the tag.";
        return false;
    }
    JsonDocument document;
    if (deserializeJson(document, record) || !document.is<JsonObject>()) {
        error = "Lift and rescan the tag."; return false;
    }
    document["candidate_age_ms"] = millis() - last_saved_ms;
    document["can_register"] = false;
    json.clear(); error.clear();
    serializeJson(document, json);
    return true;
}

void refreshLatest() {
    if (!latest.id.empty()) {
        std::string json, error;
        if (inventory.readRecord(latest.id, json, error)) latest = viewOf(json);
    }
    if (page == Page::List) reloadList();
    dirty = true;
}

bool commitRegistration(const std::string& payload, std::string& error) {
    std::string capture;
    if (!inspectCandidate(capture, error)) return false;
    std::string registered, ndef;
    bool writeTag = false, added = false;
    if (!prepareRegistration(capture, payload, registered, ndef, writeTag, error)) return false;
    if (writeTag) {
        JsonDocument request;
        if (deserializeJson(request, payload)) { error = "Registration details need correction."; return false; }
        const std::string uid = request["tag_uid"] | "";
        if (!reader.writeBlankOpenSpool(uid, ndef, error)) return false;
        JsonDocument completed;
        deserializeJson(completed, registered);
        completed["tag_write_verified"] = true;
        completed["tag_write_format"] = "openspool";
        completed["raw_capture_phase"] = "before_owner_write";
        registered.clear(); serializeJson(completed, registered);
        last_capture_json = registered;
    }
    if (!inventory.registerTag(registered, added, error)) {
        if (writeTag) error = "Sticker write verified. Rescan it or retry registration with portable writing turned off. " + error;
        return false;
    }
    latest = viewOf(registered);
    banner = added ? "Spool registered" : "Registration updated";
    banner_error = false;
    last_capture_json = registered;
    if (writeTag) reader.allowRescan();
    M5.Power.setVibration(180);
    vibration_until_ms = millis() + 70;
    dirty = true;
    return true;
}

void startBleIfReady() {
    if (ble_started || !inventory.ready()) return;
    std::string catalogWarning;
    catalog_ready = catalog.begin(catalogWarning);
    if (!catalogWarning.empty()) Serial.println(catalogWarning.c_str());
    Serial.printf("Catalog ready: %s (%u definitions).\n", catalog.version().c_str(), static_cast<unsigned>(catalog.entryCount()));
    updates.begin([](const std::string& path, std::string& error) {
                      if (!catalog.install(path, error)) return false;
                      refreshLatest();
                      return true;
                  }, commitRegistration, []() { return catalog.version(); }, scanner::kFirmwareVersion);
    ble.begin([](std::vector<std::string>& ids, std::string& error) {
                  return inventory.snapshotIds(ids, error);
              },
              [](const std::string& id, std::string& json, std::string& error) {
                  return inventory.readRecord(id, json, error) && catalog.enrich(json, error);
              }, &updates, inspectLastScan);
    ble_started = true;
    ble_status = ble.status();
}

void setPage(Page next) {
    if ((page == Page::Update || page == Page::ConfirmOwner) &&
        next != Page::Update && next != Page::ConfirmOwner) updates.closeWindow();
    page = next;
    hold_started_ms = 0;
    if (next == Page::List) reloadList();
    dirty = true;
}

void resetInventory() {
    if ((ble_started && ble.isExporting()) || updates.busy()) {
        setPage(Page::Sync);
        return;
    }
    gfx().setFont(&fonts::Font2);
    gfx().fillScreen(kBackground);
    wrapped("Preparing scanner storage...", 12, 75, 3, kAccent);
    if (canvas_ready) canvas.pushSprite(0, 0);
    const bool initialized = inventory.ready();
    if (initialized ? inventory.clear(storage_error) : inventory.format(storage_error)) {
        latest = SpoolView{};
        last_read_ms = 0;
        last_blocks_read = 0;
        last_pages_read = 0;
        last_type2 = false;
        last_capture_json.clear();
        last_saved_id.clear();
        list_page = 0;
        list_ids.clear();
        list_rows.clear();
        banner = "Ready to scan";
        banner_error = false;
        reader.allowRescan();
        startBleIfReady();
        setPage(Page::Scan);
        Serial.println("Storage initialized; saved inventory is empty.");
    } else {
        Serial.printf("Storage setup failed: %s\n", storage_error.c_str());
        setPage(Page::Storage);
    }
    noteActivity();
}

void handleButton(int button) {
    if (page == Page::ConfirmOwner) {
        if (!confirmation_armed) return;
        if (button == 0) { updates.rejectPendingKey(); setPage(Page::Update); }
        if (button == 2) {
            std::string error;
            if (!updates.confirmPendingKey(error)) Serial.println(error.c_str());
            setPage(Page::Update);
        }
        return;
    }
    if (page == Page::ConfirmOwnerReset) {
        if (!confirmation_armed) return;
        if (button == 0) setPage(Page::Settings);
        if (button == 2) {
            std::string error;
            if (!updates.forgetOwnerKey(error)) Serial.println(error.c_str());
            setPage(Page::Settings);
        }
        return;
    }
    if (page == Page::ConfirmErase) {
        if (!confirmation_armed) return;
        if (button == 0) setPage(inventory.ready() ? Page::Scan : Page::Storage);
        if (button == 2) resetInventory();
        return;
    }
    if (page == Page::Storage) {
        if (button == 0) {
            if (inventory.begin(storage_error)) {
                startBleIfReady();
                setPage(Page::Scan);
            } else dirty = true;
        }
        return;
    }
    if (page == Page::Settings) {
        if (button == 0) setPage(Page::Sync);
        return;
    }
    if (page == Page::Update) {
        if (button == 0) setPage(Page::Sync);
        if (button == 1 && !updates.busy()) { reader.allowRescan(); dirty = true; }
        return;
    }
    if (page == Page::Sync && button == 1) {
        if (ble_started && ble.isExporting()) return;
        std::string error;
        if (updates.openWindow(error)) {
            reader.allowRescan();
            setPage(Page::Update);
        } else { ble_status = error; dirty = true; }
        return;
    }
    if (page == Page::Sync && button == 2) { setPage(Page::Settings); return; }
    if (button == 0) {
        reader.allowRescan();
        banner = "Ready to scan";
        banner_error = false;
        setPage(Page::Scan);
    } else if (button == 1) {
        if (page == Page::List) ++list_page;
        setPage(Page::List);
    } else if (button == 2 && page != Page::Sync) {
        setPage(Page::Sync);
    }
}

void handleInput(bool consumeContact) {
    if (M5.BtnPWR.wasClicked()) queueManualSleep();
    if (consumeContact) {
        hold_started_ms = 0;
        return;
    }
    const auto touch = M5.Touch.getDetail();
    if (touch.wasPressed() && touch.x >= kSleepButtonX &&
        touch.x < kSleepButtonX + kSleepButtonWidth && touch.y >= 3 && touch.y < 32) {
        queueManualSleep();
        return;
    }
    // A requested sleep consumes the initiating contact until release.
    if (manual_sleep_pending) return;
    const bool touch_down = touch.isPressed();
    const bool right_pressed = M5.BtnC.isPressed() ||
        (touch_down && touch.y >= kNavY && touch.x >= 214);
    const bool middle_pressed = M5.BtnB.isPressed() ||
        (touch_down && touch.y >= kNavY && touch.x >= 107 && touch.x < 214);
    const bool any_pressed = touch_down || M5.BtnA.isPressed() ||
                             M5.BtnB.isPressed() || M5.BtnC.isPressed();
    if ((page == Page::ConfirmErase || page == Page::ConfirmOwner || page == Page::ConfirmOwnerReset) &&
        !confirmation_armed && !any_pressed) {
        confirmation_armed = true;
        dirty = true;
    }
    const bool hold_clear = (page == Page::Storage || page == Page::Settings) && right_pressed;
    const bool hold_pair = page == Page::Settings && middle_pressed && !right_pressed;
    if ((hold_clear || hold_pair) && !(ble_started && ble.isExporting()) && !updates.busy()) {
        if (!hold_started_ms) hold_started_ms = millis();
        dirty = true;
        if (millis() - hold_started_ms >= kSetupHoldMs) {
            confirmation_armed = false;
            setPage(hold_pair ? Page::ConfirmOwnerReset : Page::ConfirmErase);
            return;
        }
    } else if (hold_started_ms) {
        hold_started_ms = 0;
        dirty = true;
    }
    int pressed = -1;
    if (touch.wasPressed() && touch.y >= kNavY && touch.y < kHeight)
        pressed = std::min(2, static_cast<int>(touch.x) / 107);
    else if (M5.BtnA.wasPressed()) pressed = 0;
    else if (M5.BtnB.wasPressed()) pressed = 1;
    else if (M5.BtnC.wasPressed()) pressed = 2;
    if (pressed >= 0) handleButton(pressed);
}

void enterSleep(bool manual) {
    if (sleepBlocked()) {
        powerNotice("Finish the current task to sleep.");
        return;
    }
    bool bluetooth_stopped = false;
    bool restart_required = false;
    std::string error;
    Serial.println("Sleeping; tap the screen to wake.");
    // The helper verifies touch wake before changing any powered component.
    // BLE shutdown checks connections and queued work again at the boundary.
    scanner_sleep::enterDeepSleep(reader, [&](std::string& stop_error) {
        if (sleepBlocked()) {
            stop_error = "Finish the current task to sleep.";
            return false;
        }
        if (!ble.stopForSleep(stop_error, restart_required)) return false;
        updates.closeWindow();
        return true;
    }, error, bluetooth_stopped, !manual);

    // Deep sleep returns through setup(). Reaching here means a preflight or
    // hardware step failed. A partial radio shutdown is recovered by reboot.
    M5.Display.setBrightness(kAwakeBrightness);
    display_dimmed = false;
    power_policy.notifyWake(millis(), usb_connected);
    Serial.printf("Sleep needs attention: %s\n", error.c_str());
    if (bluetooth_stopped || restart_required) {
        powerNotice("Restoring scanner; restarting...");
        render();
        Serial.flush();
        delay(600);
        ESP.restart();
        return;
    }
    powerNotice(error.empty() ? "Sleep needs another try." : error);
}

void processScan(const ScanResult& scan) {
    reading = false;
    noteActivity();
    last_read_ms = scan.elapsed_ms;
    last_blocks_read = scan.blocks_read;
    last_pages_read = scan.pages_read;
    last_type2 = !scan.json.empty();
    last_capture_json.clear();
    last_saved_id.clear();
    if (!scan.error.empty()) {
        banner = "Scan needs attention";
        banner_error = true;
        reader_error = scan.error;
        Serial.printf("Scan: %s (%lu ms)\n", scan.error.c_str(),
                      static_cast<unsigned long>(scan.elapsed_ms));
        latest = SpoolView{};
        latest.material = "Lift tag and try again";
        latest.color = scan.error;
        dirty = true;
        return;
    }
    std::string json = scan.json, error;
    if (json.empty() && !bambu::decodeTag(scan.dump, json, error)) {
        banner = "Read incomplete";
        banner_error = true;
        latest = SpoolView{};
        latest.material = "Lift tag and try again";
        latest.color = error;
        Serial.printf("Decode: %s (%u blocks)\n", error.c_str(), scan.blocks_read);
        dirty = true;
        return;
    }
    JsonDocument captured;
    if (last_type2) {
        last_capture_json = json;
        last_capture_ms = millis();
        deserializeJson(captured, json);
        const std::string id = captured["spool_id"] | "";
        std::string previous, previousError;
        bool registered = false;
        if (inventory.readRecord(id, previous, previousError)) {
            JsonDocument saved;
            if (!deserializeJson(saved, previous)) registered = saved["registration"].is<JsonObject>();
        }
        if (scan.needs_registration && !registered) {
            latest = SpoolView{};
            latest.id = id;
            latest.complete = captured["capture_complete"] | false;
            if (!latest.complete || scan.format != "unknown") {
                latest.material = "Lift tag and rescan";
                latest.color = "Full tag details need another read";
                banner = "Read needs attention";
                banner_error = true;
            } else {
                latest.material = "Tag ready to register";
                latest.color = "Use SYNC > UPDATE and your Mac";
                banner = "Sticker detected";
                banner_error = false;
            }
            dirty = true;
            return;
        }
    }
    bool added = false;
    if (!inventory.save(json, added, error)) {
        banner = "Storage needs attention";
        banner_error = true;
        latest = viewOf(json);
        latest.color = error;
        Serial.printf("Save failed: %s\n", error.c_str());
        dirty = true;
        return;
    }
    // Only a committed record receives the saved banner and tactile feedback.
    if (last_type2) {
        std::string saved;
        if (inventory.readRecord(captured["spool_id"] | "", saved, error)) {
            json = saved;
            last_capture_json = saved;
        }
    }
    latest = viewOf(json);
    last_saved_id = latest.id;
    last_saved_ms = millis();
    banner = added ? "Spool saved" : "Spool updated";
    if (!latest.complete) banner += " (partial)";
    banner_error = false;
    M5.Power.setVibration(added ? 180 : 140);
    vibration_until_ms = millis() + 70;
    Serial.printf("%s %s | %u %s | %lu ms | %u saved\n",
                  added ? "Saved" : "Updated", latest.id.c_str(), last_type2 ? scan.pages_read : scan.blocks_read,
                  last_type2 ? "pages" : "blocks",
                  static_cast<unsigned long>(scan.elapsed_ms),
                  static_cast<unsigned>(inventory.count()));
    if (!scan.warning.empty()) Serial.println(scan.warning.c_str());
    dirty = true;
}
}  // namespace

void setup() {
    // Begin trial-boot supervision before hardware/storage initialization.
    updates.tick();
    const bool woke_from_sleep = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0;
    scanner_sleep::restoreWakePin();
    M5.begin();
    Serial.begin(115200);
    Serial.printf("Bambu Core2 Scanner firmware %s\n", scanner::kFirmwareVersion);
    // M5GFX Core2 uses a native 320x240 ILI9342 panel and rotation offset 0.
    M5.Display.setRotation(0);
    Serial.printf("Display geometry: %d x %d (rotation 0).\n",
                  static_cast<int>(M5.Display.width()), static_cast<int>(M5.Display.height()));
    M5.Display.setBrightness(kAwakeBrightness);
    canvas.setPsram(true);
    canvas.setColorDepth(16);
    canvas_ready = canvas.createSprite(kWidth, kHeight) != nullptr;
    M5.Power.setVibration(0);
    external_power_ok = M5.Power.setExtOutput(true);
    battery_percent = M5.Power.getBatteryLevel();
    usb_connected = usbPowerPresent();
    if (!external_power_ok)
        Serial.println("External power enable needs attention; charge the Core2 battery.");
    delay(60);
    if (!reader.begin(reader_error)) {
        Serial.printf("RFID2: %s\n", reader_error.c_str());
    } else {
        Serial.printf("RFID2 ready at 0x28, register version 0x%02X.\n", reader.version());
    }
    if (!inventory.begin(storage_error)) {
        page = Page::Storage;
        Serial.printf("Storage setup required: %s\n", storage_error.c_str());
    } else {
        Serial.printf("Inventory ready: %u saved spools.\n", static_cast<unsigned>(inventory.count()));
        startBleIfReady();
    }
    next_hardware_retry_ms = millis() + 5000;
    healthy_since_ms = millis();
    if (woke_from_sleep) {
        power_policy.notifyWake(millis(), usb_connected);
        Serial.println("Woke from touch sleep; saved inventory restored.");
    }
    render();
}

void loop() {
    M5.update();
    if (ble_started) ble.tick();
    updates.tick();
    if (updates.hasPendingKey() && page == Page::Update) {
        confirmation_armed = false;
        setPage(Page::ConfirmOwner);
    } else if (page == Page::ConfirmOwner && !updates.hasPendingKey()) setPage(Page::Update);
    if (page == Page::Update && !updates.isWindowOpen() && !updates.busy()) setPage(Page::Sync);
    // The first touch on a dimmed/waking screen only restores brightness.
    const auto input_policy = updatePowerPolicy();
    handleInput(input_policy.consumeTouch);
    const uint32_t now = millis();
    if (vibration_until_ms && static_cast<int32_t>(now - vibration_until_ms) >= 0) {
        M5.Power.setVibration(0);
        vibration_until_ms = 0;
    }
    if (power_notice_until_ms && static_cast<int32_t>(now - power_notice_until_ms) >= 0) {
        power_notice.clear();
        power_notice_until_ms = 0;
        dirty = true;
    }
    if (static_cast<int32_t>(now - next_hardware_retry_ms) >= 0) {
        next_hardware_retry_ms = now + 5000;
        if (!external_power_ok) external_power_ok = M5.Power.setExtOutput(true);
        if (!reader.ready() && !updates.busy()) {
            reader.begin(reader_error);
            dirty = true;
        }
    }
    if (static_cast<int32_t>(now - next_status_ms) >= 0) {
        next_status_ms = now + 1000;
        const int battery = M5.Power.getBatteryLevel();
        const bool on_usb = usbPowerPresent();
        const std::string status = ble_started ? ble.status() : "Storage setup required";
        const std::string updater = updates.status() + std::to_string(updates.progressPercent());
        if (battery != battery_percent || on_usb != usb_connected || status != ble_status || updater != update_status || page == Page::Update) {
            battery_percent = battery;
            usb_connected = on_usb;
            ble_status = status;
            update_status = updater;
            dirty = true;
        }
    }
    if (!boot_confirmed && now - healthy_since_ms >= 10000 && inventory.ready() && catalog_ready &&
        ble_started && ble.ready() && M5.Display.width() == kWidth && M5.Display.height() == kHeight) {
        std::string error;
        if (updates.confirmHealthyBoot(error)) {
            boot_confirmed = true;
            Serial.println("Startup health confirmed; firmware accepted.");
        } else Serial.println(error.c_str());
    }
    if (dirty) render();
    if ((page == Page::Scan || page == Page::Update) && inventory.ready() && reader.ready() &&
        !manual_sleep_pending && !(ble_started && ble.isExporting()) && !updates.busy() && !updates.hasPendingKey()) {
        ScanResult scan;
        if (reader.poll(scan, []() {
                reading = true;
                noteActivity();
                banner_error = false;
                render();
            })) {
            processScan(scan);
        }
    }
    // Poll NFC first so a newly presented tag wins over an idle deadline.
    const bool manual_request = manual_sleep_pending && !screenContactActive();
    const auto sleep_policy = updatePowerPolicy(manual_request);
    if (manual_request) manual_sleep_pending = false;
    if (sleep_policy.manualSleepDeclined) powerNotice("Finish the current task to sleep.");
    if (sleep_policy.requestSleep) enterSleep(manual_request);
    delay(5);
}

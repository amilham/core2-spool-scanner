// SPDX-License-Identifier: GPL-3.0-only
#include "TagReader.h"
#include <ArduinoJson.h>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>

unsigned assertions = 0;
void expect(bool value, const char* message) {
    ++assertions;
    if (!value) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}
const std::string payload = "{\"protocol\":\"openspool\",\"version\":\"1.0\",\"type\":\"PLA\","
    "\"color_hex\":\"102030\",\"brand\":\"Polymaker\",\"min_temp\":\"190\",\"max_temp\":\"230\"}";

void reset(unsigned model = 215) {
    fake_tag = FakeTag{};
    fake_connected = true;
    fake_wire_ends = 0;
    fake_pin_inputs = 0;
    fake_millis += 1000;
    fake_tag.memory.resize(model == 213 ? 180 : model == 215 ? 540 : 924);
    fake_tag.user_end = model == 213 ? 40 : model == 215 ? 130 : 226;
    fake_tag.version[6] = model == 213 ? 0x0F : model == 215 ? 0x11 : 0x13;
    const uint8_t cc[] = {0xE1,0x10,static_cast<uint8_t>(model == 213 ? 0x12 : model == 215 ? 0x3E : 0x6D),0};
    std::copy_n(cc, 4, fake_tag.memory.begin() + 12);
}

void scan(TagReader& reader, ScanResult& result) {
    std::string error;
    expect(reader.begin(error), "reader initializes");
    expect(reader.poll(result), "tag produces a scan");
    expect(result.error.empty(), "scan completed without a transport error");
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string fixtures = argv[1];
    for (unsigned model : {213u, 215u, 216u}) {
        reset(model);
        TagReader reader; ScanResult result; scan(reader, result);
        expect(result.needs_registration, "blank tag requests registration");
        expect(result.pages_read == fake_tag.user_end - 4, "all user pages read");
        expect(fake_tag.authenticate_calls == 0, "Type2 avoids Classic authentication");
        expect(fake_tag.writes.empty(), "scan never writes");
        expect(result.tag_uid == "04112233445566", "UID preserves RF byte order");
        for (unsigned page : fake_tag.reads) expect(page + 3 < fake_tag.user_end, "read stays below lock/config pages");
        fake_millis += 200;
        expect(!reader.poll(result), "held tag debounces");
        reader.allowRescan();
        expect(reader.poll(result), "explicit rescan reads a held tag");
    }
    for (const char* name : {"elegoo_grey_pla.bin", "elegoo_red_pla.bin", "elegoo_dark_blue_pla.bin",
                              "sunlu_roasted_chestnut_tigertag_plus.bin"}) {
        reset(213);
        std::ifstream stream(fixtures + "/" + name, std::ios::binary);
        fake_tag.memory.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
        expect(fake_tag.memory.size() == 180, "real fixture loaded");
        TagReader reader; ScanResult result; scan(reader, result);
        expect(!result.needs_registration && !result.json.empty(), "factory fixture decodes via actual TagReader");
        expect(result.format == (name[0] == 's' ? "tigertag_plus" : "elegoo_canvas"), "format routed before Classic");
    }
    reset(215); fake_tag.version_ok = false;
    {
        TagReader reader; ScanResult result; scan(reader, result);
        expect(result.pages_read == 124, "unsupported GET_VERSION falls back to CC capacity");
        std::string error;
        expect(!reader.writeBlankOpenSpool(result.tag_uid, payload, error), "writer requires verified NTAG model");
        expect(fake_tag.writes.empty(), "unknown model leaves memory unchanged");
    }
    reset(215); fake_tag.fail_read_page = 20;
    {
        TagReader reader; ScanResult result; scan(reader, result);
        expect(result.pages_read == 16 && !result.warning.empty(), "page failure produces bounded partial diagnostic");
        std::string error;
        expect(!reader.writeBlankOpenSpool(result.tag_uid, payload, error), "partial capture prevents writes");
        expect(fake_tag.writes.empty(), "partial capture has zero writes");
    }
    for (unsigned model : {215u, 216u}) {
        reset(model);
        TagReader reader; ScanResult result; scan(reader, result);
        const auto system_before = std::vector<uint8_t>(fake_tag.memory.begin(), fake_tag.memory.begin() + 16);
        const auto config_before = std::vector<uint8_t>(fake_tag.memory.begin() + fake_tag.user_end * 4, fake_tag.memory.end());
        std::string error;
        expect(reader.writeBlankOpenSpool(result.tag_uid, payload, error), "blank NTAG writes and verifies OpenSpool");
        expect(!fake_tag.writes.empty() && fake_tag.writes.front().page == 4, "writer stages NDEF header first");
        expect(fake_tag.writes.front().data[1] == 0, "staged NDEF length is zero");
        expect(fake_tag.writes.back().page == 4 && fake_tag.writes.back().data[1] != 0, "NDEF length committed last");
        expect(fake_tag.reads_after_writes > 2, "body and final header receive readback");
        for (const auto& w : fake_tag.writes) expect(w.page >= 4 && w.page < fake_tag.user_end, "write touches user pages only");
        expect(std::equal(system_before.begin(), system_before.end(), fake_tag.memory.begin()), "UID, lock bits and CC unchanged");
        expect(std::equal(config_before.begin(), config_before.end(), fake_tag.memory.begin() + fake_tag.user_end * 4), "config/password tail unchanged");
        expect(reader.poll(result), "successful write allows immediate rescan");
        expect(result.format == "openspool" && !result.needs_registration, "written label roundtrips through TagReader");
        const size_t writes = fake_tag.writes.size();
        expect(!reader.writeBlankOpenSpool(result.tag_uid, payload, error), "existing NDEF content protected from replacement");
        expect(fake_tag.writes.size() == writes, "replacement refusal has zero additional writes");
    }
    reset(215);
    {
        TagReader reader; ScanResult result; scan(reader, result);
        std::string error;
        expect(!reader.writeBlankOpenSpool("FFFFFFFFFFFFFF", payload, error), "mismatched authorized UID rejected");
        fake_tag.uid[0] = 0x05;
        expect(!reader.writeBlankOpenSpool(result.tag_uid, payload, error), "fresh different tag rejected");
        expect(fake_tag.writes.empty(), "UID mismatch leaves memory unchanged");
    }
    reset(216);
    {
        TagReader reader; ScanResult result; scan(reader, result); std::string error;
        JsonDocument document; deserializeJson(document, payload);
        document["name"] = std::string(120, 'N');
        document["manufacturer_sku"] = std::string(120, 'S');
        std::string long_payload; serializeJson(document, long_payload);
        expect(reader.writeBlankOpenSpool(result.tag_uid, long_payload, error), "extended NDEF/TLV writes safely");
        expect(fake_tag.memory[17] == 255, "extended TLV length is committed");
        expect(reader.poll(result) && result.format == "openspool", "extended write roundtrips through reader");
    }
    reset(215); fake_tag.memory[500] = 1;
    {
        TagReader reader; ScanResult result; scan(reader, result); std::string error;
        expect(!reader.writeBlankOpenSpool(result.tag_uid, payload, error), "hidden existing user data prevents write");
        expect(fake_tag.writes.empty(), "existing data remains unchanged");
    }
    reset(215); fake_tag.fail_write_page = 6;
    {
        TagReader reader; ScanResult result; scan(reader, result); std::string error;
        expect(!reader.writeBlankOpenSpool(result.tag_uid, payload, error), "write failure is reported");
        expect(fake_tag.memory[16] == 3 && fake_tag.memory[17] == 0, "failed body write never publishes NDEF length");
        expect(fake_tag.writes.back().page != 4, "failed body prevents final commit");
    }
    reset(215); fake_tag.corrupt_readback_page = 8;
    {
        TagReader reader; ScanResult result; scan(reader, result); std::string error;
        expect(!reader.writeBlankOpenSpool(result.tag_uid, payload, error), "mismatched body readback is reported");
        expect(fake_tag.memory[17] == 0, "mismatched body stays uncommitted");
    }
    reset(215);
    {
        TagReader reader; ScanResult result; scan(reader, result); std::string error;
        expect(!reader.writeBlankOpenSpool(result.tag_uid, "{}", error), "malformed OpenSpool is rejected before writing");
        expect(fake_tag.writes.empty(), "malformed payload leaves blank tag intact");
    }
    reset(); fake_tag.sak=8; fake_tag.uid={1,2,3,4}; fake_tag.memory.resize(1024);
    {
        TagReader reader; ScanResult result; scan(reader, result);
        expect(result.format == "bambu" && result.json.empty(), "Classic preserves original Bambu decoder path");
        expect(fake_tag.authenticate_calls == 16 && result.blocks_read == 48, "Classic reads authenticated data blocks");
        expect(result.dump.read_mask == UINT64_C(0x7777777777777777), "Classic excludes every sector trailer");
        expect(fake_tag.writes.empty(), "Bambu scan stays read-only");
    }
    reset(); fake_connected=false;
    {
        TagReader reader; std::string error;
        expect(!reader.begin(error) && !error.empty(), "disconnected reader fails cleanly");
        expect(reader.suspend(error), "already absent reader permits sleep");
        expect(fake_wire_ends == 1 && fake_pin_inputs == 2, "absent reader still releases external I2C");
    }
    reset();
    {
        TagReader reader; std::string error;
        expect(reader.begin(error) && fake_tag.antenna_on, "reader starts with RF enabled");
        const auto before = fake_tag.memory;
        expect(reader.suspend(error), "reader suspends after verified RF and software shutdown");
        expect(!reader.ready() && !fake_tag.antenna_on && fake_tag.command == 0x10,
               "suspended reader has RF disabled and power-down set");
        expect(fake_wire_ends == 1 && fake_pin_inputs == 2, "suspend releases I2C and both external pins");
        expect(fake_tag.memory == before && fake_tag.writes.empty(), "suspend leaves spool tag memory intact");
        expect(reader.begin(error) && reader.ready() && fake_tag.antenna_on && fake_tag.command == 0,
               "begin recovers a USB-powered reader after software sleep");
    }
    reset();
    {
        TagReader reader; std::string error; expect(reader.begin(error), "sleep fault reader starts");
        fake_tag.fail_antenna_off = true;
        expect(!reader.suspend(error) && !error.empty(), "RF shutdown readback failure blocks sleep");
        expect(!reader.ready() && fake_wire_ends == 0, "failed RF shutdown asks caller to restart");
    }
    reset();
    {
        TagReader reader; std::string error; expect(reader.begin(error), "power-down fault reader starts");
        fake_tag.fail_power_down = true;
        expect(!reader.suspend(error) && !error.empty(), "software power-down readback failure blocks sleep");
    }
    reset();
    {
        TagReader reader; std::string error; expect(reader.begin(error), "disconnect race reader starts");
        fake_connected = false;
        expect(!reader.suspend(error) && !error.empty(), "new reader disconnect during shutdown is reported");
    }
    reset();
    {
        TagReader reader; std::string error;
        expect(reader.suspend(error), "never initialized reader permits sleep");
        expect(fake_wire_ends == 0 && fake_pin_inputs == 2, "uninitialized reader releases pins without ending unused Wire");
    }
    std::cout << "TagReader host integration: " << assertions << " assertions passed\n";
}

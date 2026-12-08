// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "Arduino.h"
#include "Wire.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

struct FakeTag {
    std::vector<uint8_t> memory;
    std::array<uint8_t, 8> version{{0,4,4,2,1,0,0x11,3}};
    std::vector<uint8_t> uid{4,17,34,51,68,85,102};
    uint8_t sak = 0;
    bool present = true;
    bool version_ok = true;
    bool auth_ok = true;
    int fail_read_page = -1;
    int fail_write_page = -1;
    int corrupt_readback_page = -1;
    bool reset_failed = false;
    bool antenna_on = false;
    bool fail_antenna_off = false;
    bool fail_power_down = false;
    uint8_t command = 0;
    unsigned user_end = 130; // first protected/non-user page
    unsigned authenticate_calls = 0;
    unsigned halts = 0;
    unsigned reads_after_writes = 0;
    std::vector<unsigned> reads;
    struct Write { unsigned page; std::array<uint8_t,4> data; };
    std::vector<Write> writes;
};
inline FakeTag fake_tag;

class MFRC522_I2C {
public:
    enum { STATUS_OK=0, STATUS_ERROR=1, STATUS_COLLISION=2 };
    enum { CommandReg, VersionReg, TModeReg, TPrescalerReg, TReloadRegH, TReloadRegL,
           TxASKReg, ModeReg, PCD_SoftReset, PICC_CMD_MF_AUTH_KEY_A, TxControlReg };
    enum { PICC_TYPE_MIFARE_1K, PICC_TYPE_MIFARE_UL, PICC_TYPE_UNKNOWN };
    struct Uid { uint8_t size=0; uint8_t uidByte[10]{}; uint8_t sak=0; } uid;
    struct MIFARE_Key { uint8_t keyByte[6]{}; };
    MFRC522_I2C(unsigned, int, TwoWire*) {}
    void PCD_WriteRegister(unsigned reg, unsigned value) {
        if (reg == CommandReg) {
            fake_tag.command = value == PCD_SoftReset ? 0 :
                (fake_tag.fail_power_down ? 0 : static_cast<uint8_t>(value));
        }
    }
    uint8_t PCD_ReadRegister(unsigned r) {
        if (r == TxControlReg) return fake_tag.antenna_on ? 0x03 : 0;
        if (r == CommandReg && !fake_tag.reset_failed) return fake_tag.command;
        return r == VersionReg ? 0x92 : fake_tag.reset_failed ? 0x10 : 0;
    }
    void PCD_AntennaOn() { fake_tag.antenna_on = true; }
    void PCD_AntennaOff() { if (!fake_tag.fail_antenna_off) fake_tag.antenna_on = false; }
    void PCD_StopCrypto1() {}
    void PICC_HaltA() { ++fake_tag.halts; }
    byte PICC_WakeupA(byte*, byte*) { return fake_tag.present ? STATUS_OK : STATUS_ERROR; }
    bool PICC_ReadCardSerial() {
        uid.size = static_cast<byte>(fake_tag.uid.size());
        std::copy(fake_tag.uid.begin(), fake_tag.uid.end(), uid.uidByte);
        uid.sak = fake_tag.sak;
        return fake_tag.present;
    }
    int PICC_GetType(byte sak) {
        return sak == 0 ? PICC_TYPE_MIFARE_UL : sak == 8 ? PICC_TYPE_MIFARE_1K : PICC_TYPE_UNKNOWN;
    }
    byte PCD_CalculateCRC(byte*, byte, byte* crc) { crc[0]=0; crc[1]=0; return STATUS_OK; }
    byte PCD_TransceiveData(byte* command, byte length, byte* out, byte* out_size,
                            byte*, byte, bool) {
        if (!fake_tag.version_ok || length != 3 || command[0] != 0x60 || *out_size < 10) return STATUS_ERROR;
        std::copy(fake_tag.version.begin(), fake_tag.version.end(), out);
        out[8]=0; out[9]=0; *out_size=10; return STATUS_OK;
    }
    byte PCD_Authenticate(byte, byte, MIFARE_Key*, Uid*) {
        ++fake_tag.authenticate_calls;
        return fake_tag.auth_ok ? STATUS_OK : STATUS_ERROR;
    }
    byte MIFARE_Read(byte page, byte* out, byte* out_size) {
        fake_tag.reads.push_back(page);
        ++fake_millis;
        if (*out_size < 18 || int(page) == fake_tag.fail_read_page || !fake_tag.present) return STATUS_ERROR;
        size_t start = size_t(page) * (fake_tag.sak == 8 ? 16 : 4);
        if (start + 16 > fake_tag.memory.size()) return STATUS_ERROR;
        // Any crossing into lock/config pages fails: catches boundary mistakes.
        if (fake_tag.sak == 0 && unsigned(page) + 3 >= fake_tag.user_end) return STATUS_ERROR;
        std::copy_n(fake_tag.memory.begin() + start, 16, out);
        if (!fake_tag.writes.empty()) {
            ++fake_tag.reads_after_writes;
            if (int(page) == fake_tag.corrupt_readback_page) out[4] ^= 1;
        }
        out[16]=0; out[17]=0; *out_size=18;
        return STATUS_OK;
    }
    byte MIFARE_Ultralight_Write(byte page, byte* bytes, byte size) {
        if (size != 4 || page < 4 || page >= fake_tag.user_end ||
            int(page) == fake_tag.fail_write_page || !fake_tag.present) return STATUS_ERROR;
        FakeTag::Write w{page, {{bytes[0],bytes[1],bytes[2],bytes[3]}}};
        fake_tag.writes.push_back(w);
        std::copy_n(bytes, 4, fake_tag.memory.begin() + size_t(page) * 4);
        return STATUS_OK;
    }
};

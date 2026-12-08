// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "Arduino.h"
inline bool fake_connected = true;
inline unsigned fake_wire_ends = 0;
class TwoWire {
public:
    bool begin(int, int, unsigned) { return true; }
    bool end() { ++fake_wire_ends; return true; }
    void setTimeOut(unsigned) {}
    void beginTransmission(unsigned) {}
    uint8_t endTransmission() { return fake_connected ? 0 : 4; }
};
inline TwoWire Wire;

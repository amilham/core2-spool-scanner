// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <functional>
#include <string>
#include <vector>

class UpdateManager;

class BleExporter {
public:
    using ListIds = std::function<bool(std::vector<std::string>&, std::string&)>;
    using ReadRecord = std::function<bool(const std::string&, std::string&, std::string&)>;
    using InspectCandidate = std::function<bool(std::string& json, std::string& error)>;
    void begin(ListIds listIds, ReadRecord readRecord, UpdateManager* updates = nullptr,
               InspectCandidate inspect = {});
    void tick();
    bool ready() const;
    bool isConnected() const;
    bool isExporting() const;
    std::string status() const;
    // Deep-sleep shutdown only. A true restartRequired means the BLE stack was
    // touched and the caller must reboot if hardware sleep subsequently fails.
    // An existing connection/transfer is refused before shutdown starts.
    bool stopForSleep(std::string& error, bool& restartRequired);
};

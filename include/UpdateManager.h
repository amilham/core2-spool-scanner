// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include "FirmwareVersion.h"

// All methods run on the Arduino main loop. BLE callbacks enqueue bytes only.
class UpdateManager {
public:
    using CatalogCommit = std::function<bool(const std::string& stagedPath, std::string& error)>;
    using RegistrationCommit = std::function<bool(const std::string& json, std::string& error)>;
    using CatalogVersion = std::function<std::string()>;

    void begin(CatalogCommit catalog, RegistrationCommit registration,
               CatalogVersion catalogVersion, const std::string& firmwareVersion = scanner::kFirmwareVersion);
    bool openWindow(std::string& error, uint32_t seconds = 900);
    void closeWindow();
    bool isWindowOpen() const;
    bool busy() const;
    bool hasOwnerKey() const;
    bool hasPendingKey() const;
    std::string pendingFingerprint() const;
    std::string ownerFingerprint() const;
    bool confirmPendingKey(std::string& error);
    void rejectPendingKey();
    // Local UI only: expose behind a separate physical confirmation if desired.
    bool forgetOwnerKey(std::string& error);
    std::string status() const;
    unsigned progressPercent() const;

    void tick();
    bool isTrialBoot() const;
    bool confirmHealthyBoot(std::string& error);

    // BLE transport integration. Caller checks connection generation first.
    void connectionChanged();
    void receive(const uint8_t* frame, size_t length, bool exportBusy);
    uint32_t statusRevision() const;
    std::string statusJson() const;
    void statusPacket(uint8_t output[20]) const;
};

// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace scanner_power {

constexpr std::uint32_t kDimAfterMs = 30U * 1000U;
constexpr std::uint32_t kSleepAfterMs = 180U * 1000U;

struct Input {
    std::uint32_t nowMs = 0;
    bool usbConnected = false;
    // An active scan, transfer, BLE connection, pairing, or trial boot.
    // This blocks both automatic sleep and an explicit manual request.
    bool busy = false;
    // An idle update window can hold the screen awake while still allowing
    // the caller to close that window for an explicit manual sleep request.
    bool keepAwake = false;
    // Real activity, including every tick of a held hardware button.
    bool activity = false;
    // Current contact state, including the entire duration of a held touch.
    bool touchActive = false;
    // A one-shot user request; a declined request is never queued.
    bool manualSleepRequested = false;
};

struct Decision {
    bool dimmed = false;
    // The caller performs its final hardware/busy checks and enters sleep.
    // This remains true for an overdue idle device until activity or wake.
    bool requestSleep = false;
    bool manualSleepDeclined = false;
    // Suppress touch UI handling for this tick, including the release tick.
    bool consumeTouch = false;
};

// Pure millis-based policy: hardware I/O and brightness values belong to the
// caller. First update starts a fresh idle period, even at a nonzero uptime.
class Policy {
public:
    Decision update(const Input& input) noexcept;

    // Call when resuming from sleep, including setup after a deep-sleep wake
    // boot. A fresh Policy resets timing; this also consumes the wake contact
    // through its release so that contact cannot activate the new screen.
    void notifyWake(std::uint32_t nowMs, bool usbConnected) noexcept;

private:
    void initialize(std::uint32_t nowMs, bool usbConnected) noexcept;

    std::uint32_t lastActivityMs_ = 0;
    bool initialized_ = false;
    bool usbConnected_ = false;
    bool dimmed_ = false;
    bool heldAwake_ = false;
    bool touchActive_ = false;
    bool consumeThroughRelease_ = false;
};

}  // namespace scanner_power

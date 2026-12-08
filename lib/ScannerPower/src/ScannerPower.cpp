// SPDX-License-Identifier: GPL-3.0-only
#include "ScannerPower.h"

namespace scanner_power {

void Policy::initialize(std::uint32_t nowMs, bool usbConnected) noexcept {
    lastActivityMs_ = nowMs;
    initialized_ = true;
    usbConnected_ = usbConnected;
    dimmed_ = false;
    heldAwake_ = false;
    touchActive_ = false;
    consumeThroughRelease_ = false;
}

void Policy::notifyWake(std::uint32_t nowMs, bool usbConnected) noexcept {
    initialize(nowMs, usbConnected);
    consumeThroughRelease_ = true;
}

Decision Policy::update(const Input& input) noexcept {
    if (!initialized_) {
        initialize(input.nowMs, input.usbConnected);
    }

    const bool heldAwake = input.busy || input.keepAwake;
    const bool holdFinished = heldAwake_ && !heldAwake;
    const bool usbChanged = usbConnected_ != input.usbConnected;
    const bool touchReleased = touchActive_ && !input.touchActive;

    if (dimmed_ && input.touchActive) {
        consumeThroughRelease_ = true;
    }

    if (input.activity || input.touchActive || touchReleased ||
        input.manualSleepRequested || heldAwake || holdFinished || usbChanged) {
        lastActivityMs_ = input.nowMs;
    }

    // Unsigned elapsed-time arithmetic handles the millis() rollover. These
    // short deadlines assume the caller continues ticking while awake.
    const std::uint32_t idleMs = input.nowMs - lastActivityMs_;
    dimmed_ = idleMs >= kDimAfterMs;

    Decision result;
    result.dimmed = dimmed_;
    result.consumeTouch = consumeThroughRelease_;

    // Clear after publishing the decision so release-triggered UI actions
    // from the wake gesture are consumed as well as its initial press.
    if (consumeThroughRelease_ && !input.touchActive) {
        consumeThroughRelease_ = false;
    }

    if (input.manualSleepRequested && !result.consumeTouch) {
        result.manualSleepDeclined = input.busy;
        result.requestSleep = !input.busy;
    } else if (!input.usbConnected && !heldAwake && idleMs >= kSleepAfterMs) {
        result.requestSleep = true;
    }

    usbConnected_ = input.usbConnected;
    heldAwake_ = heldAwake;
    touchActive_ = input.touchActive;
    return result;
}

}  // namespace scanner_power

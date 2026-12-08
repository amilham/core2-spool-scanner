// SPDX-License-Identifier: GPL-3.0-only
#include "ScannerPower.h"

#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using scanner_power::Decision;
using scanner_power::Input;
using scanner_power::Policy;

namespace {

unsigned checks = 0;

void expect(bool condition, const char* explanation) {
    ++checks;
    if (!condition) {
        throw std::runtime_error(explanation);
    }
}

Input at(std::uint32_t nowMs, bool usb = false) {
    Input input;
    input.nowMs = nowMs;
    input.usbConnected = usb;
    return input;
}

void expectAwake(const Decision& decision) {
    expect(!decision.dimmed, "Expected full brightness");
    expect(!decision.requestSleep, "Expected the device to remain awake");
}

}  // namespace

int main() {
    const std::vector<std::pair<std::string, std::function<void()>>> tests = {
        {"boot starts a fresh idle period at an arbitrary uptime", [] {
            Policy policy;
            expectAwake(policy.update(at(900000)));
            expectAwake(policy.update(at(929999)));
            expect(policy.update(at(930000)).dimmed, "Dim after thirty idle seconds from boot");
        }},
        {"battery deadlines apply at thirty and one hundred eighty seconds", [] {
            Policy policy;
            policy.update(at(0));
            expectAwake(policy.update(at(29999)));
            auto decision = policy.update(at(30000));
            expect(decision.dimmed && !decision.requestSleep, "Dim before sleeping");
            decision = policy.update(at(179999));
            expect(decision.dimmed && !decision.requestSleep, "Preserve the complete idle grace period");
            expect(policy.update(at(180000)).requestSleep, "Request sleep at the battery deadline");
        }},
        {"USB power permits dimming and keeps the scanner awake", [] {
            Policy policy;
            policy.update(at(0, true));
            for (const std::uint32_t now : {30000U, 180000U, 3600000U}) {
                const auto decision = policy.update(at(now, true));
                expect(decision.dimmed, "Idle USB screen should dim");
                expect(!decision.requestSleep, "USB power should inhibit automatic sleep");
            }
        }},
        {"ordinary activity restarts both idle deadlines", [] {
            Policy policy;
            policy.update(at(0));
            expect(policy.update(at(179999)).dimmed, "Screen should already be dim");
            auto input = at(180000);
            input.activity = true;
            const auto decision = policy.update(input);
            expectAwake(decision);
            expect(!decision.consumeTouch, "A completed scan is not a touch gesture");
            expectAwake(policy.update(at(209999)));
            expect(!policy.update(at(359999)).requestSleep, "Activity grants a complete sleep grace period");
            expect(policy.update(at(360000)).requestSleep, "Sleep becomes eligible after the new deadline");
        }},
        {"held hardware buttons remain activity every tick", [] {
            Policy policy;
            policy.update(at(0));
            for (const std::uint32_t now : {10000U, 100000U, 500000U}) {
                auto input = at(now);
                input.activity = true;
                expectAwake(policy.update(input));
            }
            expectAwake(policy.update(at(529999)));
            expect(policy.update(at(530000)).dimmed, "Start dim timing after the last held-button activity");
        }},
        {"held touch stays awake and release starts a fresh idle period", [] {
            Policy policy;
            policy.update(at(0));
            for (const std::uint32_t now : {10000U, 100000U, 500000U}) {
                auto input = at(now);
                input.touchActive = true;
                expectAwake(policy.update(input));
            }
            expectAwake(policy.update(at(510000)));
            expectAwake(policy.update(at(539999)));
            expect(policy.update(at(540000)).dimmed, "Release is the last touch activity");
        }},
        {"plugging in USB restores brightness and restarts dim timing", [] {
            Policy policy;
            policy.update(at(0));
            expect(policy.update(at(30000)).dimmed, "Screen should be dim before power changes");
            expectAwake(policy.update(at(40000, true)));
            expectAwake(policy.update(at(69999, true)));
            const auto decision = policy.update(at(70000, true));
            expect(decision.dimmed && !decision.requestSleep, "Resume USB dimming from the plug event");
        }},
        {"unplugging after prolonged USB idle grants a full battery grace period", [] {
            Policy policy;
            policy.update(at(0, true));
            policy.update(at(3600000, true));
            expectAwake(policy.update(at(3600001)));
            expect(!policy.update(at(3780000)).requestSleep, "Unplugging should not immediately sleep");
            expect(policy.update(at(3780001)).requestSleep, "Sleep follows the new battery idle interval");
        }},
        {"busy work at the sleep boundary keeps full brightness", [] {
            Policy policy;
            policy.update(at(0));
            policy.update(at(179999));
            auto input = at(180000);
            input.busy = true;
            expectAwake(policy.update(input));
            input.nowMs = 2000000;
            expectAwake(policy.update(input));
        }},
        {"busy completion grants a full grace period even after a long blocking operation", [] {
            Policy policy;
            auto input = at(1000);
            input.busy = true;
            policy.update(input);
            expectAwake(policy.update(at(500000)));
            expectAwake(policy.update(at(529999)));
            expect(!policy.update(at(679999)).requestSleep, "Measure idle from observed completion");
            expect(policy.update(at(680000)).requestSleep, "Busy completion restarts the battery deadline");
        }},
        {"closing an idle update window grants a fresh automatic-sleep interval", [] {
            Policy policy;
            auto input = at(0);
            input.keepAwake = true;
            policy.update(input);
            input.nowMs = 900000;
            expectAwake(policy.update(input));
            expectAwake(policy.update(at(1000000)));
            expect(!policy.update(at(1179999)).requestSleep, "Window closure grants grace");
            expect(policy.update(at(1180000)).requestSleep, "Idle timeout resumes after window closure");
        }},
        {"manual sleep can close an idle update window", [] {
            Policy policy;
            auto input = at(1000);
            input.keepAwake = true;
            policy.update(input);
            input.nowMs = 2000;
            input.manualSleepRequested = true;
            const auto decision = policy.update(input);
            expect(decision.requestSleep, "An idle window permits explicit sleep");
            expect(!decision.manualSleepDeclined, "The idle window is not an active operation");
        }},
        {"actual busy work declines manual sleep and leaves no queued request", [] {
            Policy policy;
            auto input = at(1000);
            input.busy = true;
            input.keepAwake = true;
            input.manualSleepRequested = true;
            const auto decision = policy.update(input);
            expect(decision.manualSleepDeclined, "Active work must decline manual sleep");
            expect(!decision.requestSleep, "Manual sleep must preserve active work");
            expectAwake(policy.update(at(2000)));
            expect(!policy.update(at(2001)).manualSleepDeclined, "Decline belongs only to the original request");
        }},
        {"manual power-button sleep works while dimmed", [] {
            Policy policy;
            policy.update(at(0));
            expect(policy.update(at(30000)).dimmed, "Establish the dimmed screen");
            auto input = at(30001);
            input.manualSleepRequested = true;
            const auto decision = policy.update(input);
            expect(decision.requestSleep, "A no-touch manual request should enter sleep");
            expect(!decision.consumeTouch, "A power-button request is not a dim-wake touch");
        }},
        {"USB power still permits an explicit manual sleep request", [] {
            Policy policy;
            policy.update(at(0, true));
            auto input = at(1000, true);
            input.manualSleepRequested = true;
            expect(policy.update(input).requestSleep, "USB only inhibits automatic sleep");
        }},
        {"a touch while fully bright remains available to the UI", [] {
            Policy policy;
            policy.update(at(0));
            auto input = at(1000);
            input.touchActive = true;
            expect(!policy.update(input).consumeTouch, "Ordinary touch should reach the UI");
            expect(!policy.update(at(1001)).consumeTouch, "Ordinary release should reach the UI");
        }},
        {"dim-wake contact is consumed through a long hold and release", [] {
            Policy policy;
            policy.update(at(0));
            policy.update(at(30000));
            auto input = at(30001);
            input.touchActive = true;
            auto decision = policy.update(input);
            expectAwake(decision);
            expect(decision.consumeTouch, "The restoring touch should be consumed");
            input.nowMs = 500000;
            decision = policy.update(input);
            expectAwake(decision);
            expect(decision.consumeTouch, "A held wake touch remains consumed");
            expect(policy.update(at(500001)).consumeTouch, "Consume release-triggered UI actions");
            expect(!policy.update(at(500002)).consumeTouch, "End suppression after release");
            input.nowMs = 500003;
            expect(!policy.update(input).consumeTouch, "A subsequent new touch should operate the UI");
        }},
        {"a dim-wake touch cannot accidentally request manual sleep", [] {
            Policy policy;
            policy.update(at(0));
            policy.update(at(30000));
            auto input = at(30001);
            input.touchActive = true;
            input.manualSleepRequested = true;
            auto decision = policy.update(input);
            expect(decision.consumeTouch && !decision.requestSleep, "Consume a touch-down sleep action while waking");
            input.nowMs = 30002;
            input.touchActive = false;
            decision = policy.update(input);
            expect(decision.consumeTouch && !decision.requestSleep, "Consume a release-triggered sleep action too");
        }},
        {"non-touch activity restoring brightness leaves the next touch usable", [] {
            Policy policy;
            policy.update(at(0));
            policy.update(at(30000));
            auto input = at(30001);
            input.activity = true;
            expectAwake(policy.update(input));
            input = at(30002);
            input.touchActive = true;
            expect(!policy.update(input).consumeTouch, "A completed scan does not consume a later touch");
        }},
        {"light-sleep wake restores brightness and starts fresh timers", [] {
            Policy policy;
            policy.update(at(0));
            expect(policy.update(at(180000)).requestSleep, "Reach automatic sleep eligibility");
            policy.notifyWake(250000, false);
            auto input = at(250000);
            input.touchActive = true;
            const auto decision = policy.update(input);
            expectAwake(decision);
            expect(decision.consumeTouch, "Consume the contact that woke the device");
            expect(policy.update(at(250001)).consumeTouch, "Consume the wake contact release");
            expectAwake(policy.update(at(280000)));
            expect(policy.update(at(280001)).dimmed, "Dim relative to the new wake interaction");
            expect(!policy.update(at(430000)).requestSleep, "Wake grants a complete sleep interval");
            expect(policy.update(at(430001)).requestSleep, "Automatic sleep remains available after waking");
        }},
        {"button wake with no touch ends suppression on the first idle tick", [] {
            Policy policy;
            policy.notifyWake(1000, false);
            const auto decision = policy.update(at(1000));
            expectAwake(decision);
            expect(decision.consumeTouch, "Discard any stale wake-release UI event");
            expect(!policy.update(at(1001)).consumeTouch, "Allow a fresh gesture after idle is observed");
        }},
        {"wake may restart the hardware millisecond counter", [] {
            Policy policy;
            policy.update(at(2000000));
            policy.update(at(2180000));
            policy.notifyWake(0, true);
            expectAwake(policy.update(at(0, true)));
            expectAwake(policy.update(at(29999, true)));
            const auto decision = policy.update(at(180000, true));
            expect(decision.dimmed && !decision.requestSleep, "Wake uses the newly reported clock and USB state");
        }},
        {"millis rollover preserves both deadlines", [] {
            Policy policy;
            const std::uint32_t start = std::numeric_limits<std::uint32_t>::max() - 10000U;
            policy.update(at(start));
            expectAwake(policy.update(at(start + 29999U)));
            expect(policy.update(at(start + 30000U)).dimmed, "Dim correctly after clock rollover");
            expect(!policy.update(at(start + 179999U)).requestSleep, "Retain the pre-deadline interval across rollover");
            expect(policy.update(at(start + 180000U)).requestSleep, "Sleep correctly after clock rollover");
        }},
        {"activity across millis rollover restarts the complete grace period", [] {
            Policy policy;
            const std::uint32_t start = std::numeric_limits<std::uint32_t>::max() - 1000U;
            policy.update(at(start));
            auto input = at(100);
            input.activity = true;
            expectAwake(policy.update(input));
            expectAwake(policy.update(at(30099)));
            expect(!policy.update(at(180099)).requestSleep, "Measure the new deadline from post-rollover activity");
            expect(policy.update(at(180100)).requestSleep, "Use the complete post-rollover grace period");
        }},
    };

    for (const auto& test : tests) {
        try {
            test.second();
            std::cout << "PASS " << test.first << '\n';
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << test.first << ": " << error.what() << '\n';
            return 1;
        }
    }
    std::cout << "Power policy: " << tests.size() << " scenarios, " << checks << " checks passed\n";
    return 0;
}

# Display dimming and idle sleep

Version 0.2.1 adds an inactivity policy for the Core2 display and battery-powered
scanner. The policy follows user activity and device work, with separate rules
for battery and USB power.

## Default behavior

| Condition | Behavior |
| --- | --- |
| 30 seconds of idle time | Reduce display brightness. |
| Touch on a dim display | Restore brightness; consume that touch through release before accepting another UI action. |
| 180 seconds of idle time on battery | Enter sleep when the scanner is ready. |
| USB power connected | Allow display dimming and keep automatic sleep paused. |
| Power status unreadable or unsupported | Keep automatic sleep paused until a reliable battery-only status is available. |
| Scan, save, export, registration, or update work | Keep the scanner awake and refresh the inactivity interval. |
| Active Bluetooth connection | Keep the scanner awake for the connected client. |
| Owner or destructive-action confirmation | Keep the scanner awake throughout the decision. |
| An open UPDATE window | Keep automatic sleep paused; an explicit Sleep request can close an idle window. |
| Trial firmware awaiting its health decision | Keep the scanner awake until the update decision completes. |

Touch activity and scanner work refresh the idle timer. After an operation or
connection ends, the next idle period starts fresh. The timing logic uses
elapsed unsigned millisecond arithmetic so the policy continues across the
device timer's wraparound.

Saved spool records, registered sticker associations, catalog snapshots, and
pairing data remain in their persistent stores. Wake performs a clean boot into
the Scan screen, restores brightness, and starts a fresh inactivity interval.
Transient UI state and the 60-second registration candidate restart with boot.

## Sleep controls and wake

There are two ways to request sleep while the scanner is awake:

- Tap **SLEEP** in the screen header.
- Briefly click the **left physical power button**.

The request waits for finger release. An active Bluetooth connection, device
operation, owner/destructive confirmation, or firmware trial inhibits sleep.
A manual request during protected work displays a message to finish that work;
request Sleep again afterward. An idle UPDATE window can close for an explicit
Sleep request. A long physical power-button hold remains the hardware power-off
action.

**Wake by tapping the touchscreen.** Wait for the normal boot into the Scan
screen, then resume scanning. This release's wake instructions use the screen
touch path. The short power-button action above applies while the scanner is
already awake.

Display dimming is a separate state: the first touch restores brightness and
is consumed through release. Select the desired action with a subsequent touch.
Keep USB available during the first sleep/wake commissioning session.

## Hardware behavior

The firmware enters ESP32 deep sleep and arms the Core2 touchscreen interrupt on
**GPIO39** as an active-low EXT0 wake source. A bounded preflight checks the touch
controller and waits for a released, quiet screen. The controller retains its
internal power supply so another touch can wake the ESP32.

Before entering deep sleep, the application stops Bluetooth, sends the LCD and
backlight to sleep, stops the vibration motor, and suspends RFID2. Reader
suspension stops RF, enters software power-down, reads back that state, and
releases the external I2C pins. The external boost output is then disabled.

**USB can continue supplying Grove voltage during manual sleep.** The reader's
checked RF/software shutdown still applies. The supply voltage and whole-device
current require measurement with the connected reader and actual power source.

Automatic sleep uses checked PMIC USB-presence status, including when the
battery is fully charged. It checks again after touch preflight and immediately
before entering deep sleep. USB insertion or a failed power-status read pauses
the attempt. A late refusal after shutdown has started restores the display and
external output, then restarts the application to recover Bluetooth and reader
state. Manual Sleep remains available with USB connected.

The implementation is in `src/ScannerSleep.cpp`, `src/TagReader.cpp`, and
`lib/ScannerPower/src/`. Hardware references are the
[Core2 v1.3 pinout](https://docs.m5stack.com/en/core/Core2_v1.3) and Espressif's
[ESP32 deep-sleep and EXT0 documentation](https://docs.espressif.com/projects/esp-idf/en/v4.4.7/esp32/api-reference/system/sleep_modes.html).

## Bluetooth updates

Open **SYNC > UPDATE** before a catalog, firmware, or registration transfer.
The open update window and active connection keep the scanner awake while the
companion works. The policy also stays awake through the new firmware's trial
startup and health decision.

For a paired scanner already running 0.2.0, the 0.2.1 Mac package includes
`update-wirelessly.command`. It sends the bundled application through the
installed companion. It works independently of the hosted update feed.

## Validation and physical commissioning

The 0.2.1 integrated ESP32 build passed. Portable power tests passed **24
scenarios / 127 checks**, the hardware-sleep adapter passed **76 checks**, and
the actual reader with mocked RF transport passed **330 assertions**. All three
suites also passed with UndefinedBehaviorSanitizer. Complete release evidence
is in [RELEASE-0.2.1.md](RELEASE-0.2.1.md).

Physical sleep/wake behavior, reader recovery, and battery-current measurements
remain hardware checks. A passing host test or firmware build establishes the
software behavior represented by that check; battery-life improvement needs
measurement on the assembled Core2 and RFID2.

Commission the release with these checks:

1. On battery, leave the scanner idle and confirm dimming around 30 seconds.
2. Touch once to restore brightness. Release, then select an action and confirm
   the waking touch caused only the brightness change.
3. Leave the scanner idle on battery for about three minutes, then tap the
   touchscreen to wake. Confirm the normal boot into Scan and the saved count.
4. Scan a Bambu tag after wake. When available, also scan a supported Type 2 tag.
5. Repeat with USB power. Confirm dimming and continued wakefulness past three
   minutes, then export a saved inventory. Also insert USB near the automatic
   sleep threshold and confirm the device stays awake or restarts into Scan.
6. Start a scan, export, registration, or catalog/firmware transfer near the idle
   threshold. Confirm normal completion and a fresh idle interval afterward.
7. Request sleep through the header button and through a short left power-button
   click while awake. Release any touch, then wake by touching the screen. Also
   exercise explicit Sleep from an idle UPDATE window.
8. Check brightness and idle timing after returning from the UPDATE screen and
   after the new application completes its trial-boot health check.
9. Measure steady battery current while active, dimmed, and asleep before
   estimating runtime. Record the reader, display, and battery configuration.

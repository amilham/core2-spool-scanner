# First hardware commissioning

Use the actual Core2 v1.3 / RFID2 pair to validate the parts that depend on RF,
power, USB and Bluetooth behavior. Record reader version, spool UID, firmware
version, elapsed scan time and observed result when diagnosing a problem.

## Bring-up

1. Connect RFID2 to Core2 Port A with the stock four-wire cable.
2. Flash environment `core2`; capture startup logs at 115200 baud.
3. Verify readable display, responsive touch zones, battery indicator and
   RFID2 detection at address `0x28`.
4. Follow the explicit storage setup flow on first boot. Confirm that a restart
   reaches the scan view and reports the saved spool count.

## Read and identity checks

| Action | Expected observation |
| --- | --- |
| Scan a spool already readable by the Flipper | Matching UID/material/variant/color/date where available |
| Hold the tag still | One capture and stable count |
| Remove and present it again | Existing record updates; unique spool count stays stable |
| Scan the opposite face's tag | One tray record with a second UID, when the spool uses a shared tray ID |
| Scan another spool of the same product | Separate tray record and increased count |
| Move the tag away mid-read | Partial result or useful read error; responsive UI |
| Present an unrelated card | Classification/read message; existing inventory retained |
| Retry after a failed read | Fresh read and normal save on success |
| Disconnect/reconnect the Grove cable | Reader recovery message, then successful reinitialization |

Compare a full export with the Flipper display and raw dump for a known spool.
Check `block_read_mask` and `capture_complete`; authentication or RF failures
can leave individual sectors unavailable. Reading all 48 payload blocks gives
the best baseline for later parser improvements.

## Persistence and power

1. Scan several spools, power off normally, and restart; compare the count.
2. Export and compare the saved records after restart.
3. Repeat scanning with USB disconnected. Check reader detection, repeated
   authentication and battery indication.
4. For power-interruption testing, use an expendable test inventory and keep an
   export on the computer. Interrupt an update, restart, and check that the
   previous or completed replacement record can be recovered.
5. Exercise the local new-inventory confirmation deliberately; verify the
   count resets only after confirmation.

## Bluetooth

1. Run the receiver and confirm discovery of the custom BLE service.
2. Export an empty inventory, then one record, then several records.
3. Compare spool IDs and decoded fields in the completed JSON file.
4. Disconnect during a transfer. Check the receiver's failure report and
   preservation of its previous output file; reconnect and export again.
5. Confirm the scanner resumes normal scanning after export/disconnection.
6. For another receiving platform, validate negotiated MTU, acknowledgments,
   retry behavior and the final checksum/count against the protocol document.

## Speed and enclosure

Collect ten repeated-read times with the modules exposed and with the proposed
case wall in place. Separate boot-to-ready time, tag reading time and batch
export time. Those measurements establish the actual improvement over the
Flipper workflow and reveal whether antenna placement needs adjustment.

Position the reader near the case surface and test with the battery/display
at their final spacing. Keep the cable's connectors accessible during early
prototypes. Verify charging and repeat scans after the final enclosure is
assembled.

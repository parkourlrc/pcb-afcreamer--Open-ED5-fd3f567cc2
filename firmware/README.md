# Door entry Zigbee firmware (ESP32-H2)

Zigbee end-device firmware for the carrier board (or a DevKitM-1 bench prototype)
that exposes the Entrotec entryphone to zigbee2mqtt:

| Endpoint | Cluster | Hardware | What it does |
|---|---|---|---|
| 2 `handset` | On/Off (**On/Off Output**) | IO12 → U4/U6 AQY212 | Off-hook emulation, latched. Declared an Output, not a light, so a hub does not offer it as a bulb. |
| 3 `call` | **Binary Input** | Q1 → IO10 | Buzzer detect, exposed as `ringing`. An input, so it is not writable as a switch. True while the pulsed buzz is present; false after `CALL_HOLD_MS` (2000 ms) of quiet, which must exceed the measured 1460 ms inter-pulse gap. |
| 4 `open` | **Door Lock** | n/a | `UnlockDoor` runs the whole sequence on-device: off-hook, 2 s, release pulse 1.5 s, 3 s, on-hook. Hubs show it as a lock, so it is excluded from "turn on the lights". |
| 5 `ota` | OTA Upgrade (client) | n/a | Firmware updates over the air. |
| 6-10 | Analog Input | n/a | Diagnostics: uptime, brownouts, boots, join failures, TX power. |

**There is deliberately no endpoint for the door-release contact.** It used to be
EP1. On its own it does nothing, because the entryphone ignores the release unless
the handset is already off-hook. So it was a footgun rather than a control, and
removing it means the open sequence is the only route to the strike.

GPIO numbers, pulse length, and the model string live in `main/door_entry.h`. The
pinout is the ESP32-H2 SuperMini one (IO10/IO11/IO12) used by both the
Door-Opener-Mini board and its breadboard prototype, so **one binary flashes to
both**. (The original machined carrier board used IO4/IO5/IO22.)

## Build & flash

Prebuilt images live in [`dist/`](dist/) and need no toolchain:

| File | Use |
|---|---|
| `door-entry-0.3.32-factory.bin` | Full image. `esptool --chip esp32h2 write_flash 0x0 <file>` |
| `door-entry-0.3.32.ota` | Zigbee OTA image, for z2m |
| `door-entry-ota-index.json` | The z2m OTA index pointing at it |

To build from source instead:

```bash
get_idf                      # alias for . ~/esp/esp-idf/export.sh
cd Open-ED5/firmware
idf.py build
idf.py -p /dev/ttyACM0 flash monitor   # devkit "USB" port; UART port shows as /dev/ttyUSB0
```

Built against ESP-IDF v5.5 and esp-zigbee-lib 2.0.x (fetched automatically by
the component manager into `managed_components/`).

## Firmware version

`FW_VERSION_MAJOR/MINOR/PATCH` in `main/door_entry.h` is the single source of
truth. `CMakeLists.txt` parses it into `PROJECT_VER`, `main/door_entry.c`
publishes it as the ZCL `SWBuildID` attribute (which is what zigbee2mqtt shows
as *Firmware version*), and `tools/make-ota.sh` derives the OTA file version
from it.

`FW_VERSION_U32` is what an OTA server compares against, so **it must increase
with every released build.** An image whose version is not greater than the
running one is silently refused as not-newer.

## OTA updates over Zigbee

The ESP32-H2 has no Wi-Fi, so the usual `esp_https_ota` route does not exist.
Updates instead travel over the ZCL OTA Upgrade cluster (0x0019) on the same
802.15.4 link that carries everything else. It is the mechanism zigbee2mqtt already
uses for IKEA and Hue devices.

```bash
# 1. bump FW_VERSION_* in main/door_entry.h, then
idf.py build
./tools/make-ota.sh          # -> build/ota/door-entry-<ver>.ota + index JSON
```

Copy both files into the zigbee2mqtt data directory and point z2m at the index
in `configuration.yaml`:

```yaml
ota:
  zigbee_ota_override_index_location: /app/data/door-entry-ota-index.json
```

Restart z2m, then use the device's **OTA** tab. Expect it to be **slow**, because the
radio is 250 kbps and block transfer over a mesh nets a few KB/s, so a ~530 KB
image plausibly takes tens of minutes. Use USB on a bench board for development
and OTA only to deploy to the installed unit.

**Safety.** `partitions.csv` provides `ota_0`/`ota_1`, and
`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` leaves a freshly written image
`PENDING_VERIFY`. `ota_mark_valid_on_join()` is the only thing that confirms it,
and it is called from the *joined the network* path rather than from `app_main`
because an image that boots but cannot get on the network is exactly the failure that
would otherwise need a cable, so it must not be allowed to self-approve. It gets
rolled back on the next reset instead.

A failed or aborted transfer only ever touches the inactive slot, so the running
firmware keeps working throughout.

**Caveat worth knowing:** OTA does not remove every reason to open the wall. An
image that joins but is broken in some other way will confirm itself, and a
partition table change cannot be delivered over the air at all. It converts most
future trips into zero trips, not all of them.

## Pairing with zigbee2mqtt

1. Copy `zigbee2mqtt/door-entry.js` into z2m's `data/external_converters/` and
   restart z2m.
2. Enable *Permit join* in z2m.
3. Power the board. A factory-new device scans all channels and joins on its
   own; watch `idf.py monitor` for "Joined network successfully".
4. The device appears as `door-entry` by Creamer with `open_door`,
   `handset_hook`, and `ringing`.

### Un-pairing / forcing a re-pair

**This device refuses `Mgmt_Leave_req`.** z2m's ordinary *Remove device* fails
with `Status 'NOT_SUPPORTED'`, and a *force* remove deletes it from z2m while
the device keeps its credentials. The two are then permanently out of step: the
firmware only steers when it is factory-new, so it never looks for a network
again and permit-join can never reach it. Recovering that state needs physical
access: opening the handset, unplugging the harness and finding a USB cable.

Use one of these instead, in order of preference:

1. **From z2m:** send the `factory_reset` command (exposed by the converter as
   *Factory reset (unjoin)*, value `RESET`) **first**, wait for the device to
   drop off, *then* remove it in z2m.
2. **At the board:** hold the BOOT button for 5 s. The device wipes its Zigbee
   state, restarts, and starts steering. Then force-remove it in z2m.
3. **Last resort, over USB:** erase just the Zigbee NVS, keeping the app.
   `esptool.py --chip esp32h2 -p /dev/ttyACM0 erase_region 0x12000 0x4000`
   (the `zb_storage` partition). `idf.py erase-flash` followed by a reflash also
   works.

   > **Changed in 0.3.0.** `zb_storage` moved from `0x10b000` to `0x12000` when
   > the OTA partitions landed. It used to sit *after* the app partition, so its
   > address shifted every time the app was resized. The data partitions are now
   > ahead of the app slots specifically so this address stops moving. Erasing
   > `0x10b000` on a 0.3.0+ board writes into `ota_1`, which is harmless but does
   > nothing useful. Always confirm against `partitions.csv`, or read it back
   > with:
   > `python3 $IDF_PATH/components/partition_table/gen_esp32part.py build/partition_table/partition-table.bin`

## Diagnostics

The board normally runs where no console is attached, so it keeps a small record
in the default `nvs` partition that survives power loss (`main/diag.[ch]`). It
needs no partition table change.

Read it by plugging into USB and watching the boot log, or by **short-pressing
the BOOT button** at any time. It reports boot count and reset history, join
successes/failures with the last BDB status, the last network joined, TX power
and ladder position, live DOOR/HANDSET/CALL levels, and counters for door
pulses, handset operations, and buzz events.

The line to look at first is **`BROWNOUTS`**. A non-zero count means the 3V3
rail actually collapsed, which is what a supply that cannot source the peak
transmit current looks like, and it distinguishes a power problem from an RF
one without needing a meter or a scope.

### TX power ladder

On field power the radio runs at the top of `ZB_TX_POWER_LADDER`
(20 → 14 → 8 → 4 → 0 dBm). Requesting 20 dBm reads back as **14 dBm** from
`ezb_get_tx_power()`, so 14 is this radio's real ceiling.

**It steps down only on a brownout reset.** That is hard evidence the 3V3 rail
actually collapsed, and it is handled at boot in `apply_boot_ladder_policy()`.

It does **not** step down on individual join failures, because cutting transmit power
when the coordinator is unreachable makes a range problem strictly worse. The
order is: restart at full power first (free, and fixes the common case), and
only after `ZB_RESTARTS_BEFORE_TX_STEP` consecutive self-restarts with no join
(~9 min) does it trade a rung for range.

That escalation exists because the brownout counter cannot see every supply
problem. The documented USB-power failure, where 20 dBm would not join and 8 dBm would,
happened with a brownout count of **zero**. A rail can sag enough to break
commissioning without ever collapsing far enough to trip the detector, so
"no brownouts" is not proof the supply is fine.

`unjoined_restarts` is cleared by any successful join or rejoin, and a power-on
resets the ladder to the top so a human intervention always gets a clean run at
full power.

A genuine power-on always returns to the top rung. Once joined, the device runs
at the power that last worked. A USB host attached forces the 8 dBm derate (see
the `ZB_TX_POWER_*` comment in `main/door_entry.h`).

### Flash quiet during commissioning

An NVS commit is a flash erase/write, and on this single-core part that disables
the instruction cache and stalls everything for tens of milliseconds, which is
the last thing Zigbee commissioning needs. So the recorder runs **quiet** from
boot until the device is actually on the network: counters accumulate in RAM and
land on the next forced write (join, restart, button press), and the heartbeat
drops to one write every 5 minutes. Quiet re-engages on leave or parent-loss.

### Self-heal

Two watchdogs, both of which restart the device rather than let it sit silent:

- **Never joined.** Nothing has joined after `ZB_UNJOINED_RESTART_MS` (30 min) →
  restart from the top of the ladder.
- **Parent lost.** On `NO_ACTIVE_LINKS_LEFT`, wait `ZB_PARENT_LOST_RESTART_MS`
  (5 min) for the stack to recover, then restart. This one matters: a
  non-factory-new device *never* steers on its own, so a board that joins and
  later loses its parent will otherwise stay silent forever while the
  coordinator's queued messages expire against it. That is exactly how this
  board was lost for ten days.

### Buttons

- **RST** is wired to `CHIP_EN` in hardware. Always works, needs no firmware.
- **BOOT** (IO9, free because J1 pin 9 is not connected on the carrier):
  short press dumps diagnostics to the console; **hold 5 s to factory reset**.

## Notes

- This is a **single firmware profile** with light sleep **off**
  (`CONFIG_PM_ENABLE=n` in `sdkconfig.defaults`), so the USB-Serial/JTAG console
  stays alive for flashing and logs during testing. The device still joins as an
  end device and polls its parent every 2 s when idle; a buzz reports immediately
  and switches to 400 ms polling for 2 minutes, so the door command that usually
  follows a buzz lands quickly. Tune `IDLE_POLL_MS` / `FAST_POLL_MS` in
  `main/door_entry.h` (poll interval = incoming command latency).
- To build the **low-power sleepy variant** once testing is done, set
  `CONFIG_PM_ENABLE=y` and uncomment the light-sleep lines in
  `sdkconfig.defaults` (the PM-lock code is already compiled in under
  `#ifdef CONFIG_PM_ENABLE`). Note light sleep makes the console drop out once
  the device goes quiet.
- Door pulse auto-off is enforced in firmware, so even if z2m dies mid-pulse the
  strike releases after `DOOR_PULSE_MS`.
- State the firmware changes by itself, meaning `ringing` and the handset during an
  open sequence, is **reported directly to the coordinator**, not through the
  binding table. Two bugs came from getting this wrong: `ezb_zcl_set_attr_value()`
  only updates the local attribute (its last argument is `check_access`, not
  "report"), so handset changes were invisible to z2m; and a binding created for
  `genOnOff` did not cover reports sent on `genBinaryInput` after EP3 changed
  cluster, so buzzes were detected and then went nowhere. Direct addressing means
  reporting no longer depends on binding state surviving a cluster change.

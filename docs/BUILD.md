# Building the Door Opener Mini

Practical detail for assembling and bringing up the board. For what it is and why,
see the [README](../README.md).

---
## Wiring

![Wiring diagram](wiring-diagram.png)

All field wiring is on one 6-way right-angle header, **J4**. The electrical pin
order is:

| J4 pin | Label | Function |
|---|---|---|
| 1 | DR | Door-release control line |
| 2 | VT | Entryphone supply into the MPM3610 buck |
| 3 | 0V | Shared entryphone/board ground |
| 4 | BZ | Call/buzzer sense line |
| 5 | S2 | Handset mic/off-hook load |
| 6 | S1 | Handset speaker/off-hook load |

On the current layout J4 sits on the lower-left wing with its right-angle pins
exiting over the left board edge. With the board text upright, the J4 pins read
top-to-bottom as `S1, S2, BZ, 0V, VT, DR` (pin 6 at the top, pin 1 at the
bottom), and each pin is labelled on the silkscreen next to the header.

## Circuit

- **DOOR**: ESP `IO11` drives U3 through R7. U3 switches `DR` to `0V`; R9 holds
  `IO11` low during reset.
- **HANDSET**: ESP `IO12` drives U4 and U6 through R8 and R8B. U4 switches S1
  through RS1 (30 ohm), and U6 switches S2 through RS2 (150 ohm). R10 holds the
  shared handset GPIO low during reset. Both loads together emulate lifting the
  handset: the entryphone presents the speaker and mic as ~33 ohm and ~150 ohm to
  0V, and RS1 at 30 ohm nets ~32.5 ohm once the PhotoMOS Ron is added.
  **The handset must be off-hook before shorting DR.** This was tested on the real
  entryphone, which ignores the door release unless both loads are present. That
  is why there are two PhotoMOS on one GPIO rather than a single contact, and why
  the open sequence is off-hook, pause, pulse DR, pause, on-hook.
- **CALL**: the measured buzz signal is only about 0.88 V, so call detect is a
  2N3904 instead of an opto input. `BZ -> R11 -> Q1 base`; Q1 pulls `IO10` low
  when the entryphone buzzes. R12 pulls `IO10` up to 3.3 V.

  **R11 is 22k.** Q1's base-emitter junction *clamps*
  the BZ line at ~0.65 V. At 4k7 that loaded the line hard enough that the
  entryphone reported the handset as off-hook and refused to ring the flat at
  all; disconnecting BZ alone fixed it. At the other extreme, ~47k stops Q1
  switching and the buzz is never detected. Measured on the installed board:

  | R11 | Load on BZ at 0.88 V | Result |
  |---|---|---|
  | 4k7 | 49 uA | entryphone will not ring |
  | **22k** | **10.5 uA** | **works. Detects, and the entryphone is happy** |
  | ~47k | 4.7 uA | no detection |

  The window is narrow because there is only 0.23 V between the buzz level and
  Q1's turn-on. **An LM393 comparator would be a more robust front end**, because a
  high-impedance input does not clamp the line at all. The ESP32-H2 ADC is not
  an option on this carrier: its ADC channels are GP1-GP5, all on the
  unconnected J2 row.

  Note also that the buzz is **pulsed** (ON 1.05 s / OFF 0.55 s), not the steady
  DC level originally assumed, so the firmware needs `CALL_HOLD_MS >= 2000`.
- **POWER**: `VT` feeds the MPM3610 `VIN`; the MPM3610 3.3 V output feeds the
  ESP SuperMini `3V3` pin. The MPM3610 `EN` pin is not socketed.

This board shares the entryphone 0V with the ESP ground because it is powered
from the entryphone supply through a non-isolated buck. Keep ESP USB unplugged
from a PC while VT power is live to avoid a mains-earth ground loop.

**USB bench power back-drives the buck.** The SuperMini's `5V` pin is left
unconnected (J1 pin 1), so the board is 3.3 V-only: powering it over the
module's USB-C port runs VBUS through the module's own LDO and out onto `P3V3`,
which lands on the MPM3610's *output*. Measured: `VIN12` sits at 2.7 V
with no supply attached, a high-side body-diode drop below the rail, leaving the
regulator biased below its minimum input. At full 20 dBm the resulting rail sag
stops the Zigbee radio completing a join. The firmware works around this by
derating to 8 dBm whenever a USB host is detected, but treat USB as a debug
interface only, and do not diagnose radio problems on USB power. A future board should
connect the `5V` pin or add a series Schottky on the buck output.

## ESP Pins

The ESP32-H2 SuperMini socket mapping follows `SUPERMINI_PINOUT.md`.

| Channel | ESP GPIO | J1 socket pad |
|---|---|---|
| DOOR | IO11 | 7 |
| HANDSET | IO12 | 6 |
| CALL | IO10 | 8 |

Firmware should use `DOOR_GPIO = 11`, `HANDSET_GPIO = 12`, and
`CALL_GPIO = 10`. The call input is active-low.

## SPICE Checks

The `hardware/spice/` directory contains lightweight ngspice sanity checks for the
current PCB-only design:

- `call_detect_dc.cir`: verifies that a 0.88 V buzz pulls `IO10` low through Q1.
- `opto_input_drive.cir`: checks PhotoMOS input LED current from `IO11`/`IO12`.
- `photomos_outputs.cir`: estimates closed-switch field currents with a simple
  AQY212 behavioural switch model.

Run them with:

```bash
cd hardware
ngspice -b spice/call_detect_dc.cir
ngspice -b spice/opto_input_drive.cir
ngspice -b spice/photomos_outputs.cir
```

## Assembly Order

1. Fit the resistors: R7, R8, R8B, R9, R10, R11, R12, RS1, and RS2.
2. Fit the three DIP-4 sockets for U3, U4, and U6 (the AQY212 parts are not
   soldered directly; the board footprints and 3D model show the holders).
3. Fit Q1, the J1/J2/J3 male pin headers, and the J4 right-angle male field header.
4. Push the AQY212 parts into U3/U4/U6, matching pin 1 to the socket mark.
5. Sit the ESP SuperMini and the MPM3610 on the protruding J1/J2 and J3 pins and
   solder them there. There are no sockets on this board -- the modules are
   soldered to the pin headers, so removing one means desoldering it.

## Fabrication

Generated Gerbers live in the gitignored `hardware/aisler/` directory so a stale package
can never be committed and ordered by mistake. Regenerate a fresh Aisler
bare-board zip from the current layout with:

```bash
cd hardware
kicad-cli pcb export gerbers \
  --layers F.Cu,B.Cu,F.Mask,B.Mask,F.Silkscreen,B.Silkscreen,Edge.Cuts \
  -o aisler/bare/ door-opener-mini.kicad_pcb
kicad-cli pcb export drill --format excellon --excellon-units mm \
  --generate-map --map-format gerberx2 -o aisler/bare/ door-opener-mini.kicad_pcb
(cd aisler/bare && zip ../door-opener-mini-aisler-bare-board.zip *)
```

## Schematic

`door-opener-mini.kicad_sch` documents the design as a flat single-sheet
schematic. It was reconstructed from the finished PCB (KiCad normally only
forward-annotates schematic to board, so this was built to match the board's
netlist and checked pin-for-pin against it).

![Schematic](../hardware/render/schematic.svg)

Regenerate that render after any schematic edit with:

```bash
cd hardware
kicad-cli sch export svg -o render/ door-opener-mini.kicad_sch
mv render/door-opener-mini.svg render/schematic.svg
```

(Keep the default background, because exporting with `--no-background-color` leaves it
transparent, which makes the dark schematic lines unreadable on a dark theme.)

Notes on how to read it:

- Connectivity is shown with visible wire runs, while labels retain the exact
  board net names (`IO10`, `CALLBZ`, `DOOR_DR`, `S1_SW`, ...). Same-named
  labels are still the same net.
- `U3/U4/U6` use an embedded `AQY212` symbol drawn as a standard PhotoMOS
  (LED input, MOSFET output); footprint is the DIP-4 socket.
- `J1` shows only the ESP pins that are wired (2/3/6/7/8); its other pins and
  all of `J2` (the SuperMini's second row) are marked no-connect.
- The four mounting holes are mechanical and intentionally board-only.

Opening the schematic in Eeschema may show benign "symbol doesn't match
library" warnings because the symbols are embedded/self-contained; run
*Tools -> Update Symbols from Library* if you want to clear them. ERC reports
only those `lib_symbol_mismatch` / `lib_symbol_issues` warnings and no errors.

### Checking the schematic still matches the board

KiCad only forward-annotates schematic to board, so nothing keeps these two in
step by itself. Re-prove the 1:1 claim after editing either file:

```bash
cd hardware
kicad-cli sch export netlist --format kicadsexpr \
  -o /tmp/door-opener-mini.net door-opener-mini.kicad_sch
tools/check-netlist.py /tmp/door-opener-mini.net door-opener-mini.kicad_pcb
```

It compares every pin against every pad and exits non-zero on any discrepancy,
so it works as a gate. Current output:

```
schematic pin-nets: 60    pcb pad-nets: 47
no-connect pins (expected): 13
  J1.1 J1.4 J1.5 J1.9 J2.1 J2.2 J2.3 J2.4 J2.5 J2.6 J2.7 J2.8 J2.9

OK - all 47 board pads match the schematic, net for net.
```

The 13 no-connect pins are `J1`'s unused pins and all of `J2`; pads with no net
do not appear in the board file at all, so the check accepts a schematic-only
pin when the schematic also shows it unconnected, and fails otherwise.

`kicad-cli` prints "schematic has annotation errors" during the export. That
warning is spurious here - the placed symbols are all correctly annotated and
the netlist it writes is complete.

# Build one: a beginner's guide

This walks through building a Door Opener Mini from nothing: ordering the bare PCB, the
module and the components, soldering it, flashing the firmware, and getting it into
Zigbee2MQTT and Home Assistant.

It assumes you have **not** done this before. If you have, [BUILD.md](BUILD.md) has the
dense version and this guide will feel slow.

For what the board actually does and whether it suits your intercom, read the
[README](../README.md) first, particularly [Compatibility](../README.md#compatibility). Ordering
parts for an intercom this cannot drive is the expensive mistake here, not the soldering.

---

## Before you spend anything

**Check your handset.** This is built for a **CAME Entrotec ED5 handset on an APEX
controller**, and its whole approach depends on being able to emulate a lifted handset by
switching two resistive loads onto the `S1` and `S2` lines. If your intercom is a 2-wire
bus system (TCS, Koch, Comelit SimpleBus, ABB Welcome), **this is the wrong project**. See
[Related projects](../README.md#related-projects) in the README for ones that decode those
buses.

**Check there is room.** The board is a backwards-L shape sized to sit in the empty space
above the PCB inside an ED5 handset. A different handset means measuring first.

**You will need a meter.** Not optional. The
[handset bench-test plan](HANDSET_TESTING.md) exists because the values this design depends
on, particularly the ~0.88 V buzz level, must be confirmed on *your* unit before you wire
anything to it.

### Skills and tools

| | |
|---|---|
| Soldering | **Through-hole only.** No surface-mount, no fine pitch, no hot air. If you have soldered a kit before, you can build this |
| Tools | Soldering iron, solder, side cutters, **multimeter** |
| Time | An evening to assemble; the parts take weeks to arrive |
| Computer | Windows, macOS or Linux. See [flashing](#step-5-install-the-toolchain-and-flash) |

### What it costs

Roughly **£25–35 / $30–45** for one board, most of it minimum-order quantities and
shipping. Building two or three costs barely more than one.

| | Approx. |
|---|---|
| PCB, 5 off, from JLCPCB | $2 + shipping |
| ESP32-H2 SuperMini, AliExpress | $4–8 |
| Adafruit MPM3610 buck breakout | $5.95 |
| Components from DigiKey | $10–15 (dominated by 3× PhotoMOS) |

---

## Step 1. Order the PCB from JLCPCB

You need a **gerber zip**: the manufacturing files describing each layer of the board. One
is committed, ready to order, no tools required:

**[`hardware/door-opener-mini-jlcpcb.zip`](../hardware/door-opener-mini-jlcpcb.zip)**

Download it and skip to the upload step below. It was exported from the board in this
repo, and re-exported whenever the board changes.

<details>
<summary>Regenerating it yourself (only needed if you modify the board)</summary>

Install [KiCad](https://www.kicad.org/download/), which is free on Windows, macOS and
Linux, then:

```bash
cd hardware
kicad-cli pcb export gerbers \
  --layers F.Cu,B.Cu,F.Mask,B.Mask,F.Silkscreen,B.Silkscreen,Edge.Cuts \
  -o fab/jlcpcb/ door-opener-mini.kicad_pcb
kicad-cli pcb export drill --format excellon --excellon-units mm \
  --generate-map --map-format gerberx2 -o fab/jlcpcb/ door-opener-mini.kicad_pcb
(cd fab/jlcpcb && zip -X ../../door-opener-mini-jlcpcb.zip *)
```

Run `kicad-cli pcb drc door-opener-mini.kicad_pcb` first and check it reports 0 violations
and 0 unconnected items before ordering anything.

</details>

Then at [jlcpcb.com](https://jlcpcb.com/): **Order now → Add gerber file**, and upload the
zip. It renders the board; check the preview shows the backwards-L outline before going on.

Every default is correct except confirming these:

| Setting | Value | Why |
|---|---|---|
| Layers | **2** | |
| Dimensions | **59.5 × 56 mm** | Should be detected automatically |
| PCB thickness | **1.6 mm** | The standard |
| Quantity | **5** | The minimum; you cannot order fewer |
| Surface finish | HASL (lead-free is fine) | ENIG is prettier and unnecessary here |
| PCB colour | Any | Green is quickest |
| **PCB Assembly** | **OFF** | You are soldering this yourself |

Choose the slowest shipping unless you are in a hurry, because it is a large fraction of the cost.
Expect **2–3 weeks**.

---

## Step 2. Order the ESP32-H2 SuperMini from AliExpress

Search AliExpress for **`ESP32-H2 SuperMini`**. Around $4–8.

> [!WARNING]
> **It must be ESP32-H2.** The overwhelming majority of boards sold in this "SuperMini"
> shape are **ESP32-C3**, which has Wi-Fi and Bluetooth but **no 802.15.4 radio** and
> therefore cannot do Zigbee at all. ESP32-C6 *can* do Zigbee but has a different pinout
> and is not what this board is wired for. Read the title *and* the specification table,
> and check the photo shows `ESP32-H2` on the metal can.

What you are looking for:

- Two rows of 9 pins, 2.54 mm pitch, castellated edges
- USB-C connector
- The pinout in [SUPERMINI_PINOUT.md](SUPERMINI_PINOUT.md), which the board's socket mapping
  assumes it

Boards normally ship with loose **male header strips**. Those are exactly what you want,
they go through the main board and the SuperMini solders onto the protruding ends.

Order **two**. They are cheap, shipping is slow, and having a spare to bench-test with
while the real one is installed in a handset is worth more than the few dollars.

---

## Step 3. Order the components from DigiKey

[`digikey-basket.csv`](../hardware/digikey-basket.csv) covers **every component that goes
on the board**. At [DigiKey](https://www.digikey.com/): **My DigiKey → Lists → Upload a
list**, then upload that file. Nothing else to choose, nothing to add by hand. Quantities
include spares on the cheap parts.

The only two things it does not cover are the two plug-on modules: the **ESP32-H2
SuperMini** ([Step 2](#step-2-order-the-esp32-h2-supermini-from-aliexpress)) and the
**MPM3610 buck breakout** ([Also needed](#also-needed), below). Neither is ordered from
DigiKey in the form you want.

Part numbers were last verified against DigiKey stock on **2026-08-03**. If one has gone
stale, any 1/4 W axial resistor of the right value or any 4-position 7.62 mm DIP socket
will do. The values matter, the exact part does not.

### Full component list

Every row is in the basket CSV. "Qty" is what the board needs; the CSV orders spares on
the cheap parts.

| Ref | Qty | Part | DigiKey PN | Notes |
|---|---|---|---|---|
| U3, U4, U6 | 3 | **Panasonic AQY212EH** PhotoMOS, DIP-4 | [`255-2963-ND`](https://www.digikey.com/en/products/detail/panasonic-industry/AQY212EH/512405) | The expensive part. SPST-NO, 60 V, 550 mA |
| n/a | 3 | **4-position DIP socket**, 7.62 mm | `1212-1001-ND` | The only sockets on the board. Keeps the PhotoMOS off the iron, and replaceable |
| Q1 | 1 | **2N3904** NPN, TO-92 | `2N3904FS-ND` | Call detect |
| R7, R8, R8B | 3 | **330 Ω** | `S330CACT-ND` | PhotoMOS input LED series resistors |
| R9, R10 | 2 | **100 kΩ** | `RNF14FTD100KCT-ND` | GPIO pulldowns that hold the relays off during reset |
| R11 | 1 | **22 kΩ** | `13-MFR-25FTE52-22KCT-ND` | Call detect base resistor. **This value is critical. See below** |
| R12 | 1 | **10 kΩ** | `13-MFR-25FRF52-10KCT-ND` | Call detect pull-up |
| RS1 | 1 | **30 Ω** | `13-MFR-25FTE52-30RCT-ND` | Handset speaker load. Without it the off-hook emulation fails and the door will not release |
| RS2 | 1 | **150 Ω** | `150XBK-ND` | Handset mic load. Same again: required for door release |
| J1, J2 | 2 | **1×9 male pin header**, 2.54 mm | `S1011EC-40-ND` | Snapped from the 1×40 strip. The SuperMini solders onto these |
| J3 | 1 | **1×3 male pin header**, 2.54 mm | `S1011EC-40-ND` | Same strip as J1/J2 |
| J4 | 1 | **1×6 right-angle male pin header**, 2.54 mm | `S1111EC-40-ND` | Snapped from the right-angle 1×40 strip. Field wiring to the intercom |

### About the headers

The basket orders **breakaway strips, not cut lengths**. One 1×40 straight strip covers
J1, J2 and J3 (21 pins between them) and one 1×40 right-angle strip covers J4. They cost
about the same as the exact pieces and leave you spares. Snap them to length with side
cutters.

All resistors are **1/4 W axial**, 1 % metal film, 10.16 mm lead pitch. Nothing here
dissipates meaningfully, and the largest is RS1 at about 28 mW, so the cheapest 1/4 W part
is fine. Buy strips of 10; they cost pennies and you will drop some.

**There are no sockets for the modules.** J1/J2/J3 are plain male pin headers: the pins go
down through the board, and the SuperMini and the MPM3610 sit on the ends that stick up and
are soldered there. Everything on this board is male pin header, and the only sockets are the
three DIP-4 ones for the PhotoMOS.

That means the modules are **not removable** without desoldering them, so get the
orientation right before you commit the solder.

> [!IMPORTANT]
> **R11 must be 22 kΩ.** This is the one value you cannot substitute. Q1's base clamps the
> call line, and the working window is narrow: at 4.7 kΩ the load is heavy enough that the
> **entryphone stops ringing the flat at all**, and at 47 kΩ the buzz is never detected.
> The full measurements are in [BUILD.md](BUILD.md#circuit).

### Also needed

The **[Adafruit MPM3610 3.3 V buck breakout, product 4683](https://www.adafruit.com/product/4683)**
($5.95) takes the intercom's ~12 V down to 3.3 V. Available from
[Adafruit](https://www.adafruit.com/product/4683) directly, from DigiKey, and in the UK
from [The Pi Hut](https://thepihut.com/products/adafruit-mpm3610-3-3v-buck-converter-breakout-21v-in-3-3v-out-at-1-2a).
Its 4.5–21 V input range comfortably covers the entryphone supply.

You will also want **hook-up wire** for the six field connections to the intercom.

---

## Step 4. Assemble it

Full detail is in [BUILD.md](BUILD.md#assembly-order). In short, shortest parts first:

1. **The nine resistors**: R7, R8, R8B, R9, R10, R11, R12, RS1, RS2
2. **The three DIP-4 sockets** for U3, U4, U6. Note the notch orientation
3. **Q1** (watch the flat face), the **J1/J2/J3 male pin headers**, and the **J4
   right-angle header**
4. **Push the AQY212 parts into the sockets**, pin 1 to the socket's notch
5. **Sit the SuperMini and the MPM3610 on the protruding pins and solder them there.**
   there are no sockets, so check the orientation first

Check the [wiring diagram and schematic](BUILD.md#wiring) before wiring to the intercom.
Field wiring is all on J4: `DR / VT / 0V / BZ / S2 / S1`.

> [!CAUTION]
> **Never have USB plugged into a computer while the intercom supply is live.** The board
> shares the intercom's 0 V through a non-isolated buck converter, so a PC's mains earth
> creates a ground loop. USB is for flashing on the bench, with the field wiring
> disconnected.
>
> Also, do not diagnose radio problems on USB power: the SuperMini's `5 V` pin is not
> connected, so USB back-feeds the buck converter's *output* and the rail sags. The
> firmware detects this and derates transmit power, but readings taken on USB will mislead
> you. [Detail in BUILD.md](BUILD.md#circuit).

---

## Step 5. Flash the firmware

A prebuilt image is committed, so **you do not need the ESP-IDF toolchain** unless you
intend to change the firmware. Flashing it needs one small Python package.

```bash
pip install esptool
esptool --chip esp32h2 -p /dev/ttyACM0 write_flash 0x0 \
  firmware/dist/door-entry-0.3.32-factory.bin
```

Port is `/dev/ttyACM0` on Linux, `/dev/cu.usbmodem*` on macOS (`ls /dev/cu.*` to find it),
`COM4` or similar on Windows. On Linux you may need `sudo usermod -aG dialout $USER`, then
log out and back in.

That single file contains the bootloader, partition table and application, so it goes to
offset `0x0` and nothing else needs flashing. It is built from the source in this repo and
its version string records the commit it came from, which you can read back with
`esptool --chip esp32h2 -p /dev/ttyACM0 read_flash 0x20030 32 -` if you want to check.

Then skip to [Step 6](#step-6-install-the-converter-in-zigbee2mqtt). After this first flash,
[updates go over the air](../firmware/README.md#ota-updates-over-zigbee) and the handset
stays shut.

---

### Building it yourself instead

Only needed if you are modifying the firmware. It is
[ESP-IDF](https://github.com/espressif/esp-idf), Espressif's C SDK. You need **ESP-IDF
v5.5**, because the Zigbee library this uses tracks it closely and other versions may not
build.

> This project was developed and tested on **Ubuntu 24.04**. Windows and macOS use the same
> official toolchain and should work, but they are **untested here**, so treat those steps
> as a starting point rather than a verified recipe.

The SuperMini has **native USB** (USB-Serial/JTAG built into the chip), so there is no
CH340 or CP2102 driver to install on any modern OS.

<details open>
<summary><b>Linux (tested on Ubuntu 24.04)</b></summary>

```bash
sudo apt install git wget flex bison gperf python3 python3-pip python3-venv \
                 cmake ninja-build ccache libffi-dev libssl-dev dfu-util libusb-1.0-0
sudo usermod -aG dialout $USER     # then log out and back in, for serial port access

mkdir -p ~/esp && cd ~/esp
git clone -b v5.5 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32h2
. ./export.sh                       # run this in every new terminal
```
The board appears as `/dev/ttyACM0`.
</details>

<details>
<summary><b>macOS</b> (untested)</summary>

```bash
brew install cmake ninja dfu-util python3

mkdir -p ~/esp && cd ~/esp
git clone -b v5.5 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32h2
. ./export.sh                       # run this in every new terminal
```
The board appears as `/dev/cu.usbmodem*`. Run `ls /dev/cu.*` to find it.
</details>

<details>
<summary><b>Windows</b> (untested)</summary>

Download the **ESP-IDF Windows Installer** from
[the Espressif download page](https://dl.espressif.com/dl/esp-idf/) and choose **v5.5**.
Let it install Python, Git and the toolchain.

Then use the **"ESP-IDF 5.5 PowerShell"** shortcut it creates, because a normal PowerShell window
will not have the environment set up.

The board appears as `COM3`, `COM4` and so on. Check Device Manager under *Ports (COM & LPT)*.
</details>

### Build and flash

With the environment active, from the repo root:

```bash
cd firmware
idf.py set-target esp32h2
idf.py build
idf.py -p /dev/ttyACM0 flash monitor      # macOS: -p /dev/cu.usbmodemXXXX
                                          # Windows: -p COM4
```

The first build downloads the Zigbee library and takes a few minutes. `monitor` shows the
boot log; **Ctrl-]** exits.

To regenerate the committed artefacts after a firmware change, bump `FW_VERSION_*` in
`main/door_entry.h`, then:

```bash
python -m esptool --chip esp32h2 merge_bin -o dist/door-entry-<ver>-factory.bin \
  --flash_mode dio --flash_freq 48m --flash_size 4MB \
  0x0 build/bootloader/bootloader.bin 0x8000 build/partition_table/partition-table.bin \
  0xf000 build/ota_data_initial.bin 0x20000 build/door_entry.bin
./tools/make-ota.sh dist
```

---

## Step 6. Install the converter in Zigbee2MQTT

The device is **not** natively known to [Zigbee2MQTT](https://www.zigbee2mqtt.io/). z2m has
never heard of this model, so it cannot put friendly names on the endpoints by itself. One
file fixes that.

1. **Copy the converter** into z2m's data directory, in a subdirectory called
   `external_converters`:

   ```
   <your zigbee2mqtt data dir>/external_converters/door-entry.js
   ```

   The file is [`firmware/zigbee2mqtt/door-entry.js`](../firmware/zigbee2mqtt/door-entry.js).
   If you run z2m in Docker, that is the directory you already bind-mount as `/app/data`.
   Create `external_converters/` if it does not exist.

2. **Restart Zigbee2MQTT.**

3. **Enable *Permit join*** in the z2m web interface.

4. **Power the board.** A factory-new device scans every channel and joins by itself. Watch
   `idf.py monitor` for `Joined network successfully`.

5. It appears as **`door-entry` by Creamer**, exposing:

   | Entity | What it is |
   |---|---|
   | `open_door` | Runs the full unlock sequence: off-hook, pause, release pulse, pause, on-hook |
   | `handset_hook` | On = emulating a lifted handset; off = not |
   | `ringing` | On while the intercom is buzzing your flat |
   | 5 diagnostic sensors | Uptime, brownouts, boots, join failures, TX power |

Without the converter the device still joins and still works, because the endpoints declare
standard Zigbee device types, so the release presents as a **Door Lock** on any hub. You
just get generic cluster names instead of friendly ones.

> [!NOTE]
> **Removing the device from z2m needs care.** This firmware refuses the standard
> `Mgmt_Leave_req`, so z2m's ordinary *Remove device* fails and a *force* remove leaves the
> device and z2m permanently out of step, recoverable only by opening the handset and
> plugging in USB. Read
> [Un-pairing / forcing a re-pair](../firmware/README.md#un-pairing--forcing-a-re-pair)
> **before** you press anything.

---

## Step 7. Home Assistant

With z2m's MQTT integration set up in [Home Assistant](https://www.home-assistant.io/), the
device and its entities appear automatically.

[`homeassistant/door-entry-automations.yaml`](../homeassistant/) has working examples:

- **Someone is buzzing** → actionable notification on your phone → one tap opens the door
- **Off-hook failsafe** → if the handset is left emulated off-hook, put it back

Adapt the entity IDs to match yours, then add them through
*Settings → Automations → Edit in YAML*.

---

## If you get stuck

- **The board never joins.** Check the intercom supply is present on `VT`, and that you
  are not on USB power (see the caution in [step 4](#step-4-assemble-it)). The firmware's
  diagnostic sensors record join failures and brownouts.
- **It joins but never reports ringing.** Check R11 is 22 kΩ, and confirm the buzz level
  on your unit with a meter. The buzz is *pulsed*, roughly 1.05 s on / 0.55 s off.
- **The door does not release.** The handset must be emulated off-hook *before* `DR` is
  shorted. That is why `open_door` runs a sequence rather than closing one contact.
- **Anything else.** The firmware keeps a persistent flight recorder in NVS, and that is
  where to look next. Short-press the BOOT button with USB attached to dump it, or read the
  diagnostic sensors the device reports to Home Assistant: `uptime`, `brownouts`, `boots`,
  `joins_failed` and `tx_power`. A non-zero `brownouts` means the 3V3 rail actually
  collapsed, which tells a supply problem apart from an RF one without a meter or a scope.
  [firmware/README.md](../firmware/README.md#diagnostics) explains how to read each value.

## Projects this builds on

| | |
|---|---|
| [ESP-IDF](https://github.com/espressif/esp-idf) | Espressif's SDK for the ESP32-H2 |
| [esp-zigbee-sdk](https://github.com/espressif/esp-zigbee-sdk) | The Zigbee stack |
| [Zigbee2MQTT](https://www.zigbee2mqtt.io/) | Bridges Zigbee to MQTT, with no vendor hub and no cloud |
| [Home Assistant](https://www.home-assistant.io/) | Automation and the phone notifications |
| [KiCad](https://www.kicad.org/) | The schematic and PCB were drawn in it |

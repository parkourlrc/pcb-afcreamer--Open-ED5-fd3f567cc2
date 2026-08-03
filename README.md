<!--
Repository metadata. Set these on GitHub/Forgejo rather than in the page body.

Description (About):
  Zigbee smart door entry for the CAME Entrotec ED5 handset. Fits inside the
  handset, works with Home Assistant via Zigbee2MQTT. No cloud, no subscription.

Topics:
  home-assistant zigbee zigbee2mqtt esp32-h2 esp32 intercom door-entry entryphone
  came-entrotec entrotec ed5 apex smart-home kicad pcb iot door-opener 4plusn
  esp-idf smart-lock
-->

# Door Opener Mini: Zigbee smart door entry for the CAME Entrotec ED5 handset

[![Home Assistant](https://img.shields.io/badge/Home_Assistant-18BCF2?style=flat&logo=homeassistant&logoColor=white)](https://www.home-assistant.io/)
[![Zigbee2MQTT](https://img.shields.io/badge/Zigbee2MQTT-FFC135?style=flat&logo=zigbee2mqtt&logoColor=black)](https://www.zigbee2mqtt.io/)
[![Zigbee](https://img.shields.io/badge/Zigbee-EB0443?style=flat&logo=zigbee&logoColor=white)](https://csa-iot.org/all-solutions/zigbee/)
[![ESP32-H2](https://img.shields.io/badge/ESP32--H2-E7352C?style=flat&logo=espressif&logoColor=white)](https://www.espressif.com/en/products/socs/esp32-h2)
[![KiCad](https://img.shields.io/badge/KiCad-314CB0?style=flat&logo=kicad&logoColor=white)](https://www.kicad.org/)
[![License: CC0 1.0](https://img.shields.io/badge/License-CC0_1.0-ED592F?style=flat&logo=creativecommons&logoColor=white)](LICENSE)

**Open your building's front door from your phone. Zigbee, local, no cloud, no subscription.**

A hand-solderable PCB shaped to fit **inside the CAME Entrotec ED5 handset itself**, in the
empty space above its PCB. It wires to the handset's existing terminals and
exposes the entryphone to **Home Assistant** through **Zigbee2MQTT**. Someone buzzes your
flat, your phone gets an actionable notification, you tap **Open door**, and the communal
door opens.

Designed for and tested on an **ED5 handset backed by an APEX controller**, so the board
outline, connector placement and height are all dimensioned around that handset's internal
cavity. Other Entrotec systems, meaning **Elite**, **legacy DC**, and the **ED3+ / ED4+** handsets
the ED5 replaces, share the same terminals and would likely work electrically, but the
board will not necessarily fit their cases; see [Compatibility](#compatibility).

**[Schematic](docs/BUILD.md#schematic)**  ·  **[Wiring diagram](docs/BUILD.md#wiring)**  ·
**[Beginner's build guide](docs/GETTING-STARTED.md)**  ·  **[BOM](hardware/BOM.csv)**  ·
**[Firmware](firmware/)**

There is no separate box on the wall and nothing on show. The handset looks and works
exactly as before, nothing is cut or drilled, and the board runs from the entryphone's own
supply, so no extra PSU, no mains wiring, and no second thing to explain to anyone else in
the building.

> **Why the off-the-shelf kit struggles here:** CAME Entrotec systems only release the door
> *during an active call with the handset off-hook*. As far as I can tell that interlock
> defeats every off-the-shelf **smart intercom** adapter I could find, such as Nuki Opener and Ring
> Intercom, because I don't believe any of them can emulate a lifted handset.
> This board does, using resistive loads on the speaker and microphone pairs.

![The assembled Door Opener Mini board](hardware/render/physical_board.jpg)

*An assembled board. Everything is through-hole; the ESP32-H2 SuperMini and the MPM3610 buck
module solder onto 2.54 mm pin headers.*

![CAD render of the board](hardware/render/top.png)

---

## Why this exists

### What it is for

Two things:

1. **Knowing someone is buzzing the flat.** The entryphone becomes a sensor in Home
   Assistant, so a buzz can raise a notification, or anything else you want to trigger.
2. **Getting in when you're locked out.** If you've left without your fob but still have
   your phone, you can buzz your own flat from the street panel and let yourself in.

### What it is not for

**It is not meant for opening the door to visitors remotely or automatically.** The board
carries no audio. It emulates the electrical load of a lifted handset, not a conversation,
so there is no way to hear who is at the panel and no way to verify them. Opening the door
to whoever happens to be standing there is not something this should be used for.

The sensible middle ground is a fallback for people you are expecting: a relative arrives,
rings your mobile to say they are outside, and you let them in. You have verified them by
another route. Because it runs through Home Assistant, that works from anywhere.

### Why it needed building

CAME Entrotec systems have a deliberate interlock: **the door release only works during an
active call, with the handset off-hook.** Pulling the DR line to 0 V on its own does nothing.

That design decision is why the off-the-shelf products struggle. They all connect the same
way, with a doorbell-detect input and a door-release contact, and none of the ones I could find
have anywhere to plug the *audio* pair in.

Real reports from people who hit this wall:

- **[Nuki Opener + Entrotec EV+ (Apex/Elite)](https://developer.nuki.io/t/entrotec-ev-apex-elite-entrysystem/5468)**: two years of attempts, 2021–2023. The Opener lacks terminals for the speaker and microphone lines. Door release never worked. The thread concluded *"this system should be marked as incompatible."*
- **[Nuki Opener + Entrotec ED3+](https://developer.nuki.io/t/not-working-opener-with-entrotec-ed3/9201)**: *"someone inside the flat would have to take the ED3+ receiver off-hook in order for the opener to send the signal to open the gate."* Abandoned; the user switched to a commercial installed system.
- **[Ring Intercom + CAME Entrotec ED3/ED4/Entroview](https://community-ring.sprinklr.com/t/ring-intercom-came-entrotec-ed3-ed4-entroview/169617)**: Ring doesn't officially support Entrotec. The best workaround anyone found was leaving the handset permanently off-hook and using a **robot finger** to press the cradle.

That Nuki thread contains an open question, unanswered since 2021:

> *"Whether connecting S1/S2 (microphone/speaker) cables would simulate an active call state
> and enable functionality."*

**It does.** That's what this board is.

---

## How it works

Three independent channels, all on the handset's existing terminal block. Nothing is
intercepted, because the board sits in parallel and the handset carries on working normally.

### 1. Off-hook emulation, the bit that makes this possible

When the handset is on its cradle, the hook switch disconnects the speaker and microphone,
so `S1` and `S2` present no load. The system reads that as "on-hook".

The board puts its own loads across those lines through solid-state relays:

```
S1 ──[ RS1 30R ]── AQY212 (U4) ── 0V     emulates the speaker
S2 ──[ RS2 150R ]── AQY212 (U6) ── 0V    emulates the microphone
```

Close both and the system believes someone lifted the receiver. **No audio hardware is
involved**, because the entryphone only checks that something with roughly the right impedance is
hanging on those lines. Both PhotoMOS are driven from one GPIO so they always switch
together.

This is transient: the board is on-hook at idle, goes off-hook for about five seconds to open
the door, then releases.

### 2. Door release

`DR` is pulled to `0V` through a third AQY212, for a firmware-timed 1.5 s pulse. The pulse
self-terminates in firmware, so the strike releases even if the network drops mid-command.

### 3. Call detection

The call tone on `BZ` is a **0.88 V pulsed signal**, far below an optocoupler LED's ~1.2 V
turn-on, so the usual opto-isolated approach cannot see it. Instead a single 2N3904 senses it
directly:

```
BZ ──[ R11 22k ]── base
                   collector ── IO10 (10k pull-up to 3V3)
                   emitter   ── 0V
```

---

## Measured system behaviour

Everything below was measured on a live installation. If you're adapting this, these are the
numbers to check against your own system first.

| Property | Measured |
|---|---|
| Call tone on `BZ` | **0.88 V DC**, pulsed |
| Pulse cadence | **ON 1.05 s / OFF 0.55 s**, ~1.6 s period |
| Time to answer before the system resets | **~30 s** from the start of the tone † |
| Talk time once answered | ~2 minutes † |
| Door release duration | ~10 s † |
| Off-hook loads that work | **RS1 30 Ω** (speaker), **RS2 150 Ω** (mic) |

† These three are **installer-adjustable at the Apex controller**, not fixed properties of
the product. They match CAME's published ED5 figures so are probably the defaults, but see
[Compatibility](#compatibility) before relying on them.

The pulsed call tone is documented by CAME as a *"distinctive pulsing tone for up to 25
seconds"*, which is worth knowing because a naive edge-triggered detector will report one ring as a
dozen separate events.

---

## Terminal map

The board's 6-way field header maps directly onto the handset terminal block. Terminal
numbering and cable colours follow CAME's own wiring convention (CW1308):

| Pin | Terminal | Function | CW1308 pair |
|---|---|---|---|
| 1 | `DR` | Door release (pull to 0 V) | white/blue |
| 2 | `VT` | 12–15 V DC supply (13.8 V nominal) | blue/white |
| 3 | `0V` | Common | white/orange |
| 4 | `BZ` | Call tone input | orange/white |
| 5 | `S2` | Microphone | white/green |
| 6 | `S1` | Speaker | green/white |

Handsets also have `DS` (door status) and `EX` (extension sounder output). This board uses
neither, so a flat wired with only the six core connections, which is the common case, needs
no new cable.

---

## Hardware

- **59.5 × 56 mm** through-hole PCB, hand-solderable, ~£30 in parts. The outline is drawn
  around the free space inside an **ED5 handset**, clearing its screw posts, ribs, hook-switch
  area and cable exit. It is not a general-purpose board in a general-purpose box
- **ESP32-H2 SuperMini** (Zigbee) and an **Adafruit MPM3610 3.3 V buck** (#4683), both on 2.54 mm pin headers
- **3 × AQY212 PhotoMOS** in DIP-4 sockets for door release and the two off-hook loads
- **1 × 2N3904** for call detect
- Powered from the entryphone's own `VT` supply, so no separate PSU

Full BOM in [`BOM.csv`](hardware/BOM.csv). The **[schematic](docs/BUILD.md#schematic)** and the
**[wiring diagram](docs/BUILD.md#wiring)** are both in [BUILD.md](docs/BUILD.md), along with the
circuit detail, assembly order and fabrication notes. KiCad source and a
netlist-consistency check are in the repo.

Never built anything like this? **[GETTING-STARTED.md](docs/GETTING-STARTED.md)** walks through
ordering the PCB, the module and the parts, then flashing and pairing it.

| GPIO | Function |
|---|---|
| `IO11` | Door release |
| `IO12` | Handset off-hook (both PhotoMOS) |
| `IO10` | Call detect (active low) |

---

## Firmware and integration

Zigbee end device, exposed to Zigbee2MQTT through the
[included external converter](firmware/zigbee2mqtt/door-entry.js) as `open_door`,
`handset_hook`, `ringing` and five diagnostic sensors.

Each endpoint declares its real Zigbee device type, so the board behaves sensibly on hubs
that don't have the converter: the release is a **Door Lock**, off-hook emulation is an
**On/Off Output**, buzzer detect is a **Binary Input**, diagnostics are **Analog Inputs**.
Presenting it as a lock matters, because hubs treat locks carefully, and a front door should never
end up grouped with the lighting.

For the same reason the door endpoint carries **no Groups or Scenes cluster**, though the
standard ZHA door lock includes both. Groups would let a hub add the front door to
"Downstairs" and unlock it as a side effect of a group command, and Scenes would let it be
recorded into "Movie night" and replayed. Neither is implemented, so advertising them would
claim a capability that does not exist.

**It's ESP-IDF Zigbee, not ESPHome.** If you were hoping to paste a YAML file, this isn't
that. The upside is no WiFi credentials and no cloud.

It is not a native Zigbee2MQTT device. z2m has never heard of this model, so it can't put
friendly names on the endpoints by itself. You copy
[`door-entry.js`](firmware/zigbee2mqtt/door-entry.js) into Zigbee2MQTT's
`data/external_converters/` and restart it. One file, one restart, and that is the whole
integration step. [Details in the firmware README](firmware/README.md).

**Firmware updates over the air.** Zigbee OTA, so the handset only has to come apart once.
The device asks the coordinator for a newer image on join and every 6 hours, so a scheduled
update lands on its own. A failed transfer only touches the inactive flash slot, and an
image that boots but cannot rejoin is rolled back automatically.

The firmware also keeps a persistent diagnostics record in NVS covering boot count, reset reasons,
brownouts, join history and buzz cadence, because "it stopped working" is not a useful bug
report. Read it over USB, or by the button, or watch the five that matter (uptime,
brownouts, boots, join failures, TX power) as sensors in Home Assistant.

Example Home Assistant automations are included: buzz → actionable notification → one
button press, plus an off-hook failsafe.

---

## The open sequence

Order matters:

1. **Idle on-hook.** If the board is off-hook when a call arrives, the system reports *busy*
   and the visitor can't reach you. This is why permanently-off-hook workarounds are a bad
   idea.
2. Buzz detected → `ringing` → notification.
3. Tap **Open door** → the *firmware* runs off-hook → 2 s → release pulse → 3 s → on-hook.

Step 3 has to start inside the ~30 second answer window, or the system has already reset.

The whole sequence runs **on the device**, from a single Zigbee command. That is
deliberate: driving it as separate steps from Home Assistant means a restart or a dropped
connection part-way through can leave the handset off-hook, with the entryphone reporting
busy to the whole flat, and a failsafe living in Home Assistant cannot help if Home
Assistant is what failed. The board also arms its own 30 second off-hook guard on a
hardware timer, covering every route that can close the contact.

---

## Security

**This does not bypass the entryphone's security model.**

The door release still requires a real call from the door panel. A remote attacker who
compromised your Home Assistant still could not open the door, because someone has to be physically
at the panel pressing your buzzer. That interlock is enforced by the building's system, in
hardware, independently of anything here.

Worth thinking about before you build: this puts a credential for a **shared building door**
on your phone. Check whether your phone fires notification actions from the lock screen, and
consider who else can reach your Home Assistant.

### Secured by Design

UK communal door entry is commonly specified against [**Secured by Design**](https://www.securedbydesign.com/)
(SBD), the official police crime-prevention initiative. Its *Homes* guide defines a visitor
door entry system as one that lets a visitor call a specific dwelling and hold a two-way
conversation, and then

> "...enable the occupant of the dwelling to remotely operate the electric locking device from
> their room terminal, thereby unlocking the communal entrance door(s) **associated with the
> action** and allowing the visitor access."
>
> SBD *Homes* guide, clause 29.3

That phrase, *associated with the action*, is the point: the release is meant to be bound to a
specific call that someone deliberately answered, not available on its own. The off-hook
interlock described above is the mechanism that enforces it.

**As far as I can see, this board preserves that property rather than weakening it.** A real
call to your flat is still required, the release is still tied to that individual call, and it still takes a
deliberate per-event action to open the door. The board emulates the occupant answering; it does
not create a way to release the door outside a call, and it adds no standing or time-based
release of any kind. Contrast this with the permanently-off-hook workarounds, which hold the
line open continuously, which both blocks incoming calls and decouples the release from any
particular caller.

The honest caveat: clause 29.3 says *from their room terminal*, and acting from a phone that
may not be in the dwelling looks like a departure from the letter of that. If your building is SBD-accredited
or managed by a freeholder or managing agent, modifications to communal entry equipment may be
something they want a say in. This section is my reading of a public standard, not a compliance
claim or an accreditation.

---

## Compatibility

There are two separate questions here, and they have different answers: **does the
electronics work with your system**, and **does the board physically fit your handset**.

### Tested

**CAME Entrotec ED5 handset on an APEX controller.** That is the only combination this has
run on, every measurement on this page came from it, and the board outline is drawn around
that handset's internal cavity.

### Electrically likely, untested

The ED5 is documented by CAME as compatible with **APEX, Elite and legacy DC** systems, and
it is their direct replacement for the **ED3+, ED4+ and ED4+/CONC**. The Apex and Elite
manuals list identical handset terminals, `DR, VT, 0V, BZ, S2, S1, DS`, in the same order,
so the wiring this board depends on looks like a family convention rather than an Apex quirk.

| System / handset | Electronics | Physical fit |
|---|---|---|
| **ED5** on **Elite** or **legacy DC** | Should work, same handset and same terminals | Fits, same case |
| **ED3+ / ED4+ / ED4+ CONC** handsets | Likely, since the ED5 replaces them, so the interface is meant to match | **Unknown**, different cases, so expect to redraw the outline |
| **Entroview** / **EV-series video** handsets | Unknown, different product line, 12-way terminals rather than 10, and video changes the call signalling | **Unlikely** |
| Anything not CAME Entrotec | Treat as a fresh port | Treat as a fresh board |

None of the above has been tried. They are inferences from CAME's own documentation, not
results.

### If it doesn't fit your handset

The circuit is the interesting part; the outline is not. Everything electrical, meaning the
off-hook loads, the sub-volt call detect and the firmware, is independent of the board shape,
so adapting it to a different handset is mostly a KiCad job: measure the free space, screw
posts, ribs and cable exit inside your case, move the outline and connectors, re-route. The
KiCad source is here for exactly that. A version that lives in a small box beside the
handset would work equally well electrically, if you don't mind it being visible.

### The wider case

More generally this targets **4+N analogue intercoms**, which use separate wires for speaker,
microphone, call and lock plus a common, rather than 2-wire bus systems.

### The timings here are settings, not constants

The figures in *Measured system behaviour* above are what this installation is configured
to do. On Apex, four of them are adjustable by the installer at the controller:

| Setting | What it controls | Range |
|---|---|---|
| Call Period | how long the handset stays live once called, the answer window | 1–60 s, DIP switches |
| Call Tone Period | how long it actually rings | 1–60 s, DIP switches |
| Speech Period | talk time once off-hook | adjustable |
| Lock Release Period | how long the door stays released | adjustable preset |

The measured ~30 s answer window, ~2 minute talk time and ~10 s release all match the
figures CAME quotes in the ED5 user instructions, which describe them as normal product
behaviour rather than as one site's configuration. **On that basis these are probably the
factory defaults**, but that is an inference from the documentation reading that way, not
something confirmed against a controller, so check yours rather than assume.

It matters mainly at the short end: the answer window has to accommodate the notification
reaching your phone, you noticing it, and the unlock sequence's own 2 second off-hook
delay. Wound down to a few seconds, that stops fitting.

**Before building, measure your own system:**

- Voltage and waveform on `BZ` during a ring. AC, or a few volts DC, means the call-detect
  front end needs rethinking.
- Whether door release works with the handset simply lifted and no active call. If it does,
  your system is much simpler than this one and you don't need the off-hook channel at all.
- Speaker and microphone impedances, so you can size `RS1` / `RS2`.

---

## Related projects

Genuinely useful prior work, all of which handles an easier case:

| Project | System | Approach |
|---|---|---|
| [HarvsG's gist](https://gist.github.com/HarvsG/35aef01640f3e147e31081cd0da53bbf) | Generic audio entryphone | Pico W + ESPHome, optocouplers. Call line is a full 12 V and door release is unconditional. |
| [roscoe81/Doorbell-Monitor](https://github.com/roscoe81/Doorbell-Monitor) | Fermax 4+N | Raspberry Pi + USB sound card. Answers with *real audio* and SIP calls, and the most complete 4+N project out there. |
| [PricelessToolkit/ESPBell-MAX](https://github.com/PricelessToolkit/ESPBell-MAX) | 4+N | ESP8266, battery, MQTT. Opto call input rated 2–30 V; SSRs for lock lines. |
| [AzonInc/Doorman](https://github.com/AzonInc/Doorman) | TCS / Koch / Niko / Scantron | ESP32-S3 bus gateway for 2-wire bus protocol decoding. |
| [Mat931/esp32-doorbell-bus-interface](https://github.com/Mat931/esp32-doorbell-bus-interface) | ABB / Busch-Welcome | 2-wire bus. |
| [Zak Kemble](https://blog.zakkemble.net/iot-and-a-door-entry-system/) | Elvox art 870 | Opto-isolated SSR across the door-open switch. |

What's different here is narrow and specific: **deliberate, audio-free, resistive off-hook
emulation from the terminal block**, sized to the handset's speaker and microphone
impedances, combined with call detection that works on a sub-volt pulsed signal.

---

## Status

Running in a real installation.

**Everything is in this repo:** the KiCad schematic and PCB, the [BOM](hardware/BOM.csv), the
[beginner's guide](docs/GETTING-STARTED.md), the [build notes](docs/BUILD.md), the
[handset bench-test plan](docs/HANDSET_TESTING.md), the
[ESP32-H2 firmware](firmware/), the [Zigbee2MQTT converter](firmware/zigbee2mqtt/) and the
[Home Assistant automations](homeassistant/).

## Build one, or make it better

It would be great to see other people build this, either as-is or improved.
**[GETTING-STARTED.md](docs/GETTING-STARTED.md)** is a step-by-step guide written for someone who
has not done this before: where to order the PCB, the module and the parts, how to flash it
on Windows, macOS or Linux, and how to get it into Zigbee2MQTT and Home Assistant.

If you build one as-is, a note saying which handset and controller you have, and whether it
worked, is genuinely useful. The two things most likely to differ between installations are
the **`BZ` call-tone voltage and waveform** and the **speaker/microphone impedances**, so
measurements of those on any system other than an ED5/APEX are the single most valuable
contribution.

If you want to improve it, obvious directions:

- **Outlines for other handsets.** The electronics are handset-agnostic; what is
  ED5-specific is the board shape. A variant that fits an ED3+ or ED4+ case would widen
  this a lot
- **Other intercom families.** The off-hook emulation idea should generalise to any 4+N
  system that gates door release on an active call
- **Bluetooth LE commissioning.** The ESP32-H2 has BLE 5 alongside Zigbee, so diagnostics
  could be read from a phone without opening the handset
- **Board revisions.** It is a simple two-layer through-hole design and there is plenty of
  room to improve it

Pull requests welcome. If you are going to change the board or the firmware, enable the
artefact check first:

```bash
git config core.hooksPath .githooks
```

Three build artefacts are committed rather than generated on demand: the gerber zip, the
factory image and the OTA image. That hook fails a commit that leaves any of them out of
date with its sources, and prints the commands to regenerate the one that drifted. Git
does not enable hooks from a clone, so this is a one-time step per checkout.

This is a personal project, published because the same entryphone is fitted in a lot of
buildings and nothing else worked on it. It is shared as-is rather than as a supported
product, so please do not count on help with your particular installation. Everything
needed to build, flash and debug it is in this repo, including the diagnostics the firmware
reports about itself.

## Support the projects this is built on

This board is a small piece of hardware sitting on top of two very large pieces of
software. Without them it would be an ESP32 with some relays on it. There would be no
`open_door`, no notification on your phone, no way to talk to a Zigbee device at all
without a vendor's hub and a vendor's cloud. If you build one of these, please consider
putting something toward them first.

- **[Zigbee2MQTT](https://www.zigbee2mqtt.io/).** Everything this device is, to a hub, is
  defined by z2m and its converter API. It is what makes a home-made Zigbee device
  possible at all rather than just a radio talking to itself.
  [Sponsor Koen Kanters](https://github.com/sponsors/Koenkk)
- **[Home Assistant](https://www.home-assistant.io/).** The automations, the actionable
  notification, the off-hook failsafe. Now stewarded by the non-profit
  [Open Home Foundation](https://www.openhomefoundation.org/), funded largely by
  [Nabu Casa](https://www.nabucasa.com/): a Home Assistant Cloud subscription or a piece of
  their hardware sends most of its profit back to the foundation, and it is the most
  direct way to support the work.

Also worth a mention, though not asked for anything here:
[ESP-IDF](https://github.com/espressif/esp-idf) and
[esp-zigbee-sdk](https://github.com/espressif/esp-zigbee-sdk) from Espressif, and
[KiCad](https://www.kicad.org/donate/), which drew the board.

### Written with Claude

[Claude](https://claude.ai) was a great tool for authoring the code and for assistance in
getting this project built. The firmware, the Zigbee2MQTT converter, the Home Assistant
automations and most of this documentation were written with it.

### Supporting this project

If this saved you some time and you want to send something, Bitcoin over Lightning:

```
afcreamer@btcpay.wayhoptransport.co.uk
```

Entirely optional, and genuinely second in the queue behind the two above. The
[licence](#licence) asks nothing of you either way.

## Licence

[**CC0 1.0 Universal**](LICENSE). A public domain dedication.

Do whatever you like with it. No attribution, no credit, no permission needed. Build one,
sell them, fork it, close-source your changes, put your own name on it. There are no
strings.

If you do build one I'd genuinely like to hear how it went, but that is a request, not a
condition.

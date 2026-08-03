# Entrotec Apex Handset Bench Test Plan

Test steps for characterising the handset terminals before wiring the Door Opener Mini board
to them. Scope is **the handset only**, because the main distribution box is locked and is **not**
touched in any of these tests.

> Treat every expected value below as *what the docs predict*, not a guarantee. The whole
> point of these tests is to **confirm with a meter on your actual unit**. Record the real
> readings in the results table at the bottom.

---

## Safety & ground rules

- This is a low-voltage **SELV ~12 V DC** handset bus. Still treat it with care.
- **Multimeter must be on VOLTS, leads in the `VΩ`/`COM` jacks**, never current/`A` mode
  when probing live terminals. An ammeter is nearly a short and *will* trigger the door
  (and may blow the meter fuse).
- **Do not bridge two probe tips across two terminals at once** unless a step explicitly
  says to. A slipped tip shorting `DR`↔`0V` releases the door.
- Do these when an **unexpected door release is harmless** (nobody waiting at the door).
- Do **not** open or rewire the locked distribution box. All work is at the handset.
- If anything reads mains-level voltage or behaves unexpectedly, **stop**.

## Equipment

- Multimeter (DC volts, AC volts, continuity/beep)
- A short insulated jumper wire / test lead with a current-limiting resistor (~1 kΩ) in
  series for the release test (limits current if you mis-probe)
- Notebook / this sheet to record readings
- *(Optional, later)* 8-channel USB logic analyzer + 33 kΩ & 10 kΩ resistors, or a PC817
  optocoupler + 2.2 kΩ (0.5 W) & 10 kΩ, only needed for capturing the BZ waveform

## Terminal quick reference (this handset)

| Terminal | Expected function | Expected idle | Expected active |
|----------|-------------------|---------------|-----------------|
| `VT` | 12 V DC handset supply | ~11–14 V DC | n/a |
| `0V`  | Common / reference (meter black lead, analyzer GND) | 0 V | n/a |
| `DR`  | Door release | ~12 V (HIGH) | pulled to **0 V** to release (active-low) |
| `BZ`  | Call / ring tone | ~0 V | tone present, **may be AC or DC** |
| `S2`  | Mic from handset (analog audio) | ~0 V until called | ~2.5 V off-hook |
| `S1`  | Speaker to handset (analog audio) | ~0 V until called | ~0.9 V off-hook |

`DS`, `CB`, `X`, `EX` are not present or unused on this handset.

---

## Tests

### Test 0. Establish reference & sanity-check supply
**Goal:** confirm it's a ~12 V DC system and identify `0V`.
1. Meter on **DC volts**. Black probe on `0V`, red on `VT`.
2. Read voltage.
- **Expected:** ~11–14 V DC, steady.
- **Record:** `VT`–`0V` = ______ V DC
- ✅ Pass if within ~11–15 V DC. ❌ If ~24 V or AC, stop and re-identify terminals.

### Test 1. Find the door-release pair (no release yet)
**Goal:** confirm `DR` is the release line and how it idles.
1. Meter on **DC volts**, black on `0V`, red on `DR`.
2. Read idle voltage.
3. *(If safe/possible)* have someone press release on the handset and watch the reading.
- **Expected:** idles ~12 V; dips toward **0 V** when release is pressed (active-low).
- **Record:** `DR`–`0V` idle = ______ V; during release = ______ V
- ✅ Pass if idle ~12 V and it drops near 0 V on release.

> Alternative with the handset **off the bus**: meter on **continuity**, probe the handset's
> own release button and find the pair that beeps only while pressed. That pair is
> `DR`↔`0V` (confirms which terminals the button shorts, at no cost and with no live testing).

### Test 2. Confirm release by momentary short
**Goal:** prove the door releases by shorting `DR` to `0V`.
1. Use the jumper lead **with the ~1 kΩ series resistor**.
2. **Briefly** touch it between `DR` and `0V` (well under a second).
3. Observe the door / lock.
- **Expected:** door releases (audible click / unlock).
- **Record:** released? Y / N. Notes: ____________________
- This is exactly what the PCB's **J3 PhotoMOS** will do, so a pass here validates the
  board's door-release approach.

### Test 3. Who controls the unlock duration?
**Goal:** decide whether firmware sends a short **pulse** or **holds** the line.
1. Short `DR`→`0V` for just a **fraction of a second**, then remove.
2. Time how long the door stays unlocked.
- **Interpretation:**
  - Stays unlocked a fixed few seconds after a brief tap → **controller-timed** → firmware
    only needs a brief pulse.
  - Re-locks the instant you remove the short → **you** time it → firmware holds the output
    for the desired unlock duration.
- **Record:** behaviour = ______________ ; unlock time ≈ ______ s

### Test 4. Characterise the call / ring (BZ)
**Goal:** find out what the call signal looks like (drives the R11/U5 call-detect circuit).
1. Meter on **DC volts**, black on `0V`, red on `BZ`. Read idle, then read **while ringing**.
2. Switch meter to **AC volts** and repeat (idle and while ringing).
- **Expected:** ~0 V idle; a 12 V-ish tone when ringing, **AC or DC depending on the
  (locked-box) jumper**, so you must measure both ranges.
- **Record:** `BZ`–`0V` DC idle = ____ V, DC ringing = ____ V; AC idle = ____ V, AC ringing = ____ V
- **Decision:**
  - Reads on **DC only** → a `33k/10k` divider into the analyzer is safe.
  - Any **AC** present → use the **PC817 optocoupler** front-end (don't use a bare divider).

### Test 5 *(optional)*. Off-hook / hook-switch behaviour
**Goal:** determine whether the system needs the handset "lifted" before release/audio works.
1. With handset on-cradle vs lifted, observe whether `DR` release still works (repeat Test 2),
   and note any change on `S1`/`S2`.
- **Record:** release works on-hook? Y / N. Notes: ______________
- Only relevant if your application needs to simulate off-hook (drives the J4 PhotoMOS).

### Test 6 *(optional, later)*. Logic-analyzer capture
Only if you want timing traces (mainly useful for **BZ**, not the simple release).
- **DR (DC):** `DR ─[33k]─┬─[10k]─ 0V`, tap → analyzer CH0; analyzer **GND → `0V`**.
- **BZ (if DC):** second `33k/10k` divider on CH1. **If BZ is AC:** PC817 opto instead.
  `BZ ─[2.2k 0.5W]─►|─ LED ─ 0V`; output side 10k pull-up from analyzer 3.3 V, transistor to
  CH1, emitter to analyzer GND (logic inverts, which is fine).
- **Always tie analyzer GND to handset `0V`.** Cheap analyzers are 3.3 V, so 12 V kills them,
  so the divider/opto is mandatory.

---

## Results summary (fill in)

| # | Test | Reading / result | Pass? |
|---|------|------------------|-------|
| 0 | `VT`–`0V` supply | ______ V DC | ☐ |
| 1 | `DR` idle / on release | ______ V / ______ V | ☐ |
| 2 | Release via short | Y / N | ☐ |
| 3 | Unlock timing | controller / manual, ~__ s | ☐ |
| 4 | `BZ` DC idle/ring; AC idle/ring | __ / __ ; __ / __ V | ☐ |
| 5 | Off-hook needed? | Y / N | ☐ |

## Conclusions to capture for firmware/PCB
- Door release = short `DR` to `0V`: **confirmed / not** → drives **J3 PhotoMOS**.
- Unlock timing owned by: **controller / firmware**.
- Call detect (`BZ`): **DC / AC**, ~____ V → front-end = **divider / optocoupler**, tune **R11**.
- Off-hook simulation needed: **yes / no** → **J4 PhotoMOS** used / unused.

---

*Related: see `README.md` (terminal map, PCB connections J2–J5) and the ED5 datasheet/instructions
plus the Elite installation manual in this repo. Electrical expectations sourced from CAME Entrotec
family manuals + FAQ. Verify against this unit.*

# 3D Models

Both models are stored **gzipped**. KiCad reads `.step.gz` directly, and it takes
these from 48 MB to 7 MB, which matters in a repo that is otherwise a few MB.

The repair scripts below emit plain `.step`; compress with `gzip -9` afterwards
and keep the `.gz` extension in the board's model path.

## ESP32-H2-Supermini.step.gz

Source: https://github.com/Zektopic/esp32-h2-supermini-kicad

Upstream file: `ESP32 H2 Supermini.step`

License: MIT, copyright 2025 Manupa Wickramasinghe.

Local changes:

- Recentered the STEP geometry so the ESP32-H2 SuperMini module body center is at the model XY origin.
- Shifted the body underside to Z=0 for KiCad placement.
- Removed one thin stray top plate from the imported solid set.
- Changed the PCB substrate from the upstream bright blue to dark green (`#09372d`) to match the physical module photo.

The reproducible conversion script is `../tools/repair_h2_step.py`.

## Adafruit-MPM3610-4683.step.gz

**This board is Adafruit 4683, the 3.3 V version.** Order 4683. Do not order
4739.

Source: https://github.com/adafruit/Adafruit_CAD_Parts

Upstream file: `4739 MPM3610 5V Buck/4739 MPM3610 5V Buck.step`

License: MIT, copyright 2016 Adafruit Industries.

The upstream filename says 5 V because Adafruit publishes a CAD model for the
**5 V** breakout (4739) and none for the **3.3 V** one (4683). They are the same
breakout PCB with a different output, so the 5 V model is geometrically correct
for 4683 and is the only model available. The silkscreen in this file has been
set to the 3.3 V labelling (`GND / 3V / Vin / En`) to match the part you should
actually buy.

This board needs 3.3 V. Fitting a 4739 would put 5 V on the ESP32-H2, which is
not 5 V tolerant.

Local changes:

- Recentered the STEP geometry so the breakout PCB body center is at the model XY origin.
- Coloured the PCB substrate user-selected purple (`#581268`) to match the physical buck module photo.
- Added simple component and metal colours because the upstream STEP is uncoloured.
- Added source-derived top silkscreen text and the Adafruit logo from the Eagle `.brd` file.

The reproducible conversion script is `../tools/repair_mpm3610_step.py`; pass `--eagle-board` with the Adafruit `.brd` source to include the silkscreen/logo geometry.

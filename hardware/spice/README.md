# Door-Opener-Mini ngspice checks

These are hand-written behavioural simulations for the board circuits that are
worth checking without a schematic.

They are not manufacturer macromodels. They are sanity checks for logic levels,
currents, and rough margins:

- `call_detect_dc.cir` sweeps the entryphone `BZ` voltage into the 2N3904 call
  detector and measures when `IO10` is pulled low.
- `opto_input_drive.cir` checks the AQY212 input LED current from `IO11` and
  `IO12` through the 330R resistors.
- `photomos_outputs.cir` models the AQY212 outputs as low-ohm closed switches
  and estimates door/S1/S2 field currents.

Run all checks, from the `hardware/` directory:

```bash
ngspice -b spice/call_detect_dc.cir
ngspice -b spice/opto_input_drive.cir
ngspice -b spice/photomos_outputs.cir
```

If you get a real AQY212 SPICE model later, replace the behavioural diode/switch
models here and keep the same board-level connections.

# Muon sensor-node firmware

Particle Device OS 6.4.1 application for the Particle Muon (M-SoM, platform `msom`).
See the repository README for the overview and `../docs/` for design notes.

| File | Purpose |
|------|---------|
| `src/config.h` | All timing and limits (sampling, send interval, test mode, cellular-only, charger input limit) |
| `src/firmware.cpp` | Main application: sampling, averaging, flash store, sending with database receipts, sleep, power readings |
| `src/RowStore.*` | Flash store of 24-byte rows kept until the database confirms them |
| `src/MS5803.*` | MS5803 pressure/temperature driver, ported from OpenOBS-328 (GPL-3.0) |
| `src/VCNL4010.*` | VCNL4010 backscatter/ambient light driver, ported from Adafruit/OpenOBS-328 (BSD) |

Build and flash (from the repository root, after `./setup.sh` and `source ./env.sh`):

```sh
particle compile msom firmware --target 6.4.1 --saveTo firmware/firmware.bin
particle flash --local firmware/firmware.bin
```

Set `TEST_MODE 1` in `src/config.h` for a bench test: 20 s readings, 1 min rows, 3 min sends,
sleep forced on. A board that is asleep has no USB port: flash it while it is on external
power (it then stays awake) or right after pressing RESET.

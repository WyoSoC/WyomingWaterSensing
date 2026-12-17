# Muon sensor-node firmware

Particle Device OS 6.4.1 application for the Particle Muon (M-SoM, platform `msom`).
See the repository README for the overview and `../docs/` for design notes.

| File | Purpose |
|------|---------|
| `src/config.h` | All timing and limits (sampling, send interval, test mode, cellular-only, bench mode, clock sync, charger input limit) |
| `src/firmware.cpp` | Main application: sampling, averaging, sending with database receipts, sleep, power and charger, signal report, clock sync, bench mode |
| `src/RowStore.*` | Flash store of 24-byte rows kept until the database confirms them |
| `src/MS5803.*` | MS5803 pressure/temperature driver, ported from OpenOBS-328 (GPL-3.0) |
| `src/VCNL4010.*` | VCNL4010 backscatter/ambient light driver, ported from Adafruit/OpenOBS-328 (BSD) |

Build and flash (from the repository root, after `./setup.sh` and `source ./env.sh`):

```sh
particle compile msom firmware --target 6.4.1 --saveTo firmware/firmware.bin
particle flash --local firmware/firmware.bin          # over USB
particle flash <device> firmware/firmware.bin         # over the air, while the board is online
```

Set `TEST_MODE 1` in `src/config.h` for a bench test: 20 s readings, 1 min rows, 3 min sends,
sleep forced on. A board that is asleep (on any power source) has no USB port and does not
answer the cloud: press RESET, then flash it over USB or over the air while it connects, or
switch on bench mode (`particle call <device> bench "on"`) right after the RESET.
For logs without a cable, see bench mode in the repository README.

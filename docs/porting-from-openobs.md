# Porting the OpenOBS-328 sensor code to the Particle Muon

This note describes how the sensor code from Ted Langhorst's
[OpenOBS-328](https://github.com/tedlanghorst/OpenOBS-328) (branch `pyGUI`,
`sensor/firmware/OpenOBS-328/src`) was adapted to run on a Particle Muon carrier board with an
M-SoM module. It covers what was kept, what changed and why, and the hardware details of the
Muon that the port depends on.

## 1. Hardware

| | OpenOBS-328 logger | This project |
|---|---|---|
| MCU | ATmega328 (Arduino, 8-bit, 2 KB RAM) | Particle M-SoM (Realtek RTL8722, Cortex-M33, Device OS 6.4.1) |
| Carrier | OpenOBS PCB | Particle Muon |
| Storage | SD card (CSV) + EEPROM settings | 2 MB flash file system (LittleFS) on the M-SoM |
| Clock | DS3231 RTC | Device OS time, set from the Particle cloud |
| Telemetry | none (USB serial to the Python GUI) | LTE-M/NB-IoT cellular (Particle EtherSIM); Wi-Fi available but disabled |
| Power | battery, `LowPower` library sleep | LiPo via the Muon's bq24195 charger and MAX17043 battery gauge; 5 V 500 mA solar panel |

Sensors (both on the Muon's Qwiic connector, I2C bus `Wire`, pins D0/D1):

| Sensor | Address | Board |
|---|---|---|
| VCNL4010 IR backscatter (proximity) + ambient light | `0x13` | Custom PCB, functionally identical to the Adafruit VCNL4010 breakout |
| MS5803-05BA pressure + temperature (5 bar) | `0x76` | Custom PCB, address pin set for `0x76` |

The Muon's own I2C devices share the bus: `0x28` STUSB4500 (USB-C PD), `0x36` MAX17043
(battery gauge), `0x48` TMP112A (board temperature), `0x61` LoRaWAN radio, `0x69` AM1805 RTC,
`0x6B` bq24195 (charger). None collides with the sensors.

## 2. What was kept

The measurement code is a direct port. Particle's Device OS offers the same `Wire`, `Serial` and
`delay()` APIs as Arduino, so most code compiled with small changes.

- **MS5803** (`firmware/src/MS5803.*`, from `src/libs/MS5803`, GPL-3.0, based on Luke Miller's
  library): the same command set, PROM read, CRC-4 check (Measurement Specialties AN520), first-
  and second-order temperature compensation per version (2, 5 and 14 bar) and integer math. Same
  constructor defaults as the logger: version 5, address `0x76`, oversampling 4096.
- **VCNL4010** (`firmware/src/VCNL4010.*`, from `src/libs/Adafruit_VCNL4010` and
  `src/OpenOBS/VCNL4010Sensor.*`, BSD): the same registers, the OpenOBS read timeouts (250 ms,
  65535 = timed out), and the OpenOBS default settings: proximity rate 250 Hz, LED current 50 mA,
  ambient averaging 2^1, continuous ambient mode **off** (OpenOBS found that continuous mode hangs
  the sensor when ambient and proximity reads alternate).
- **Units and column meanings** match the OpenOBS CSV, so data from both systems can be compared:
  ambient light and backscatter in raw counts, pressure in 0.01 mbar (= Pa), water temperature in
  0.01 °C (the database stores °C).

## 3. What changed, and why

### Driver changes

| Change | Reason |
|---|---|
| Every I2C transaction is wrapped in `WITH_LOCK(Wire)` | Device OS runs a system thread that can use the same bus (the Muon's charger and gauge are on it). The lock keeps transactions from interleaving. |
| I2C errors are checked (`endTransmission`, `requestFrom` byte counts) and reported | The original code read whatever bytes were in the buffer, so a missing sensor returned stale or zero values. |
| MS5803 raw ADC members `D1`/`D2` renamed `rawD1`/`rawD2` | Particle defines `D1` and `D2` as pin-name macros, which broke compilation. |
| MS5803 `getPressure()` documented as 0.01 mbar | The original header says mbar, but for every version the value is in 0.01 mbar (the 14 bar version is multiplied by 10 to match). The OpenOBS CSV `pressure` column is therefore in Pa. Values were kept unchanged for compatibility. |
| `Adafruit_I2CDevice` dependency removed | Replaced by direct `Wire` calls with a repeated start for register reads. |
| The `OpticalSensor` interface, GUI settings protocol and EEPROM settings were not ported | The Muon has no GUI connection in the field; settings are compile-time constants in `firmware/src/config.h`. |

The MS5803 driver has no second-order correction below −15 °C for the 5 bar version, as in the
original library. Check it against the MS5803-05BA datasheet if the sensor will see sub-zero water.

### Logger changes (the parts that are new)

OpenOBS writes every reading to an SD card and is downloaded by hand. The Muon instead sends data
over cellular to a database, which drove most of the new code:

1. **Sampling and averaging.** One reading every 5 minutes; 3 readings are averaged into one row
   every 15 minutes, stamped with the row's start time (UTC). Failed reads are left out of the
   average; a value is null only if all 3 readings failed. Readings happen at fixed clock
   times (:00, :05, :10, …), so rows from different boards line up. The row being averaged is
   kept in RAM, so a restart loses that one row.
2. **Flash store with database receipts** (`RowStore`). Each finished row is written to flash
   immediately as a 24-byte record. A row is kept until the database confirms it: the ingest API
   answers each batch with the timestamp of its last row, and Particle forwards that answer back
   to the board as a webhook response. Only then is the row marked as delivered. A reset, a power
   loss or a server outage does not lose stored rows. The store holds 43,690 rows (1 MB, about 15 months
   at 4 rows per hour); when full, it drops the oldest rows, confirmed ones first.
3. **Batched sending.** Consecutive rows are packed into events of up to 1024 bytes (one
   Particle data operation each), without per-row timestamps, and sent every 6 hours (00, 06, 12,
   18 UTC). The first event of a send also carries a cellular signal report. After a failed send
   the board retries after 30 minutes. See `fleet-data-budget.md` and `ingest-api-spec.md`.
4. **Sleep.** The board sleeps between readings in `ULTRA_LOW_POWER` mode with the radio off
   and connects only to send, on battery and on solar/external power alike (staying connected
   on solar used most of the panel's output and would add keep-alive cellular data). Sensors are re-initialized after every wake, in case they
   lost power during sleep. (Replaces the OpenOBS `LowPower` library.) It stays awake only
   in bench mode or while a computer has the USB serial port open.
5. **Cellular only.** The M-SoM has Wi-Fi and cellular. The firmware switches Wi-Fi off and
   prefers cellular. Device OS turned Wi-Fi back on by itself during `Particle.connect()`, so the
   firmware also keeps it off while connecting. The exception is bench mode (item 8).
6. **Power and health data.** Each row also carries the Muon board temperature (TMP112A), the
   battery charge (MAX17043) and the charging state (bq24195).
7. **Clock.** OpenOBS used a DS3231 RTC set from the GUI. The Muon's clock is set by the Particle
   cloud on connect and re-synced once a day by the firmware, which logs each correction.
8. **Bench mode.** Instead of the OpenOBS USB GUI: a cloud function switches the board to Wi-Fi,
   keeps it awake and broadcasts its log lines on the local network (`tools/benchlog.py`), for a
   set time. Firmware updates go over the air.

## 4. Muon-specific findings

These cost time to discover and are not obvious from the documentation:

- **Qwiic power.** The Qwiic connector is powered by `3V3_AUX`, switched by pin D7. It must be
  enabled with `SystemPowerConfiguration::auxiliaryPowerControlPin(D7)`, which takes effect only
  after a reset. While it is off, the unpowered sensors hold the I2C lines low and **no device
  answers, not even the Muon's own chips**. The firmware detects a silent bus at boot and resets
  once.
- **Battery data is read directly from the chips.** On this board Device OS returned "unknown"
  for `System.batteryCharge()`, `System.powerSource()` and `System.batteryState()`, even with
  `SystemPowerFeature::PMIC_DETECTION` enabled. The firmware reads the bq24195 (status `REG08`,
  faults `REG09`) and MAX17043 (`VCELL`, `SOC`) over I2C instead.
- **Charger input limit.** The bq24195 starts with a 100 mA input current limit, and its I2C
  watchdog restores that default unless the watchdog is fed. With a 5 V 500 mA solar panel this
  used only a fifth of the panel. The firmware turns the watchdog off and sets the limit to
  `CHARGER_INPUT_LIMIT_MA` (500 mA), checking it at every reading.
- **Charge current and cold.** The bq24195 runs the CC/CV profile on its own (pre-charge 256 mA
  below 3.0 V, constant current, 4.208 V constant voltage, stop at 256 mA, 8 h safety timer,
  charging suspended when the battery NTC reads cold or hot), but its default charge current is
  2048 mA. For the 3100 mAh 18650 cell the firmware sets 1536 mA (~0.5C) and, below 10 °C board
  temperature, 20 % of that (~0.1C), because Li-ion cells need reduced current between 0 and
  ~10 °C. The chip has no setting for that range on its own.
- **Battery temperature.** The Muon's 3-pin battery connector has a 10K NTC thermistor, but the
  schematic routes it only to the charger's `TS` pin. Firmware can read only a zone
  (normal/cold/hot, `REG09`), and only while external power is present. Board temperature
  (TMP112A) is used as the numeric stand-in.
- **USB power needs USB-C PD at 9 V.** The Muon's STUSB4500 controller only enables USB power
  after negotiating 9 V. A computer's USB port (or a USB-A cable, or a 5 V-only adapter) gives
  serial data but no power: the charger reported no input (`REG08 = 0x00`). Power the board from
  VIN (6–12 V), a solar panel on VIN, or a USB-C PD charger.
- **Flashing a sleeping board.** A sleeping board has no USB port and is offline. Press RESET
  and flash it (over USB or over the air) while it connects, or switch on bench mode then.
- **`millis()` barely advances in ULTRA_LOW_POWER sleep.** Anything timed with `millis()` (a
  cached power-source check, in our case) can stay stale across many sleep cycles. The firmware
  re-checks after every wake.
- **`Particle.timeSyncedLast()` returns a `millis()` value**, not a time. Comparing it with
  `Time.now()` made a first daily-sync version resync continuously; the firmware tracks its own
  last-sync time.
- **Switching networks drops the cloud reply.** Switching from cellular to Wi-Fi inside a cloud
  function call made the caller time out; the firmware waits 2 s before switching.

## 5. Licensing

`firmware/src/MS5803.*` derive from GPL-3.0 code (OpenOBS-328 / Luke Miller) and keep that
license; `firmware/src/VCNL4010.*` derive from BSD-licensed Adafruit code. Firmware that includes
the MS5803 driver is a GPL-3.0 derivative.

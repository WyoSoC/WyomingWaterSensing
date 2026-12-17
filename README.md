# Wyoming Water Sensing: Particle Muon sensor node

Cellular water-sensing node for the Wyoming Water Sensing project with the Wyoming Game and Fish
Department. A Particle Muon (M-SoM) reads an optical backscatter/ambient light sensor (VCNL4010,
turbidity proxy) and a pressure/temperature sensor (MS5803-05BA) every 5 minutes, stores 15-minute
averages in flash, and sends them over cellular every 6 hours to a database through Particle's cloud.
The sensor drivers are ported from Ted Langhorst's
[OpenOBS-328](https://github.com/tedlanghorst/OpenOBS-328).

| Document | Contents |
|---|---|
| [docs/porting-from-openobs.md](docs/porting-from-openobs.md) | How the OpenOBS-328 code was adapted to the Muon, and Muon hardware findings |
| [docs/fleet-data-budget.md](docs/fleet-data-budget.md) | Sampling / send interval trade-offs for 100 boards on Particle's free plan |
| [docs/ingest-api-spec.md](docs/ingest-api-spec.md) | Contract for the permanent ingest API and database (for WyGISC) |
| [docs/data-pipeline-plan.md](docs/data-pipeline-plan.md) | Development log of the data pipeline |
| [firmware/README.md](firmware/README.md) | Firmware files, build and flash |

> **The database, API and dashboard in `ingest/` are for testing only.** They run in Docker on a
> developer's computer behind an ngrok tunnel. The permanent server is to be built to
> `docs/ingest-api-spec.md`.

## Repository layout

```
firmware/   Particle firmware (Device OS 6.4.1, platform msom)
ingest/     Test server: FastAPI ingest API, Postgres schema, Grafana dashboard (Docker Compose)
docs/       Design notes and specifications
tools/      benchlog.py: prints the log lines a board broadcasts in bench mode
setup.sh, env.sh, package.json   Local Particle CLI + Python environment (macOS / Linux)
udev/       Linux USB rules for Particle devices
```

## Development environment

Everything is installed locally in this folder; nothing global except Node.js and Python.

### First time on a machine (macOS or Linux)

```sh
./setup.sh          # installs particle-cli into node_modules, creates .venv (pyserial)
source ./env.sh     # puts `particle` and the venv on PATH for this shell
particle login
```

`node_modules/` and `.venv/` hold OS-specific native binaries, so `setup.sh` marks them
Dropbox-ignored and each machine builds its own. On Linux it also installs
`udev/50-particle.rules` (needs sudo once) so the board works without root.

### Everyday commands

| Task | Command |
|------|---------|
| List connected boards | `particle usb list` (or `npm run list`) |
| USB serial log | `particle serial monitor --follow` (or `npm run monitor`) |
| Cloud-compile firmware | `npm run compile` → `firmware/firmware.bin` |
| Flash over USB | `npm run flash` |
| Flash over the air (board online: after RESET or in bench mode) | `particle flash <device> firmware/firmware.bin` |
| Raw serial from Python | `.venv/bin/python -m serial.tools.miniterm <port> 115200` |

Firmware source is in `firmware/src/`. Platform name for the Muon is `msom`.
Serial port: macOS `/dev/cu.usbmodem*`, Linux `/dev/ttyACM*`.

Local (offline) compilation needs the Device OS toolchain from the
Particle Workbench extension in VS Code; the CLI's `compile` uses Particle's cloud compiler.

## Bench mode (logs over Wi-Fi, no USB cable)

The Muon only draws power from a USB-C port that supports USB-C PD at 9 V, so a computer's USB
port gives serial data but no power or charging. Powering the board from VIN (6–12 V) keeps the
computer's USB cable usable for serial logs. To work on a board powered by VIN, solar or a PD
charger without a cable:

```sh
python3 tools/benchlog.py                    # on a computer on the same Wi-Fi network
particle call <device> bench "on"            # 60 min; or "on 30" (max 480), "off"
particle flash <device> firmware/firmware.bin   # over the air, any time the board is online
```

In bench mode the board uses Wi-Fi (credentials from setup) instead of cellular, stays awake, and
broadcasts its log lines and readings on UDP port 5140. It switches itself off after the set
time, after a reset, or if it cannot connect over Wi-Fi within 2 minutes. The command only reaches
the board while it is online: right after a RESET, during the 6-hourly sends, or while a computer
has its USB serial port open.
Each call costs 1 data operation; over-the-air updates cost none.

## Sensors (Qwiic / I2C `Wire`)

| Sensor | Address | Driver |
|--------|---------|--------|
| VCNL4010 IR backscatter + ambient light | 0x13 | `firmware/src/VCNL4010.*` (port of Adafruit/OpenOBS, BSD) |
| MS5803-05BA pressure + temperature | 0x76 | `firmware/src/MS5803.*` (port of OpenOBS, GPL v3) |

Serial CSV, one line per reading (also sent in bench mode): `time,ambient_light,backscatter,pressure,water_temp`
(ISO 8601 UTC time), in the same units as OpenOBS: raw counts (65535 = read timed out), pressure in
0.01 mbar (= Pa), water_temp in 0.01 °C.

Cloud variables, readable while the board is online (1 data operation each):
`particle get <device> <name>` with `ambient`, `backscatter`, `pressure_pa`, `water_temp_c` (latest
reading), `status` (sensors found), `pending` (rows waiting for the database), `stored`, `power`
(`battery` / `external`), `network` (`cellular` / `wifi` / `none`). Cloud function: `bench`.

The Qwiic port is powered from 3V3_AUX (pin D7). The firmware saves that power setting.
On a board where it wasn't set, the first boot finds a silent I2C bus and resets itself once to apply it.

## Data pipeline: Particle → Postgres

```
Muon ──"sensors" event, every 6 h──▶ Particle Cloud ──webhook──▶ ngrok ──▶ FastAPI /ingest ──▶ Postgres
     ◀──────────── receipt {"ack": ts of last row} (webhook response) ────────┘
```

- Firmware (`firmware/src/config.h` sets the timing): one reading every 5 min, 3 averaged into a
  row every 15 min, sent at 00, 06, 12 and 18 UTC (~1 data operation per send + 1 for the receipt,
  ~240/month). Set `TEST_MODE 1` for a bench test (20 s readings, 1 min rows, 3 min sends, sleep forced).
- Every row is written to flash (`RowStore`, 24 bytes per row) and kept until the database confirms it.
  Failed sends retry after 30 min. The store holds 43,690 rows (1 MB, ~15 months); when full it drops
  the oldest rows, confirmed ones first.
- The board sleeps between readings with the radio off and connects only to send, on battery and
  on external power (VIN, solar, USB-C PD) alike: this saves the battery and keeps cellular data
  to the sends. It stays awake and online only in bench mode or while a computer has its USB
  serial port open. To reach a sleeping board sooner than the next send, press RESET: it connects
  at startup (and stays awake if a serial monitor is open).
- A restart (RESET, firmware update, power loss) loses the 15-minute row being averaged at that
  moment; stored rows are kept.
- Sends over cellular only (`CELLULAR_ONLY` in `config.h`; Wi-Fi is kept off while connecting),
  except in bench mode.
- Each row also carries board temperature (Muon TMP112A, the stand-in for battery temperature),
  battery charge % (MAX17043, estimated from cell voltage) and charging state (bq24195), read directly
  over I2C (Device OS did not report them on this board). Event format v1 (`docs/ingest-api-spec.md`) sends
  consecutive 15 min averages without timestamps, so a 6 h batch (~880 bytes) is 1 data operation. Battery voltage, power source and
  battery temperature zone are still stored on the board but no longer sent.
- The first event of each send also reports cellular signal strength (RSRP), quality (RSRQ), network
  type and seconds to connect; the test database keeps them in `network_reports`.
- Clock: set by Device OS when the board connects, and re-synced by the firmware once a day
  (`TIME_SYNC_EVERY_S`), also while it stays connected on external power. Each sync logs its
  correction ("clock synced, corrected by +1 s"). A complete power loss loses the time until the
  board reaches the cloud again.
- `power` cloud variable / dashboard: `external` when the charger sees input power (checked
  after every wake).
- Charger (bq24195) settings, kept by the firmware: input limit 500 mA for the 5 V 500 mA solar
  panel (`CHARGER_INPUT_LIMIT_MA`; default 100 mA), and charge current 1536 mA, ~0.5C for the
  3100 mAh 18650 cell (`CHARGE_CURRENT_MA`; default 2048 mA). Below 10 °C board temperature
  (`COLD_CHARGE_BELOW_C`) it charges at 20 % (~0.1C); below ~0 °C the charger stops charging
  (battery NTC). The chip does the CC/CV profile itself: 4.208 V, 8 h safety timer.
- `ingest/`: Postgres 17 + FastAPI + Grafana in Docker (`docker compose up -d` in `ingest/`).
  Secrets are in `ingest/.env` (generated; not in git, not synced by Dropbox).
- Tunnel (testing): `ngrok http --url=https://<your-ngrok-domain> 8000`
- Webhook `muon-sensors-to-postgres` (event `sensors`, replies to
  `<device>/hook-response/sensors`), created by `ingest/make_webhook.sh <url>`.
- In Python: `from ingest.readings import load; df = load(hours=24)`
- Dashboard: Grafana at http://localhost:3000 (local only; viewing needs no login,
  editing: user `admin`, password `GRAFANA_ADMIN_PASSWORD` in `ingest/.env`).
  Status tiles (data age, latest readings, battery, charging state, board temperature, signal),
  sensor charts, battery charge colored by power (green external, amber on battery), board
  temperature with the cold-charging bands shaded, a charging-state timeline with labeled colors,
  and signal/connect-time charts with threshold lines.
  Panels are generated by `ingest/grafana/make_dashboard.py`: edit it, re-run it, then
  `docker compose restart grafana`. Grafana reads the database through the read-only role `grafana_ro`.

The API must be reachable (Docker + ngrok running) for rows to be confirmed; until then they wait on the board.

## Licenses

`firmware/src/MS5803.*` derive from GPL-3.0 code (OpenOBS-328, Luke Miller's MS5803 library);
`firmware/src/VCNL4010.*` derive from BSD-licensed Adafruit code. See
`docs/porting-from-openobs.md` §5.

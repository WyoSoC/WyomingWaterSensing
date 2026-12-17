# Plan: Muon sensor data → Postgres

Decisions (2026-12-16): database host not decided yet, so build locally first and keep it
portable; store 1 row per 10 s, sent once a minute; own FastAPI ingest service.

```
Muon ──publish "sensors" (batch, 1/min)──▶ Particle Cloud ──webhook POST──▶ FastAPI /ingest ──▶ Postgres
```

## 1. Firmware (firmware/src)
- Keep sampling at 1 Hz; average each 10 s window into one row:
  `ts` (Unix time from `Time.now()`), ambient, backscatter, pressure_pa, water_temp_c, n (samples used).
- Skip failed reads (65535, I2C errors) from the average; report n so gaps are visible.
- Every 60 s publish one event `sensors` with 6 rows, compact JSON:
  `{"v":1,"rows":[[ts,amb,bs,p,t,n], ...]}` (~250 bytes, well inside the event size limit).
- Offline buffering: queue events in flash with the PublishQueuePosixRK library so data
  survives lost connectivity and resets; it sends the backlog when the cloud returns.
- Don't publish until `Time.isValid()`, so no rows carry 1970 timestamps.

## 2. Database
- Postgres in Docker (`docker compose`), same setup later on a server or hosted Postgres.
- Table (idempotent: a re-sent batch inserts nothing new):
  ```sql
  CREATE TABLE readings (
    device_id    text        NOT NULL,
    ts           timestamptz NOT NULL,
    ambient      integer,
    backscatter  integer,
    pressure_pa  integer,
    water_temp_c real,
    n_samples    smallint,
    received_at  timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY (device_id, ts)
  );
  ```
  Inserts use `ON CONFLICT DO NOTHING`.

## 3. Ingest API (ingest/, Python, FastAPI + psycopg)
- `POST /ingest`: Particle webhook body `{event, data, coreid, published_at}`;
  parse `data`, validate with pydantic, insert rows in one transaction.
- Auth: shared secret in a header (`Authorization: Bearer <INGEST_TOKEN>`) set in the webhook;
  token and DB URL come from environment variables (`.env`, not committed or synced).
- `GET /health` for checks. Return 2xx only after the commit, so Particle retries real failures.
- Runs in the same docker compose as Postgres.

## 4. Getting events from Particle to a local API
- Particle's webhook needs a public HTTPS URL. While the API runs on this Mac,
  expose it with an ngrok tunnel (already installed). Later, point the webhook at the server URL.
- Create the webhook with the CLI from a JSON file (`ingest/webhook.json`), scoped to
  event `sensors` and device Ground_0, with the auth header.

## 5. Test in stages
1. API + DB: `curl` a sample batch → rows appear; re-send → no duplicates.
2. Webhook: `particle publish sensors '<sample>'` from the CLI → rows appear.
3. Board: flash new firmware → a batch every minute; unplug the antenna/Wi-Fi briefly → backlog arrives.
4. Read the data from a notebook (pandas `read_sql`).

## Open questions for later
- Final database host (hosted vs. own server) → only the webhook URL and DATABASE_URL change.
- Retention/rollups, and whether to also keep raw 1 Hz data on the board's flash.

## Status (2026-12-17)
Built and working end to end on this Mac (Docker + ngrok static domain + webhook
6b2389f68f5c7fb653ee690d). Outage test: API down 07:07:58–07:10:28 UTC → batches for 07:07
and 07:08 lost, 07:09 arrived by retry. Fix to choose: always-on host and/or device backfill.

## Update (2026-12-17, afternoon)
Changed to 5-min readings → 15-min rows → sends every 6 h, with rows kept in flash until the
database's receipt (webhook response) confirms them; sleep with radio off on battery.
Tested in TEST_MODE: receipts within ~1 s; API down → board kept rows and retried; board
reflashed while rows were waiting → all rows delivered 13 s after reboot. Webhook now
6b23e7f774f571daa7c791c1. Not yet tested on a real battery (sleep was forced in test mode).

## Update (2026-12-17, 15:15 UTC)
Cellular-only, power data and battery temperature zone added (event v2, API accepts v1/v2).
Device OS reported no battery/power data even with PMIC_DETECTION, so the firmware reads the
bq24195 and MAX17043 directly. Finding: the charger sees no input power while the board is on
this Mac's USB (REG08 = 0x00, not in HIZ) — the board runs on its battery (~3.53 V at 15:15).

## Update (2026-12-17, 16:20 UTC)
Charger input limit 500 mA for the solar panel (watchdog off). Signal report `sig` added to the
first event of each send, stored in `network_reports`; first report -80 dBm RSRP, -10 dB RSRQ,
LTE Cat-M1, 6 s to connect. Event limit raised to 1024 bytes and board temperature sent with
1 decimal, because daytime 24-row batches (~1,008 bytes) were splitting into two events.

## Update (2026-12-17, 16:30 UTC)
Single event format, renumbered v1: {"v":1,"t0","dt","sig","rows":[[ambient,backscatter,
pressure_pa,water_temp_c,board_temp_c,battery_pct,battery_state]]}. Rows carry no time (row i
at t0 + i*dt; a batch ends at a gap) and no reading count. 24 rows ~880 bytes. The API accepts
only this format; the test database dropped n_samples, battery_v, power_source and battery_temp.

## Update (2026-12-17, 18:30 UTC)
- USB-C power: the Muon needs USB-C PD at 9 V; a computer's USB port powers nothing. Board now on
  9 V at VIN (charging: 1.1 % -> 13.4 % in an hour).
- Fix: power source re-checked after every wake (a millis()-based cache outlived power changes in
  sleep, so external power was noticed only after ~20-30 min).
- Bench mode: cloud function "bench" -> Wi-Fi, awake, logs over UDP (tools/benchlog.py). OTA flashing.
- Daily clock sync with correction logging (first correction +1 s). A first version resynced
  continuously for ~8 min (timeSyncedLast() returns millis()); fixed.
- Restarts lose the 15-minute row being averaged (17:30, 18:00, 18:15 rows missing from flashes).

## Update (2026-12-17, 19:00 UTC)
- Charge current 1536 mA (~0.5C, 3100 mAh 18650), 20 % below 10 C board temperature. Verified
  REG02 = 0x40 at 25.9 C. Battery 27.8 % / 3.90 V at 18:45 on 9 V VIN.
- Dashboard: status tile row (battery, charging, board temp, RSRP, RSRQ), battery charge colored
  by power source, cold bands on board temperature, labeled charging-state colors, signal split
  into RSRP and RSRQ charts with threshold lines.

## Update (2026-12-17, 19:00 UTC)
Sleep on every power source (solar/VIN too); awake only in bench mode or with USB serial open.
Verified: after an OTA flash on 9 V VIN the board sent its backlog (signal -82 dBm / -11 dB, 5 s)
and stopped answering cloud requests (asleep).

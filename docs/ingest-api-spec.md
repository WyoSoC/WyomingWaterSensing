# Ingest API specification

**Audience:** the team building the permanent server and dashboard (WyGISC).
**Status:** the server in `ingest/` (FastAPI + Postgres + Grafana in Docker, reached through an
ngrok tunnel) is a **test implementation only**. This document is the contract a permanent server
must meet so the deployed boards keep working unchanged. Where it says MUST, the boards depend on
it; everything else is a recommendation.

## 1. How data flows

```
Muon board ──cellular──▶ Particle Device Cloud ──HTTPS POST (webhook)──▶ Ingest API ──▶ Database
     ▲                                                                        │
     └──────── receipt: {"ack": <newest ts stored>} (webhook response) ───────┘
```

1. Every 6 hours each board publishes one or more events named `sensors`, each holding up to
   ~1000 bytes of rows (see §4).
2. A Particle **webhook** forwards each event to the ingest API as an HTTPS POST.
3. The API stores the rows and answers with a small JSON receipt.
4. Particle forwards the receipt back to the board. **The board deletes nothing until it receives
   a receipt covering its rows.** No receipt (error, timeout, wrong format) = the board keeps the
   rows and sends them again 30 minutes later.

The server never talks to the boards directly and needs no Particle credentials.

## 2. Endpoint

```
POST https://<host>/ingest
Authorization: Bearer <INGEST_TOKEN>
Content-Type: application/json
```

| Requirement | Detail |
|---|---|
| Transport | HTTPS with a certificate from a public CA (the webhook verifies it: `rejectUnauthorized: true`). Must be reachable from the internet; do not rely on allow-listing Particle source IPs. |
| Authentication | MUST check a shared secret bearer token, compared in constant time. Reject with **401**. The token is stored in the Particle webhook, never on the boards. |
| Response time | MUST answer within **20 s** (Particle's webhook timeout). Typical batch: 24 rows. Aim for < 2 s. |
| Commit before answering | MUST commit rows to durable storage **before** returning the receipt. The receipt is the board's permission to forget them. |
| Idempotent | MUST accept the same rows more than once without duplicating them (the board resends after any lost receipt). Key: `(device_id, ts)`. |
| Order | Batches may arrive out of order and, after an outage, contain rows days or months old. |
| Rate | Low: ~4 requests per board per 6 h plus retries. 100 boards ≈ 70 requests/hour on average, bursts at 00/06/12/18 UTC (boards' clocks align sends). |
| Body size | ≤ ~1.2 KB per request today (event data ≤ 1024 bytes). Accept at least 16 KB to allow future formats. |

A health endpoint is recommended for monitoring: `GET /health` → `200 {"ok": true}` when the
database is reachable.

### 2.1 Request body

The webhook (see §6) wraps the event:

```json
{
  "event": "sensors",
  "data": {"v": 3, "t0": 1797500700, "rows": [[0, 1, 28092, 78203, 17.97, 3, 18.25, 1.6, 4]]},
  "coreid": "0123456789abcdef01234567",
  "published_at": "2026-12-17T15:41:24.512Z"
}
```

| Field | Type | Meaning |
|---|---|---|
| `event` | string | Always `sensors`. |
| `data` | object (or a string holding JSON) | The batch, see §3. Accept both forms: if the webhook body template is changed to quote the value, it arrives as a string. |
| `coreid` | string, 24 hex chars | Particle device ID, the board's permanent identity. |
| `published_at` | ISO 8601 string | When Particle received the event. Not the measurement time. Useful for latency monitoring only. |

### 2.2 Responses

| Status | When | Body | Board's behaviour |
|---|---|---|---|
| **200** | Rows stored (including "all were already stored") | `{"ack": <int>, "received": <int>, "inserted": <int>}` | Marks every row with `ts ≤ ack` delivered. |
| 401 | Bad or missing token | any | Keeps rows, retries in 30 min. |
| 422 | Malformed JSON, unknown version, wrong row length | `{"detail": "..."}` | Keeps rows, retries in 30 min. Fix the server: the board will never change a stored row. |
| 5xx | Database down, overload | any | Keeps rows, retries in 30 min. |

**Receipt rules (MUST):**

- `ack` is the **largest row timestamp in this request**, as Unix seconds (UTC), after decoding
  (see §3.2). It is a bare integer, not a string.
- Return `ack` only if **every** row in the request is stored (newly inserted or already there).
  Do not acknowledge a partial insert.
- Keep the response under 512 bytes (one webhook response chunk = one data operation charged to
  the project). The board finds the receipt by searching for `"ack":` followed by digits, so
  field order and extra fields do not matter, but keep `ack` in the first 512 bytes.
- `received` and `inserted` are informational (the board logs them; the test server reports how
  many rows were new).

Note on Particle's error handling: if a server returns more 4xx/5xx than 2xx responses, Particle
throttles the webhook for that host and skips events, retrying skipped events after 30 s and
1 min before dropping them. The board's own retry covers this, but a server that errors
persistently will delay every board's data.

## 3. Batch format

Three versions exist. **v3 is what current firmware sends.** v1 and v2 batches may still arrive
from boards running older firmware, or from rows stored on a board before it was updated; a
permanent server should accept all three.

`null` in any measurement field means the sensor had no good reading in that 15-minute window;
store it as SQL NULL. Never treat a missing value as 0.

### 3.1 v3 (current)

```json
{"v": 3, "t0": 1797500700, "rows": [[0, 1, 28092, 78203, 17.97, 3, 18.25, 1.6, 4],
                                    [15, null, null, 78200, 17.90, 3, null, null, 0]]}
```

`t0` (integer, Unix seconds UTC) = timestamp of the batch's first row.

The **first event of each send** also carries a network report, measured right after the board
connects:

```json
{"v": 3, "t0": 1797500700, "sig": [-80, -10, 8, 6], "rows": [...]}
```

| # | `sig` element | Meaning |
|---|---|---|
| 0 | `rsrp_dbm` | Signal strength, LTE RSRP in dBm. Above −90 good, below −110 weak. |
| 1 | `rsrq_db` | Signal quality, LTE RSRQ in dB. Above −10 good, below −15 poor. |
| 2 | `access_tech` | Device OS network type code: 6 LTE, 8 LTE Cat-M1, 9 LTE Cat-NB1 (2 GSM, 3 EDGE, 4 UTRAN, 1 Wi-Fi) |
| 3 | `connect_s` | Seconds from starting the connection to being connected to the Particle cloud (0 = already connected) |

`sig` is optional (absent in later events of the same send, and when the board is not on
cellular). A malformed `sig` MUST NOT cause the batch to be rejected: ignore it and store the
rows, otherwise the board resends the batch forever. Time the report with the webhook's
`published_at`.

Each row has 9 elements:

| # | Field | Type | Unit / meaning |
|---|---|---|---|
| 0 | `minutes` | int ≥ 0 | Minutes after `t0`. Row time `ts = t0 + minutes × 60`. |
| 1 | `ambient` | int or null | VCNL4010 ambient light, raw counts (0–65535) |
| 2 | `backscatter` | int or null | VCNL4010 IR backscatter (proximity), raw counts (0–65535). The turbidity proxy. |
| 3 | `pressure_pa` | int or null | MS5803-05BA absolute pressure, Pa (= 0.01 mbar). Includes atmospheric pressure. |
| 4 | `water_temp_c` | number or null | MS5803 temperature, °C, 2 decimals |
| 5 | `n` | int 0–3 | Number of 5-minute readings averaged into the row. 0 = all failed. |
| 6 | `board_temp_c` | number or null | Muon board temperature (TMP112A), °C, 1 decimal (2 in firmware before 2026-12-17 16:20 UTC). Stand-in for battery/enclosure temperature. |
| 7 | `battery_pct` | number or null | Battery state of charge, %, 1 decimal (MAX17043, estimated from cell voltage) |
| 8 | `battery_state` | int | Charging state code, see §3.4 |

### 3.2 Row time

- `ts` is the **start** of the 15-minute window, aligned to :00, :15, :30, :45 UTC.
- Values are the mean of the readings taken at `ts`, `ts+5 min` and `ts+10 min`.
- Rows from one board are unique per `ts`.

### 3.3 v2 and v1 (older firmware)

```
v2: {"v": 2, "rows": [[ts, ambient, backscatter, pressure_pa, water_temp_c, n,
                        board_temp_c, battery_pct, battery_v, battery_state, power_source
                        (, battery_temp_zone)], ...]}        11 or 12 elements
v1: {"v": 1, "rows": [[ts, ambient, backscatter, pressure_pa, water_temp_c, n], ...]}   6 elements
```

In v1 and v2, `ts` is the full Unix timestamp (no `t0`). `battery_v` is the cell voltage in V
(3 decimals). `power_source` and `battery_temp_zone` are codes (§3.4). v1 rows from the first
tests are 10-second or 1-minute windows; all later rows are 15-minute windows.

### 3.4 Codes

| Code | `battery_state` | `power_source` (v2) | `battery_temp_zone` (v2) |
|---|---|---|---|
| 0 | unknown | unknown | unknown (no external power) |
| 1 | not_charging (external power, not charging) | vin | normal |
| 2 | charging | usb_host | cold |
| 3 | charged | usb_adapter | hot |
| 4 | discharging (running on battery) | usb_otg | |
| 5 | fault | battery | |
| 6 | disconnected (no battery) | | |

The test server stores the names (text). Store an unknown code as `code_<n>` rather than
rejecting the batch.

### 3.5 Validation

Reject with 422 (whole request) when: `data` is not valid JSON; `v` is not 1, 2 or 3; a row has
the wrong number of elements for its version; v3 has no `t0`; a timestamp or `minutes` is not an
integer. Do **not** reject for out-of-range sensor values: store them, flag them later. A rejected
batch is retried forever, so a too-strict validator stops that board's data until the server is
fixed. Limit `rows` to a sane maximum (the test server allows 500).

## 4. Database

The test schema (`ingest/initdb/*.sql`, Postgres 17):

```sql
CREATE TABLE readings (
  device_id     text        NOT NULL,        -- Particle device ID (coreid)
  ts            timestamptz NOT NULL,        -- start of the 15-min window, UTC
  ambient       integer,                     -- raw counts
  backscatter   integer,                     -- raw counts
  pressure_pa   integer,                     -- Pa (absolute)
  water_temp_c  real,                        -- °C
  n_samples     smallint,                    -- readings averaged (0-3)
  board_temp_c  real,                        -- °C
  battery_pct   real,                        -- %
  battery_v     real,                        -- V (v2 only)
  battery_state text,                        -- charging, discharging, ...
  power_source  text,                        -- v2 only
  battery_temp  text,                        -- v2 only: normal / cold / hot / unknown
  received_at   timestamptz NOT NULL DEFAULT now(),
  PRIMARY KEY (device_id, ts)
);
-- insert: ... ON CONFLICT (device_id, ts) DO NOTHING

CREATE TABLE network_reports (             -- one row per send, from "sig"
  device_id    text        NOT NULL,
  reported_at  timestamptz NOT NULL,       -- webhook published_at
  rsrp_dbm     smallint,
  rsrq_db      smallint,
  access_tech  text,                       -- LTE Cat-M1, ...
  connect_s    smallint,
  received_at  timestamptz NOT NULL DEFAULT now(),
  PRIMARY KEY (device_id, reported_at)
);
```

Recommendations for the permanent database:

- **Keep `(device_id, ts)` unique** — that is what makes resends harmless.
- **Store raw values as received.** Calibration (backscatter → NTU, pressure → water depth)
  belongs in views or the dashboard, so it can be redone. Water depth needs atmospheric pressure
  subtracted (a nearby barometer or weather station), then ÷ (ρ·g) ≈ 9,800 Pa per metre of fresh
  water.
- **Add a `devices` table** for metadata that boards do not send: name, site, latitude/longitude,
  install date, sensor serial numbers, calibration coefficients, notes. Join on `device_id`.
  Board IDs are listed in the Particle console under the product.
- **Size:** 100 boards × 96 rows/day × ~120 bytes ≈ 1.2 MB/day, ~420 MB/year with indexes. A
  plain Postgres table is enough; TimescaleDB or monthly partitions are optional.
- Keep `received_at` to measure delivery delay and spot boards that stopped sending.

## 5. Dashboard and monitoring guidance

What the test dashboard (`ingest/grafana/`) shows, as a starting point:

- Latest value and time series per board: pressure, water temperature, backscatter, ambient
  light, battery %, board temperature, charging state.
- `n_samples` < 3 highlights sensor read failures.
- "Last data received" per board: data arrives in 6-hour batches, so a board is **late** after
  ~6.5 h without new rows and **missing** after ~12.5 h (two missed sends). Do not alert on
  15-minute gaps in real time: rows arrive up to 6 h after they were measured.
- Draw lines with gaps for missing rows (break lines when two rows are > 20 min apart) rather than
  interpolating across outages.
- Cellular health per board from `network_reports`: signal strength and quality per send, and time
  to connect. Falling RSRP/RSRQ or rising connect times warn of a site problem before sends fail.
- Battery: `battery_state = discharging` during daylight hours on a solar board means the panel is
  not charging (dirty, shaded or disconnected).

## 6. Particle webhook configuration

The webhook lives in the Particle **product** (project) that holds the boards, so one webhook
serves every board. Template (`ingest/webhook.template.json`):

```json
{
  "name": "muon-sensors-to-postgres",
  "event": "sensors",
  "url": "https://<host>/ingest",
  "requestType": "POST",
  "headers": {"Authorization": "Bearer <INGEST_TOKEN>", "Content-Type": "application/json"},
  "body": "{\"event\":\"{{{PARTICLE_EVENT_NAME}}}\",\"data\":{{{PARTICLE_EVENT_VALUE}}},\"coreid\":\"{{{PARTICLE_DEVICE_ID}}}\",\"published_at\":\"{{{PARTICLE_PUBLISHED_AT}}}\"}",
  "responseTopic": "{{PARTICLE_DEVICE_ID}}/hook-response/{{PARTICLE_EVENT_NAME}}",
  "errorResponseTopic": "{{PARTICLE_DEVICE_ID}}/hook-error/{{PARTICLE_EVENT_NAME}}",
  "noDefaults": true,
  "rejectUnauthorized": true
}
```

These settings are part of the contract:

- `data` is inserted **unquoted** (triple braces, no quotes), so the API receives a JSON object.
- `responseTopic` and `errorResponseTopic` MUST start with `{{PARTICLE_DEVICE_ID}}/hook-`: each
  board subscribes to `<its device ID>/hook-` and only hears its own receipts. Without this the
  receipt never reaches the board and it resends forever.
- Moving to the permanent server = edit the webhook URL and token in the Particle console (or
  `ingest/make_webhook.sh <url>`). No firmware change, and rows stored on the boards during the
  switch are delivered to the new server on the next send.

## 7. Acceptance tests for a new server

Run these before pointing the webhook at it (curl examples, token in `$TOKEN`):

1. A v3 batch of 2 rows → 200, `ack` = `t0 + 15×60` when the second row has `minutes` = 15.
2. The same batch again → 200, same `ack`, `inserted` = 0, no duplicate rows.
3. v2 (12 elements) and v1 (6 elements) batches → 200, stored.
4. Wrong token → 401. v3 without `t0` → 422. Row of 8 elements in v3 → 422.
5. `data` sent as a JSON string instead of an object → 200.
6. Database stopped → 5xx, not 200.
7. In the Particle console, use the webhook's **Test** button, then watch a real board: its log
   shows `database confirmed rows up to HH:MM` and `0 rows waiting`.

```sh
curl -s -X POST https://<host>/ingest -H "Authorization: Bearer $TOKEN" \
  -H 'Content-Type: application/json' \
  -d '{"event":"sensors","coreid":"test00000000000000000000",
       "data":{"v":3,"t0":1797500700,"rows":[[0,1,28092,78203,17.97,3,18.25,1.6,4],
                                             [15,null,null,78200,17.9,3,null,null,0]]}}'
# → {"ack":1797501600,"received":2,"inserted":2}
```

The reference implementation is `ingest/app.py` (~120 lines).

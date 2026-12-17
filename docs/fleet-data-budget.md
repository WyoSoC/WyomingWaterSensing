# Sampling rate and data rate: staying on the Particle free plan with 100 boards

This note explains how the sampling interval, row interval and send interval were chosen, so that a
fleet of up to 100 Muon boards stays inside Particle's **free plan**. The settings live in
`firmware/src/config.h`.

## 1. The limits

Particle free plan (docs.particle.io, "Cellular data" billing page, checked 2026-12-17):

| Limit | Free plan |
|---|---|
| Devices | up to 100, cellular and Wi-Fi mixed |
| Data operations | **100,000 per month, pooled across all devices** |
| Cellular data | **100 MB per month, pooled across all devices** (and 500 MB per SIM) |
| When exceeded | warnings at 70 %, 90 % and 100 %; after 100 % there are 3 days to upgrade, otherwise device communication is **paused until the next billing month** |

What counts as a data operation:

- Each event a device publishes: **1 data operation per 1024 bytes** of event data.
- Each event a device receives: webhook responses (our database receipts) count, 1 per 512-byte
  chunk delivered.
- Each cloud variable read or function call: 1.
- Not counted: the webhook call to the server itself, Particle API calls, OTA updates, Particle's
  own system events.

The real constraint is **data operations**. A board that publishes often, even tiny events, uses
up the pool quickly. So the design is: **measure often, store on the board, send rarely in full
events.**

## 2. The three intervals

| Interval | Value | What it affects |
|---|---|---|
| Reading | every **5 min** (at :00, :05, …) | Battery only. Readings never leave the board on their own. |
| Row | every **15 min**, the average of 3 readings | Number of rows to send. This is what the database receives. |
| Send | every **6 h** (00, 06, 12, 18 UTC) | Number of cellular connections and events. |

Readings are averaged on the board because single optical backscatter readings are noisy; the
average of 3 smooths that out at no data cost. Only the 15-minute averages are sent.

## 3. Cost of one send

Each row is a JSON array of about 35 bytes with no timestamp: the event gives the first row's
time (`t0`) and the row interval (`dt`), and rows are consecutive.

```json
{"v":1,"t0":1797500700,"dt":900,"sig":[-80,-10,8,6],"rows":[[453,9574,78020,15.44,19.3,1.6,2],...]}
```

`sig` (signal strength, quality, network type, seconds to connect) is added once per send, in
the first event: ~22 bytes. Board temperature is sent with 1 decimal (the sensor's real
resolution).

| Rows in one send | Event bytes (typical) | Events | Receipts | Data operations |
|---|---|---|---|---|
| 12 (3 h of rows) | ~460 | 1 | 1 | 2 |
| **24 (6 h)** | **~880** | **1** | **1** | **2** |
| 48 (12 h) | ~1,730 | 2 | 2 | 4 |
| 96 (24 h) | ~3,420 | 4 | 4 | 8 |

Each event waits for its own database receipt before the next is sent, so data operations per
send = 2 × events. **6 hours of 15-minute rows is the largest batch that fits in one event**,
which makes it the sweet spot: sending less often does not save data operations, it only adds
latency.

Sizes for 24 rows, signal report included: ~880 bytes with daytime values, ~810 at night. The
limit is 1,024 bytes (`Particle.maxEventDataSize()` on the M-SoM, and 1 data operation), so
**up to 28 rows fit in one event**: the 6-hour batch has ~140 bytes of headroom. Only with
worst-case values (saturated light readings, negative temperatures, 100 % charge: ~1,070 bytes)
does a send split into two events, costing 4 data operations instead of 2. The firmware never
builds an event over the limit.

## 4. Fleet budget

Data operations per month = boards × sends per month × 2 × events per send.

| Row interval | Send interval | Ops / board / month | 100 boards | % of free pool |
|---|---|---|---|---|
| 5 min | 1 h | 1,440 | 144,000 | **144 % (over)** |
| 15 min | 1 h | 1,440 | 144,000 | **144 % (over)** |
| 15 min | 3 h | 480 | 48,000 | 48 % |
| **15 min** | **6 h** | **240** | **24,000** | **24 %** |
| 15 min | 12 h | 240 | 24,000 | 24 % (latency doubles, no saving) |
| 10 min | 6 h | 480 | 48,000 | 48 % |
| 5 min | 6 h | 720 | 72,000 | 72 % (no room for retries) |

(30-day month, 120 sends per board at 6 h.)

The chosen setting uses about **a quarter of the pool**, leaving room for:

- **Retries.** A failed send is retried after 30 minutes. A board with poor coverage may need
  several tries; each attempt that publishes costs data operations even if the receipt is lost.
- **Catch-up after outages.** Rows kept on the board are sent in extra events after a server or
  coverage outage (each extra 24 rows = 2 data operations).
- **Remote checks.** Reading a cloud variable (`status`, `power`, `pending`, …) or calling the
  `bench` function from the console or CLI costs 1 data operation each. These only answer while a
  board is online: a few seconds every 6 hours, after a RESET, or in bench mode.
  The daily clock sync is a Particle system message; we believe it is not counted, but have not
  verified it in the usage figures.
- **Firmware updates** (OTA, ~40 KB) are free of data operations, but use cellular data unless
  the board is in bench mode on Wi-Fi.

## 5. Cellular data

Each 6-hourly send is a short cellular session: register on the network, resume the Particle
cloud session (encrypted), publish ~1 KB, receive ~60 bytes of receipt, disconnect. The total
per session, including protocol overhead, is estimated at **2–6 KB**; it has not been measured
yet for these boards (Particle's per-SIM usage reports lag by a day, and today's tests mixed many
connections).

| | Per board / month | 100 boards |
|---|---|---|
| 120 sessions × 2–6 KB | 0.25–0.75 MB | 25–75 MB of the 100 MB pool |

This fits, but with less headroom than data operations. **Check it after the first week** of
field deployment with the Particle API (`GET /v1/products/<product>/sims/<iccid>/data_usage`) or
the console's SIM view, and scale to the fleet size. If cellular data turns out tight, sending
every 12 h halves the number of sessions (the data operations stay the same).

Boards sleep between sends on every power source, solar included: a board that stayed connected
would add keep-alive traffic (~every 20-25 min) and reconnections, estimated ~1 MB per board per
month, which for 100 boards could exceed the pool by itself. Bench mode uses Wi-Fi and no
cellular data. Firmware updates over cellular are ~40 KB per board (~4 MB per fleet-wide update).

## 6. The board's own limits

- **Storage.** Rows wait in flash until the database confirms them. The store holds 43,690 rows
  of 24 bytes (1 MB), about **15 months** of 15-minute rows, so a board can ride out a long
  server outage or a winter of no coverage. When full, the oldest confirmed rows are dropped first.
- **Battery.** On battery the board sleeps between readings, wakes for about 1 s every 5 minutes,
  and keeps the radio off except during sends. The 5-minute reading interval is the main battery
  cost. Readings do not affect the data budget, so their interval can be changed freely (with
  rows kept at 15 minutes, a 7.5-minute reading interval would average 2 readings per row instead
  of 3). Measure current draw before changing it.

## 7. If the requirements change

- **More frequent rows** (e.g. 5 min) cost more data operations at any send interval (table
  above). With 100 boards this leaves no room for retries; budget the Particle Basic plan
  (720,000 data operations per block) instead.
- **Larger events.** Device OS 6.3+ supports events up to 16 KB through the newer CloudEvent API.
  Data operations are still counted per 1024 bytes, but one receipt would cover a whole day's
  rows, saving up to half the data operations for longer send intervals. The current firmware
  does not use it.
- **Binary encoding.** Packing rows as binary (e.g. base64 of the 24-byte records) would roughly
  halve the event size and allow 12-hour batches in one event. Not done, to keep the events
  readable and easy to implement on the server.
- **Fewer boards on Wi-Fi.** Boards in Wi-Fi range use no cellular data, but data operations are
  the same.

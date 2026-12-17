"""Ingest API: receives Particle webhook posts and stores sensor rows in Postgres.

Webhook body (set in webhook.json):
    {"event": "sensors", "data": <event data, as a JSON object or a string>,
     "coreid": "<device id>", "published_at": "<ISO time>"}
Event data, as published by the firmware:
    v1: {"v": 1, "rows": [[ts, ambient, backscatter, pressure_pa, water_temp_c, n], ...]}
    v2: {"v": 2, "rows": [[ts, ambient, backscatter, pressure_pa, water_temp_c, n,
                           board_temp_c, battery_pct, battery_v, battery_state, power_source,
                           battery_temp_zone], ...]}   (the zone was added later: optional)
        battery_state / power_source / battery_temp_zone are codes, stored as text.
    v3: {"v": 3, "t0": <ts of first row>, "rows": [[minutes_after_t0, ambient, backscatter,
         pressure_pa, water_temp_c, n, board_temp_c, battery_pct, battery_state], ...]}
        (smaller: battery_v, power_source and battery_temp are no longer sent)
        The first event of each send also carries "sig": [rsrp_dbm, rsrq_db, access_tech,
        connect_s], stored in network_reports.
ts is Unix seconds (UTC). A null value means the sensor had no good reading in that window.

Reply (sent back to the device by Particle as its receipt, only after the commit):
    {"ack": <newest ts in the batch>, "received": n, "inserted": m}
The device keeps rows in flash until it gets an ack covering them.
"""
import hmac
import json
import os
from datetime import datetime, timezone

import psycopg
from fastapi import FastAPI, Header, HTTPException
from pydantic import BaseModel, Field

DATABASE_URL = os.environ["DATABASE_URL"]
INGEST_TOKEN = os.environ["INGEST_TOKEN"]

app = FastAPI(title="Muon sensor ingest")


class WebhookBody(BaseModel):
    event: str
    data: str | dict
    coreid: str = Field(min_length=24, max_length=24)
    published_at: str | None = None


RowV1 = tuple[int, int | None, int | None, int | None, float | None, int]
RowV2 = tuple[int, int | None, int | None, int | None, float | None, int,
              float | None, float | None, float | None, int, int]
RowV3 = tuple[int, int | None, int | None, int | None, float | None, int,
              float | None, float | None, int]
RowV2Zone = tuple[int, int | None, int | None, int | None, float | None, int,
                  float | None, float | None, float | None, int, int, int]


class Batch(BaseModel):
    v: int
    t0: int | None = None   # v3: rows carry minutes after t0
    sig: list | None = None   # first event of a send; ignored if malformed (never blocks rows)
    rows: list[RowV2Zone | RowV2 | RowV3 | RowV1] = Field(max_length=500)


# Device OS System.batteryState() and System.powerSource() codes.
BATTERY_STATES = ["unknown", "not_charging", "charging", "charged", "discharging",
                  "fault", "disconnected"]
POWER_SOURCES = ["unknown", "vin", "usb_host", "usb_adapter", "usb_otg", "battery"]
BATTERY_TEMP_ZONES = ["unknown", "normal", "cold", "hot"]
# Device OS NET_ACCESS_TECHNOLOGY_* codes (CellularSignal::getAccessTechnology()).
ACCESS_TECH = ["unknown", "Wi-Fi", "GSM", "EDGE", "UTRAN", "CDMA", "LTE", "802.15.4",
               "LTE Cat-M1", "LTE Cat-NB1"]


def code_name(names: list[str], code: int) -> str:
    return names[code] if 0 <= code < len(names) else f"code_{code}"


INSERT = """
INSERT INTO readings (device_id, ts, ambient, backscatter, pressure_pa, water_temp_c, n_samples,
                      board_temp_c, battery_pct, battery_v, battery_state, power_source, battery_temp)
VALUES (%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)
ON CONFLICT (device_id, ts) DO NOTHING
"""


INSERT_SIGNAL = """
INSERT INTO network_reports (device_id, reported_at, rsrp_dbm, rsrq_db, access_tech, connect_s)
VALUES (%s, %s, %s, %s, %s, %s)
ON CONFLICT (device_id, reported_at) DO NOTHING
"""


@app.get("/health")
def health():
    with psycopg.connect(DATABASE_URL) as conn:
        conn.execute("SELECT 1")
    return {"ok": True}


@app.post("/ingest")
def ingest(body: WebhookBody, authorization: str = Header(default="")):
    if not hmac.compare_digest(authorization, f"Bearer {INGEST_TOKEN}"):
        raise HTTPException(status_code=401, detail="bad token")
    try:
        raw = json.loads(body.data) if isinstance(body.data, str) else body.data
        batch = Batch.model_validate(raw)
    except (ValueError, TypeError) as e:
        # 4xx: a malformed batch will never succeed, so Particle should not retry it.
        raise HTTPException(status_code=422, detail=f"bad event data: {e}")
    lengths = {1: (6,), 2: (11, 12), 3: (9,)}.get(batch.v)
    if not lengths or any(len(r) not in lengths for r in batch.rows) or (batch.v == 3 and batch.t0 is None):
        raise HTTPException(status_code=422, detail=f"rows do not match version {batch.v}")

    params = []
    acked = []
    for r in batch.rows:
        ts, amb, bs, p, t, n = r[:6]
        if batch.v == 3:
            ts = batch.t0 + ts * 60
            board_t, pct, state = r[6:9]
            extra = (board_t, pct, None, code_name(BATTERY_STATES, state), None, None)
        elif batch.v == 2:
            board_t, pct, volts, state, source = r[6:11]
            zone = code_name(BATTERY_TEMP_ZONES, r[11]) if len(r) > 11 else None
            extra = (board_t, pct, volts, code_name(BATTERY_STATES, state),
                     code_name(POWER_SOURCES, source), zone)
        else:
            extra = (None,) * 6
        acked.append(ts)
        params.append((body.coreid, datetime.fromtimestamp(ts, tz=timezone.utc), amb, bs, p, t, n, *extra))
    # Commit before answering: a 5xx (e.g. database down) makes Particle retry later,
    # and the primary key makes the retry harmless.
    with psycopg.connect(DATABASE_URL) as conn, conn.cursor() as cur:
        cur.executemany(INSERT, params)
        inserted = cur.rowcount
        if (batch.sig and len(batch.sig) == 4
                and all(isinstance(x, int) or x is None for x in batch.sig)):
            rsrp, rsrq, tech, connect_s = batch.sig
            try:
                reported = datetime.fromisoformat(body.published_at.replace("Z", "+00:00"))
            except (AttributeError, ValueError):
                reported = datetime.now(timezone.utc)
            cur.execute(INSERT_SIGNAL, (body.coreid, reported, rsrp, rsrq,
                                        code_name(ACCESS_TECH, tech or 0), connect_s))
    ack = max(acked, default=0)
    return {"ack": ack, "received": len(params), "inserted": inserted}

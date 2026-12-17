"""Ingest API: receives Particle webhook posts and stores sensor rows in Postgres.

Specification: docs/ingest-api-spec.md. Webhook body (set in webhook.template.json):
    {"event": "sensors", "data": <event data, as a JSON object or a string>,
     "coreid": "<device id>", "published_at": "<ISO time>"}
Event data (format v1):
    {"v": 1, "t0": <Unix s of first row>, "dt": <row interval s>,
     "sig": [rsrp_dbm, rsrq_db, access_tech, connect_s],        (first event of a send only)
     "rows": [[ambient, backscatter, pressure_pa, water_temp_c,
               board_temp_c, battery_pct, battery_state], ...]}
Row i covers [t0 + i*dt, t0 + (i+1)*dt) and is stored at ts = t0 + i*dt.
A null value means no good reading in that window.

Reply (sent back to the device by Particle as its receipt, only after the commit):
    {"ack": <ts of the last row>, "received": n, "inserted": m}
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


Row = tuple[int | None, int | None, int | None, float | None, float | None, float | None, int]


class Batch(BaseModel):
    v: int
    t0: int
    dt: int = Field(gt=0)
    sig: list | None = None   # ignored if malformed: must never block the rows
    rows: list[Row] = Field(min_length=1, max_length=500)


# Device OS System.batteryState() codes.
BATTERY_STATES = ["unknown", "not_charging", "charging", "charged", "discharging",
                  "fault", "disconnected"]
# Device OS NET_ACCESS_TECHNOLOGY_* codes (CellularSignal::getAccessTechnology()).
ACCESS_TECH = ["unknown", "Wi-Fi", "GSM", "EDGE", "UTRAN", "CDMA", "LTE", "802.15.4",
               "LTE Cat-M1", "LTE Cat-NB1"]


def code_name(names: list[str], code: int) -> str:
    return names[code] if 0 <= code < len(names) else f"code_{code}"


INSERT = """
INSERT INTO readings (device_id, ts, ambient, backscatter, pressure_pa, water_temp_c,
                      board_temp_c, battery_pct, battery_state)
VALUES (%s, %s, %s, %s, %s, %s, %s, %s, %s)
ON CONFLICT (device_id, ts) DO NOTHING
"""
INSERT_SIGNAL = """
INSERT INTO network_reports (device_id, reported_at, rsrp_dbm, rsrq_db, access_tech, connect_s)
VALUES (%s, %s, %s, %s, %s, %s)
ON CONFLICT (device_id, reported_at) DO NOTHING
"""


def utc(ts: int) -> datetime:
    return datetime.fromtimestamp(ts, tz=timezone.utc)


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
    if batch.v != 1:
        raise HTTPException(status_code=422, detail=f"unsupported format version {batch.v}")

    params = []
    for i, (amb, bs, p, t, board_t, pct, state) in enumerate(batch.rows):
        params.append((body.coreid, utc(batch.t0 + i * batch.dt), amb, bs, p, t,
                       board_t, pct, code_name(BATTERY_STATES, state)))
    # Commit before answering: a 5xx (e.g. database down) makes Particle retry later,
    # and the primary key makes the retry harmless.
    with psycopg.connect(DATABASE_URL) as conn, conn.cursor() as cur:
        cur.executemany(INSERT, params)
        inserted = cur.rowcount
        sig = batch.sig
        if sig and len(sig) == 4 and all(isinstance(x, int) or x is None for x in sig):
            try:
                reported = datetime.fromisoformat(body.published_at.replace("Z", "+00:00"))
            except (AttributeError, ValueError):
                reported = datetime.now(timezone.utc)
            cur.execute(INSERT_SIGNAL, (body.coreid, reported, sig[0], sig[1],
                                        code_name(ACCESS_TECH, sig[2] or 0), sig[3]))
    ack = batch.t0 + (len(batch.rows) - 1) * batch.dt
    return {"ack": ack, "received": len(params), "inserted": inserted}

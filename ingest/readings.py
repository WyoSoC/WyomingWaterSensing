"""Load Muon sensor readings from the local Postgres into pandas.

    from ingest.readings import load
    df = load(hours=24)                  # all devices, last 24 h
    df = load(device="<particle device id>", hours=1)
"""
from pathlib import Path

import pandas as pd
from sqlalchemy import create_engine, text


def _url() -> str:
    env = dict(line.split("=", 1) for line in
               (Path(__file__).parent / ".env").read_text().split() if "=" in line)
    return f"postgresql+psycopg://sensors:{env['POSTGRES_PASSWORD']}@127.0.0.1:5432/sensors"


def load(hours: float = 24, device: str | None = None) -> pd.DataFrame:
    q = """SELECT * FROM readings
           WHERE ts > now() - make_interval(secs => :secs)
             AND (CAST(:device AS text) IS NULL OR device_id = :device)
           ORDER BY ts"""
    with create_engine(_url()).connect() as conn:
        return pd.read_sql(text(q), conn, params={"secs": hours * 3600, "device": device},
                           index_col="ts")

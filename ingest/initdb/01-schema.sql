-- Muon sensor readings: one row per device per 15-minute window (average of 3 readings).
CREATE TABLE IF NOT EXISTS readings (
  device_id     text        NOT NULL,   -- Particle device ID
  ts            timestamptz NOT NULL,   -- start of the window, UTC
  ambient       integer,                -- VCNL4010 ambient light, raw counts
  backscatter   integer,                -- VCNL4010 IR backscatter, raw counts
  pressure_pa   integer,                -- MS5803 absolute pressure, Pa
  water_temp_c  real,                   -- MS5803 temperature, degC
  board_temp_c  real,                   -- Muon TMP112A, degC
  battery_pct   real,                   -- MAX17043 state of charge, %
  battery_state text,                   -- charging, discharging, charged, ...
  received_at   timestamptz NOT NULL DEFAULT now(),
  PRIMARY KEY (device_id, ts)
);

-- Cellular signal reported by each board once per send (first event of the send).
CREATE TABLE IF NOT EXISTS network_reports (
  device_id    text        NOT NULL,
  reported_at  timestamptz NOT NULL,   -- Particle's published_at of the event (time of the send)
  rsrp_dbm     smallint,               -- signal strength (LTE RSRP), dBm
  rsrq_db      smallint,               -- signal quality (LTE RSRQ), dB
  access_tech  text,                   -- LTE Cat-M1, LTE Cat-NB1, ...
  connect_s    smallint,               -- seconds from starting the connection to cloud connected
  received_at  timestamptz NOT NULL DEFAULT now(),
  PRIMARY KEY (device_id, reported_at)
);

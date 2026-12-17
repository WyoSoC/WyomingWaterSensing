-- Muon sensor readings: one row per device per 15-minute window (early tests: 10 s and 1 min).
CREATE TABLE IF NOT EXISTS readings (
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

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
GRANT SELECT ON network_reports TO grafana_ro;

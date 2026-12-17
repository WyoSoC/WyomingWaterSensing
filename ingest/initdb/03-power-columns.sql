-- Board temperature and battery status, one value per row (taken when the 15 min row closes).
ALTER TABLE readings
  ADD COLUMN IF NOT EXISTS board_temp_c  real,      -- Muon TMP112A, degC
  ADD COLUMN IF NOT EXISTS battery_pct   real,      -- fuel gauge state of charge, %
  ADD COLUMN IF NOT EXISTS battery_v     real,      -- battery voltage, V
  ADD COLUMN IF NOT EXISTS battery_state text,      -- charging, discharging, charged, ...
  ADD COLUMN IF NOT EXISTS power_source  text;      -- battery, usb_host, vin, ...
-- Battery temperature zone from the charger's thermistor input: normal, cold, hot, unknown.
-- (The Muon cannot measure battery temperature as a value.)
ALTER TABLE readings ADD COLUMN IF NOT EXISTS battery_temp text;

"""Generates grafana/dashboards/muon.json. Edit here and re-run, rather than editing the JSON."""
import json
from pathlib import Path

DS = {"type": "grafana-postgresql-datasource", "uid": "sensors-pg"}
WHERE = "$__timeFilter(ts) AND device_id IN ($device)"
GAP_MS = 20 * 60_000   # rows every 15 min: break the line after a 20 min gap (missing data)

panels, pid = [], 0


def panel(kind, title, sql, x, y, w, h, unit=None, fmt="time_series", decimals=None,
          desc=None, thresholds=None, options=None, custom=None):
    global pid
    pid += 1
    defaults = {"unit": unit} if unit else {}
    if decimals is not None:
        defaults["decimals"] = decimals
    if thresholds:
        defaults["thresholds"] = {"mode": "absolute", "steps": thresholds}
        defaults["color"] = {"mode": "thresholds"}
    if custom:
        defaults["custom"] = custom
    p = {
        "id": pid, "type": kind, "title": title, "datasource": DS,
        "gridPos": {"x": x, "y": y, "w": w, "h": h},
        "targets": [{"refId": "A", "datasource": DS, "editorMode": "code",
                     "format": fmt, "rawQuery": True, "rawSql": sql}],
        "fieldConfig": {"defaults": defaults, "overrides": []},
        "options": options or {},
    }
    if desc:
        p["description"] = desc
    panels.append(p)


def latest(col, alias):
    return (f'SELECT {col} AS "{alias}" FROM readings WHERE device_id IN ($device) '
            f"AND {col.split('/')[0].strip()} IS NOT NULL ORDER BY ts DESC LIMIT 1")


stat_opts = {"reduceOptions": {"calcs": ["lastNotNull"], "fields": "", "values": False},
             "colorMode": "value", "graphMode": "none", "textMode": "value"}

# Row 1: latest values and data freshness.
panel("stat", "Last data received",
      "SELECT EXTRACT(EPOCH FROM now() - max(received_at)) AS age FROM readings WHERE device_id IN ($device)",
      0, 0, 4, 4, unit="s", fmt="table", decimals=0, options=stat_opts,
      desc="Time since the newest data arrived. The board sends every 6 h (00, 06, 12, 18 UTC), so up to ~6 h is normal.",
      thresholds=[{"color": "green", "value": None}, {"color": "orange", "value": 6.5 * 3600},
                  {"color": "red", "value": 12.5 * 3600}])
panel("stat", "Pressure", latest("pressure_pa / 100.0", "hPa"), 4, 0, 5, 4,
      unit="pressurehpa", fmt="table", decimals=2, options=stat_opts,
      thresholds=[{"color": "blue", "value": None}])
panel("stat", "Water temperature", latest("water_temp_c", "degC"), 9, 0, 5, 4,
      unit="celsius", fmt="table", decimals=2, options=stat_opts,
      thresholds=[{"color": "blue", "value": None}])
panel("stat", "Backscatter", latest("backscatter", "counts"), 14, 0, 5, 4,
      unit="none", fmt="table", decimals=0, options=stat_opts,
      thresholds=[{"color": "blue", "value": None}])
panel("stat", "Ambient light", latest("ambient", "counts"), 19, 0, 5, 4,
      unit="none", fmt="table", decimals=0, options=stat_opts,
      thresholds=[{"color": "blue", "value": None}])

# Time series. One line per device (metric = device_id).
ts_custom = {"insertNulls": GAP_MS, "spanNulls": False, "lineWidth": 2, "fillOpacity": 8,
             "showPoints": "never"}
ts_opts = {"legend": {"displayMode": "list", "placement": "bottom", "showLegend": True},
           "tooltip": {"mode": "multi", "sort": "none"}}


def series(title, expr, unit, x, y, w, h, desc=None, decimals=None):
    sql = (f"SELECT ts AS time, device_id AS metric, {expr} AS value FROM readings "
           f"WHERE {WHERE} ORDER BY ts")
    panel("timeseries", title, sql, x, y, w, h, unit=unit, decimals=decimals, desc=desc,
          custom=ts_custom, options=ts_opts)


series("Pressure", "pressure_pa / 100.0", "pressurehpa", 0, 4, 12, 9, decimals=2,
       desc="MS5803-05BA absolute pressure, 15 min rows (average of 3 readings). Gaps = missing data.")
series("Water temperature", "water_temp_c", "celsius", 12, 4, 12, 9, decimals=2,
       desc="MS5803 temperature, 15 min rows.")
series("Backscatter (IR proximity)", "backscatter", "none", 0, 13, 12, 9,
       desc="VCNL4010 raw counts, 15 min rows. LED current 50 mA.")
series("Ambient light", "ambient", "none", 12, 13, 12, 9,
       desc="VCNL4010 raw counts, 15 min rows.")
series("Readings per row", "n_samples", "none", 0, 22, 24, 6,
       desc="5-minute readings in each 15 min row: 3 is normal (rows before 2026-12-17 used 10 s rows of 10).")

# Battery and board (one value per 15 min row; empty before 2026-12-17 afternoon).
series("Battery charge", "battery_pct", "percent", 0, 28, 12, 8, decimals=1,
       desc="MAX17043 fuel gauge state of charge (estimated from the cell voltage).")
series("Board temperature", "board_temp_c", "celsius", 12, 28, 12, 8, decimals=2,
       desc="Muon TMP112A on-board sensor: the stand-in for battery temperature "
            "(the battery thermistor is wired only to the charger).")
panel("state-timeline", "Charging state",
      "SELECT ts AS time, battery_state AS \"charging\" FROM readings "
      f"WHERE {WHERE} AND battery_state IS NOT NULL ORDER BY ts",
      0, 36, 24, 5, fmt="table",
      desc="charging / charged / not_charging = external power present; discharging = running on battery.",
      options={"showValue": "auto", "mergeValues": True, "rowHeight": 0.8,
               "legend": {"showLegend": False}})

# Cellular signal, one point per 6-hourly send (network_reports).
NET_WHERE = "$__timeFilter(reported_at) AND device_id IN ($device)"
points = {"drawStyle": "line", "showPoints": "always", "pointSize": 6, "spanNulls": False,
          "insertNulls": 13 * 3600_000}   # break the line after two missed sends
panel("timeseries", "Cellular signal strength (RSRP) and quality (RSRQ)",
      "SELECT reported_at AS time, rsrp_dbm AS \"strength RSRP (dBm)\", rsrq_db AS \"quality RSRQ (dB)\" "
      f"FROM network_reports WHERE {NET_WHERE} ORDER BY 1",
      0, 41, 16, 8, unit="none", custom=points,
      desc="Measured right after connecting, once per send. RSRP: above -90 good, below -110 weak. "
           "RSRQ: above -10 good, below -15 poor.")
panel("timeseries", "Time to connect",
      f"SELECT reported_at AS time, connect_s AS \"seconds\" FROM network_reports WHERE {NET_WHERE} ORDER BY 1",
      16, 41, 8, 8, unit="s", custom=points,
      desc="Seconds from starting the cellular connection to being connected to the Particle cloud. "
           "0 = the board was already connected (on external power).")

dashboard = {
    "uid": "muon-sensors",
    "title": "Muon sensors",
    "tags": ["particle", "muon"],
    "timezone": "browser",
    "refresh": "5m",
    "time": {"from": "now-7d", "to": "now"},
    "schemaVersion": 39,
    "templating": {"list": [{
        "name": "device", "label": "Device", "type": "query", "datasource": DS,
        "query": "SELECT DISTINCT device_id FROM readings ORDER BY 1",
        "definition": "SELECT DISTINCT device_id FROM readings ORDER BY 1",
        "multi": True, "includeAll": True, "refresh": 2,
        "current": {"selected": True, "text": ["All"], "value": ["$__all"]},
    }]},
    "panels": panels,
}

out = Path(__file__).parent / "dashboards" / "muon.json"
out.write_text(json.dumps(dashboard, indent=2) + "\n")
print(f"wrote {out} ({len(panels)} panels)")

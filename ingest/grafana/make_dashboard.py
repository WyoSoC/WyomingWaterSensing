"""Generates grafana/dashboards/muon.json. Edit here and re-run, rather than editing the JSON."""
import json
from pathlib import Path

DS = {"type": "grafana-postgresql-datasource", "uid": "sensors-pg"}
WHERE = "$__timeFilter(ts) AND device_id IN ($device)"
GAP_MS = 20 * 60_000   # rows every 15 min: break the line after a 20 min gap (missing data)

panels, pid = [], 0


def panel(kind, title, sql, x, y, w, h, unit=None, fmt="time_series", decimals=None,
          desc=None, thresholds=None, options=None, custom=None, mappings=None,
          overrides=None, color=None, minmax=None):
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
    if mappings:
        defaults["mappings"] = mappings
    if color:   # fixed series color (thresholds then only draw lines/areas)
        defaults["color"] = {"mode": "fixed", "fixedColor": color}
    if minmax:
        defaults["min"], defaults["max"] = minmax
    p = {
        "id": pid, "type": kind, "title": title, "datasource": DS,
        "gridPos": {"x": x, "y": y, "w": w, "h": h},
        "targets": [{"refId": "A", "datasource": DS, "editorMode": "code",
                     "format": fmt, "rawQuery": True, "rawSql": sql}],
        "fieldConfig": {"defaults": defaults, "overrides": overrides or []},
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

# Colors. Status colors (good / warning / critical) are reserved for states and always come
# with a text label; one neutral blue for plain values.
GOOD, WARNING, SERIOUS, CRITICAL = "#0aac23", "#fbb315", "#f18a59", "#dc3c3d"
BLUE, GRAY, DARK_GRAY = "#338ced", "#8e8e8e", "#5a5a5a"

# Charging state: color + text, so the color never carries the meaning alone.
CHARGE_STATES = {
    "charging":     ("Charging", GOOD),
    "charged":      ("Full", BLUE),
    "not_charging": ("External power, not charging", GRAY),
    "discharging":  ("On battery", WARNING),
    "fault":        ("Charger fault", CRITICAL),
    "disconnected": ("No battery", CRITICAL),
    "unknown":      ("Unknown", DARK_GRAY),
}
CHARGE_MAP = [{"type": "value", "options": {
    k: {"text": t, "color": c, "index": i} for i, (k, (t, c)) in enumerate(CHARGE_STATES.items())}}]

# ---- Row 1: latest sensor values and data freshness ----
panel("stat", "Last data received",
      "SELECT EXTRACT(EPOCH FROM now() - max(received_at)) AS age FROM readings WHERE device_id IN ($device)",
      0, 0, 4, 4, unit="s", fmt="table", decimals=0, options=stat_opts,
      desc="Time since the newest data arrived. The board sends every 6 h (00, 06, 12, 18 UTC), "
           "so up to ~6 h is normal; orange = one send missed, red = two.",
      thresholds=[{"color": GOOD, "value": None}, {"color": WARNING, "value": 6.5 * 3600},
                  {"color": CRITICAL, "value": 12.5 * 3600}])
for title, col, alias, unit, dec, x in (
        ("Pressure", "pressure_pa / 100.0", "hPa", "pressurehpa", 2, 4),
        ("Water temperature", "water_temp_c", "degC", "celsius", 2, 9),
        ("Backscatter", "backscatter", "counts", "none", 0, 14),
        ("Ambient light", "ambient", "counts", "none", 0, 19)):
    panel("stat", title, latest(col, alias), x, 0, 5, 4, unit=unit, fmt="table", decimals=dec,
          options=stat_opts, thresholds=[{"color": BLUE, "value": None}])

# ---- Row 2: latest power and network status ----
panel("stat", "Battery", latest("battery_pct", "pct"), 0, 4, 4, 4, unit="percent", fmt="table",
      decimals=1, options=stat_opts, minmax=(0, 100),
      desc="Fuel gauge state of charge. Red below 15 %, orange below 30 %.",
      thresholds=[{"color": CRITICAL, "value": None}, {"color": WARNING, "value": 15},
                  {"color": GOOD, "value": 30}])
panel("stat", "Charging",
      "SELECT battery_state AS state FROM readings WHERE device_id IN ($device) "
      "AND battery_state IS NOT NULL ORDER BY ts DESC LIMIT 1",
      4, 4, 5, 4, fmt="table", mappings=CHARGE_MAP,
      options={**stat_opts, "reduceOptions": {"calcs": ["lastNotNull"], "fields": "/.*/", "values": False}},
      desc="Charger state when the newest row closed.")
panel("stat", "Board temperature", latest("board_temp_c", "degC"), 9, 4, 5, 4, unit="celsius",
      fmt="table", decimals=1, options=stat_opts,
      desc="Stand-in for battery temperature. Below 10 C the firmware charges at 20 % current; "
           "below ~0 C the charger stops charging.",
      thresholds=[{"color": BLUE, "value": None}, {"color": "#8ab8ff", "value": 0},
                  {"color": GRAY, "value": 10}])
panel("stat", "Signal strength",
      "SELECT rsrp_dbm AS rsrp FROM network_reports WHERE device_id IN ($device) ORDER BY reported_at DESC LIMIT 1",
      14, 4, 5, 4, unit="dBm", fmt="table", decimals=0, options=stat_opts,
      desc="LTE RSRP at the last send. Green above -90 dBm, orange -90 to -110, red below -110.",
      thresholds=[{"color": CRITICAL, "value": None}, {"color": WARNING, "value": -110},
                  {"color": GOOD, "value": -90}])
panel("stat", "Signal quality",
      "SELECT rsrq_db AS rsrq FROM network_reports WHERE device_id IN ($device) ORDER BY reported_at DESC LIMIT 1",
      19, 4, 5, 4, unit="dB", fmt="table", decimals=0, options=stat_opts,
      desc="LTE RSRQ at the last send. Green above -10 dB, orange -10 to -15, red below -15.",
      thresholds=[{"color": CRITICAL, "value": None}, {"color": WARNING, "value": -15},
                  {"color": GOOD, "value": -10}])

# ---- Sensor time series: one line per device ----
ts_custom = {"insertNulls": GAP_MS, "spanNulls": False, "lineWidth": 2, "fillOpacity": 8,
             "showPoints": "never"}
ts_opts = {"legend": {"displayMode": "list", "placement": "bottom", "showLegend": True},
           "tooltip": {"mode": "multi", "sort": "none"}}


def series(title, expr, unit, x, y, w, h, desc=None, decimals=None, **kw):
    sql = (f"SELECT ts AS time, device_id AS metric, {expr} AS value FROM readings "
           f"WHERE {WHERE} ORDER BY ts")
    custom = {**ts_custom, **kw.pop("custom_extra", {})}
    panel("timeseries", title, sql, x, y, w, h, unit=unit, decimals=decimals, desc=desc,
          custom=custom, options=ts_opts, **kw)


series("Pressure", "pressure_pa / 100.0", "pressurehpa", 0, 8, 12, 9, decimals=2,
       desc="MS5803-05BA absolute pressure, 15 min rows (average of 3 readings). Gaps = missing data.")
series("Water temperature", "water_temp_c", "celsius", 12, 8, 12, 9, decimals=2,
       desc="MS5803 temperature, 15 min rows.")
series("Backscatter (IR proximity)", "backscatter", "none", 0, 17, 12, 9,
       desc="VCNL4010 raw counts, 15 min rows. LED current 50 mA.")
series("Ambient light", "ambient", "none", 12, 17, 12, 9,
       desc="VCNL4010 raw counts, 15 min rows.")

# ---- Power ----
# Battery charge, drawn green while on external power and amber while on battery.
panel("timeseries", "Battery charge",
      "SELECT ts AS time, device_id || CASE WHEN battery_state = 'discharging' THEN ' on battery' "
      "ELSE ' external power' END AS metric, battery_pct AS value FROM readings "
      f"WHERE {WHERE} AND battery_pct IS NOT NULL ORDER BY ts",
      0, 26, 12, 8, unit="percent", decimals=1, minmax=(0, 100),
      custom={**ts_custom, "showPoints": "always", "pointSize": 4},
      options=ts_opts,
      overrides=[
          {"matcher": {"id": "byRegexp", "options": ".* on battery$"},
           "properties": [{"id": "color", "value": {"mode": "fixed", "fixedColor": WARNING}}]},
          {"matcher": {"id": "byRegexp", "options": ".* external power$"},
           "properties": [{"id": "color", "value": {"mode": "fixed", "fixedColor": GOOD}}]}],
      desc="Fuel gauge state of charge (estimated from the cell voltage). Green = external power "
           "(charging, full or held), amber = running on battery.")
series("Board temperature", "board_temp_c", "celsius", 12, 26, 12, 8, decimals=1,
       color=BLUE,
       thresholds=[{"color": BLUE, "value": None}, {"color": "#8ab8ff", "value": 0},
                   {"color": "transparent", "value": 10}],
       custom_extra={"thresholdsStyle": {"mode": "line+area"}},
       desc="Muon TMP112A, the stand-in for battery temperature. Shaded: below 10 C charging at "
            "20 % current; darker below 0 C, where the charger stops charging.")
panel("state-timeline", "Charging state",
      "SELECT ts AS time, battery_state AS \"charging\" FROM readings "
      f"WHERE {WHERE} AND battery_state IS NOT NULL ORDER BY ts",
      0, 34, 24, 4, fmt="table", mappings=CHARGE_MAP,
      desc="Green charging, blue full, gray external power but not charging (full or too cold), "
           "amber on battery, red fault / no battery.",
      options={"showValue": "auto", "mergeValues": True, "rowHeight": 0.8,
               "legend": {"showLegend": True, "displayMode": "list", "placement": "bottom"}})

# ---- Cellular: one point per 6-hourly send (network_reports) ----
NET_WHERE = "$__timeFilter(reported_at) AND device_id IN ($device)"
points = {"drawStyle": "line", "lineWidth": 2, "showPoints": "always", "pointSize": 8,
          "spanNulls": False, "insertNulls": 13 * 3600_000,   # break after two missed sends
          "thresholdsStyle": {"mode": "dashed"}}


def net(title, col, unit, x, w, thresholds, desc):
    panel("timeseries", title,
          f"SELECT reported_at AS time, device_id AS metric, {col} AS value FROM network_reports "
          f"WHERE {NET_WHERE} ORDER BY 1",
          x, 38, w, 8, unit=unit, custom=points, options=ts_opts, color=BLUE,
          thresholds=thresholds, desc=desc)


net("Signal strength (RSRP)", "rsrp_dbm", "dBm", 0, 9,
    [{"color": CRITICAL, "value": None}, {"color": WARNING, "value": -110}, {"color": GOOD, "value": -90}],
    "Measured right after connecting, once per send. Dashed lines: -90 dBm (good above), "
    "-110 dBm (weak below).")
net("Signal quality (RSRQ)", "rsrq_db", "dB", 9, 9,
    [{"color": CRITICAL, "value": None}, {"color": WARNING, "value": -15}, {"color": GOOD, "value": -10}],
    "Once per send. Dashed lines: -10 dB (good above), -15 dB (poor below).")
net("Time to connect", "connect_s", "s", 18, 6,
    [{"color": BLUE, "value": None}],
    "Seconds from starting the cellular connection to being connected to the Particle cloud. "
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

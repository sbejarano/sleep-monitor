"""Nightly AI sleep review.

Every morning: pull last night's sensor data from InfluxDB, compare it with recent nights and
your habit tags, ask Claude for a short review with suggestions, and store the result in
InfluxDB (measurement "ai_review") so the Grafana "Last night" dashboard shows it.

Run (on the Pi, from ~/sleep-monitor):
    docker compose run --rm reviewer                     # review last night
    docker compose run --rm reviewer --dry-run           # print what would be sent, no API call
    docker compose run --rm reviewer --night 2026-12-09  # redo a specific night
    docker compose run --rm reviewer --stages-only       # only (re)compute sleep stages, no Claude call
Cron: see reviewer/README.md.

Personal trend tool, not a medical device. The MAX30102 is a hobby pulse oximeter.
"""
import argparse, bisect, datetime as dt, json, os, statistics, sys
from influxdb_client import InfluxDBClient, Point, WritePrecision
from influxdb_client.client.write_api import SYNCHRONOUS
import sleep_stages

URL = os.environ.get("INFLUX_URL", "http://influxdb:8086")
TOKEN, ORG, BUCKET = os.environ.get("INFLUX_TOKEN", ""), "home", "sleep"
MODEL = os.environ.get("REVIEW_MODEL", "claude-opus-5-5")
NIGHT_START = os.environ.get("NIGHT_START", "20:00")   # window opens on the night date
NIGHT_END = os.environ.get("NIGHT_END", "12:00")       # and closes the next day (or now, if earlier)
HISTORY_NIGHTS = int(os.environ.get("HISTORY_NIGHTS", "30"))
BACKFILL_NIGHTS = int(os.environ.get("BACKFILL_NIGHTS", "14"))
REVIEW_DIR = os.environ.get("REVIEW_DIR", "/app/reviews")

# (key, measurement, device, field, agg every 1 min, valid filter)
SIGNALS = [
    ("co2",   "env",    "air",   "co2_ppm",   "mean", "r._value >= 300.0"),
    ("temp",  "env",    "air",   "temp_c",    "mean", "true"),
    ("rh",    "env",    "air",   "rh",        "mean", "true"),
    ("voc",   "env",    "air",   "voc_index", "mean", "r._value > 0.0"),
    ("nox",   "env",    "air",   "nox_index", "mean", "r._value > 0.0"),
    ("pm25",  "pm",     "air",   "pm2_5",     "mean", "true"),     # PMS5003, one reading every 5 min
    ("pm10",  "pm",     "air",   "pm10",      "mean", "true"),
    ("pm1",   "pm",     "air",   "pm1",       "mean", "true"),
    ("spo2",  "spo2",   "wrist", "spo2",      "min",  "r._value >= 70.0"),   # 0 = no good contact
    ("hr",    "spo2",   "wrist", "hr_bpm",    "mean", "r._value >= 30.0"),
    ("db",    "audio",  "mics",  "db",        "mean", "true"),
    ("snore", "audio",  "mics",  "snore",     "max",  "true"),
    ("snores","audio",  "mics",  "snore_n",   "sum",  "true"),   # snore count per minute
    ("noises","audio",  "mics",  "noise_n",   "sum",  "true"),   # other sound events per minute
    ("listen","audio",  "mics",  "bed",       "max",  "true"),   # >= 1 = snore counting on (in bed, lights out)
    ("snores_ml","snore","snoreml","snore",   "sum",  "true"),   # snores per minute from the model trained on his labels
    ("floor", "audio",  "mics",  "floor_db",  "mean", "true"),   # room background level
    ("breath","vitals", "radar", "breath_rpm","mean", "r._value > 0.0"),
    ("rhr",   "vitals", "radar", "hr_bpm",    "mean", "r._value > 0.0"),
    ("present","vitals","radar", "present",   "mean", "true"),     # share of the minute someone was in the radar beam
    ("lux",   "light",  "air",   "lux",       "mean", "true"),     # TSL2591 on the air node
    ("o2",    "o2",     "air",   "o2_pct",    "mean", "r._value >= 15.0 and r._value <= 25.0"),   # DFRobot O2 cell, %
]

def c_to_f(c): return None if c is None else round(c * 9 / 5 + 32, 1)
def rnd(x, n=1): return None if x is None else round(x, n)

def pct(vals, p):
    if not vals: return None
    s = sorted(vals); k = (len(s) - 1) * p / 100
    lo, hi = int(k), min(int(k) + 1, len(s) - 1)
    return s[lo] + (s[hi] - s[lo]) * (k - lo)

def window(night: dt.date, now: dt.datetime):
    h1, m1 = map(int, NIGHT_START.split(":")); h2, m2 = map(int, NIGHT_END.split(":"))
    start = dt.datetime.combine(night, dt.time(h1, m1)).astimezone()
    stop = dt.datetime.combine(night + dt.timedelta(days=1), dt.time(h2, m2)).astimezone()
    return start, min(stop, now)

def default_night(now):  # same rule as the habits form: before noon, the night started yesterday
    return now.date() - dt.timedelta(days=1) if now.hour < 12 else now.date()

# ---------- InfluxDB ----------
def fetch(q, sig, start, stop):
    key, meas, dev, field, fn, valid = sig
    flux = f'''from(bucket:"{BUCKET}") |> range(start:{start.isoformat()}, stop:{stop.isoformat()})
  |> filter(fn:(r) => r._measurement == "{meas}" and r.device == "{dev}" and r._field == "{field}")
  |> filter(fn:(r) => {valid})
  |> aggregateWindow(every:1m, fn:{fn}, createEmpty:false)'''
    out = []
    for t in q.query(flux):
        for r in t.records:
            if r.get_value() is not None: out.append((r.get_time(), float(r.get_value())))
    out.sort(key=lambda x: x[0])
    return out

def fetch_night(q, start, stop):
    return {s[0]: fetch(q, s, start, stop) for s in SIGNALS}

def fetch_stage_minutes(q, start, stop, cfg):
    """Per-minute radar inputs for sleep_stages.classify(): presence share, breathing and heart-rate median
    and count (valid range only), peak motion."""
    b0, b1 = cfg["breath_valid"]; h0, h1 = cfg["hr_valid"]
    parts = [("present", "present", "mean", "true"),
             ("br", "breath_rpm", "median", f"r._value >= {float(b0)} and r._value <= {float(b1)}"),
             ("br_n", "breath_rpm", "count", f"r._value >= {float(b0)} and r._value <= {float(b1)}"),
             ("hr", "hr_bpm", "median", f"r._value >= {float(h0)} and r._value <= {float(h1)}"),
             ("hr_n", "hr_bpm", "count", f"r._value >= {float(h0)} and r._value <= {float(h1)}"),
             ("mot", "motion", "max", "true")]
    by = {}
    for key, field, fn, valid in parts:
        for t, v in fetch(q, (key, "vitals", "radar", field, fn, valid), start, stop):
            by.setdefault(t, {"t": t})[key] = v
    return [by[t] for t in sorted(by) if "present" in by[t]]

def compute_stages(q, start, stop, cfg):
    return sleep_stages.classify(fetch_stage_minutes(q, start, stop, cfg), cfg)

def habit_tags(q, start_d: dt.date, stop_d: dt.date):
    """{night: {habit: value, note: str}} from the habits form, latest submission per night wins."""
    a = dt.datetime.combine(start_d - dt.timedelta(days=1), dt.time()).astimezone()
    b = dt.datetime.combine(stop_d + dt.timedelta(days=2), dt.time()).astimezone()
    flux = f'''from(bucket:"{BUCKET}") |> range(start:{a.isoformat()}, stop:{b.isoformat()})
  |> filter(fn:(r) => r._measurement == "tags" and r.device == "notes")
  |> pivot(rowKey:["_time"], columnKey:["_field"], valueColumn:"_value")'''
    rows = []
    for t in q.query(flux):
        for r in t.records: rows.append(r.values)
    rows.sort(key=lambda v: v["_time"])
    skip = {"result", "table", "_start", "_stop", "_time", "_measurement", "room", "device", "host", "topic", "night"}
    out = {}
    for v in rows:
        n = v.get("night")
        if not n: continue
        out[n] = {k: x for k, x in v.items() if k not in skip and x is not None and not k.startswith("_")}
    return out

# ---------- Night statistics ----------
def in_bed_span(d):
    """First to last minute someone was in bed: radar presence when the radar ran, else valid wrist readings
    (or radar breathing). None if no body data."""
    pres = [p for p in d.get("present", []) if p[1] >= 0.5]
    pts = pres if len(pres) >= 20 else (d["spo2"] or d["hr"] or d["breath"])
    if len(pts) < 20: return None
    return pts[0][0], pts[-1][0]

def presence_metrics(pts):
    """Radar presence per minute inside the in-bed span: minutes present, and times he left the bed
    (3+ minutes in a row with nobody in the beam)."""
    if len(pts) < 20: return {}
    on = [p[1] >= 0.5 for p in pts]
    away, run, gaps = 0, 0, []
    for x in on:
        if not x: run += 1
        else:
            if run >= 3: away += 1; gaps.append(run)
            run = 0
    return {"radar_present_min": sum(on), "out_of_bed_times": away,
            "out_of_bed_min": sum(gaps)}

def clip(series, span):
    if not span: return series
    return [p for p in series if span[0] <= p[0] <= span[1]]

def spo2_metrics(pts):
    """Per-minute minimum SpO2. ODI3 = drops of >= 3 points below the median of the previous 5 min,
    per hour. Counts one event per drop. Hobby-sensor estimate, not a clinical ODI."""
    if len(pts) < 30: return {}
    times = [p[0] for p in pts]; vals = [p[1] for p in pts]
    events, in_dip = 0, False
    for i, (t, v) in enumerate(pts):
        j = bisect.bisect_left(times, t - dt.timedelta(minutes=5))
        prev = vals[j:i]
        if len(prev) < 3: continue
        dip = v <= statistics.median(prev) - 3
        if dip and not in_dip: events += 1
        in_dip = dip
    hours = len(pts) / 60
    return {"spo2_mean": rnd(statistics.mean(vals)), "spo2_p10": rnd(pct(vals, 10)), "spo2_min": min(vals),
            "spo2_min_below_90": sum(v < 90 for v in vals), "spo2_min_below_94": sum(v < 94 for v in vals),
            "odi3_per_h": rnd(events / hours, 1), "spo2_valid_h": rnd(hours, 2)}

def basic(prefix, pts, nd=1, f=False):
    if not pts: return {}
    v = [p[1] for p in pts]
    conv = c_to_f if f else (lambda x: rnd(x, nd))
    return {f"{prefix}_mean": conv(statistics.mean(v)), f"{prefix}_min": conv(min(v)),
            f"{prefix}_max": conv(max(v)), f"{prefix}_p90": conv(pct(v, 90))}

def night_stats(d, stage_stats=None):
    span = in_bed_span(d)
    s = {}
    if span:
        s["in_bed_start"] = span[0].astimezone().strftime("%H:%M")
        s["in_bed_end"] = span[1].astimezone().strftime("%H:%M")
        s["in_bed_h"] = rnd((span[1] - span[0]).total_seconds() / 3600, 2)
    c = {k: clip(v, span) for k, v in d.items()}
    s.update(basic("co2", c["co2"], 0))
    if c["co2"]: s["co2_min_over_1000"] = sum(p[1] > 1000 for p in c["co2"])
    s.update(basic("temp_f", c["temp"], f=True))
    s.update(basic("rh", c["rh"]))
    s.update(basic("voc", c["voc"], 0)); s.update(basic("nox", c["nox"], 0)); s.update(basic("pm25", c["pm25"]))
    s.update(basic("pm10", c["pm10"])); s.update(basic("pm1", c["pm1"]))
    if c["pm25"]: s["pm25_readings_over_15"] = sum(p[1] > 15 for p in c["pm25"])   # 5-min readings above the WHO 24 h level
    s.update(spo2_metrics(c["spo2"]))
    if c["hr"]:
        hv = [p[1] for p in c["hr"]]
        s.update({"hr_mean": rnd(statistics.mean(hv)), "hr_low_p5": rnd(pct(hv, 5)), "hr_max": rnd(max(hv))})
    s.update(basic("db", c["db"]))
    if c["snore"]: s["snore_min"] = int(sum(p[1] >= 1 for p in c["snore"]))
    if c["snores"]: s["snore_count"] = int(sum(p[1] for p in c["snores"]))
    if c["noises"]: s["noise_events"] = int(sum(p[1] for p in c["noises"]))
    if c["listen"]:                          # snores are only counted while in bed with the lights out
        lh = sum(p[1] >= 1 for p in c["listen"]) / 60
        s["snore_listen_h"] = rnd(lh, 2)
        if lh >= 0.5 and "snore_count" in s: s["snores_per_h"] = rnd(s["snore_count"] / lh, 1)
    if c["snores_ml"]:
        s["snore_ml_count"] = int(sum(p[1] for p in c["snores_ml"]))
        if s.get("snore_listen_h", 0) >= 0.5: s["snores_ml_per_h"] = rnd(s["snore_ml_count"] / s["snore_listen_h"], 1)
    s.update(basic("sound_floor_db", c["floor"]))
    s.update(basic("breath_rpm", c["breath"])); s.update(basic("radar_hr", c["rhr"]))
    if len(c["breath"]) >= 10:
        bv = [p[1] for p in c["breath"]]
        s["breath_rpm_p10"], s["breath_rpm_sd"] = rnd(pct(bv, 10)), rnd(statistics.pstdev(bv), 2)
    s.update(presence_metrics(c["present"]))
    s.update(basic("lux", c["lux"], 3))
    s.update(basic("o2_pct", c["o2"], 2))
    if c["lux"]: s["lux_min_over_1"] = sum(p[1] > 1 for p in c["lux"])   # minutes brighter than 1 lux (sleep wants < 1)
    if stage_stats: s.update(stage_stats)
    s["data_minutes"] = {k: len(v) for k, v in c.items() if v}
    return s

def half_hour_profile(d, span, stage_rows=None):
    """30-minute bins of the key signals across the night, so Claude can see when things happened."""
    if not span: return []
    rows, t = [], span[0].replace(second=0, microsecond=0)
    t -= dt.timedelta(minutes=t.minute % 30)
    while t <= span[1]:
        e = t + dt.timedelta(minutes=30)
        def seg(k): return [p[1] for p in d[k] if t <= p[0] < e]
        row = {"time": t.astimezone().strftime("%H:%M")}
        for k, nd in (("co2", 0), ("rh", 0), ("voc", 0), ("hr", 0), ("db", 0), ("breath", 1)):
            v = seg(k)
            if v: row[k] = rnd(statistics.mean(v), nd)
        v = seg("temp")
        if v: row["temp_f"] = c_to_f(statistics.mean(v))
        v = seg("spo2")
        if v: row["spo2_mean"], row["spo2_min"] = rnd(statistics.mean(v)), min(v)
        v = seg("snore")
        if v: row["snore_min"] = int(sum(x >= 1 for x in v))
        v = seg("snores")
        if v: row["snores"] = int(sum(v))
        v = seg("snores_ml")
        if v: row["snores_ml"] = int(sum(v))
        v = seg("noises")
        if v: row["noise_events"] = int(sum(v))
        v = seg("lux")
        if v: row["lux_max"] = rnd(max(v), 2)
        v = seg("o2")
        if v: row["o2_pct"] = rnd(statistics.mean(v), 2)
        v = seg("present")
        if v: row["in_bed_pct"] = int(round(100 * sum(x >= 0.5 for x in v) / len(v)))
        st = [r["stage"] for r in (stage_rows or []) if t <= r["t"] < e]
        if st:
            row["deep_min"] = st.count(sleep_stages.DEEP)
            row["light_rem_min"] = st.count(sleep_stages.LIGHT)
            row["awake_min"] = st.count(sleep_stages.AWAKE)
        if len(row) > 1: rows.append(row)
        t = e
    return rows

def save_stages(c, night, rows, start, stop):
    """Per-minute stage (0 away, 1 awake, 2 light/REM, 3 deep) as measurement sleep_stage, for the hypnogram.
    Old points for this night are deleted first, so a re-run with new thresholds leaves nothing stale."""
    c.delete_api().delete(start - dt.timedelta(minutes=2), stop + dt.timedelta(minutes=2),
                          f'_measurement="sleep_stage" AND night="{night}"', bucket=BUCKET, org=ORG)
    if not rows: return
    pts = [Point("sleep_stage").tag("night", night).field("stage", float(r["stage"])).time(r["t"], WritePrecision.S)
           for r in rows]
    c.write_api(write_options=SYNCHRONOUS).write(bucket=BUCKET, org=ORG, record=pts)

# ---------- History (cached nightly stats) ----------
FLAT_SKIP = {"data_minutes", "in_bed_start", "in_bed_end", "sleep_start", "sleep_end"}

def save_stats(w, night, stats):
    # Fixed timestamp per night (noon of the night date), so a re-run overwrites instead of duplicating.
    t = dt.datetime.combine(dt.date.fromisoformat(night), dt.time(12)).astimezone()
    p = Point("night_stats").tag("night", night).time(t, WritePrecision.S)
    for k, v in stats.items():
        if k in FLAT_SKIP or v is None: continue
        p = p.field(k, float(v))
    for k in ("in_bed_start", "in_bed_end", "sleep_start", "sleep_end"):
        if stats.get(k): p = p.field(k, stats[k])
    w.write(bucket=BUCKET, org=ORG, record=p)

def load_history(q, days):
    flux = f'''from(bucket:"{BUCKET}") |> range(start:-{days + 2}d)
  |> filter(fn:(r) => r._measurement == "night_stats")
  |> pivot(rowKey:["_time"], columnKey:["_field"], valueColumn:"_value")'''
    out = {}
    for t in q.query(flux):
        for r in t.records:
            v = r.values
            out[v["night"]] = {k: x for k, x in v.items() if not k.startswith("_") and k not in
                               ("result", "table", "night") and x is not None}
    return out

def past_reviews(q, before_night, n=3):
    flux = f'''from(bucket:"{BUCKET}") |> range(start:-14d)
  |> filter(fn:(r) => r._measurement == "ai_review" and r._field == "text")
  |> filter(fn:(r) => r.kind == "Try tonight" or r.kind == "Suggestion" or r.kind == "Headline")'''
    by = {}
    for t in q.query(flux):
        for r in t.records:
            v = r.values
            if v["night"] >= before_night: continue
            by.setdefault((v["night"], v["run"]), []).append((v["idx"], v["kind"], v["_value"]))
    latest = {}
    for (night, run), items in by.items():  # newest run per night
        if night not in latest or run > latest[night][0]: latest[night] = (run, sorted(items))
    return [{"night": k, "items": [f"{kind}: {txt}" for _, kind, txt in latest[k][1]]}
            for k in sorted(latest)[-n:]]

# ---------- Claude ----------
SYSTEM = """You review one person's sleep data each morning and suggest practical changes. The person is Saul, who built a
DIY bedroom monitoring system on a Raspberry Pi. His goals: find which habits and room conditions give him his best
nights, especially better blood oxygen (SpO2), and later build a "sleep pod" that holds the best conditions.

His sensors (all hobby-grade):
- Room air node: SCD41 CO2 (ppm), SHT31 room temperature and humidity, SGP41 VOC index (100 = this room's normal,
  higher = worse) and NOx index (1 = clean). PMS5003 particles in ug/m3, one reading every 5 minutes: PM1 (smoke,
  very fine), PM2.5 (fine, reaches the lungs; under 5 is very clean, 15 is the WHO 24 h guideline, above 35 is high)
  and PM10 (coarse dust, pollen, pet dander; under 15 is good, above 45 is high). PM spikes often come from cooking,
  candles, incense, smoke, a dusty bed being made, or an open window on a polluted night; dust and pollen can
  irritate the nose and airways and worsen snoring or breathing at night.
- Wrist node: MAX30102 pulse oximeter, heart rate and SpO2. Values are per-minute minimums for SpO2; motion and loose
  contact cause false dips, so treat single short dips with caution and look for patterns. "in bed" time (when the radar is off) is the span
  with valid wrist readings, which is only roughly when he slept.
- Bedside microphones (if present): sound level in dB (unweighted, approximate), the room's background level
  (sound_floor_db), a snore detector (snore_count = snores, snore_min = minutes with snoring, snores_per_h =
  snores per hour of counting; it is a simple rule, not a medical device, and a partner or pet can trigger it),
  and noise_events (doors, coughs, traffic...). Snores and noises are counted only while he is in bed with the
  lights out (radar presence + light below 5 lux); snore_listen_h is how long counting was on.
  snore_ml_count / snores_ml_per_h come from a classifier trained on clips he labeled himself (snore lab); when
  present, trust them over the simple rule's snore_count, which also counts other low-pitched sounds.
- Light (TSL2591 on the air node): room light in lux. Under 1 lux is dark enough for sleep; 1-10 lux is dim light
  (a night light, standby LEDs, street light); above 10 lux is a lamp or daylight.
- Room oxygen (DFRobot Gravity electrochemical O2 cell on the air node, o2_pct, % by volume): fresh air is 20.9 %.
  The cell is about +-0.1-0.3 % absolute and drifts slowly, so read changes within a night, not small absolute
  differences between nights. One sleeper in a closed room lowers O2 only by a few hundredths of a percent (CO2 is the
  far more sensitive ventilation signal), so only call out O2 when it moves by 0.3 % or more, or sits below 20.5 %
  or above 21.5 % (then suspect calibration first). Below 19.5 % is oxygen-deficient air. It is also the baseline
  for his future sleep pod, which aims to hold 21-22 %.
- mmWave radar (Seeed MR60BHA2, 60 GHz, aimed at his chest): contactless breathing rate (breath_rpm, per minute;
  12-20 is typical for a resting adult, often 12-16 in steady sleep), heart rate (radar_hr, less precise than the
  wrist; trust the wrist when both exist) and presence. "in bed" times come from radar presence when it ran;
  out_of_bed_times counts gaps of 3+ minutes with nobody in the beam (bathroom trips, getting up). breath_rpm_sd is
  how much breathing rate varied minute to minute: higher can mean restless or lighter sleep, rolling out of the
  beam, or a second person/pet in range. A breathing rate that is high or erratic on nights with high CO2, alcohol
  or a late meal is worth pointing out. Single-sensor, not a sleep study.
- Sleep stages (estimated from the radar by a fixed rule script, sleep_stages.py, not by EEG): each minute is
  away, awake, light/REM or deep. Deep = very regular breathing, the night's lowest and steadiest heart rate and no
  movement for several minutes; REM cannot be told apart from light sleep without EEG, so they are combined. Stats:
  sleep_onset_min (in bed to first sleep), time_to_deep_min (in bed to first deep stretch), deep_min, deep_pct (of
  sleep time; adults often show roughly 10-25 % deep, falling with age), light_rem_min, waso_min (awake after first
  falling asleep), awakenings (awake or out of bed 2+ min), sleep_eff_pct (asleep share of the in-bed span),
  deep_first_half_pct (deep sleep normally clusters early in the night). stage_coverage_pct is the share of in-bed
  minutes with usable breathing data (under 40 % no stages are computed): below about 60 % treat the stage numbers as unreliable and say so. Treat stages
  as a rough, consistent estimate for comparing nights with each other, not an absolute measure; compare deep sleep
  and awakenings against CO2, temperature, light, noise and habits across nights. stage_motion_data 0 means the
  radar sent no motion values, so awake periods are under-counted.
- A habits form he fills in before bed (alcohol, caffeine, late meal, exercise, screens, nasal strip, mouth tape,
  window open, fan, thermostat setting, and so on). Tags are 1/0 or numbers; missing means he didn't log that night.

How to write the review:
- Base every statement on the numbers given. Compare last night with his recent nights and say how it differs.
- When several nights exist, look at which habits and conditions line up with better or worse SpO2, ODI3, heart rate,
  snoring and CO2. Say how many nights a pattern rests on; with fewer than about 5 nights per group call it a hunch,
  not a finding. Correlation is not proof: suggest testing one change at a time.
- Suggestions must be concrete things he can do tonight or this week (crack the window 2 cm, aim for 65-67 °F,
  keep CO2 under 1000 ppm, humidity 40-60 %, stop caffeine by 2 PM...). Explain each in one short sentence.
- Use °F for temperature. Keep each item to one or two short sentences: it is read on a small bedside screen.
- Note data problems (sensor gaps, implausible readings, a sensor missing) in data_issues so he can fix them.
- This is not a medical device. If the data repeatedly shows many SpO2 dips (ODI3 above about 5 per hour on several
  nights) or long time below 90 %, say calmly in health_note that it is worth checking with a doctor and that a
  clinical sleep study is the reliable test. Otherwise leave health_note empty. Never diagnose.
- If there is too little data to judge (sensors not worn, first night), say so plainly and keep it short."""

SCHEMA = {
    "type": "object", "additionalProperties": False,
    "required": ["headline", "summary", "findings", "suggestions", "try_tonight", "data_issues", "health_note"],
    "properties": {
        "headline": {"type": "string", "description": "One line, under 90 characters, the main takeaway."},
        "summary": {"type": "string", "description": "2-3 sentences on how last night went versus recent nights."},
        "findings": {"type": "array", "items": {"type": "string"}, "description": "Up to 4 notable patterns, with numbers."},
        "suggestions": {"type": "array", "items": {"type": "string"}, "description": "Up to 4 concrete changes, each with a short why."},
        "try_tonight": {"type": "string", "description": "The single change to test tonight, so nights can be compared."},
        "data_issues": {"type": "array", "items": {"type": "string"}, "description": "Sensor gaps or suspicious data. Empty if none."},
        "health_note": {"type": "string", "description": "Empty unless the data warrants seeing a doctor."},
    },
}

def ask_claude(payload):
    import anthropic
    client = anthropic.Anthropic()  # reads ANTHROPIC_API_KEY
    resp = client.beta.messages.create(
        model=MODEL, max_tokens=16000,
        betas=["server-side-fallback-2026-07-01"], fallbacks="default",   # retry on another model if declined
        thinking={"type": "adaptive"}, output_config={"effort": "high", "format": {"type": "json_schema", "schema": SCHEMA}},
        system=SYSTEM,
        messages=[{"role": "user", "content": "Here is the data as JSON. Write this morning's review.\n\n" + json.dumps(payload, default=str)}],
    )
    if resp.stop_reason == "refusal":
        raise SystemExit(f"Claude declined the request: {resp.stop_details}")
    text = "".join(b.text for b in resp.content if b.type == "text")
    u = resp.usage
    print(f"[review] model {resp.model}, tokens in {u.input_tokens} out {u.output_tokens}", file=sys.stderr)
    return json.loads(text), resp.model

# ---------- Output ----------
def to_items(review, night, model):
    d = dt.date.fromisoformat(night)
    items = [("Night", f"{d:%a %b %-d} → {d + dt.timedelta(days=1):%a %b %-d}"), ("Headline", review["headline"]),
             ("Summary", review["summary"])]
    if review.get("health_note"): items.append(("Health note", review["health_note"]))
    items.append(("Try tonight", review["try_tonight"]))
    items += [("Suggestion", s) for s in review["suggestions"]]
    items += [("Finding", s) for s in review["findings"]]
    items += [("Data issue", s) for s in review["data_issues"]]
    items.append(("Model", f"{model} · {dt.datetime.now().astimezone():%b %-d %H:%M}"))
    return items

def save_review(w, night, items, now):
    run = now.strftime("%Y%m%dT%H%M%S")
    pts = [Point("ai_review").tag("night", night).tag("run", run).tag("kind", k).tag("idx", f"{i:02d}")
           .field("text", t).time(now + dt.timedelta(milliseconds=i), WritePrecision.MS)
           for i, (k, t) in enumerate(items)]
    w.write(bucket=BUCKET, org=ORG, record=pts)

def write_markdown(night, items):
    os.makedirs(REVIEW_DIR, exist_ok=True)
    path = os.path.join(REVIEW_DIR, f"{night}.md")
    with open(path, "w") as f:
        f.write(f"# Sleep review, night of {night}\n\n")
        for k, t in items: f.write(f"- **{k}:** {t}\n")
    return path

# ---------- Main ----------
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--night", help="night id (date the night starts), default: last night")
    ap.add_argument("--dry-run", action="store_true", help="print the data sent to Claude, don't call it or write")
    ap.add_argument("--stages-only", action="store_true", help="only compute and save sleep stages (no Claude call)")
    a = ap.parse_args()
    cfg = sleep_stages.load_config()
    now = dt.datetime.now().astimezone()
    night = a.night or default_night(now).isoformat()
    nd = dt.date.fromisoformat(night)

    with InfluxDBClient(url=URL, token=TOKEN, org=ORG, timeout=120_000) as c:
        q, w = c.query_api(), c.write_api(write_options=SYNCHRONOUS)
        start, stop = window(nd, now)
        stage_rows, stage_stats = compute_stages(q, start, stop, cfg)
        if stage_rows:
            print("[stages] " + sleep_stages.hypnogram_text(stage_rows), file=sys.stderr)
            print("[stages] " + json.dumps(stage_stats), file=sys.stderr)
            if not a.dry_run:
                save_stages(c, night, stage_rows, start, stop)
                sleep_stages.write_csv(stage_rows, os.path.join(REVIEW_DIR, f"stages-{night}.csv"))
        else:
            print(f"[stages] no stages for this night (radar data: {stage_stats or 'none'})", file=sys.stderr)
        data = fetch_night(q, start, stop)
        stats = night_stats(data, stage_stats)
        span = in_bed_span(data)
        if a.stages_only:
            if stage_rows: save_stats(w, night, stats)
            print(f"[stages] saved for night {night}" if stage_rows else "[stages] nothing saved")
            return
        if not any(data.values()):
            print(f"[review] no sensor data at all for night {night} ({start:%m-%d %H:%M} to {stop:%m-%d %H:%M})")
            return
        hist = load_history(q, HISTORY_NIGHTS)
        # Backfill stats for recent nights that have raw data but no cached stats yet (first runs).
        for i in range(1, BACKFILL_NIGHTS + 1):
            n = (nd - dt.timedelta(days=i)).isoformat()
            if n in hist and not ("radar_present_min" in hist[n] and "stage_in_bed_min" not in hist[n]):
                continue   # cached; recompute only radar nights cached before sleep stages existed
            s0, s1 = window(nd - dt.timedelta(days=i), now)
            dd = fetch_night(q, s0, s1)
            if any(dd.values()):
                st = night_stats(dd, compute_stages(q, s0, s1, cfg)[1]); hist[n] = {k: v for k, v in st.items() if k != "data_minutes"}
                if not a.dry_run: save_stats(w, n, st)
        hist.pop(night, None)
        tags = habit_tags(q, nd - dt.timedelta(days=HISTORY_NIGHTS), nd)
        payload = {
            "today": now.strftime("%A %Y-%m-%d %H:%M"),
            "night": night,
            "window_searched": f"{start:%m-%d %H:%M} to {stop:%m-%d %H:%M}",
            "last_night": {"stats": stats, "habits": tags.get(night, "not logged"),
                           "half_hour_profile": half_hour_profile(data, span, stage_rows)},
            "recent_nights": [{"night": n, **hist[n], "habits": tags.get(n, "not logged")}
                              for n in sorted(hist)[-HISTORY_NIGHTS:]],
            "previous_reviews": past_reviews(q, night),
        }
        if a.dry_run:
            print(json.dumps(payload, indent=1, default=str)); return
        save_stats(w, night, stats)
        review, model = ask_claude(payload)
        items = to_items(review, night, model)
        save_review(w, night, items, now)
        path = write_markdown(night, items)
        print(f"[review] saved for night {night} -> Grafana 'Last night' and {path}")
        for k, t in items: print(f"{k}: {t}")

if __name__ == "__main__":
    main()

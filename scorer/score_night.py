"""Score last night and publish the summary to sleep/summary/night.
Run from cron each morning, e.g.  0 10 * * *  cd ~/sleep-monitor/scorer && python score_night.py
Personal trend number only. Not a medical assessment."""
import os, json, datetime as dt
import numpy as np, pandas as pd
import paho.mqtt.client as mqtt
from influxdb_client import InfluxDBClient

URL, TOKEN, ORG, BUCKET = "http://localhost:8086", os.environ["INFLUX_TOKEN"], "home", "sleep"
EPOCH = "30s"

def window(today=None):
    """Night = 21:00 yesterday to 11:00 today (local). Replace with session start/stop events later."""
    today = today or dt.date.today()
    start = dt.datetime.combine(today - dt.timedelta(days=1), dt.time(21, 0)).astimezone()
    return start, start + dt.timedelta(hours=14), (today - dt.timedelta(days=1)).isoformat()

def series(q, start, stop, measurement, field, device=None, agg="mean"):
    dev = f'|> filter(fn: (r) => r.device == "{device}")' if device else ""
    flux = f'''from(bucket:"{BUCKET}") |> range(start:{start.isoformat()}, stop:{stop.isoformat()})
      |> filter(fn:(r) => r._measurement == "{measurement}" and r._field == "{field}") {dev}
      |> aggregateWindow(every:{EPOCH}, fn:{agg}, createEmpty:true)'''
    df = q.query_data_frame(flux)
    if isinstance(df, list): df = pd.concat(df) if df else pd.DataFrame()
    if df.empty: return pd.Series(dtype=float)
    return df.set_index("_time")["_value"].astype(float)

def night_tags(q, night, start, stop):
    """Habits logged in the form for this night (latest submission wins)."""
    flux = f'''from(bucket:"{BUCKET}") |> range(start:{(start - dt.timedelta(hours=12)).isoformat()}, stop:{stop.isoformat()})
      |> filter(fn:(r) => r._measurement == "tags" and r.device == "notes")
      |> pivot(rowKey:["_time"], columnKey:["_field"], valueColumn:"_value")'''
    df = q.query_data_frame(flux)
    if isinstance(df, list): df = pd.concat(df) if df else pd.DataFrame()
    if df.empty or "night" not in df: return {}
    df = df[df["night"] == night].sort_values("_time")
    if df.empty: return {}
    row = df.iloc[-1]
    skip = {"result", "table", "_start", "_stop", "_time", "_measurement", "room", "device", "host", "topic", "night", "note"}
    return {f"tag_{k}": float(v) for k, v in row.items() if k not in skip and pd.notna(v) and isinstance(v, (int, float, np.number))}

def oxygen_metrics(spo2):
    """ODI3: dips of >= 3 points below the rolling 5-min median baseline, per hour of valid data.
    T90: minutes below 90%. Computed on 30 s epochs of the per-epoch minimum, so it undercounts very short dips."""
    s = spo2.dropna()
    if len(s) < 60: return {}
    base = s.rolling(10, min_periods=4).median().shift(1)
    dip = (base - s) >= 3
    events = int((dip & ~dip.shift(1, fill_value=False)).sum())
    hours = len(s) * 0.5 / 60
    return {"spo2_mean": round(float(s.mean()), 2), "spo2_min": float(s.min()),
            "odi3_per_h": round(events / hours, 2), "t90_min": float((s < 90).sum() * 0.5)}

def mean_or_none(x, nd=2):
    return round(float(x.mean()), nd) if x.notna().any() else None

def lin(x, lo, hi):
    """Map x to 0..100: lo -> 0, hi -> 100 (works for descending too)."""
    if x is None or np.isnan(x): return np.nan
    return float(np.clip((x - lo) / (hi - lo) * 100, 0, 100))

def main():
    start, stop, night = window()
    with InfluxDBClient(url=URL, token=TOKEN, org=ORG) as c:
        q = c.query_api()
        act   = series(q, start, stop, "motion", "activity", "wrist", "max")
        hr    = series(q, start, stop, "spo2", "hr_bpm", "wrist")
        spo2  = series(q, start, stop, "spo2", "spo2", "wrist", "min")
        conf  = series(q, start, stop, "spo2", "confidence", "wrist", "min")
        snore = series(q, start, stop, "audio", "snore", "bedside", "max")
        room  = series(q, start, stop, "env", "temp_c", "bedside")
        rh    = series(q, start, stop, "env", "rh", "bedside")
        co2   = series(q, start, stop, "env", "co2_ppm", "air")
        pm25  = series(q, start, stop, "pm", "pm2_5", "air")
        voc   = series(q, start, stop, "env", "voc_index", "air")
        light = series(q, start, stop, "light", "lux", "radar")
        noise = series(q, start, stop, "audio", "rms_db", "bedside")
        breath= series(q, start, stop, "vitals", "breath_rpm", "radar")
        skin  = series(q, start, stop, "skin_temp", "temp_c", "wrist")
        tags  = night_tags(q, night, start, stop)

    if act.dropna().empty:
        print("No wrist data for", night); return

    # 1. Asleep/awake per epoch: low movement + HR below evening baseline (simple actigraphy rule)
    present = act.notna()
    still = act.fillna(1).rolling(5, center=True, min_periods=1).max() < 0.02  # tune threshold to your sensor
    hr_base = hr.dropna().iloc[:40].median() if hr.notna().sum() > 40 else np.nan
    calm = (hr < hr_base) if not np.isnan(hr_base) else pd.Series(True, index=act.index)
    asleep = (still & calm.reindex(act.index, fill_value=True)) & present

    in_bed = present.sum() * 0.5 / 60                      # hours
    tst = asleep.sum() * 0.5 / 60                          # total sleep time, hours
    eff = 100 * tst / in_bed if in_bed else np.nan
    bursts = ((~still) & still.shift(1, fill_value=True) & present).sum()
    bursts_per_h = bursts / in_bed if in_bed else np.nan

    good = spo2.where(conf.reindex(spo2.index) >= 80) .where(still.reindex(spo2.index, fill_value=False))
    min_below_90 = (good < 90).sum() * 0.5
    snore_min = snore.fillna(0).sum() * 0.5

    s = {
        "duration": lin(tst, 5, 7),
        "efficiency": lin(eff, 70, 90),
        "stages": np.nan,                                  # filled by EEG staging (YASA) when available
        "oxygen": lin(min_below_90, 10, 0),
        "restlessness": lin(bursts_per_h, 20, 5),
        "snoring": lin(snore_min, 60, 5),
    }
    w = {"duration": .25, "efficiency": .20, "stages": .20, "oxygen": .15, "restlessness": .10, "snoring": .10}
    used = {k: v for k, v in s.items() if not np.isnan(v)}
    score = sum(w[k] * v for k, v in used.items()) / sum(w[k] for k in used)  # re-weight missing parts

    summary = {
        "ts": int(stop.timestamp() * 1000), "night": night, "score": round(score, 1),
        "tst_h": round(tst, 2), "efficiency_pct": round(eff, 1), "bursts_per_h": round(bursts_per_h, 1),
        "snore_min": float(snore_min),
        **oxygen_metrics(good),
        "room_temp_mean": mean_or_none(room), "room_rh_mean": mean_or_none(rh),
        "co2_mean": mean_or_none(co2, 0), "co2_max": float(co2.max()) if co2.notna().any() else None,
        "pm2_5_mean": mean_or_none(pm25, 1), "voc_mean": mean_or_none(voc, 0),
        "light_mean": mean_or_none(light), "noise_db_mean": mean_or_none(noise, 1),
        "breath_rpm_mean": mean_or_none(breath, 1),
        "skin_temp_mean": mean_or_none(skin),
        "hr_rest": float(hr.quantile(0.05)) if hr.notna().any() else None,
        **{f"sub_{k}": round(v, 1) for k, v in used.items()},
        **tags,
    }
    summary = {k: v for k, v in summary.items() if v is not None}
    m = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    m.username_pw_set(os.environ.get("MQTT_USER", "sleep"), os.environ.get("MQTT_PASSWORD", ""))
    m.connect(os.environ.get("MQTT_HOST", "localhost"), 1883); m.loop_start()
    m.publish("sleep/summary/night", json.dumps(summary), qos=1).wait_for_publish()
    m.loop_stop()
    print(json.dumps(summary, indent=2))

if __name__ == "__main__":
    main()

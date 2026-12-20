"""What works for my sleep? Compares nights with vs. without each habit, and across
room-temperature / humidity / CO2 bands, for oxygen and sleep outcomes.
Run weekly:  INFLUX_TOKEN=... python what_works.py  -> prints a report and writes reports/what_works_<date>.md
Needs ~20+ scored nights to say anything; treat differences with n < 5 per group as noise.
Correlation, not proof: change one habit at a time for a week to test it."""
import os, datetime as dt, pathlib
import numpy as np, pandas as pd
from scipy.stats import mannwhitneyu
from influxdb_client import InfluxDBClient

OUTCOMES = {  # column: (label, higher_is_better)
    "score": ("Sleep score", True), "spo2_mean": ("Mean SpO2 %", True), "odi3_per_h": ("ODI3 dips/h", False),
    "t90_min": ("Min under 90%", False), "snore_min": ("Snore min", False), "tst_h": ("Sleep h", True),
    "efficiency_pct": ("Efficiency %", True), "hr_rest": ("Resting HR", False),
}
BANDS = {  # environment column: bin edges
    "room_temp_mean": [0, 17, 18, 19, 20, 21, 22, 23, 50],
    "room_rh_mean":   [0, 30, 40, 50, 60, 100],
    "co2_max":        [0, 800, 1000, 1400, 2000, 10000],
    "light_mean":     [0, 1, 5, 20, 1e6],
    "pm2_5_mean":     [0, 5, 12, 35, 1000],
    "voc_mean":       [0, 100, 150, 250, 500],
    "noise_db_mean":  [0, 30, 35, 40, 45, 120],
}

def load():
    flux = '''from(bucket:"sleep") |> range(start:-365d)
      |> filter(fn:(r) => r._measurement == "night_summary")
      |> pivot(rowKey:["_time","night"], columnKey:["_field"], valueColumn:"_value")'''
    with InfluxDBClient(url="http://localhost:8086", token=os.environ["INFLUX_TOKEN"], org="home") as c:
        df = c.query_api().query_data_frame(flux)
    if isinstance(df, list): df = pd.concat(df)
    return df.drop_duplicates("night", keep="last").set_index("night").sort_index()

def fmt(x): return "–" if pd.isna(x) else f"{x:.1f}"

def habit_table(df):
    rows = []
    for tag in [c for c in df if c.startswith("tag_")]:
        vals = df[tag].dropna()
        if vals.nunique() < 2: continue
        on = df[tag] > 0 if set(vals.unique()) <= {0, 1} else df[tag] > vals.median()
        for col, (label, up) in OUTCOMES.items():
            if col not in df: continue
            a, b = df.loc[on, col].dropna(), df.loc[~on, col].dropna()
            if len(a) < 3 or len(b) < 3: continue
            p = mannwhitneyu(a, b).pvalue
            diff = a.mean() - b.mean()
            better = (diff > 0) == up
            rows.append((tag[4:], label, len(a), len(b), a.mean(), b.mean(), diff, p,
                         ("better" if better else "worse") + ("" if p < 0.1 else " (weak)")))
    return pd.DataFrame(rows, columns=["habit", "outcome", "n with", "n without", "with", "without", "diff", "p", "verdict"])

def band_table(df):
    out = []
    for env, edges in BANDS.items():
        if env not in df or df[env].isna().all(): continue
        g = df.groupby(pd.cut(df[env], edges), observed=True)
        t = g[[c for c in OUTCOMES if c in df]].mean()
        t.insert(0, "nights", g.size())
        out.append((env, t))
    return out

def main():
    df = load()
    lines = [f"# What works — {len(df)} nights, {df.index.min()} to {df.index.max()}\n"]
    h = habit_table(df)
    if not h.empty:
        lines.append("## Habits (with vs. without)\n")
        lines.append("| Habit | Outcome | n with | n without | With | Without | Diff | p | Verdict |\n|---|---|---|---|---|---|---|---|---|")
        for r in h.sort_values("p").itertuples(index=False):
            lines.append(f"| {r[0]} | {r[1]} | {r[2]} | {r[3]} | {fmt(r[4])} | {fmt(r[5])} | {r[6]:+.1f} | {r[7]:.2f} | {r[8]} |")
    for env, t in band_table(df):
        lines.append(f"\n## By {env}\n")
        cols = list(t.columns)
        lines.append("| Band | " + " | ".join(cols) + " |\n|" + "---|" * (len(cols) + 1))
        for band, r in t.iterrows():
            lines.append(f"| {band} | " + " | ".join(fmt(v) if c != "nights" else str(int(v)) for c, v in r.items()) + " |")
    if "co2_max" in df and "odi3_per_h" in df:
        rho = df[[c for c in ["co2_max", "room_temp_mean", "room_rh_mean", "pm2_5_mean", "voc_mean", "light_mean", "noise_db_mean", "odi3_per_h", "spo2_mean", "score"] if c in df]].corr(method="spearman")
        lines.append("\n## Rank correlations\n\n```\n" + rho.round(2).to_string() + "\n```")
    report = "\n".join(lines)
    print(report)
    out = pathlib.Path("reports"); out.mkdir(exist_ok=True)
    (out / f"what_works_{dt.date.today()}.md").write_text(report)

if __name__ == "__main__":
    main()

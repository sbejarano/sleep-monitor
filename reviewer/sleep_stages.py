"""Sleep-stage estimate from the MR60BHA2 radar (breathing, heart rate, motion, presence).

Each minute of the night gets one of: AWAY (not in bed), AWAKE, LIGHT (light or REM sleep), DEEP.
It is a fixed rule set, so the same data always gives the same answer. It is NOT a sleep study:
only EEG can see real sleep stages. The rules follow what deep (N3) sleep looks like on a body:
very regular breathing, the night's lowest and steadiest heart rate, and no movement. REM looks like
light sleep here (irregular breathing, higher heart rate), so the two are reported together.

Every threshold lives in DEFAULTS below and can be overridden without rebuilding by editing
reviewer/stage_config.json on the Pi (mounted into the container). When the EEG runs, compare its
stages with the CSV this writes (reviews/stages-<night>.csv) and tune those numbers.
"""
import json, os, statistics

AWAY, AWAKE, LIGHT, DEEP = 0, 1, 2, 3
NAMES = {AWAY: "away", AWAKE: "awake", LIGHT: "light/REM", DEEP: "deep"}

DEFAULTS = {
    # --- cleaning the radar numbers ---
    "breath_valid": [8, 30],          # breaths/min outside this = artifact (the radar sometimes says 5)
    "hr_valid": [40, 105],            # bpm outside this = artifact (the radar sometimes says 118)
    "breath_outlier_rpm": 6,          # a minute further than this from the 15-min rolling median is dropped
    "hr_outlier_bpm": 20,
    "min_samples_per_min": 10,        # seconds with a value needed for a minute to count
    "fill_gap_min": 5,                # missing breathing while lying still is filled from the last value for up
                                      # to this many minutes (the sketch drops a value unchanged for 60 s, which
                                      # is exactly what very steady breathing looks like)
    # --- movement ---
    "move_factor": 4.0,               # minute's peak motion > this x the night's typical (median) = movement
    "wake_move_minutes": 2,           # movement in at least this many of 3 minutes in a row = awake
    "wake_hr_above_median": 12,       # heart rate this far above the night's sleeping median = awake
    # --- falling asleep ---
    "onset_still_min": 10,            # sleep starts at the first stretch of this many still minutes in bed
    # --- deep sleep ---
    "deep_window_min": 7,             # centred window used to judge regularity
    "deep_breath_cv_max": 0.06,       # breathing-rate SD / mean in the window at or below this
    "deep_hr_sd_max": 2.5,            # heart-rate SD (bpm) in the window at or below this
    "deep_hr_pctl_max": 50,           # heart rate at or below this percentile of the night's sleeping HR
    "deep_still_margin_min": 3,       # no movement within this many minutes either side
    "deep_min_run": 5,                # shorter deep stretches are counted as light
    "deep_min_window_coverage": 0.6,  # share of the window that needs a breathing value
    # --- reporting ---
    "awakening_min": 2,               # awake/away stretch of at least this long after sleep onset = one awakening
    "min_coverage_pct": 40,           # fewer in-bed minutes with breathing data than this = no stages that night
}


def load_config(path=None):
    cfg = dict(DEFAULTS)
    path = path or os.environ.get("STAGE_CONFIG", "/app/stage_config.json")
    if path and os.path.isfile(path):
        with open(path) as f:
            user = json.load(f)
        cfg.update({k: v for k, v in user.items() if k in DEFAULTS})
    return cfg


def _pct(vals, p):
    if not vals: return None
    s = sorted(vals); k = (len(s) - 1) * p / 100
    lo, hi = int(k), min(int(k) + 1, len(s) - 1)
    return s[lo] + (s[hi] - s[lo]) * (k - lo)


def _rolling_clean(vals, max_dev, half=7):
    """Drop values further than max_dev from the median of the valid values within +-half minutes."""
    out = list(vals)
    for i, v in enumerate(vals):
        if v is None: continue
        nb = [x for x in vals[max(0, i - half): i + half + 1] if x is not None]
        if len(nb) >= 3 and abs(v - statistics.median(nb)) > max_dev:
            out[i] = None
    return out


def _runs(labels):
    """[(value, start_index, length)]"""
    runs, i = [], 0
    while i < len(labels):
        j = i
        while j < len(labels) and labels[j] == labels[i]: j += 1
        runs.append((labels[i], i, j - i)); i = j
    return runs


def classify(minutes, cfg=None):
    """minutes: list of dicts sorted by time, one per minute:
         t, present (0-1 share of the minute), br, br_n, hr, hr_n, mot (peak motion in the minute, may be None)
    Returns (rows, stats). rows = minutes with the derived features and 'stage' added."""
    cfg = cfg or load_config()
    n = len(minutes)
    if n == 0 or not any((m.get("present") or 0) >= 0.5 for m in minutes):
        return [], {}
    in_bed = [(m.get("present") or 0) >= 0.5 for m in minutes]
    nmin = cfg["min_samples_per_min"]

    def clean(key, nkey, valid, dev):
        v = [m.get(key) if (in_bed[i] and m.get(key) is not None and (m.get(nkey) or 0) >= nmin
                            and valid[0] <= m[key] <= valid[1]) else None
             for i, m in enumerate(minutes)]
        return _rolling_clean(v, dev)

    br = clean("br", "br_n", cfg["breath_valid"], cfg["breath_outlier_rpm"])
    hr = clean("hr", "hr_n", cfg["hr_valid"], cfg["hr_outlier_bpm"])

    # Movement, relative to this night's typical motion (the motion number has no fixed unit)
    mot = [m.get("mot") if in_bed[i] else None for i, m in enumerate(minutes)]
    mv = [x for x in mot if x is not None]
    base = statistics.median(mv) if len(mv) >= 20 else None
    move = [bool(base and x is not None and x > cfg["move_factor"] * max(base, 1e-6)) for x in mot]

    # Fill short breathing gaps while still (see fill_gap_min)
    last, gap = None, 0
    br_f = list(br)
    for i in range(n):
        if br[i] is not None:
            last, gap = br[i], 0
        elif in_bed[i] and not move[i] and last is not None and gap < cfg["fill_gap_min"]:
            br_f[i] = last; gap += 1
        else:
            last = None          # moved, left the bed or gap too long: stop filling until a fresh value

    # Awake: repeated movement, or heart rate well above the night's sleeping level
    hr_all = [x for x in hr if x is not None]
    hr_med = statistics.median(hr_all) if len(hr_all) >= 20 else None
    wake = [False] * n
    for i in range(n):
        if not in_bed[i]: continue
        w = move[max(0, i - 1): i + 2]
        if move[i] and sum(w) >= cfg["wake_move_minutes"]: wake[i] = True
        if hr_med is not None and hr[i] is not None and hr[i] > hr_med + cfg["wake_hr_above_median"]: wake[i] = True

    # Sleep onset: first run of onset_still_min in-bed, still minutes
    onset, k = None, cfg["onset_still_min"]
    for i in range(n - k + 1):
        if all(in_bed[j] and not move[j] and not wake[j] for j in range(i, i + k)):
            onset = i; break

    # Deep criteria (centred window)
    half = cfg["deep_window_min"] // 2
    asleep_hr = [hr[i] for i in range(n) if hr[i] is not None and in_bed[i] and not wake[i] and onset is not None and i >= onset]
    hr_cut = _pct(asleep_hr, cfg["deep_hr_pctl_max"]) if len(asleep_hr) >= 20 else None
    m_marg = cfg["deep_still_margin_min"]
    rows, stage = [], []
    for i in range(n):
        a, b = max(0, i - half), min(n, i + half + 1)
        wb = [x for x in br_f[a:b] if x is not None]
        wh = [x for x in hr[a:b] if x is not None]
        cv = statistics.pstdev(wb) / statistics.mean(wb) if len(wb) >= 3 else None
        hsd = statistics.pstdev(wh) if len(wh) >= 3 else None
        if not in_bed[i]: s = AWAY
        elif onset is None or i < onset or wake[i]: s = AWAKE
        else:
            still = not any(move[max(0, i - m_marg): i + m_marg + 1])
            cover = len(wb) >= cfg["deep_min_window_coverage"] * (b - a)
            reg = cv is not None and cv <= cfg["deep_breath_cv_max"]
            hr_ok = (hsd is None or hsd <= cfg["deep_hr_sd_max"]) and \
                    (hr_cut is None or hr[i] is None or hr[i] <= hr_cut)
            s = DEEP if (still and cover and reg and hr_ok) else LIGHT
        stage.append(s)
        rows.append({**minutes[i], "in_bed": int(in_bed[i]), "br_clean": br_f[i], "hr_clean": hr[i],
                     "move": int(move[i]), "breath_cv": None if cv is None else round(cv, 4),
                     "hr_sd": None if hsd is None else round(hsd, 2)})

    # Short deep stretches -> light
    for v, s0, ln in _runs(stage):
        if v == DEEP and ln < cfg["deep_min_run"]:
            for j in range(s0, s0 + ln): stage[j] = LIGHT
    for r, s in zip(rows, stage): r["stage"] = s

    stats = summarize(rows, onset, cfg)
    stats["stage_motion_data"] = int(base is not None)
    if stats.get("stage_coverage_pct", 0) < cfg["min_coverage_pct"]:   # too little radar data to judge
        return [], {k: stats[k] for k in ("stage_in_bed_min", "stage_coverage_pct", "stage_motion_data")}
    return rows, stats


def summarize(rows, onset, cfg):
    st = [r["stage"] for r in rows]
    bed_idx = [i for i, r in enumerate(rows) if r["in_bed"]]
    if not bed_idx: return {}
    first, last_bed = bed_idx[0], bed_idx[-1]
    out = {"stage_in_bed_min": sum(r["in_bed"] for r in rows[first:last_bed + 1])}
    with_br = sum(1 for r in rows if r["in_bed"] and r["br_clean"] is not None)
    out["stage_coverage_pct"] = round(100 * with_br / max(1, len(bed_idx)))
    if onset is None:
        out["sleep_onset_min"] = None
        return out
    sleep_idx = [i for i, s in enumerate(st) if s in (LIGHT, DEEP)]
    final = sleep_idx[-1] if sleep_idx else onset
    seg = st[onset:final + 1]
    out["sleep_onset_min"] = onset - first
    out["asleep_min"] = sum(s in (LIGHT, DEEP) for s in seg)
    out["deep_min"] = seg.count(DEEP)
    out["light_rem_min"] = seg.count(LIGHT)
    out["waso_min"] = sum(s in (AWAKE, AWAY) for s in seg)          # awake after first falling asleep
    out["awakenings"] = sum(1 for v, _, ln in _runs([s in (AWAKE, AWAY) for s in seg])
                            if v and ln >= cfg["awakening_min"])
    span = last_bed - first + 1
    out["sleep_eff_pct"] = round(100 * out["asleep_min"] / span) if span else None
    out["deep_pct"] = round(100 * out["deep_min"] / out["asleep_min"]) if out["asleep_min"] else None
    deep_idx = [i for i, s in enumerate(st) if s == DEEP]
    out["time_to_deep_min"] = (deep_idx[0] - first) if deep_idx else None
    if deep_idx and out["asleep_min"]:
        mid = onset + (final - onset) // 2
        out["deep_first_half_pct"] = round(100 * sum(i <= mid for i in deep_idx) / len(deep_idx))
    out["sleep_start"] = rows[onset]["t"].astimezone().strftime("%H:%M")
    out["sleep_end"] = rows[final]["t"].astimezone().strftime("%H:%M")
    return out


def hypnogram_text(rows, step=10):
    """Compact text view for the terminal: one character per `step` minutes (most common stage)."""
    ch = {AWAY: " ", AWAKE: "W", LIGHT: "-", DEEP: "#"}
    out = []
    for i in range(0, len(rows), step):
        seg = [r["stage"] for r in rows[i:i + step]]
        out.append(ch[max(set(seg), key=seg.count)])
    t0 = rows[0]["t"].astimezone().strftime("%H:%M") if rows else ""
    return f"{t0} |{''.join(out)}|  (W awake, - light/REM, # deep, blank away; 1 char = {step} min)"


CSV_COLS = ["t", "stage", "in_bed", "present", "br", "br_n", "br_clean", "hr", "hr_n", "hr_clean", "mot",
            "move", "breath_cv", "hr_sd"]


def write_csv(rows, path):
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w") as f:
        f.write(",".join(CSV_COLS) + "\n")
        for r in rows:
            vals = []
            for c in CSV_COLS:
                v = r.get(c)
                if c == "t": v = v.astimezone().strftime("%Y-%m-%d %H:%M")
                elif c == "stage": v = NAMES[v]
                vals.append("" if v is None else str(round(v, 3) if isinstance(v, float) else v))
            f.write(",".join(vals) + "\n")

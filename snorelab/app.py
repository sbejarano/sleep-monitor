"""Snore lab: learn YOUR snoring from labeled sounds.

The mic board POSTs every sound event to /event: a fingerprint (32 bands x 186 steps, always) plus 3 s of
mu-law audio (only while collecting). Here:
  - events while the radar says you are away are labeled "other" automatically (audio is not kept),
  - other clips wait on the labeling page (http://<pi>:8090) until you label them; the audio file is deleted
    as soon as a clip is labeled, and unlabeled audio is deleted after KEEP_UNLABELED_DAYS,
  - "Train" fits a small classifier on the labeled fingerprints (scikit-learn, runs in seconds on the Pi),
  - once trained, every in-bed event is scored and published to MQTT sleep/bedroom/snoreml/snore
    {"snore": 0/1, "prob": 0-1, "peak_db", "ts"} -> Telegraf -> InfluxDB (measurement "snore", device "snoreml").
Collecting on/off is a retained MQTT message (sleeplab/mics/collect) that the mic board follows.
"""
import io, json, os, sqlite3, threading, time, wave
import datetime as dt

import joblib
import numpy as np
from flask import Flask, abort, jsonify, render_template, request, send_file
import paho.mqtt.client as mqtt

import features as F

DATA = os.environ.get("DATA_DIR", "/data")
DB = os.path.join(DATA, "snorelab.db")
CLIPS = os.path.join(DATA, "clips")
MODEL = os.path.join(DATA, "model.joblib")
MODEL_META = os.path.join(DATA, "model.json")
KEEP_UNLABELED_DAYS = int(os.environ.get("KEEP_UNLABELED_DAYS", "7"))
THRESHOLD = float(os.environ.get("SNORE_THRESHOLD", "0.5"))
MIN_PER_CLASS = 20
LABELS = ("snore", "breathing", "other")
os.makedirs(CLIPS, exist_ok=True)

app = Flask(__name__)
lock = threading.Lock()


# ---------- storage ----------
def db():
    c = sqlite3.connect(DB, timeout=10)
    c.row_factory = sqlite3.Row
    return c


with db() as c:
    c.execute("""CREATE TABLE IF NOT EXISTS events (
        id INTEGER PRIMARY KEY, ts INTEGER, received INTEGER, dur INTEGER, peak REAL, low REAL, floor REAL,
        rule INTEGER, bed INTEGER, radar INTEGER, mels INTEGER, frames INTEGER, mel BLOB,
        audio TEXT, label TEXT, label_src TEXT, labeled_at INTEGER, prob REAL)""")
    c.execute("CREATE INDEX IF NOT EXISTS ev_ts ON events(ts)")
    c.execute("CREATE TABLE IF NOT EXISTS settings (k TEXT PRIMARY KEY, v TEXT)")


def setting(k, default=None):
    with db() as c:
        r = c.execute("SELECT v FROM settings WHERE k=?", (k,)).fetchone()
    return r["v"] if r else default


def set_setting(k, v):
    with db() as c:
        c.execute("INSERT OR REPLACE INTO settings VALUES (?, ?)", (k, str(v)))


def cleanup():
    """Unlabeled audio older than KEEP_UNLABELED_DAYS is deleted (the fingerprint row goes too)."""
    cutoff = int((time.time() - KEEP_UNLABELED_DAYS * 86400) * 1000)
    with db() as c:
        old = c.execute("SELECT id, audio FROM events WHERE label IS NULL AND received < ?", (cutoff,)).fetchall()
        for r in old:
            if r["audio"]:
                try: os.remove(os.path.join(CLIPS, r["audio"]))
                except FileNotFoundError: pass
        c.execute("DELETE FROM events WHERE label IS NULL AND received < ?", (cutoff,))


def drop_audio(c, row_id):
    r = c.execute("SELECT audio FROM events WHERE id=?", (row_id,)).fetchone()
    if r and r["audio"]:
        try: os.remove(os.path.join(CLIPS, r["audio"]))
        except FileNotFoundError: pass
        c.execute("UPDATE events SET audio=NULL WHERE id=?", (row_id,))


# ---------- MQTT ----------
mq = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="snorelab")
mq.username_pw_set(os.environ.get("MQTT_USER", "sleep"), os.environ.get("MQTT_PASSWORD", ""))
try:
    mq.connect_async(os.environ.get("MQTT_HOST", "mosquitto"), 1883, 30)
    mq.loop_start()
except Exception as e:  # the lab still works for labeling without MQTT
    print("[mqtt] not connected:", e, flush=True)


def publish_collect(on: bool):
    mq.publish("sleeplab/mics/collect", "1" if on else "0", qos=1, retain=True)
    set_setting("collect", 1 if on else 0)


# ---------- model ----------
_model = None


def load_model():
    global _model
    if _model is None and os.path.exists(MODEL):
        _model = joblib.load(MODEL)
    return _model


def model_meta():
    try:
        return json.load(open(MODEL_META))
    except Exception:
        return None


def row_features(r):
    mel = F.mel_db(r["mel"], r["mels"], r["frames"])
    return F.features(mel, {"dur": r["dur"], "low": r["low"], "peak": r["peak"], "floor": r["floor"]})


def train():
    from sklearn.ensemble import HistGradientBoostingClassifier
    from sklearn.model_selection import StratifiedKFold, cross_val_predict
    with db() as c:
        rows = c.execute("SELECT * FROM events WHERE label IS NOT NULL").fetchall()
    y = np.array([1 if r["label"] == "snore" else 0 for r in rows])
    n_pos, n_neg = int(y.sum()), int(len(y) - y.sum())
    if n_pos < MIN_PER_CLASS or n_neg < MIN_PER_CLASS:
        return {"ok": False, "error": f"Need at least {MIN_PER_CLASS} snores and {MIN_PER_CLASS} other sounds "
                                      f"(have {n_pos} and {n_neg})."}
    X = np.stack([row_features(r) for r in rows])
    # Your own labels count more than the automatic "away" ones (there are many of those).
    w = np.array([1.0 if r["label_src"] == "you" else 0.5 for r in rows])
    w *= np.where(y == 1, len(y) / (2 * n_pos), len(y) / (2 * n_neg))
    clf = HistGradientBoostingClassifier(max_iter=200, learning_rate=0.08, max_leaf_nodes=15,
                                         l2_regularization=1.0, random_state=0)
    folds = min(5, n_pos, n_neg)
    p = cross_val_predict(clf, X, y, cv=StratifiedKFold(folds, shuffle=True, random_state=0),
                          method="predict_proba", params={"sample_weight": w})[:, 1]
    pred = p >= THRESHOLD
    tp, fp = int((pred & (y == 1)).sum()), int((pred & (y == 0)).sum())
    fn, tn = int((~pred & (y == 1)).sum()), int((~pred & (y == 0)).sum())
    you = np.array([r["label_src"] == "you" for r in rows])
    fp_you = int((pred & (y == 0) & you).sum())
    clf.fit(X, y, sample_weight=w)
    joblib.dump(clf, MODEL)
    meta = {"trained_at": dt.datetime.now().astimezone().strftime("%Y-%m-%d %H:%M"), "snores": n_pos, "others": n_neg,
            "precision": round(tp / max(tp + fp, 1), 3), "recall": round(tp / max(tp + fn, 1), 3),
            "tp": tp, "fp": fp, "fn": fn, "tn": tn, "fp_your_labels": fp_you, "threshold": THRESHOLD}
    json.dump(meta, open(MODEL_META, "w"))
    global _model
    _model = clf
    return {"ok": True, **meta}


# ---------- routes ----------
@app.post("/event")
def event():
    a = request.args
    try:
        mels, frames, rate = int(a["mels"]), int(a["frames"]), int(a.get("rate", 8000))
        has_audio = int(a.get("audio", 0)) == 1
        meta = dict(ts=int(a["ts"]), dur=int(a["dur"]), peak=float(a["peak"]), low=float(a["low"]),
                    floor=float(a.get("floor", 0)), rule=int(a["rule"]), bed=int(a["bed"]), radar=int(a["radar"]))
    except (KeyError, ValueError):
        abort(400, "bad parameters")
    body = request.get_data()
    mb = mels * frames
    n_audio = rate * 3
    if len(body) != mb + (n_audio if has_audio else 0) or not (0 < mb <= 64 * 1024):
        abort(400, f"body is {len(body)} bytes, expected {mb + (n_audio if has_audio else 0)}")
    mel = body[:mb]
    away = meta["radar"] == 0 and meta["bed"] == 0
    label, src, audio_name = (("other", "auto", None) if away else (None, None, None))
    if has_audio and not away:
        x = F.mu_decode(body[mb:])
        x = x / max(float(np.abs(x).max()), 1e-6) * 0.9                 # louder for listening
        audio_name = f"{meta['ts']}.wav"
        with wave.open(os.path.join(CLIPS, audio_name), "wb") as w:
            w.setnchannels(1); w.setsampwidth(2); w.setframerate(rate)
            w.writeframes((x * 32767).astype("<i2").tobytes())
    prob = None
    m = load_model()
    if m is not None:
        row = {"mel": mel, "mels": mels, "frames": frames, **meta}
        prob = float(m.predict_proba(row_features(row)[None, :])[0, 1])
        if meta["bed"] >= 1:                                           # counts only in bed, lights out
            mq.publish("sleep/bedroom/snoreml/snore", json.dumps(
                {"snore": 1 if prob >= THRESHOLD else 0, "prob": round(prob, 3), "peak_db": meta["peak"], "ts": meta["ts"]}))
    with lock, db() as c:
        c.execute("""INSERT INTO events (ts, received, dur, peak, low, floor, rule, bed, radar, mels, frames, mel, audio,
                     label, label_src, labeled_at, prob) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
                  (meta["ts"], int(time.time() * 1000), meta["dur"], meta["peak"], meta["low"], meta["floor"], meta["rule"],
                   meta["bed"], meta["radar"], mels, frames, mel, audio_name, label, src,
                   int(time.time() * 1000) if label else None, prob))
    return "ok"


def fmt_time(ms):
    return dt.datetime.fromtimestamp(ms / 1000).strftime("%a %H:%M:%S")


@app.get("/")
def page():
    cleanup()
    with db() as c:
        counts = {r["k"]: r["n"] for r in c.execute(
            "SELECT COALESCE(label,'unlabeled') || '|' || COALESCE(label_src,'') AS k, COUNT(*) AS n FROM events GROUP BY k")}
        queue = c.execute("""SELECT id, ts, dur, peak, floor, rule, bed, radar, prob FROM events
                             WHERE label IS NULL AND audio IS NOT NULL
                             ORDER BY (bed >= 1) DESC, ts DESC LIMIT 40""").fetchall()
        waiting = c.execute("SELECT COUNT(*) FROM events WHERE label IS NULL AND audio IS NOT NULL").fetchone()[0]
        recent = c.execute("""SELECT id, ts, label, peak FROM events WHERE label_src='you'
                              ORDER BY labeled_at DESC LIMIT 12""").fetchall()
    tally = {l: counts.get(f"{l}|you", 0) for l in LABELS}
    tally["auto"] = sum(v for k, v in counts.items() if k.endswith("|auto"))
    return render_template("index.html", tally=tally, waiting=waiting, fmt=fmt_time,
                           queue=queue, recent=recent, collect=setting("collect", "1") == "1",
                           meta=model_meta(), min_per_class=MIN_PER_CLASS, labels=LABELS)


@app.get("/clip/<int:eid>.wav")
def clip(eid):
    with db() as c:
        r = c.execute("SELECT audio FROM events WHERE id=?", (eid,)).fetchone()
    if not r or not r["audio"]:
        abort(404)
    return send_file(os.path.join(CLIPS, r["audio"]), mimetype="audio/wav")


@app.post("/label")
def label():
    j = request.get_json(force=True)
    eid, lab = int(j["id"]), j["label"]
    with lock, db() as c:
        if lab == "delete":
            drop_audio(c, eid)
            c.execute("DELETE FROM events WHERE id=?", (eid,))
        elif lab in LABELS:
            c.execute("UPDATE events SET label=?, label_src='you', labeled_at=? WHERE id=?", (lab, int(time.time() * 1000), eid))
            drop_audio(c, eid)                                          # audio is not kept once labeled
        else:
            abort(400)
    return jsonify(ok=True)


@app.post("/collect")
def collect():
    on = bool(request.get_json(force=True).get("on"))
    publish_collect(on)
    return jsonify(ok=True, collect=on)


@app.post("/train")
def train_route():
    with lock:
        return jsonify(train())


@app.get("/stats.json")
def stats():
    with db() as c:
        n = c.execute("SELECT label, label_src, COUNT(*) n FROM events GROUP BY label, label_src").fetchall()
    return jsonify(counts=[dict(r) for r in n], model=model_meta())


if __name__ == "__main__":
    app.run(host="0.0.0.0", port=8090, threaded=True)

"""Habit log: a phone-friendly form on the Pi (http://<pi-ip>:8080).
Fill it in before bed. Each submit publishes one JSON message to sleep/bedroom/notes/tags
with the night id (the date the night starts), which Telegraf stores and the scorer joins."""
import json, os, time, datetime as dt
from flask import Flask, render_template, request, redirect
import paho.mqtt.client as mqtt

app = Flask(__name__)
BOOL = ["alcohol", "caffeine_after_2pm", "late_meal", "exercise", "evening_screens",
        "nap", "nasal_strip", "mouth_tape", "melatonin", "stressful_day", "window_open", "fan_on"]
NUM = ["alcohol_drinks", "caffeine_mg", "last_meal_hours_before_bed", "exercise_min",
       "thermostat_c", "pillow_height_cm"]

def night_id(now=None):
    now = now or dt.datetime.now()
    d = now.date() if now.hour >= 12 else now.date() - dt.timedelta(days=1)
    return d.isoformat()

def publish(payload):
    c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    c.username_pw_set(os.environ["MQTT_USER"], os.environ["MQTT_PASSWORD"])
    c.connect(os.environ.get("MQTT_HOST", "mosquitto"), 1883); c.loop_start()
    c.publish("sleep/bedroom/notes/tags", json.dumps(payload), qos=1, retain=True).wait_for_publish()
    c.loop_stop(); c.disconnect()

@app.get("/")
def form():
    return render_template("form.html", night=night_id(), bools=BOOL, nums=NUM, saved=request.args.get("saved"))

@app.post("/")
def save():
    f = request.form
    p = {"ts": int(time.time() * 1000), "night": f.get("night") or night_id()}
    for k in BOOL:
        p[k] = 1 if f.get(k) else 0          # numbers, so InfluxDB/Grafana can average them
    for k in NUM:
        if f.get(k, "").strip():
            p[k] = float(f[k])
    if f.get("note", "").strip():
        p["note"] = f["note"].strip()[:200]
    publish(p)
    return redirect("/?saved=1")

if __name__ == "__main__":
    app.run(host="0.0.0.0", port=8080)

"""Shared MQTT helper for the bridge scripts."""
import json, os, time
import paho.mqtt.client as mqtt

def connect():
    c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"bridge-{os.getpid()}")
    c.username_pw_set(os.environ.get("MQTT_USER", "sleep"), os.environ.get("MQTT_PASSWORD", ""))
    c.connect(os.environ.get("MQTT_HOST", "localhost"), 1883, keepalive=30)
    c.loop_start()
    return c

def publish(client, topic, payload, qos=0):
    payload.setdefault("ts", int(time.time() * 1000))
    client.publish(topic, json.dumps(payload), qos=qos)

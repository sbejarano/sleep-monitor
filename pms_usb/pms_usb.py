"""PMS5003 particle sensor on the Pi's USB (through the USB-to-serial adapter that came with it).

Every 5 minutes (on the clock: :00, :05, ...): wake the sensor, let the fan run 30 s (datasheet settling time),
take 3 readings 2 s apart, publish the median, put it back to sleep. Sleep/wake use serial commands, so the
adapter's SET pin doesn't matter.

MQTT (same as the air node would send, so the Bedroom panels and the morning review just work):
  sleep/bedroom/air/pm    {"pm1", "pm2_5", "pm10"}  ug/m3, atmospheric values
  sleep/bedroom/air/diag  {"pms5003": 1 OK / 0 problem, "pms5003_err": 0 ok, 1 no port, 2 no data, 3 implausible}

Env: PMS_PORT (default "auto": tries /dev/serial/by-id/*, /dev/ttyUSB*, /dev/ttyACM* until one answers like a
PMS5003), MQTT_HOST, MQTT_USER, MQTT_PASSWORD, PMS_PERIOD_S (300), PMS_WARMUP_S (30).
"""
import glob, json, os, statistics, struct, time
import serial
import paho.mqtt.client as mqtt

PORT = os.environ.get("PMS_PORT", "auto")
PERIOD = int(os.environ.get("PMS_PERIOD_S", "300"))
WARMUP = int(os.environ.get("PMS_WARMUP_S", "30"))
TOPIC_PM, TOPIC_DIAG = "sleep/bedroom/air/pm", "sleep/bedroom/air/diag"
MAX_UG = 1000

def log(msg): print(time.strftime("%Y-%m-%d %H:%M:%S"), msg, flush=True)

# ---------- PMS5003 serial protocol (datasheet appendix B) ----------
def cmd(ser, c, hi=0, lo=0):
    f = bytes([0x42, 0x4D, c, hi, lo])
    ser.write(f + struct.pack(">H", sum(f)))
    ser.flush()

def passive(ser): cmd(ser, 0xE1, 0, 0)
def wake(ser):    cmd(ser, 0xE4, 0, 1)
def sleep_(ser):  cmd(ser, 0xE4, 0, 0)
def request(ser): cmd(ser, 0xE2, 0, 0)

def read_frame(ser, timeout=2.0):
    """Return (pm1, pm2_5, pm10) atmospheric values from the next valid 32-byte data frame, or None."""
    end = time.monotonic() + timeout
    buf = b""
    while time.monotonic() < end:
        buf += ser.read(64)
        while len(buf) >= 4:
            i = buf.find(b"\x42\x4d")
            if i < 0: buf = buf[-1:]; break
            buf = buf[i:]
            n = struct.unpack(">H", buf[2:4])[0]
            if n != 28:                       # command reply (length 4) or noise: skip this header
                buf = buf[2:]; continue
            if len(buf) < 32: break
            frame, buf = buf[:32], buf[32:]
            if sum(frame[:30]) & 0xFFFF != struct.unpack(">H", frame[30:32])[0]: continue
            w = struct.unpack(">13H", frame[4:30])
            return w[3], w[4], w[5]           # words 4-6 = PM1 / PM2.5 / PM10 "atmospheric environment"
    return None

def candidates():
    if PORT != "auto": return [PORT]
    seen, out = set(), []
    for p in sorted(glob.glob("/dev/serial/by-id/*")) + sorted(glob.glob("/dev/ttyUSB*")) + sorted(glob.glob("/dev/ttyACM*")):
        r = os.path.realpath(p)
        if r not in seen: seen.add(r); out.append(p)
    return out

def find_sensor():
    """Open each serial port and keep the first one that sends a valid PMS5003 frame."""
    for p in candidates():
        try:
            ser = serial.Serial(p, 9600, timeout=0.2)
        except Exception as e:
            log(f"[pms5003] {p}: can't open ({e})"); continue
        wake(ser); time.sleep(0.2); passive(ser); time.sleep(0.2); ser.reset_input_buffer()
        for _ in range(3):
            request(ser)
            if read_frame(ser, 2.0):
                log(f"[pms5003] found on {p}")
                return ser
        log(f"[pms5003] {p}: no PMS5003 data (not this port?)"); ser.close()
    return None

# ---------- MQTT ----------
def mqtt_connect():
    c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="pms5003-usb")
    c.username_pw_set(os.environ.get("MQTT_USER", "sleep"), os.environ.get("MQTT_PASSWORD", ""))
    c.connect_async(os.environ.get("MQTT_HOST", "localhost"), 1883, keepalive=60)
    c.loop_start()                            # reconnects on its own
    return c

def pub(c, topic, d):
    d["ts"] = int(time.time() * 1000)
    c.publish(topic, json.dumps(d), qos=1)

def health(c, ok, err, msg):
    pub(c, TOPIC_DIAG, {"pms5003": 1 if ok else 0, "pms5003_err": err})
    log(f"[pms5003] {'OK     ' if ok else 'PROBLEM'} {msg}")

def main():
    c = mqtt_connect()
    ser = None
    while True:
        if ser is None:
            ser = find_sensor()
            if ser is None:
                health(c, False, 1, "no PMS5003 found on any USB serial port: check the cable "
                                    "(ls /dev/ttyUSB* /dev/ttyACM*); retrying in 60 s")
                time.sleep(60); continue
            first = True                      # it has been awake since power-up: read now-ish
        else:
            first = False
            time.sleep(PERIOD - time.time() % PERIOD)   # next :00 / :05 / ...
        try:
            wake(ser); time.sleep(0.2); passive(ser)
            time.sleep(5 if first else WARMUP)
            vals = []
            for _ in range(3):
                ser.reset_input_buffer(); request(ser)
                r = read_frame(ser, 2.0)
                if r: vals.append(r)
                time.sleep(2)
            sleep_(ser)
        except (serial.SerialException, OSError) as e:
            health(c, False, 1, f"serial port lost ({e}): looking for it again")
            try: ser.close()
            except Exception: pass
            ser = None; time.sleep(10); continue
        if not vals:
            health(c, False, 2, "no data from the sensor: is the fan spinning? (adapter needs 5 V from the Pi's USB)")
            continue
        pm1, pm25, pm10 = (int(statistics.median(v[i] for v in vals)) for i in range(3))
        if pm10 > MAX_UG or not (pm1 <= pm25 <= pm10):
            health(c, False, 3, f"implausible: PM1 {pm1}, PM2.5 {pm25}, PM10 {pm10} ug/m3 (not sent)")
            continue
        pub(c, TOPIC_PM, {"pm1": pm1, "pm2_5": pm25, "pm10": pm10})
        band = "very clean" if pm25 < 5 else "fine" if pm25 < 15 else "elevated" if pm25 < 35 else "high"
        health(c, True, 0, f"PM1 {pm1}, PM2.5 {pm25} ({band}), PM10 {pm10} ug/m3 ({len(vals)}/3 reads)")

if __name__ == "__main__":
    main()

# Bring-up: Pi stack + first XIAO ESP32-S3 (before the sensors arrive)

Goal: a fake heartbeat made on the XIAO's core 0, sent over Wi-Fi/MQTT from core 1, stored in
InfluxDB and drawn in Grafana. When this works, every sensor later is "just" a new capture task.

```
XIAO S3 (core 0 fake data -> queue -> core 1 Wi-Fi/MQTT)
   -> Mosquitto :1883 -> Telegraf -> InfluxDB :8086 -> Grafana :3000      (all Docker on the Pi)
```

## Part 1: the Pi (about 20 minutes)

### 1.1 Check the OS
Open a terminal on the Pi and run:
```
uname -m
cat /etc/os-release | head -2
```
`uname -m` must print **aarch64**. If it prints `armv7l`, reflash the SD/NVMe with
**Raspberry Pi OS (64-bit)** from Raspberry Pi Imager; InfluxDB 2 has no 32-bit image.
Pi 4 or Pi 5 both work. Booting from the NVMe SSD is ideal (InfluxDB writes all night).

Update first: `sudo apt update && sudo apt full-upgrade -y && sudo reboot`

### 1.2 Give the Pi a fixed address
In your router, add a DHCP reservation for the Pi (find its IP with `hostname -I`).
The ESP32s connect to this IP, so it must not change.

### 1.3 Get the code onto the Pi
Download `sleep-monitor.zip` (attached in the thread) on the Pi, then:
```
cd ~ && unzip ~/Downloads/sleep-monitor.zip -d ~ && cd ~/sleep-monitor && ls
```
You should see `docker-compose.yml`, `scripts/`, `firmware/` and so on.
(If the zip unpacked into a nested folder, `cd` into the one that holds docker-compose.yml.)

### 1.4 Run the setup script
```
bash scripts/setup_pi.sh
```
It checks the Pi, installs Docker if missing, writes `.env` with random passwords, creates the
MQTT user, starts the 5 containers and runs a self-test. The first run pulls images, so give it
a few minutes. It ends with:

```
PASS: InfluxDB has 5 pitest points. MQTT -> Telegraf -> InfluxDB works.
...
For the ESP32 secrets.h:
  #define MQTT_HOST "192.168.x.x"
  #define MQTT_USER "sleep"
  #define MQTT_PASS "..."
```
**Keep that block**, you paste it into the firmware in Part 2. After Docker is installed, log out and
back in once so `docker` works without `sudo`.

### 1.5 Check in the browser
- Grafana: `http://<pi-ip>:3000`, user `admin`, password printed by the script.
  Open **Dashboards > Sleep monitor > Pipeline test**. Empty for now, that's fine.
- Habit form: `http://<pi-ip>:8080` (try it from your phone).

Useful commands (run in `~/sleep-monitor`):
```
docker compose ps                      # all 5 should be "running"
docker compose logs -f telegraf        # watch messages being written / errors
docker compose exec mosquitto mosquitto_sub -u sleep -P <MQTT_PASS> -t 'sleep/#' -v   # live MQTT traffic
bash scripts/test_pipeline.sh          # re-run the Pi-only test any time
```

## Part 2: the XIAO ESP32-S3 (about 20 minutes)

### 2.1 Arduino IDE
On your computer (or the Pi itself) install **Arduino IDE 2**, then:
1. *File > Preferences > Additional boards manager URLs*:
   `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
2. *Boards Manager*: install **esp32 by Espressif Systems** (3.x).
3. *Library Manager*: install **PubSubClient** (Nick O'Leary) and **ArduinoJson** (Benoit Blanchon, 7.x).

### 2.2 Open the test sketch
Open `firmware/test_heartbeat/test_heartbeat.ino`. In that same folder, copy
`../common/secrets.h.example` to **`secrets.h`** and fill it in:
```
#define WIFI_SSID "your 2.4 GHz network"
#define WIFI_PASS "..."
#define MQTT_HOST "192.168.x.x"   // from the setup script
#define MQTT_USER "sleep"
#define MQTT_PASS "..."           // from the setup script
#define NODE_ID   "test"
#define WIFI_MODEM_SLEEP false    // on USB power
```
The ESP32-S3 only does **2.4 GHz** Wi-Fi. If your router merges 2.4/5 GHz under one name it
usually still works; if it never connects, that is the first suspect.

### 2.3 Flash
- Board: **XIAO_ESP32S3**. Tools > **USB CDC On Boot: Enabled**. Pick the port.
- Upload. If the port doesn't show up or upload fails: hold **BOOT**, tap **RESET**, release BOOT,
  upload again, then tap RESET.
- Open Serial Monitor at **115200**. Expected:
```
[node] test starting
[wifi] connecting to MyWifi
[wifi] connected, IP 192.168.1.73, RSSI -52 dBm
[ntp] time synced: 2026-12-06 22:10:04 UTC
[mqtt] connecting to 192.168.1.50:1883 as test
[mqtt] connected
[status] {"ts":...,"queued":0,"dropped":0,"published":0,"rssi":-52,...}
```
The small user LED blinks once a second while core 0 is producing data.

### 2.4 See it in Grafana
Refresh **Pipeline test**: *Last message* should stay under ~2 s, *Messages in range* grows by 60 a
minute, *Fake signals* shows a 1-minute wave and a 10-minute wave, and the RSSI tile fills in.

**Done = the pipeline works end to end.**

### 2.5 Robustness test (2 minutes, worth it)
- Unplug the Pi's network for 30 s, plug it back: the node buffers (queue holds 2 minutes)
  and the gap fills in on the graph; `dropped` should stay 0.
- `docker compose restart mosquitto`: Serial shows `[mqtt] failed, state -2` then reconnects.

## Troubleshooting

| Symptom | Fix |
|---|---|
| `[wifi]` never connects | 2.4 GHz network? SSID/password typo? Move closer. |
| `[ntp] waiting for time...` forever | The network blocks internet NTP. Tell Claude; the Pi can serve time instead. |
| `[mqtt] failed, state -2` | Wrong MQTT_HOST, or stack down (`docker compose ps`). Test from a laptop: `nc -vz <pi-ip> 1883`. |
| `[mqtt] failed, state 4` or `5` | MQTT_PASS doesn't match `MQTT_PASSWORD` in `.env`. |
| MQTT works but Grafana empty | `docker compose logs telegraf`; check the dashboard time range (last 15 min). |
| setup script: `FAIL` | `docker compose logs telegraf mosquitto influxdb` and send Claude the last lines. |
| Changed passwords in `.env` later | InfluxDB keeps its first password/token. For a clean start: `docker compose down -v` (**deletes all data**) and re-run setup. |

## What gets stored
Topic `sleep/<room>/<device>/<signal>` becomes InfluxDB measurement `<signal>` with tags `room`,
`device`; each JSON key except `ts` becomes a field (numbers always stored as floats).
The test node writes `heartbeat` (device `test`) and `status` every 60 s.

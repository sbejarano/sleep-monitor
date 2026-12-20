# DIY Raspberry Pi sleep monitor (starter skeleton)

**Not a medical device.** Body sensors and EEG run on batteries only and talk over Wi-Fi/BLE.

## Layout
```
docker-compose.yml        Mosquitto + InfluxDB 2 + Telegraf + Grafana
.env.example              passwords and tokens (copy to .env)
mosquitto/config/         broker config (auth on)
telegraf/telegraf.conf    MQTT -> InfluxDB, topic sleep/<room>/<device>/<signal>
grafana/provisioning/     InfluxDB datasource
bridge/                   Python: Polar H10 (bleak) and EEG (BrainFlow) -> MQTT
scorer/score_night.py     nightly sleep score, oxygen metrics (ODI3, T90), room conditions, habits
habits/                   phone form at http://<pi-ip>:8080 to log habits each night
analysis/what_works.py    weekly report: habits and room conditions vs. oxygen and sleep
reviewer/                 morning AI review (Claude): last night vs. recent nights and habits -> Grafana "Last night"
firmware/common/          FreeRTOS + MQTT plumbing: capture on core 0, Wi-Fi/MQTT on core 1
firmware/wearable/        XIAO ESP32S3 wrist node: SpO2/HR, skin temp, movement (battery only)
firmware/bedside/         XIAO ESP32S3 Sense bedside node: INMP441 mic pair, SHT31-D (optional 3-point temp map via Modulino Hub), bed mat, pillow FSR
firmware/air/             ESP32-S3-DevKitC-1 (or XIAO) room air node: CO2 (SCD41), VOC/NOx (SGP41), PM1/2.5/10 (PMS5003)
firmware/radar_c6/        MR60BHA2 radar kit on its own XIAO ESP32-C6: breathing, heart rate, presence, distance, light
firmware/radar/           (old plan: XIAO ESP32S3 swapped onto the radar board; not used)
firmware/test_heartbeat/  pipeline test: fake data from core 0, Wi-Fi/MQTT on core 1, no sensors
scripts/                  setup_pi.sh (one-time setup) and test_pipeline.sh (end-to-end check)
grafana/dashboards/       provisioned dashboards (Pipeline test)
```

## Quick start on the Pi (64-bit Raspberry Pi OS, Pi 4 or 5)
Full walkthrough with checks and troubleshooting: **BRINGUP.md**.
1. Copy this folder to the Pi (e.g. `~/sleep-monitor`), then run `bash scripts/setup_pi.sh`.
   It installs Docker if needed, creates `.env` with random passwords, creates the MQTT user,
   starts the stack and runs `scripts/test_pipeline.sh` (fake MQTT data read back from InfluxDB).
2. Grafana at `http://<pi-ip>:3000` (admin / GRAFANA_PASSWORD from `.env`), dashboard *Sleep monitor > Pipeline test*.
3. Manual test publish: `docker compose exec mosquitto mosquitto_pub -u sleep -P <pw> -t sleep/bedroom/test/env -m '{"ts":'$(date +%s000)',"temp_c":21.5}'`
4. First board: flash `firmware/test_heartbeat` (no sensors needed) to verify ESP32 -> Pi end to end.
5. Sensor sketches: Arduino board "XIAO_ESP32S3", USB CDC On Boot: Enabled; copy firmware/common/xiao_rtos_mqtt.h and secrets.h (from secrets.h.example) into each sketch folder.
6. Every numeric field is stored as a float (Telegraf starlark processor) so InfluxDB never rejects a point when "60" becomes "60.5".
7. Bridge: `cd bridge && python3 -m venv .venv && . .venv/bin/activate && pip install -r requirements.txt`
   then `python polar_h10.py <MAC>` and/or `python eeg_brainflow.py muse|ganglion` (run as systemd services).
8. Scorer: `cd scorer && pip install -r requirements.txt`, cron `0 10 * * * INFLUX_TOKEN=... python score_night.py`.
9. Morning AI review: see reviewer/README.md (API key in .env, cron at 8:00).

The code is a starting point: untested on hardware, thresholds need calibration on your own nights.

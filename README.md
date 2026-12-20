# DIY Raspberry Pi sleep monitor

A home-built sleep lab for one bedroom. Small ESP32 sensor nodes measure the room air, light, sound, breathing,
heart rate and blood oxygen all night and send everything over Wi-Fi to a Raspberry Pi. The Pi stores it, shows
it on a bedside touchscreen, and every morning asks Claude to review the night and compare it with earlier ones.

**Not a medical device.** The sensors are hobby parts and the sleep stages are an estimate from radar, not EEG.

## What it's for

The goal is to find out what actually makes for a good night, by comparing nights:

- **by date**: how last night compares with the last week or month;
- **by habits**: each evening you tick a short form (caffeine, alcohol, late meal, exercise, screens, nap,
  nasal strip, mouth tape, window open, fan on, and more), so nights can be grouped by what you did;
- **by room conditions**: CO2, oxygen, temperature, humidity, air quality, particles, light and noise.

The main question is what improves oxygenation and deep sleep. The answers feed the next project: a **sleep pod**
that holds the best conditions found here (fresh air, temperature, darkness, quiet).

## How it fits together

Solid boxes are running on hardware. Dashed boxes and arrows are planned or not yet verified.
The same diagram, with a status table, is in [docs/system-diagram.md](docs/system-diagram.md).

```mermaid
flowchart LR
  subgraph AIR["Air node: ESP32-S3-DevKitC, USB power, air_single.ino, 10.0.0.10"]
    direction TB
    HUB["Modulino Hub TCA9548A 0x70<br/>on I2C GPIO8/9, 100 kHz"]
    SCD["ch0 SCD41 0x62<br/>CO2 every 5 s<br/>self-test or 1 min probation<br/>350-6000 ppm plausibility<br/>'frc' serial cmd = 420 ppm outdoors"]
    SHT["ch1 SHT31 0x44<br/>room temp + humidity"]
    TSL["ch3 TSL2591 0x29<br/>room light, lux every 10 s<br/>auto-gain 1x-9876x<br/>(code searches all channels)"]
    SGP["ch5 SGP41 0x59<br/>VOC + NOx index at 1 Hz<br/>compensated by SHT31 T/RH"]
    O2["ch2 DFRobot Gravity O2 0x73<br/>electrochemical, 0-25 %vol<br/>read every 5 s, 1-min average<br/>3-min warm-up, 'o2cal' = 20.9 %"]
    PMS["PMS5003 on UART<br/>RX GPIO17, TX GPIO18, 5 V<br/>5-min duty cycle<br/>PLANNED: breakout arrives Mon Dec 14"]
    HUB --- SCD
    HUB --- SHT
    HUB --- TSL
    HUB --- SGP
    HUB --- O2
    C0A["Core 0 capture task, 1 Hz loop<br/>every 30 s: build JSON + health report"]
    QA[("FreeRTOS queue<br/>buffers Wi-Fi outages")]
    C1A["Core 1 comms task<br/>Wi-Fi ACSO 2.4 GHz, NTP,<br/>MQTT publish, status every 60 s"]
    SCD --> C0A
    SHT --> C0A
    TSL --> C0A
    SGP --> C0A
    O2 --> C0A
    PMS -.-> C0A
    C0A --> QA --> C1A
  end

  subgraph MIC["Mic node: ESP32-S3-DevKitC, USB power, mics_single.ino"]
    direction TB
    INM["2x INMP441 stereo on I2S<br/>SCK GPIO4, WS GPIO5, SD GPIO6<br/>L/R pin: GND = left, 3V3 = right"]
    SND["On-board features only, no raw audio<br/>dB, low-band dB, learned floor,<br/>snore + noise events"]
    C1M["Wi-Fi + MQTT"]
    INM --> SND --> C1M
  end

  subgraph RADAR["Radar node: Seeed MR60BHA2 kit on its built-in XIAO ESP32-C6, radar_c6.ino, 10.0.0.109"]
    direction TB
    MR["MR60BHA2 60 GHz radar<br/>UART1 D7/D6, 115200<br/>own frame parser, no Seeed lib"]
    PRES["In bed = human flag + distance <= 1.6 m, 10 s hold<br/>breathing + HR, stale values dropped after 60 s<br/>distance sent in metres"]
    BH["Kit BH1750 light sensor<br/>UNUSED (HAVE_BH1750 0):<br/>room light comes from the TSL2591"]
    C1R["Wi-Fi + MQTT (single core)"]
    MR --> PRES --> C1R
  end

  subgraph WRIST["Wrist node: XIAO ESP32-C5, 1000 mAh LiPo, wrist_c5.ino"]
    direction TB
    MAX["MAX30102 on D4/D5<br/>red + IR at 25 Hz"]
    ALG["Maxim HR/SpO2 algorithm<br/>median of last 7 good readings<br/>battery ADC, deep sleep below 3.40 V"]
    C1W["Wi-Fi + MQTT (single core)"]
    MAX --> ALG --> C1W
  end

  subgraph PI["Raspberry Pi 4 8 GB, 10.0.0.127, Debian 13, boots from 512 GB SSD, Docker"]
    direction TB
    MQ["Mosquitto :1883<br/>user 'sleep', no anonymous"]
    TG["Telegraf<br/>sleep/room/device/signal<br/>= measurement + tags room, device"]
    IDB[("InfluxDB 2 :8086<br/>org home, bucket sleep")]
    GF["Grafana :3000<br/>Bedroom, System, Last night<br/>touch menu"]
    AIRP["Bedroom air panels<br/>CO2 chart: green < 800, yellow < 1000, orange < 1400 ppm<br/>Room O2 chart: green 20.3-21.5 %, fresh air 20.9<br/>+ O2, CO2, VOC/NOx, PM, light tiles"]
    GF --- AIRP
    HB["Habits form :8080<br/>fill in before bed"]
    KIOSK["Touchscreen kiosk<br/>off 10 PM-7 AM, touch wakes"]
    subgraph JOB["Morning review job: cron 8 AM, docker compose run reviewer (review_night.py), log reviews/cron.log"]
      direction TB
      STG["1. Sleep stages (sleep_stages.py)<br/>per minute from radar: away, awake,<br/>light/REM, deep · rules, not EEG"]
      STATS["2. Night stats<br/>SpO2, HR, breathing, CO2, O2, temp,<br/>light, noise, in-bed span, habits tags"]
      ASK["3. Build prompt: last night<br/>+ earlier nights' stats for comparison"]
      SAVE["5. Save review<br/>summary, findings, suggestions"]
      STG --> STATS --> ASK
    end
    MQ --> TG --> IDB --> GF --> KIOSK
    IDB -->|"query last night"| STG
    STG -->|"sleep_stage (hypnogram)"| IDB
    STATS -->|"night_stats"| IDB
    SAVE -->|"ai_review"| IDB
    HB -->|"sleep/bedroom/notes/tags, retained"| MQ
  end

  C1A -->|"air/env: co2_ppm, temp_c, rh, voc_index, nox_index"| MQ
  C1A -->|"air/light: lux, ir_pct, saturated (10 s)"| MQ
  C1A -.->|"air/pm: pm1, pm2_5, pm10 (5 min, planned)"| MQ
  C1A -->|"air/o2: o2_pct (30 s)"| MQ
  C1A -->|"air/diag + air/status: sensor health, queue, RSSI"| MQ
  C1M -->|"mics/audio (1 s): db, low_db, floor_db, snore, db_l, db_r<br/>mics/diag, mics/status"| MQ
  C1R -->|"radar/vitals (1 s): present, breath_rpm, hr_bpm, distance_m, motion<br/>radar/diag, radar/status"| MQ
  C1W -->|"wrist/spo2: hr_bpm, spo2, confidence, ir<br/>wrist/battery, wrist/status"| MQ

  CLAUDE["Anthropic Claude API (internet)<br/>model claude-opus-5-5<br/>key ANTHROPIC_API_KEY in ~/sleep-monitor/.env"]
  ASK -->|"4. HTTPS request: night stats + stages"| CLAUDE
  CLAUDE -->|"JSON review"| SAVE
  IDB -.->|"ai_review + sleep_stage"| LN["Grafana 'Last night' screen<br/>hypnogram, stage minutes,<br/>Claude summary + suggestions"]
  GF --- LN

  subgraph LATER["Not running yet"]
    SC["Nightly scorer -> sleep/summary/night"]
    EEG["EEG: BioAmp EXG Pill on a battery board"]
  end
  LATER -.-> MQ

  classDef planned stroke-dasharray: 5 5,stroke:#d08700,color:#8a5a00
  classDef ai fill:#f4e6dc,stroke:#c15f3c,color:#5a2a14
  class CLAUDE,JOB ai
  classDef unused stroke-dasharray: 2 4,stroke:#999,color:#888
  class PMS,SC,EEG planned
  class BH unused
```

## What it measures

### Air node: room conditions
ESP32-S3-DevKitC with an I2C multiplexer (Arduino Modulino Hub, TCA9548A). Sketch: `firmware/air_single/`.

| Sensor | Measures | How often |
|---|---|---|
| Sensirion **SCD41** | CO2 (ppm), with a plausibility check and a `frc` command for outdoor recalibration | every 5 s |
| **SHT31** | room temperature and humidity | every 30 s |
| Sensirion **SGP41** | VOC index and NOx index (air quality, humidity-compensated) | 1 Hz |
| **TSL2591** | light level in lux, down to 0.001 lux, auto-gain (how dark the room really is) | every 10 s |
| DFRobot Gravity **O2** (electrochemical, 0-25 %) | room oxygen %, 1-min average, `o2cal` command for 20.9 % | every 5 s |
| Plantower **PMS5003** | particles PM1, PM2.5, PM10 (µg/m³); fan runs only during readings | every 5 min |

The PMS5003 runs on its own small ESP32 (`firmware/pms_node/`) and publishes to the same `air/pm` topic.

### Mic node: sound and snoring
Two **INMP441** I2S microphones as a stereo pair on one ESP32 (`firmware/mics_single/`). Raw audio never leaves
the board: it sends sound level (dB), low-frequency level, the room's learned background level, left/right levels,
and snore and noise events once a second. Snores are only counted while you're in bed with the lights out (taken
from the radar and the light sensor).

### Radar node: breathing, heart rate, presence
Seeed **MR60BHA2** 60 GHz mmWave radar kit on its built-in XIAO ESP32-C6 (`firmware/radar_c6/`). No contact needed:
it reads breathing rate, heart rate, distance to the chest, motion, and whether someone is in bed.
An AMG8833 thermal camera is planned to make in-bed detection more reliable.

### Wrist node: blood oxygen and pulse
**MAX30102** pulse-oximeter sensor on a battery-powered Seeed XIAO ESP32-C5 (`firmware/wrist_c5/`). Computes heart
rate and SpO2 on the board, with motion rejection, and reports battery level. 3D-printable cases are in `enclosures/`.

All nodes buffer readings if Wi-Fi drops and take their clock from the Pi, so they never depend on the internet.
Topics look like `sleep/bedroom/<node>/<signal>`, JSON with a `ts` in milliseconds.

## On the Raspberry Pi

Raspberry Pi 4 running Docker Compose (`docker-compose.yml`):

| Service | Port | Job |
|---|---|---|
| Mosquitto | 1883 | MQTT broker, password protected |
| Telegraf | | MQTT → InfluxDB, every number stored as float |
| InfluxDB 2 | 8086 | time-series database (org `home`, bucket `sleep`) |
| Grafana | 3000 | dashboards, shown full screen on the bedside touchscreen (off at night, touch wakes) |
| Habits form | 8080 | phone form to log the evening's habits before bed |
| Snore lab | 8090 | label clips and train a snore model on your own snoring |
| Reviewer | | morning AI review, run by cron at 8 AM |

### Dashboards (`grafana/dashboards/`)
- **Bedroom**: live tiles and overnight charts for SpO2, heart rate (radar vs wrist), breathing, in bed, CO2,
  O2, temperature, humidity, VOC/NOx, particles, light (log scale) and sound/snores, each with green "good" bands.
- **Last night**: hypnogram (away / awake / light-REM / deep), deep-sleep minutes, time to deep, awakenings, a
  recent-nights comparison table, and Claude's summary and suggestions.
- **System**: health of every sensor and node (Wi-Fi signal, queue, battery).

### Morning AI review (`reviewer/`)
At 8 AM the Pi pulls last night from InfluxDB, estimates sleep stages per minute from the radar
(`sleep_stages.py`: breathing regularity, heart rate and motion; rules, not EEG), works out night stats (SpO2 dips
per hour, minutes below 90 %, time in bed, CO2, O2, temperature, light, snores, habit tags) and sends them with up to
30 earlier nights to Claude. The answer (headline, what changed, suggestions, one thing to try tonight) shows on the
Last night screen. Needs an Anthropic API key in `.env`. Details: [reviewer/README.md](reviewer/README.md).

### Snore lab (`snorelab/`)
The simple built-in snore rule also counts doors and traffic, so the snore lab learns your snoring instead: the mic
node sends a sound fingerprint (and, while collecting, 3 s of audio) for each event, you label clips on
`http://<pi-ip>:8090`, and a model trained on the Pi scores every sound from then on. Details:
[snorelab/README.md](snorelab/README.md).

### Weekly analysis
`analysis/what_works.py` compares habits and room conditions against oxygen and sleep over the past weeks.

## Getting started

Step-by-step setup with checks and troubleshooting: **[BRINGUP.md](BRINGUP.md)**.

1. Copy this folder to the Pi (`~/sleep-monitor`) and run `bash scripts/setup_pi.sh`. It installs Docker, creates
   `.env` with random passwords, creates the MQTT user, starts the stack and runs an end-to-end test.
2. Open Grafana at `http://<pi-ip>:3000` (admin / `GRAFANA_PASSWORD` from `.env`).
3. Optional: `bash scripts/setup_kiosk.sh` for the bedside touchscreen.
4. Flash `firmware/test_heartbeat_single` first to check ESP32 → Pi works with no sensors, then each node sketch.
   In every sketch fill in `WIFI_SSID`, `WIFI_PASS` (2.4 GHz network), `MQTT_HOST` (the Pi) and `MQTT_PASS`
   (`MQTT_PASSWORD` from the Pi's `.env`). The repo ships placeholders only.
5. Morning review: put `ANTHROPIC_API_KEY` in `.env` and add the cron line from `reviewer/README.md`.

## Repository layout

```
docker-compose.yml      the Pi stack
telegraf/  mosquitto/   broker and MQTT → InfluxDB config
grafana/                datasource + Bedroom, Last night, System dashboards
habits/                 evening habit form (:8080)
reviewer/               morning Claude review + radar sleep stages
snorelab/               snore labeling and model (:8090)
analysis/               weekly "what works" report
scripts/                Pi setup, kiosk, screen schedule, Wi-Fi watchdog, crash report
firmware/
  air_single/           air node (SCD41, SHT31, SGP41, TSL2591, O2)
  pms_node/             PMS5003 particle sensor node
  mics_single/          INMP441 stereo mic node
  radar_c6/             MR60BHA2 radar on its XIAO ESP32-C6
  wrist_c5/             MAX30102 wrist node on XIAO ESP32-C5 (+ host test harness)
  *_test, i2c_scan, mux_scan, sensor_debug   bench test sketches
  air, mics, bedside, wearable, radar, common   original XIAO ESP32-S3 plan (kept for reference)
enclosures/             OpenSCAD wrist cases + printable STLs
bridge/                 optional Polar H10 and EEG (BrainFlow) bridges
scorer/                 nightly score (older, not running)
pms_usb/                optional PMS5003 on the Pi's USB (off by default)
docs/system-diagram.md  full system diagram and status table
```

## Planned
- AMG8833 thermal camera for in-bed detection
- EEG headband for real sleep staging
- The sleep pod

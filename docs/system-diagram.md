# Sleep monitor: how it works now (Dec 12 2026)

Solid boxes are working on hardware. Dashed orange boxes and dashed arrows are planned, or written but not yet verified.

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

All device topics start with `sleep/bedroom/` (for example `sleep/bedroom/radar/vitals`).

Status as of Dec 11 2026:

| Part | State |
|---|---|
| Air node: SCD41, SHT31, SGP41, TSL2591, O2 | Working on hardware |
| PMS5003 | Wired, sketch ready (HAVE_PMS5003 1), breakout arrives Mon Dec 14 |
| DFRobot Gravity O2 sensor | Working on hub ch2 (0x73), sleep/bedroom/air/o2, Bedroom panel + reviewer |
| Radar MR60BHA2 on XIAO ESP32-C6 | Presence and distance verified; breathing and HR still need a night of data |
| Kit BH1750 | Unused on purpose; room light comes from the TSL2591 |
| Mic node | Sketch written; snore detection not yet checked on real nights |
| Wrist node on XIAO ESP32-C5 | Sketch written; not yet verified on hardware |
| Pi stack, kiosk, habits form | Working |
| Claude review at 8 AM (Anthropic API) | Working since Dec 10; writes ai_review to the Last night screen |
| Sleep stages before the Claude call | New Dec 12 (sleep-stages-update.zip); radar rules, not EEG, not yet checked on a full night |

First night with CO2 and O2 together (Dec 11-12): after about 3 AM CO2 fell from ~1050 to ~850 ppm while room O2 rose from ~21.0 to ~21.3 %. After 9 AM CO2 climbed back to ~1200 ppm and O2 dipped toward 21.0 %. The direction matches (more fresh air = less CO2, more O2), but breathing swaps O2 for CO2 roughly one for one, so a 200 ppm CO2 change should move O2 by only ~0.02 %. Most of the 0.3 % swing, and the ~30-minute ripple, is likely the O2 cell reacting to temperature or humidity, not a real change in oxygen.

Phone or laptop: Grafana at http://10.0.0.127:3000, habits form at http://10.0.0.127:8080.

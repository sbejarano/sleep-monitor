// mics_single.ino: one-file version of firmware/mics (bedside mic node). Contains a password: do not share.
// ---- Your settings: only WIFI_PASS needs filling in ----
#define WIFI_SSID "ACSO"
#define WIFI_PASS "YOUR-WIFI-PASSWORD"
#define MQTT_HOST "10.0.0.127"
#define MQTT_USER "sleep"
#define MQTT_PASS "YOUR-MQTT-PASSWORD"
#define NODE_ID   "mics"
#define WIFI_MODEM_SLEEP false        // USB powered
#define SINGLE_FILE 1
#define NODE_SUBSCRIBES 1             // listens to light + radar to count snores only in bed
#define NODE_LOOP 1                   // sends snore-lab clips to the Pi from core 1

// Mic node: its own board (not the air node), on USB power, + two INMP441 I2S MEMS mics.
// Default board: Freenove ESP32-WROOM (ESP32-WROOM-32E, classic ESP32). The same sketch also runs on an
// ESP32-S3-DevKitC-1: the pins switch automatically from the board selected in Arduino.
// Both mics share one I2S bus as a stereo pair (same clock, so both sides stay in exact sync):
//   INMP441 pin   mic L (left)   mic R (right)   Freenove ESP32-WROOM      ESP32-S3-DevKitC-1
//   VDD           3V3            3V3             3.3V                      3V3          (never 5V)
//   GND           GND            GND             GND                       GND
//   SCK           both mics, shared              GPIO26 (bit clock)        GPIO4
//   WS            both mics, shared              GPIO25 (word select)      GPIO5
//   SD            both mics, shared              GPIO33 (data)             GPIO6
//   L/R           GND -> left    3V3 -> right    (this is what tells the two mics apart)
// On the Freenove board 33, 25, 26 are three pins in a row on the left header (under 32).
// Avoid there: GPIO0/2/5/12/15 (boot strapping; 2 is also the IO2 LED), GPIO16 (on-board LED), 1/3 (USB serial), 6-11 (flash).
// One mic only: set MIC_COUNT 1 and tie its L/R to GND.
// No amplifier needed: the INMP441 has its own preamp + 24-bit ADC.
// Placement: 20-40 cm from your head, ~10 cm apart, foam covers, not touching the bed frame. Wires under ~30 cm.
// Raw audio never leaves the board: it sends a 1 s summary (levels, background, snore and noise counts).
// Serial Monitor (115200): a per-mic health report every 30 s; health also goes to sleep/bedroom/mics/diag every 60 s.
// Arduino (esp32 core 3.x, which has ESP_I2S): Freenove board -> "ESP32 Dev Module", Upload speed 921600
//   (use 115200 if uploads fail), Flash 4MB, Partition "Default 4MB with spiffs", PSRAM Disabled.
//   If it sits at "Connecting...", hold BOOT/IO0 until the upload starts. USB driver: the board's CH340/CH9102 chip.
//   S3 DevKitC -> "ESP32S3 Dev Module", USB CDC On Boot: Enabled.
// Libraries: PubSubClient, ArduinoJson (ESP_I2S is built in).
#include <ESP_I2S.h>
#include <HTTPClient.h>
// ===== Shared plumbing (same as firmware/common/xiao_rtos_mqtt.h) =====
// Shared FreeRTOS + MQTT plumbing for the XIAO ESP32S3 nodes.
// Core 0: captureTask (sensors only, never touches the network)
// Core 1: commsTask   (Wi-Fi, NTP, MQTT reconnect + publish from the queue)
// Note: the ESP32 Wi-Fi driver/lwIP tasks run on core 0 by default, so the capture task
// shares core 0 with them. Give capture a higher priority and keep its work short;
// I2S/PDM audio uses DMA, so short Wi-Fi interrupts do not lose samples.
//
// Arduino setup: board "XIAO_ESP32S3", Tools > USB CDC On Boot: Enabled (Serial = USB).
// Libraries: PubSubClient (Nick O'Leary), ArduinoJson 7.x (Benoit Blanchon).
// Copy this file and secrets.h (from secrets.h.example) into each sketch folder.
#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <sys/time.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/event_groups.h>

#ifndef MQTT_PORT
#define MQTT_PORT 1883
#endif
#ifndef ROOM
#define ROOM "bedroom"
#endif
#ifndef WIFI_MODEM_SLEEP          // true saves battery; set false in secrets.h for USB-powered nodes
#define WIFI_MODEM_SLEEP true
#endif
#ifndef NODE_LOG                  // serial logging of Wi-Fi/NTP/MQTT state (115200 over USB)
#define NODE_LOG 1
#endif
#if NODE_LOG
#define LOGF(...) Serial.printf(__VA_ARGS__)
#else
#define LOGF(...) do {} while (0)
#endif

struct Msg { char topic[48]; char payload[176]; };

static QueueHandle_t   g_queue;
static EventGroupHandle_t g_events;
static const EventBits_t TIME_SYNCED = BIT0;
static volatile uint32_t g_dropped = 0;
static volatile uint32_t g_published = 0;

static WiFiClient   g_net;
static PubSubClient g_mqtt(g_net);
static WiFiClient   g_net2;           // second socket: HTTP to the Pi while MQTT stays connected
#ifdef NODE_SUBSCRIBES            // the node defines these two: subscribe after each (re)connect, handle messages (core 1)
static void nodeSubscribe();
static void nodeMessage(char* topic, byte* payload, unsigned int len);
#endif
#ifdef NODE_LOOP                  // the node defines nodeLoop(): extra work on core 1 while MQTT is connected
static void nodeLoop();
#endif

static inline uint64_t nowMs() {
  struct timeval tv; gettimeofday(&tv, nullptr);
  return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

// Called from the capture task: stamp, serialize, enqueue. Never blocks.
static inline void enqueue(const char* topic, JsonDocument& d) {
  Msg m; d["ts"] = nowMs();
  strlcpy(m.topic, topic, sizeof(m.topic));
  if (measureJson(d) >= sizeof(m.payload)) { g_dropped++; LOGF("[node] payload too big for %s\n", topic); return; }
  serializeJson(d, m.payload, sizeof(m.payload));
  if (xQueueSend(g_queue, &m, 0) != pdTRUE) g_dropped++;   // queue full: Wi-Fi down too long
}

static void wifiConnect() {
  LOGF("[wifi] connecting to %s\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    vTaskDelay(pdMS_TO_TICKS(250));
    if (millis() - start > 15000) {            // wrong password, 5 GHz-only SSID, out of range...
      LOGF("[wifi] still not connected (status %d), retrying\n", (int)WiFi.status());
      WiFi.disconnect(); WiFi.begin(WIFI_SSID, WIFI_PASS); start = millis();
    }
  }
  LOGF("[wifi] connected, IP %s, RSSI %d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
}

static void commsTask(void*) {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(WIFI_MODEM_SLEEP);
  WiFi.setAutoReconnect(true);
  wifiConnect();

  configTime(0, 0, "pool.ntp.org", "time.google.com");   // UTC; Grafana shows local time
  struct tm t;
  while (!getLocalTime(&t, 2000)) LOGF("[ntp] waiting for time...\n");
  LOGF("[ntp] time synced: %04d-%02d-%02d %02d:%02d:%02d UTC\n",
       t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
  xEventGroupSetBits(g_events, TIME_SYNCED);  // capture starts only once timestamps are real

  g_mqtt.setServer(MQTT_HOST, MQTT_PORT);
  g_mqtt.setBufferSize(512);
  g_mqtt.setKeepAlive(30);
#ifdef NODE_SUBSCRIBES
  g_mqtt.setCallback(nodeMessage);
#endif
  char statusTopic[64];
  snprintf(statusTopic, sizeof statusTopic, "sleep/%s/%s/status", ROOM, NODE_ID);
  uint32_t lastStatus = 0, lastWifiTry = 0, mqttDownSince = 0; int mqttFails = 0;
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      if (millis() - lastWifiTry > 5000) { lastWifiTry = millis(); LOGF("[wifi] lost, reconnecting\n"); WiFi.reconnect(); }
      vTaskDelay(pdMS_TO_TICKS(500)); continue;
    }
    if (!g_mqtt.connected()) {
      LOGF("[mqtt] connecting to %s:%d as %s\n", MQTT_HOST, MQTT_PORT, NODE_ID);
      if (!g_mqtt.connect(NODE_ID, MQTT_USER, MQTT_PASS)) {
        // -2 = can't reach broker (wrong IP, Docker down, firewall), 4 = bad user/password, 5 = not authorized
        LOGF("[mqtt] failed, state %d; retry in 2 s\n", g_mqtt.state());
        if (!mqttDownSince) mqttDownSince = millis();
        if (++mqttFails % 6 == 0) {             // ~30 s of failures: the Wi-Fi link is probably stale, rejoin the access point
          LOGF("[wifi] %d MQTT failures in a row (RSSI %d dBm): rejoining Wi-Fi\n", mqttFails, (int)WiFi.RSSI());
          WiFi.disconnect(); vTaskDelay(pdMS_TO_TICKS(200)); WiFi.reconnect();
        }
        if (millis() - mqttDownSince > 5UL * 60 * 1000) {   // 5 min without the broker: full restart
          LOGF("[node] no MQTT for 5 min: restarting\n"); vTaskDelay(pdMS_TO_TICKS(200)); ESP.restart();
        }
        vTaskDelay(pdMS_TO_TICKS(2000)); continue;
      }
      LOGF("[mqtt] connected%s\n", mqttFails ? " (recovered)" : "");
#ifdef NODE_SUBSCRIBES
      nodeSubscribe();
#endif
      mqttFails = 0; mqttDownSince = 0;
      lastStatus = millis() - 60000;            // send a status right away
    }
    g_mqtt.loop();
    Msg m;                                      // drain what capture produced, 50 at a time so loop() keeps running
    int n = 0;
    while (n < 50 && xQueueReceive(g_queue, &m, pdMS_TO_TICKS(n ? 0 : 50)) == pdTRUE) {
      if (!g_mqtt.publish(m.topic, m.payload)) { xQueueSendToFront(g_queue, &m, 0); break; }
      g_published++; n++;
    }
#ifdef NODE_LOOP
    nodeLoop();
#endif
    if (millis() - lastStatus >= 60000) {     // health: queue depth, drops, RSSI, heap
      lastStatus = millis();
      char buf[176];
      snprintf(buf, sizeof buf,
               "{\"ts\":%llu,\"queued\":%u,\"dropped\":%u,\"published\":%u,\"rssi\":%d,\"heap\":%u,\"uptime_s\":%u}",
               (unsigned long long)nowMs(), (unsigned)uxQueueMessagesWaiting(g_queue), (unsigned)g_dropped,
               (unsigned)g_published, (int)WiFi.RSSI(), (unsigned)ESP.getFreeHeap(), (unsigned)(millis() / 1000));
      g_mqtt.publish(statusTopic, buf);
      LOGF("[status] %s\n", buf);
    }
  }
}

// Call from setup(): queueLen messages buffered while Wi-Fi is down.
static void startNode(TaskFunction_t captureTask, size_t queueLen) {
#if NODE_LOG
  Serial.begin(115200);
  uint32_t t0 = millis(); while (!Serial && millis() - t0 < 2000) delay(10);   // give USB a moment, never hang
  LOGF("\n[node] %s starting\n", NODE_ID);
#endif
  g_queue  = xQueueCreate(queueLen, sizeof(Msg));
  g_events = xEventGroupCreate();
  xTaskCreatePinnedToCore(captureTask, "capture", 8192, nullptr, 5, nullptr, 0);  // core 0
  xTaskCreatePinnedToCore(commsTask,   "comms",   8192, nullptr, 3, nullptr, 1);  // core 1
}

static inline void waitForTime() { xEventGroupWaitBits(g_events, TIME_SYNCED, pdFALSE, pdTRUE, portMAX_DELAY); }

// ===== Mic node =====
// Per 1 s on sleep/bedroom/mics/audio:
//   db        sound level (both mics averaged, 60 Hz high-pass so HVAC rumble/DC don't count), approx dB SPL, unweighted
//   peak_db   loudest 16 ms in that second
//   low_db    level below ~500 Hz only (where snoring lives)
//   floor_db  the room's background level, learned continuously (drops fast, rises ~3 dB/min)
//   snore     1 if a snore was confirmed in this second (sum over a minute = seconds with snoring)
//   snore_n   number of snores confirmed in this second (sum = snore count)
//   noise_n   other sound events that ended this second (door, cough, talking, traffic...)
//   db_l/db_r each mic on its own (health check, and which side a sound came from)
// Snore = a sound 0.3-3.5 s long, >= EVENT_ABOVE dB over the room's floor, mostly low-frequency energy,
// that repeats at breathing pace (2-10 s after the previous one). Single sounds count as noise_n.

#define MIC_COUNT 2                          // 2 = stereo pair, 1 = single mic (L/R to GND)
#if CONFIG_IDF_TARGET_ESP32S3
static const int PIN_BCLK = 4, PIN_WS = 5, PIN_SD = 6;      // ESP32-S3-DevKitC-1
#else
static const int PIN_BCLK = 26, PIN_WS = 25, PIN_SD = 33;   // Freenove ESP32-WROOM (classic ESP32)
#endif
static const int SAMPLE_RATE = 32000;        // detail up to 16 kHz; breaths and snores sit mostly below 4 kHz
static const float DB_OFFSET = 120.0;        // dBFS -> approx dB SPL (INMP441: -26 dBFS = 94 dB SPL); fine-tune with a phone meter
static const float EVENT_ABOVE = 10.0;       // a sound event starts this many dB above the room's floor...
static const float EVENT_MIN_DB = 38.0;      // ...and above this absolute level (ignores tiny ticks in a silent room)
static const float EVENT_END_BELOW = 6.0;    // ...and ends when it falls back under floor + this
static const float SNORE_LOW_SHARE = 0.5;    // at least this share of the event's energy below ~500 Hz
static const int   SNORE_MIN_MS = 300, SNORE_MAX_MS = 3500;            // one snore sound
static const int   SNORE_GAP_MIN_MS = 2000, SNORE_GAP_MAX_MS = 10000;  // time between snores (breathing pace)


// ---- Snore lab: clips + sound fingerprints to the Pi, to train a detector on YOUR snoring ----
// After each sound event the board takes the 3 s around it (8 kHz, mu-law) and computes a "fingerprint":
// 32 frequency bands x 186 time steps (16 ms each). Both go to the snorelab service on the Pi (HTTP, port 8090).
//   Collecting (training week): fingerprint + audio, so you can listen and label the clips on http://10.0.0.127:8090.
//     Sounds while the radar says you are away are labeled "not a snore" automatically on the Pi (max 20/hour sent).
//   Collecting off: fingerprint only (no audio leaves the board), and only for in-bed events; the Pi's trained
//     model decides snore or not. Switch collecting on/off from the snorelab page (no reflashing).
// Nothing is recorded continuously; audio exists only for the 3 s around an event, and only while collecting.
#define SNORE_LAB 1
#define LAB_URL "http://10.0.0.127:8090/event"
#define COLLECT_DEFAULT 1                    // used until the snorelab page has set collecting on/off
static const int   CLIP_RATE = 8000, CLIP_DECIM = 4;          // 32 kHz / 4; snores and breathing sit below 4 kHz
static const int   CLIP_N = 3 * CLIP_RATE;                    // 3 s
static const float CLIP_GAIN = 16.0f;                         // +24 dB before mu-law: quiet sounds keep detail
static const int   FFT_N = 256, HOP = 128, N_MELS = 32;       // 32 ms frames, 16 ms hop
static const int   N_FRAMES = 1 + (CLIP_N - FFT_N) / HOP;     // 186
static const int   MEL_BYTES = N_MELS * N_FRAMES;
static const int   AWAY_CLIPS_PER_HOUR = 20;
static const uint32_t CLIP_DELAY_MS = 600, CLIP_MIN_GAP_MS = 1500;
static volatile bool g_collect = COLLECT_DEFAULT;             // switched by MQTT (retained) from the snorelab page
static volatile int  g_gateNow = 0, g_radarNow = -1;          // radar: 1 in bed, 0 away, -1 no data

static I2SClass i2s;

// Per-mic health (member functions: the Arduino IDE auto-prototypes free functions above the struct).
struct MicHealth {
  const char* name; int state;               // -1 off, 0 problem, 1 OK
  uint32_t samples, zeros, same, clipped; double sumSq; float peakDb;
  char last[128];
  void reset() { samples = zeros = same = clipped = 0; sumSq = 0; peakDb = 0; }
  float db() const { return samples ? 20 * log10(sqrt(sumSq / samples) + 1e-9) + DB_OFFSET : 0; }
  void judge(bool otherIsIdentical) {
    if (!samples) { state = 0; snprintf(last, sizeof(last), "no I2S data at all: check SCK=GPIO%d and WS=GPIO%d wires", PIN_BCLK, PIN_WS); return; }
    if (zeros > samples * 0.99) { state = 0; snprintf(last, sizeof(last), "silent (all zeros): check SD=GPIO%d, 3V3/GND, and L/R pin", PIN_SD); return; }
    if (otherIsIdentical) { state = 0; snprintf(last, sizeof(last), "same signal as the other mic: both L/R pins on the same level? (left=GND, right=3V3)"); return; }
    if (clipped > samples / 100) { state = 0; snprintf(last, sizeof(last), "clipping/stuck at full scale: wiring fault or damaged mic"); return; }
    state = 1; snprintf(last, sizeof(last), "avg %.1f dB, peak %.1f dB", db(), peakDb);
  }
  void report() const {
    LOGF("[%-5s] %s %s\n", name, state < 0 ? "OFF    " : state ? "OK     " : "PROBLEM", last);
  }
};
static MicHealth mL = {"mic L", -1, 0, 0, 0, 0, 0, 0, "starting"};
static MicHealth mR = {"mic R", -1, 0, 0, 0, 0, 0, 0, "starting"};

static inline float toDb(double meanSq) { return 20 * log10(sqrt(meanSq) + 1e-9) + DB_OFFSET; }
static inline float r1(float x) { return roundf(x * 10) / 10; }

// Sound-event / snore detector state (fed one 16 ms block at a time).
struct Detector {
  bool in; uint32_t start; double eSq, eLowSq; uint32_t lastCand; int chain; float evPeak;
  bool ended; uint32_t endStart, endDur; float endPeak, endLow; bool endRule;   // last finished event (for the snore lab)
  int snoreN, noiseN, snoresTotal, noiseTotal;
  // Returns nothing; bumps snoreN / noiseN for the current second.
  void block(float db, double sq, double lowSq, float floorDb, uint32_t now) {
    if (!in) {
      if (db > floorDb + EVENT_ABOVE && db > EVENT_MIN_DB) { in = true; start = now; eSq = sq; eLowSq = lowSq; evPeak = db; }
      return;
    }
    eSq += sq; eLowSq += lowSq; if (db > evPeak) evPeak = db;
    if (db > floorDb + EVENT_END_BELOW && now - start < 15000) return;   // still going (cap at 15 s)
    in = false;
    uint32_t dur = now - start;
    bool snoreLike = dur >= (uint32_t)SNORE_MIN_MS && dur <= (uint32_t)SNORE_MAX_MS && eLowSq >= SNORE_LOW_SHARE * eSq;
    if (dur >= 100) { ended = true; endStart = start; endDur = dur; endPeak = evPeak; endLow = eSq > 0 ? eLowSq / eSq : 0; endRule = snoreLike; }
    if (!snoreLike) { if (dur >= 100) { noiseN++; noiseTotal++; } chain = 0; return; }
    uint32_t gap = lastCand ? start - lastCand : 0;
    if (lastCand && gap >= (uint32_t)SNORE_GAP_MIN_MS && gap <= (uint32_t)SNORE_GAP_MAX_MS) {
      int add = chain == 1 ? 2 : 1;          // the 2nd in a row confirms the 1st too
      snoreN += add; snoresTotal += add; chain++;
    } else chain = 1;                        // first candidate: wait for a second one at breathing pace
    lastCand = start;
  }
};
static Detector det = {};

// ---- In-bed gate: snores and noises are counted only while you are in bed with the lights out ----
// The node listens (MQTT) to the air node's light sensor and the radar's presence:
//   lights out = lux below LUX_DARK for DARK_FOR_MS; lights on again = lux above LUX_BRIGHT for BRIGHT_FOR_MS
//   in bed     = radar "present" seen in the last PRESENT_HOLD_MS
// Counting needs both. If one source is silent for 2 min, the other decides alone; if both are silent,
// it counts anyway (bed = 2) so a dead sensor never loses a night. Sound levels are always sent.
// Field "bed" in every audio message: 0 = not counting, 1 = counting, 2 = counting without light/radar data.
#define USE_LIGHT_GATE 1
#define USE_RADAR_GATE 1
// From your logged lux (Dec 13-16): lights off reads 0.015-0.05 lux, the dim LED in the evening ~0.5, lamps/daylight 1-10.
static const float    LUX_DARK = 0.15f, LUX_BRIGHT = 0.3f;
static const uint32_t DARK_FOR_MS = 3UL * 60 * 1000, BRIGHT_FOR_MS = 2UL * 60 * 1000;
static const uint32_t PRESENT_HOLD_MS = 60UL * 1000, SOURCE_STALE_MS = 120UL * 1000;
// Per-night totals (topic sleep/bedroom/mics/night, every 60 s): a new night starts when counting
// switches on after being off for NEW_NIGHT_GAP_MS, so a trip to the bathroom does not reset it.
static const uint32_t NEW_NIGHT_GAP_MS = 4UL * 3600 * 1000;

static volatile float    g_lux = NAN;
static volatile uint32_t g_luxMs = 0, g_vitalsMs = 0, g_presentMs = 0;
static volatile uint32_t g_luxMsgs = 0, g_vitalsMsgs = 0;
static inline bool within(uint32_t stamp, uint32_t now, uint32_t ms) { return stamp && (int32_t)(now - stamp) < (int32_t)ms; }

static void nodeSubscribe() {
#if USE_LIGHT_GATE
  g_mqtt.subscribe("sleep/bedroom/air/light");
#endif
#if USE_RADAR_GATE
  g_mqtt.subscribe("sleep/bedroom/radar/vitals");
#endif
  LOGF("[gate] listening for light and radar presence\n");
#if SNORE_LAB
  g_mqtt.subscribe("sleeplab/mics/collect");                   // retained "1"/"0" from the snorelab page
#endif
}
static void nodeMessage(char* topic, byte* payload, unsigned int len) {   // runs on core 1
#if SNORE_LAB
  if (!strcmp(topic, "sleeplab/mics/collect")) {
    bool c = len && payload[0] == '1';
    if (c != g_collect) LOGF("[lab] collecting clips: %s\n", c ? "ON" : "off");
    g_collect = c; return;
  }
#endif
  JsonDocument d;
  if (deserializeJson(d, payload, len)) return;
  uint32_t now = millis();
  if (!strcmp(topic, "sleep/bedroom/air/light")) {
    g_luxMsgs++;
    if (d["lux"].is<float>()) { g_lux = d["lux"].as<float>(); g_luxMs = now; }
  } else if (!strcmp(topic, "sleep/bedroom/radar/vitals")) {
    g_vitalsMsgs++;
    g_vitalsMs = now;
    if (d["present"].as<int>() == 1) g_presentMs = now;
  }
}

struct Gate {
  bool lightsOut; uint32_t darkSince, brightSince; bool lightFresh, radarFresh, inBed; float lux;
  int update() {                             // call once a second from the capture task
    uint32_t now = millis();
    lightFresh = USE_LIGHT_GATE && within(g_luxMs, now, SOURCE_STALE_MS);
    radarFresh = USE_RADAR_GATE && within(g_vitalsMs, now, SOURCE_STALE_MS);
    lux = g_lux;
    if (lightFresh) {
      if (lux < LUX_DARK) {
        brightSince = 0; if (!darkSince) darkSince = now;
        if (!lightsOut && now - darkSince >= DARK_FOR_MS) { lightsOut = true; LOGF("[gate] lights out (%.2f lux)\n", lux); }
      } else if (lux > LUX_BRIGHT) {
        darkSince = 0; if (!brightSince) brightSince = now;
        if (lightsOut && now - brightSince >= BRIGHT_FOR_MS) { lightsOut = false; LOGF("[gate] lights on (%.1f lux)\n", lux); }
      } else darkSince = brightSince = 0;
    }
    inBed = radarFresh && within(g_presentMs, now, PRESENT_HOLD_MS);
    if (lightFresh && radarFresh) return lightsOut && inBed ? 1 : 0;
    if (lightFresh) return lightsOut ? 1 : 0;
    if (radarFresh) return inBed ? 1 : 0;
    if (now < 3UL * 60 * 1000) return 0;     // just booted: wait for the sources before falling back
    return 2;
  }
  void report(int g) const {
    char l[48], r[32];
    if (lightFresh) snprintf(l, sizeof l, "%s (%.2f lux)", lightsOut ? "lights out" : "lights on", lux);
    else snprintf(l, sizeof l, "no light data");
    snprintf(r, sizeof r, "%s", radarFresh ? (inBed ? "radar: in bed" : "radar: not in bed") : "no radar data");
    LOGF("[gate] counting snores: %s  (%s, %s; messages received: light %u, radar %u)\n", g == 1 ? "YES" : g == 2 ? "YES, no light/radar data" : "no",
         l, r, (unsigned)g_luxMsgs, (unsigned)g_vitalsMsgs);
  }
};
static Gate gate = {};

struct Night {
  bool started; uint32_t lastCountingMs, listenS; int snores, noises;
  void add(int sn, int nn) {
    uint32_t now = millis();
    if (!started || now - lastCountingMs > NEW_NIGHT_GAP_MS) {
      if (started) LOGF("[night] new night: last one had %d snores, %d noises in %lu min\n", snores, noises, (unsigned long)(listenS / 60));
      started = true; listenS = 0; snores = noises = 0;
    }
    lastCountingMs = now; listenS++; snores += sn; noises += nn;
  }
};
static Night night = {};

// ---- Snore lab implementation ----
static uint8_t* g_ring = nullptr;                              // CLIP_N mu-law samples, written by capture
static uint32_t g_ringPos = 0;
static uint8_t* g_body = nullptr;                              // [fingerprint MEL_BYTES][audio CLIP_N]
static volatile int g_clipState = 0;                           // 0 free, 1 ready for comms
struct ClipMeta { uint64_t ts; uint32_t dur; float peak, lowShare, floorDb; int rule, bed, radar, audio; };
static ClipMeta g_meta;
static uint32_t g_clipsSent = 0, g_clipsFailed = 0, g_clipsSkipped = 0, g_labDownUntil = 0;

static inline uint8_t muEnc(float x) {
  x *= CLIP_GAIN; if (x > 1) x = 1; if (x < -1) x = -1;
  float y = logf(1 + 255 * fabsf(x)) / logf(256);
  int q = (int)lroundf(y * 127); if (x < 0) q = -q;
  return (uint8_t)(q + 128);
}
static inline float muDec(uint8_t b) {                       // back to the gained signal (|x| <= 1)
  int q = (int)b - 128; float y = fabsf(q / 127.0f);
  float x = (powf(256, y) - 1) / 255; return q < 0 ? -x : x;
}

static bool labInit() {
  g_ring = (uint8_t*)malloc(CLIP_N); g_body = (uint8_t*)malloc(MEL_BYTES + CLIP_N);
  if (!g_ring || !g_body) { LOGF("[lab] not enough memory for clips: snore lab off\n"); return false; }
  memset(g_ring, 128, CLIP_N);
  LOGF("[lab] snore lab on: clips to %s, collecting %s (free heap %u)\n", LAB_URL, g_collect ? "ON" : "off", (unsigned)ESP.getFreeHeap());
  return true;
}

// Capture side: decide whether this event gets a clip; the copy happens CLIP_DELAY_MS after the event ends.
static uint32_t g_snapAt = 0, g_lastClipMs = 0, g_hourStart = 0; static int g_hourCount = 0;
static ClipMeta g_pending;
static void labEvent(uint32_t startMs, uint32_t dur, float peak, float lowShare, bool rule, float floorDb) {
  if (!g_ring || g_snapAt) return;                            // one pending clip at a time
  uint32_t now = millis();
  bool inBed = g_gateNow >= 1, collect = g_collect;
  if (!collect && !inBed) return;                             // run mode: only events in bed matter
  if (now - g_lastClipMs < CLIP_MIN_GAP_MS) { g_clipsSkipped++; return; }
  if (!inBed) {                                               // collecting while away: a few per hour as "not snore" examples
    if (now - g_hourStart > 3600000UL) { g_hourStart = now; g_hourCount = 0; }
    if (g_hourCount >= AWAY_CLIPS_PER_HOUR) return;
    g_hourCount++;
  }
  g_pending = {nowMs() - (now - startMs), dur, peak, lowShare, floorDb, rule ? 1 : 0, g_gateNow, g_radarNow, collect ? 1 : 0};
  g_snapAt = now + CLIP_DELAY_MS;
}
static void labTick() {                                        // capture task, after each block
  if (!g_snapAt || (int32_t)(millis() - g_snapAt) < 0) return;
  g_snapAt = 0;
  if (g_clipState != 0 || millis() < g_labDownUntil) { g_clipsSkipped++; return; }
  uint8_t* a = g_body + MEL_BYTES; uint32_t p = g_ringPos;    // oldest sample first
  for (int i = 0; i < CLIP_N; i++) a[i] = g_ring[(p + i) % CLIP_N];
  g_meta = g_pending; g_lastClipMs = millis();
  g_clipState = 1;
}

// Comms side (core 1): fingerprint + HTTP POST.
static float g_re[FFT_N], g_im[FFT_N], g_win[FFT_N];
static int g_melLo[N_MELS], g_melHi[N_MELS]; static float g_melC[N_MELS + 2];
static void fft(float* re, float* im, int n) {
  for (int i = 1, j = 0; i < n; i++) {
    int bit = n >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit;
    if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
  }
  for (int len = 2; len <= n; len <<= 1) {
    float ang = -2 * PI / len, wr = cosf(ang), wi = sinf(ang);
    for (int i = 0; i < n; i += len) {
      float cr = 1, ci = 0;
      for (int k = 0; k < len / 2; k++) {
        int a = i + k, b = a + len / 2;
        float tr = re[b] * cr - im[b] * ci, ti = re[b] * ci + im[b] * cr;
        re[b] = re[a] - tr; im[b] = im[a] - ti; re[a] += tr; im[a] += ti;
        float ncr = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = ncr;
      }
    }
  }
}
static float hz2mel(float f) { return 2595 * log10f(1 + f / 700); }
static float mel2hz(float m) { return 700 * (powf(10, m / 2595) - 1); }
static void melSetup() {
  for (int i = 0; i < FFT_N; i++) g_win[i] = 0.5f - 0.5f * cosf(2 * PI * i / FFT_N);   // periodic Hann
  float lo = hz2mel(60), hi = hz2mel(CLIP_RATE / 2);
  for (int m = 0; m < N_MELS + 2; m++) g_melC[m] = mel2hz(lo + (hi - lo) * m / (N_MELS + 1)) * FFT_N / CLIP_RATE;   // in FFT bins
  for (int m = 0; m < N_MELS; m++) { g_melLo[m] = (int)ceilf(g_melC[m]); g_melHi[m] = (int)floorf(g_melC[m + 2]); }
}
// Fingerprint byte = (dB + 120) * 2, i.e. 0.5 dB steps from -120 dB. The Pi uses the same formula.
static void fingerprint(const uint8_t* audio, uint8_t* out) {
  for (int f = 0; f < N_FRAMES; f++) {
    const uint8_t* a = audio + f * HOP;
    for (int i = 0; i < FFT_N; i++) { g_re[i] = muDec(a[i]) * g_win[i]; g_im[i] = 0; }
    fft(g_re, g_im, FFT_N);
    for (int k = 0; k <= FFT_N / 2; k++) g_re[k] = (g_re[k] * g_re[k] + g_im[k] * g_im[k]) / (float)(FFT_N * FFT_N);
    for (int m = 0; m < N_MELS; m++) {
      float e = 0, c0 = g_melC[m], c1 = g_melC[m + 1], c2 = g_melC[m + 2];
      for (int k = g_melLo[m]; k <= g_melHi[m] && k <= FFT_N / 2; k++) {
        float w = k <= c1 ? (k - c0) / (c1 - c0) : (c2 - k) / (c2 - c1);
        if (w > 0) e += w * g_re[k];
      }
      float q = (10 * log10f(e + 1e-14f) + 120) * 2;
      out[m * N_FRAMES + f] = (uint8_t)(q < 0 ? 0 : q > 255 ? 255 : lroundf(q));
    }
  }
}
static void nodeLoop() {
  if (g_clipState != 1) return;
  static bool melReady = false; if (!melReady) { melSetup(); melReady = true; }
  fingerprint(g_body + MEL_BYTES, g_body);
  const ClipMeta& m = g_meta;
  char url[320];
  snprintf(url, sizeof url, "%s?ts=%llu&dur=%u&peak=%.1f&low=%.2f&floor=%.1f&rule=%d&bed=%d&radar=%d&audio=%d&mels=%d&frames=%d&rate=%d&gain=%.0f",
           LAB_URL, (unsigned long long)m.ts, (unsigned)m.dur, m.peak, m.lowShare, m.floorDb, m.rule, m.bed, m.radar, m.audio,
           N_MELS, N_FRAMES, CLIP_RATE, CLIP_GAIN);
  HTTPClient http; http.setTimeout(3000); http.setConnectTimeout(2000);
  int code = -1;
  if (http.begin(g_net2, url)) {
    http.addHeader("Content-Type", "application/octet-stream");
    code = http.POST(g_body, MEL_BYTES + (m.audio ? CLIP_N : 0));
    http.end();
  }
  if (code == 200) g_clipsSent++;
  else { g_clipsFailed++; g_labDownUntil = millis() + 60000;   // Pi service down: pause clips for a minute
         LOGF("[lab] sending clip failed (HTTP %d): is the snorelab service running on the Pi?\n", code); }
  g_clipState = 0;
}

// Start (or restart) the I2S bus. The SD pin is first set up as a plain digital input: with esp32 core 4.x on the
// classic ESP32, GPIO33 (an RTC pin) otherwise stays disconnected from I2S and every sample reads 0 (seen Dec 16;
// mic_test.ino, which does this, read both mics fine on the same wiring).
static bool micStart() {
  pinMode(PIN_SD, INPUT_PULLDOWN);           // INMP441 datasheet: pull-down on SD is fine/recommended
  i2s.setPins(PIN_BCLK, PIN_WS, -1, PIN_SD);
  bool ok = i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
  LOGF("[i2s] %s: %d Hz stereo, SCK GPIO%d, WS GPIO%d, SD GPIO%d, mics %d, esp32 core %d.%d.%d\n", ok ? "started" : "FAILED to start",
       SAMPLE_RATE, PIN_BCLK, PIN_WS, PIN_SD, MIC_COUNT, ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH);
  return ok;
}

// Core 0: read audio continuously (DMA-backed), 1 s summary, 30 s health report.
static void captureTask(void*) {
  micStart();
  if (MIC_COUNT < 2) snprintf(mR.last, sizeof(mR.last), "switched off in code (MIC_COUNT 1)");
#if SNORE_LAB
  bool lab = labInit();
  // Anti-alias low-pass (biquad, 3.4 kHz) before keeping every 4th sample for the 8 kHz clip ring.
  const float w0 = 2 * PI * 3400.0f / SAMPLE_RATE, al = sinf(w0) / (2 * 0.707f), cw = cosf(w0), a0 = 1 + al;
  const float bq0 = (1 - cw) / 2 / a0, bq1 = (1 - cw) / a0, bq2 = bq0, aq1 = -2 * cw / a0, aq2 = (1 - al) / a0;
  float bx1 = 0, bx2 = 0, by1 = 0, by2 = 0; int decim = 0;
#endif
  {                                          // keep the I2S DMA drained while Wi-Fi and the clock come up
    static int32_t warm[256];
    while (!(xEventGroupGetBits(g_events) & TIME_SYNCED)) { if (!i2s.readBytes((char*)warm, sizeof(warm))) vTaskDelay(pdMS_TO_TICKS(10)); }
  }

  // Filters in float (the S3 FPU is single precision): one-pole high-pass ~60 Hz per mic,
  // two one-pole low-passes ~500 Hz on the mix for the snore band.
  const float hpA = expf(-2 * PI * 60.0f / SAMPLE_RATE);
  const float lpA = 1 - expf(-2 * PI * 500.0f / SAMPLE_RATE);
  float hpLx = 0, hpLy = 0, hpRx = 0, hpRy = 0, lp1 = 0, lp2 = 0;

  static int32_t s[1024];                    // 512 stereo frames = 16 ms at 32 kHz
  double secSq = 0, secLowSq = 0, secSqL = 0, secSqR = 0; long secN = 0; float peak = 0;
  float floorDb = NAN;
  uint32_t t1 = millis(), t30 = millis(), sec = 0;
  for (;;) {
    size_t frames = i2s.readBytes((char*)s, sizeof(s)) / 8;   // blocks ~16 ms, yields the core
    if (!frames) { vTaskDelay(pdMS_TO_TICKS(10)); }
    bool useR = MIC_COUNT == 2 && mR.state != 0;
    float bSq = 0, bLowSq = 0, bSqL = 0, bSqR = 0;
    for (size_t i = 0; i < frames; i++) {
      int32_t rl = s[2 * i] >> 8, rr = s[2 * i + 1] >> 8;     // 24-bit, left-justified in 32
      mL.samples++; mR.samples++;
      if (rl == 0) mL.zeros++;
      if (rr == 0) mR.zeros++;
      if (rl == rr && rl != 0) { mL.same++; mR.same++; }
      if (rl >= 8388607 || rl <= -8388608) mL.clipped++;
      if (rr >= 8388607 || rr <= -8388608) mR.clipped++;
      float xl = rl / 8388608.0f, xr = rr / 8388608.0f;
      hpLy = hpA * (hpLy + xl - hpLx); hpLx = xl;              // high-pass: removes DC and rumble
      hpRy = hpA * (hpRy + xr - hpRx); hpRx = xr;
      float l = hpLy, r = hpRy;
      bSqL += l * l; bSqR += r * r;
      float v = useR ? 0.5f * (l + r) : l;                     // pair sum: ~3 dB less self-noise
      bSq += v * v;
      lp1 += lpA * (v - lp1); lp2 += lpA * (lp1 - lp2);        // snore band (< ~500 Hz)
      bLowSq += lp2 * lp2;
#if SNORE_LAB
      if (lab) {
        float y = bq0 * v + bq1 * bx1 + bq2 * bx2 - aq1 * by1 - aq2 * by2;
        bx2 = bx1; bx1 = v; by2 = by1; by1 = y;
        if (++decim >= CLIP_DECIM) { decim = 0; g_ring[g_ringPos] = muEnc(y); if (++g_ringPos >= (uint32_t)CLIP_N) g_ringPos = 0; }
      }
#endif
    }
    mL.sumSq += bSqL; mR.sumSq += bSqR;
    if (frames) {
      float db = toDb(bSq / frames);
      secSq += bSq; secLowSq += bLowSq; secSqL += bSqL; secSqR += bSqR; secN += frames;
      peak = fmaxf(peak, db);
      mL.peakDb = fmaxf(mL.peakDb, toDb(bSqL / frames)); mR.peakDb = fmaxf(mR.peakDb, toDb(bSqR / frames));
      if (!isnan(floorDb)) det.block(db, bSq, bLowSq, floorDb, millis());
#if SNORE_LAB
      if (det.ended) { det.ended = false; if (lab) labEvent(det.endStart, det.endDur, det.endPeak, det.endLow, det.endRule, floorDb); }
      if (lab) labTick();
#endif
    }
    if (millis() - t1 >= 1000) {              // 1 s summary
      t1 += 1000; sec++;
      if (secN) {
        float db = toDb(secSq / secN);
        if (isnan(floorDb)) floorDb = db;      // background: follows quiet seconds down fast, rises slowly
        else if (db < floorDb) floorDb += 0.3f * (db - floorDb);
        else floorDb += fminf(db - floorDb, 0.05f);
        JsonDocument d;
        d["db"] = r1(db); d["peak_db"] = r1(peak); d["low_db"] = r1(toDb(secLowSq / secN)); d["floor_db"] = r1(floorDb);
        int g = gate.update();
#if SNORE_LAB
        g_gateNow = g; g_radarNow = gate.radarFresh ? (gate.inBed ? 1 : 0) : -1;
#endif
        int sn = g ? det.snoreN : 0, nn = g ? det.noiseN : 0;   // detector always runs; counts only kept in bed
        if (g) night.add(sn, nn);
        d["snore"] = sn ? 1 : 0; d["snore_n"] = sn; d["noise_n"] = nn; d["bed"] = g;
        if (mL.state == 1) d["db_l"] = r1(toDb(secSqL / secN));
        if (MIC_COUNT == 2 && mR.state == 1) d["db_r"] = r1(toDb(secSqR / secN));
        if (mL.state != 0 || mR.state == 1) enqueue("sleep/bedroom/mics/audio", d);   // first 30 s: unknown (-1) is let through
      }
      secSq = secLowSq = secSqL = secSqR = 0; secN = 0; peak = 0; det.snoreN = det.noiseN = 0;
    }
    if (millis() - t30 >= 30000) {            // health report
      t30 += 30000;
      bool identical = MIC_COUNT == 2 && mL.samples && mL.same > mL.samples * 0.9;
      bool allZero = mL.samples && mL.zeros > mL.samples * 0.99 && (MIC_COUNT < 2 || mR.zeros > mR.samples * 0.99);
      mL.judge(identical);
      if (MIC_COUNT == 2) mR.judge(identical);
      static int zeroRestarts = 0;
      if (allZero && zeroRestarts < 3) {     // every mic silent: restart the I2S bus (up to 3 times per boot)
        zeroRestarts++;
        LOGF("[i2s] every mic reads 0: restarting I2S (try %d of 3)\n", zeroRestarts);
        i2s.end(); vTaskDelay(pdMS_TO_TICKS(50)); micStart();
      }
      LOGF("[report] ---- mic node (uptime %lu s) ----\n", (unsigned long)sec);
      mL.report(); mR.report();
      LOGF("[sound] room floor %.1f dB; heard since boot (in or out of bed): %d snores, %d other sounds\n", floorDb, det.snoresTotal, det.noiseTotal);
      gate.report(gate.update());
#if SNORE_LAB
      if (lab) LOGF("[lab] collecting %s; clips sent %u, failed %u, skipped %u\n", g_collect ? "ON" : "off",
                    (unsigned)g_clipsSent, (unsigned)g_clipsFailed, (unsigned)g_clipsSkipped);
#endif
      if (night.started) LOGF("[night] this night so far: %d snores, %d noises, %lu min counted\n", night.snores, night.noises, (unsigned long)(night.listenS / 60));
      if (sec % 60 < 30 && night.started) {   // per-night totals for the dashboard (kept after you get up, until the next night)
        JsonDocument n; n["snores"] = night.snores; n["noises"] = night.noises; n["listen_min"] = night.listenS / 60;
        n["counting"] = gate.update() ? 1 : 0;
        enqueue("sleep/bedroom/mics/night", n);
      }
      if (sec % 60 < 30) {
        JsonDocument h; h["mic_l"] = mL.state; h["mic_r"] = mR.state;
        enqueue("sleep/bedroom/mics/diag", h);
      }
      mL.reset(); mR.reset();
    }
  }
}

void setup() { startNode(captureTask, 150); }   // ~34 KB of buffer: ~2.5 min of Wi-Fi outage (classic ESP32 has no PSRAM)
void loop()  { vTaskDelete(nullptr); }

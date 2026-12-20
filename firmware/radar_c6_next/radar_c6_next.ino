// radar_c6.ino: Seeed MR60BHA2 60 GHz mmWave radar on the kit's own XIAO ESP32-C6. Contains a password: do not share.
// ---- Your settings: only WIFI_PASS needs filling in ----
#define WIFI_SSID "ACSO"
#define WIFI_PASS "YOUR-WIFI-PASSWORD"
#define MQTT_HOST "10.0.0.127"
#define MQTT_USER "sleep"
#define MQTT_PASS "YOUR-MQTT-PASSWORD"
#define NODE_ID   "radar"
#define WIFI_MODEM_SLEEP false          // USB powered
#define STATUS_LED 0                    // 1 = RGB LED glows green while someone is detected (handy for aiming). 0 for overnight use.
#define USE_EXTERNAL_ANTENNA 0          // 1 only if you plugged an antenna into the XIAO's U.FL connector
#define BED_MAX_M 1.6f                  // "in bed" only when the radar sees a person closer than this (your chest distance + ~0.3 m)
#define DEBUG_RADAR 1                   // 1 = print what the radar reports every 2 s in Serial Monitor (for tuning BED_MAX_M)
// ---------------------------------------------------------
//
// No internet time (NTP): every message carries age_ms and the Pi timestamps it (needs the Dec 14 telegraf.conf).
// MQTT output (Telegraf stores each as measurement <last topic part>, tag device=radar):
//   sleep/bedroom/radar/vitals  every 1 s   {present, seen, human, breath_rpm, hr_bpm, distance_m, motion, age_ms}
//                                            present = in-bed state (sticky); seen = radar has you in range right now
//                                            breath_rpm / hr_bpm / distance_m are left out when nobody is there
//                                            or the value is implausible, so charts never show fake zeros.
//   sleep/bedroom/radar/light   every 60 s  {lux}            (the kit's BH1750, right by the bed)
//   sleep/bedroom/radar/diag    every 60 s  {radar, bh1750, frames_per_min}  radar/bh1750: 1 OK, 0 problem
//   sleep/bedroom/radar/status  every 60 s  {queued, dropped, published, rssi, heap, uptime_s}
//
// Board: the XIAO ESP32-C6 that comes soldered under the MR60BHA2 board (single core RISC-V, 2.4 GHz Wi-Fi 6).
// This replaces the kit's factory ESPHome firmware. Uploading over USB-C overwrites it; nothing else changes.
// Arduino: Boards Manager "esp32" by Espressif 3.1 or newer, board "XIAO_ESP32C6", USB CDC On Boot: Enabled.
// Libraries: PubSubClient (Nick O'Leary), ArduinoJson 7.x. Optional: "hp_BH1750" (Stefan Armborst) for the kit's
//   light sensor; without it the sketch still compiles and the radar works. No Seeed library needed: the radar's
//   serial protocol is decoded right here (same frame format as Seeed's mmWave library).
//
// Kit wiring is fixed on the board, nothing to connect:
//   radar UART   XIAO D6 (GPIO16) = TX to radar, D7 (GPIO17) = RX from radar, 115200 baud
//   BH1750       I2C D4 (GPIO22) SDA / D5 (GPIO23) SCL
//   WS2812 LED   D1
//
// Placement: the radar measures chest movement, so aim its front at your chest from 0.5 to 1.5 m away.
// Good spots: on the headboard/wall above the bed tilted down at the chest, or on the nightstand at
// mattress height pointing across at your torso. Nothing metal in between; blankets are fine.
// Only one person in the beam gives clean readings: a partner or pet in range mixes the signals.
//
// Single core: capture (radar parsing) outranks comms, both share the one core like the C5 wrist node.

#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/event_groups.h>
#include <Wire.h>
#include <HardwareSerial.h>
#define HAVE_BH1750 0                    // kit's light sensor unused: room light comes from the TSL2591 on the air node (Saul's call)
#if HAVE_BH1750
#include <hp_BH1750.h>
#endif

// Plain GPIO numbers for the same XIAO pins (D6, D7, D1, D4, D5) on each chip.
#if CONFIG_IDF_TARGET_ESP32C6              // the kit's own XIAO ESP32-C6
static const int PIN_RADAR_TX = 16;    // XIAO D6: ESP TX -> radar RX
static const int PIN_RADAR_RX = 17;    // XIAO D7: radar TX -> ESP RX
static const int PIN_LED      = 1;     // XIAO D1: WS2812
static const int PIN_SDA = 22, PIN_SCL = 23;   // D4 / D5
#define CHIP_NAME "XIAO ESP32-C6"
#elif CONFIG_IDF_TARGET_ESP32C5            // a XIAO ESP32-C5 swapped into the kit's socket
static const int PIN_RADAR_TX = 11;    // XIAO D6
static const int PIN_RADAR_RX = 12;    // XIAO D7
static const int PIN_LED      = 0;     // XIAO D1: WS2812
static const int PIN_SDA = 23, PIN_SCL = 24;   // D4 / D5
#define CHIP_NAME "XIAO ESP32-C5"
#else
#error "Wrong board: pick Tools > Board > esp32 > XIAO_ESP32C6 (or XIAO_ESP32C5 if you swapped in a C5)"
#endif

#define MQTT_PORT 1883
#define ROOM "bedroom"
#define NODE_LOG 1
#if NODE_LOG
#define LOGF(...) Serial.printf(__VA_ARGS__)
#else
#define LOGF(...) do {} while (0)
#endif

// Plausible ranges. Outside these the radar is guessing (moving, not facing you, out of range).
static const float BREATH_MIN = 5,  BREATH_MAX = 40;    // breaths/min
static const float HR_MIN     = 35, HR_MAX     = 150;   // beats/min
// "In bed" is a state with a memory, because the radar loses a very still sleeper for minutes at a time
// (no distance reading) while he is still lying there. Getting up is only counted on positive evidence:
static const uint32_t LEAVE_FAR_MS   = 10000;           // a person seen FARTHER than BED_MAX_M for 10 s = walked away
static const uint32_t LEAVE_NOONE_MS = 60000;           // the radar says "nobody here" for 60 s = gone
static const uint32_t LEAVE_LOST_MS  = 20UL * 60000;    // no in-bed sighting at all for 20 min = gone (safety net)
static const uint32_t STALE_MS = 60000;                 // breath/heart value unchanged this long = radar holding an old value

// ===== Shared plumbing (single core version of xiao_rtos_mqtt.h, same as wrist_c5) =====
struct Msg { uint32_t ms; char topic[48]; char payload[176]; };   // ms = millis() when the reading was taken

static QueueHandle_t      g_queue;
static EventGroupHandle_t g_events;
static volatile uint32_t g_dropped = 0, g_published = 0;

static WiFiClient   g_net;
static PubSubClient g_mqtt(g_net);


static inline void enqueue(const char* topic, JsonDocument& d) {
  Msg m; m.ms = millis();
  strlcpy(m.topic, topic, sizeof(m.topic));
  if (measureJson(d) >= sizeof(m.payload)) { g_dropped++; LOGF("[node] payload too big for %s\n", topic); return; }
  serializeJson(d, m.payload, sizeof(m.payload));
  if (xQueueSend(g_queue, &m, 0) != pdTRUE) g_dropped++;
}

// Shared with the report in commsTask
static volatile bool     g_radarOk = false, g_luxOk = false, g_present = false;
static volatile uint32_t g_framesLastMin = 0;
static volatile float    g_lastBreath = 0, g_lastHr = 0, g_lastDist = 0, g_lastLux = -1;

static void wifiConnect() {
  LOGF("[wifi] connecting to %s\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    vTaskDelay(pdMS_TO_TICKS(250));
    if (millis() - start > 15000) {
      LOGF("[wifi] still not connected (status %d), retrying\n", (int)WiFi.status());
      WiFi.disconnect(); WiFi.begin(WIFI_SSID, WIFI_PASS); start = millis();
    }
  }
  LOGF("[wifi] connected, IP %s, channel %d, RSSI %d dBm\n",
       WiFi.localIP().toString().c_str(), WiFi.channel(), WiFi.RSSI());
}

static void commsTask(void*) {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(WIFI_MODEM_SLEEP);
  WiFi.setAutoReconnect(true);
  wifiConnect();

  // No clock on the node and no internet time needed: each message carries "age_ms" (how long ago the
  // reading was taken) and Telegraf on the Pi stamps it with the Pi's clock minus that age.

  g_mqtt.setServer(MQTT_HOST, MQTT_PORT);
  g_mqtt.setBufferSize(512);
  g_mqtt.setKeepAlive(30);
  char statusTopic[64];
  snprintf(statusTopic, sizeof statusTopic, "sleep/%s/%s/status", ROOM, NODE_ID);
  uint32_t lastStatus = 0, lastWifiTry = 0, lastReport = 0;
  for (;;) {
    if (millis() - lastReport >= 30000) {
      lastReport = millis();
      LOGF("[report] ---- radar node (uptime %lu s) ----\n", (unsigned long)(millis() / 1000));
      LOGF("[report] MR60BHA2: %s, %lu frames in the last minute\n",
           g_radarOk ? "OK" : "NO DATA (radar not talking: check board, reflash, or power-cycle)", (unsigned long)g_framesLastMin);
      if (g_present)
        LOGF("[report] person: PRESENT at %.2f m, breathing %.1f /min, heart %.0f bpm\n",
             (float)g_lastDist, (float)g_lastBreath, (float)g_lastHr);
      else LOGF("[report] person: none detected\n");
#if HAVE_BH1750
      LOGF("[report] BH1750 light: %s", g_luxOk ? "OK, " : "NOT FOUND\n");
      if (g_luxOk) LOGF("%.2f lux\n", (float)g_lastLux);
#endif
      if (WiFi.status() == WL_CONNECTED)
        LOGF("[report] Wi-Fi: channel %d, RSSI %d dBm; MQTT %s; queued %u, dropped %u, published %u\n",
             WiFi.channel(), WiFi.RSSI(), g_mqtt.connected() ? "connected" : "DOWN",
             (unsigned)uxQueueMessagesWaiting(g_queue), (unsigned)g_dropped, (unsigned)g_published);
      else LOGF("[report] Wi-Fi: DOWN\n");
    }
    if (WiFi.status() != WL_CONNECTED) {
      if (millis() - lastWifiTry > 5000) { lastWifiTry = millis(); LOGF("[wifi] lost, reconnecting\n"); WiFi.reconnect(); }
      vTaskDelay(pdMS_TO_TICKS(500)); continue;
    }
    if (!g_mqtt.connected()) {
      LOGF("[mqtt] connecting to %s:%d as %s\n", MQTT_HOST, MQTT_PORT, NODE_ID);
      if (!g_mqtt.connect(NODE_ID, MQTT_USER, MQTT_PASS)) {
        LOGF("[mqtt] failed, state %d; retry in 2 s\n", g_mqtt.state());
        vTaskDelay(pdMS_TO_TICKS(2000)); continue;
      }
      LOGF("[mqtt] connected\n");
      lastStatus = millis() - 60000;
    }
    g_mqtt.loop();
    Msg m; int n = 0;
    while (n < 50 && xQueueReceive(g_queue, &m, pdMS_TO_TICKS(n ? 0 : 50)) == pdTRUE) {
      char out[208];                            // payload + ,"age_ms":N  (computed now, so queued readings keep their real time)
      size_t L = strlen(m.payload);
      snprintf(out, sizeof out, "%.*s%s\"age_ms\":%lu}", (int)(L - 1), m.payload, L > 2 ? "," : "",
               (unsigned long)(millis() - m.ms));
      if (!g_mqtt.publish(m.topic, out)) { xQueueSendToFront(g_queue, &m, 0); break; }
      g_published++; n++;
    }
    if (millis() - lastStatus >= 60000) {
      lastStatus = millis();
      char buf[176];
      snprintf(buf, sizeof buf,
               "{\"age_ms\":0,\"queued\":%u,\"dropped\":%u,\"published\":%u,\"rssi\":%d,\"heap\":%u,\"uptime_s\":%u}",
               (unsigned)uxQueueMessagesWaiting(g_queue), (unsigned)g_dropped,
               (unsigned)g_published, (int)WiFi.RSSI(), (unsigned)ESP.getFreeHeap(), (unsigned)(millis() / 1000));
      g_mqtt.publish(statusTopic, buf);
      LOGF("[status] %s\n", buf);
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// ===== Radar capture =====
// MR60BHA2 serial protocol. Every frame: 0x01, ID(2), LEN(2), TYPE(2), header checksum, DATA(LEN), data checksum.
// Big-endian header fields, little-endian payload. Checksum = NOT(XOR of the bytes).
class MR60BHA2 {
 public:
  uint32_t frames = 0, bad = 0;          // good frames / frames with a bad checksum
  bool  breathNew = false, hrNew = false, distNew = false, phaseNew = false;
  float breath = 0, hr = 0, dist = 0, totalPhase = 0;
  bool  humanNow = false; uint32_t lastHumanMs = 0, humanReports = 0;

  void poll(Stream& in) { while (in.available()) feed((uint8_t)in.read()); }

 private:
  uint8_t buf[8 + 512 + 1]; size_t n = 0, need = 0;
  static uint8_t cks(const uint8_t* d, size_t len) { uint8_t c = 0; while (len--) c ^= *d++; return (uint8_t)~c; }
  static float f32(const uint8_t* d) { float v; memcpy(&v, d, 4); return v; }
  static uint32_t u32(const uint8_t* d) { uint32_t v; memcpy(&v, d, 4); return v; }

  void feed(uint8_t b) {
    if (n == 0 && b != 0x01) return;                 // wait for start of frame
    buf[n++] = b;
    if (n == 8) {
      uint16_t len = (buf[3] << 8) | buf[4];
      if (len > 512 || cks(buf, 7) != buf[7]) { bad++; resync(); return; }   // not a real header
      need = 8 + len + 1;
    }
    if (n > 8 && n == need) {
      size_t len = need - 9;
      if (cks(buf + 8, len) == buf[8 + len]) handle((buf[5] << 8) | buf[6], buf + 8, len); else bad++;
      n = 0;
    }
  }
  // A stray 0x01 started a false frame: replay the bytes after it so a real frame hidden inside is not lost.
  void resync() {
    uint8_t tmp[8]; size_t m = n; memcpy(tmp, buf, m); n = 0;
    for (size_t i = 1; i < m; i++) feed(tmp[i]);
  }
  void handle(uint16_t type, const uint8_t* d, size_t len) {
    frames++;
    switch (type) {
      case 0x0A13: if (len >= 12) { totalPhase = f32(d); phaseNew = true; } break;            // total/breath/heart phase
      case 0x0A14: if (len >= 4) { breath = f32(d); breathNew = true; } break;                // breaths per minute
      case 0x0A15: if (len >= 4) { hr = f32(d); hrNew = true; } break;                        // beats per minute
      case 0x0A16: if (len >= 8 && u32(d)) { dist = f32(d + 4) / 100.0f; distNew = true; } break;   // flag, range in cm -> m
      case 0x0F09: if (len >= 1) { humanReports++; humanNow = d[0] != 0; if (humanNow) lastHumanMs = millis(); } break;
    }
  }
};

static HardwareSerial radarSerial(1);
static MR60BHA2 radar;
#if HAVE_BH1750
static hp_BH1750 bh;
#endif

static void led(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(PIN_LED, r, g, b); }

static void captureTask(void*) {
  radarSerial.setRxBufferSize(4096);
  radarSerial.begin(115200, SERIAL_8N1, PIN_RADAR_RX, PIN_RADAR_TX);
  Wire.begin(PIN_SDA, PIN_SCL);                               // XIAO D4 (SDA) / D5 (SCL), where the kit's BH1750 sits
#if HAVE_BH1750
  g_luxOk = bh.begin(BH1750_TO_GROUND);
  if (!g_luxOk) g_luxOk = bh.begin(BH1750_TO_VCC);
  LOGF("[bh1750] %s\n", g_luxOk ? "found" : "NOT FOUND (light reading off; radar still works)");
  if (g_luxOk) bh.start();
#endif
  LOGF("[radar] listening on RX GPIO%d (D7) / TX GPIO%d (D6) at 115200\n", PIN_RADAR_RX, PIN_RADAR_TX);

  float bSum = 0, hSum = 0, dSum = 0; int bN = 0, hN = 0, dN = 0;
  float lastTotal = NAN, motionSum = 0; int motionN = 0;
  bool inBed = false;
  uint32_t lastInRangeMs = 0, farSinceMs = 0, lastFarMs = 0, noOneSinceMs = 0, t1 = millis(), t60 = millis(), framesAt60 = 0, tDbg = millis();
  float prevB = -1, prevH = -1; uint32_t chgB = millis(), chgH = millis();
  float rawB = 0, rawH = 0, rawD = 0; uint32_t rawDMs = 0;
  for (;;) {
    radar.poll(radarSerial);                        // decode whatever bytes arrived
    uint32_t now = millis();
    float v;
    // Presence = the radar reports a person AND gives a distance inside the bed zone. The radar's own
    // "human" flag also fires for someone across the room, and it keeps sending breath/heart numbers
    // after you leave, so neither counts on its own.
    if (radar.distNew) { radar.distNew = false; v = radar.dist; rawD = v; rawDMs = now;
      if (v > 0.1f && v <= BED_MAX_M) { dSum += v; dN++; farSinceMs = 0;
        if (radar.humanNow || !radar.humanReports) lastInRangeMs = now; }   // some radar firmware never sends the human flag: then distance alone decides
      else if (v > BED_MAX_M) { if (!farSinceMs) farSinceMs = now; lastFarMs = now; } }
    if (farSinceMs && now - lastFarMs > 3000) farSinceMs = 0;   // a stray far reflection, not you walking away
    if (radar.humanReports && !radar.humanNow) { if (!noOneSinceMs) noOneSinceMs = now; } else noOneSinceMs = 0;
    if (!inBed) {
      if (lastInRangeMs && now - lastInRangeMs < 2000) inBed = true;            // fresh in-bed sighting
    } else {
      const char* why = nullptr;
      if (farSinceMs && now - farSinceMs >= LEAVE_FAR_MS) why = "seen beyond the bed";
      else if (noOneSinceMs && now - noOneSinceMs >= LEAVE_NOONE_MS) why = "radar reports nobody";
      else if (now - lastInRangeMs >= LEAVE_LOST_MS) why = "no in-bed sighting for 20 min";
      if (why) { inBed = false; LOGF("[radar] out of bed: %s\n", why); }
    }
    bool present = inBed;
    bool seenNow = lastInRangeMs && now - lastInRangeMs < 5000;   // raw: radar has you in range right now
    if (radar.breathNew) { radar.breathNew = false; v = radar.breath; rawB = v;
      if (v != prevB) { prevB = v; chgB = now; }
      if (present && now - chgB < STALE_MS && v >= BREATH_MIN && v <= BREATH_MAX) { bSum += v; bN++; } }
    if (radar.hrNew) { radar.hrNew = false; v = radar.hr; rawH = v;
      if (v != prevH) { prevH = v; chgH = now; }
      if (present && now - chgH < STALE_MS && v >= HR_MIN && v <= HR_MAX) { hSum += v; hN++; } }
#if DEBUG_RADAR
    if (now - tDbg >= 2000) {
      tDbg = now;
      LOGF("[radar] frames=%lu human=%d (%.1f s ago)  dist=%.2f m (%.1f s ago)  breath=%.1f%s  heart=%.0f%s  ->  %s\n",
           (unsigned long)radar.frames, radar.humanReports ? (int)radar.humanNow : -1, radar.lastHumanMs ? (now - radar.lastHumanMs) / 1000.0f : -1.0f,
           rawD, rawDMs ? (now - rawDMs) / 1000.0f : -1.0f,
           rawB, now - chgB >= STALE_MS ? " (stale)" : "", rawH, now - chgH >= STALE_MS ? " (stale)" : "",
           present ? "IN BED" : "empty");
    }
#endif
    if (radar.phaseNew) { radar.phaseNew = false;   // ~20 per s: chest displacement phase
      float tp = radar.totalPhase;
      if (!isnan(lastTotal)) { motionSum += fabsf(tp - lastTotal); motionN++; }
      lastTotal = tp;
    }

    if (now - t1 >= 1000) {
      t1 += 1000;
      g_present = present;
      JsonDocument d;
      d["present"] = present ? 1 : 0;
      d["seen"] = seenNow ? 1 : 0;                  // raw in-range sighting (diagnostics: shows when the radar loses you)
      if (radar.humanReports) d["human"] = radar.humanNow ? 1 : 0;
      if (present && bN) { d["breath_rpm"] = bSum / bN; g_lastBreath = bSum / bN; }
      if (present && hN) { d["hr_bpm"]     = hSum / hN; g_lastHr     = hSum / hN; }
      if (present && dN) { d["distance_m"] = dSum / dN; g_lastDist   = dSum / dN; }
      // Experimental restlessness signal: mean phase change between frames. Small and steady while you
      // breathe quietly, jumps when you turn over. Stored for later analysis, not shown as a fact yet.
      if (present && motionN) d["motion"] = motionSum / motionN;
      enqueue("sleep/bedroom/radar/vitals", d);
      bSum = hSum = dSum = motionSum = 0; bN = hN = dN = motionN = 0;
#if STATUS_LED
      if (present) led(0, 12, 0); else led(0, 0, 0);
#endif
    }

    if (now - t60 >= 60000) {
      t60 += 60000;
      uint32_t f = radar.frames;
      g_framesLastMin = f - framesAt60; framesAt60 = f;
      g_radarOk = g_framesLastMin > 10;
#if HAVE_BH1750
      if (g_luxOk && bh.hasValue()) { g_lastLux = bh.getLux(); bh.start(); }
#endif
      JsonDocument h;
      h["radar"] = g_radarOk ? 1 : 0;
#if HAVE_BH1750
      h["bh1750"] = g_luxOk ? 1 : 0;
#endif
      h["frames_per_min"] = g_framesLastMin;
      enqueue("sleep/bedroom/radar/diag", h);
      if (g_luxOk && g_lastLux >= 0) { JsonDocument l; l["lux"] = g_lastLux; enqueue("sleep/bedroom/radar/light", l); }
    } else if (!g_radarOk && radar.frames - framesAt60 > 10) {
      g_radarOk = true;                             // show OK as soon as frames flow again, not a minute later
    }
    vTaskDelay(pdMS_TO_TICKS(20));                 // 4 KB UART buffer holds far more than 20 ms of frames
  }
}

void setup() {
#if NODE_LOG
  Serial.begin(115200);
  uint32_t t0 = millis(); while (!Serial && millis() - t0 < 2000) delay(10);
  LOGF("\n[node] %s starting on %s (MR60BHA2 kit, single core)\n", NODE_ID, CHIP_NAME);
#endif
#if CONFIG_IDF_TARGET_ESP32C6
  // XIAO C6 RF switch: GPIO3 LOW enables it, GPIO14 picks the antenna (LOW = on-board ceramic, HIGH = U.FL).
  pinMode(3, OUTPUT);  digitalWrite(3, LOW);
  pinMode(14, OUTPUT); digitalWrite(14, USE_EXTERNAL_ANTENNA ? HIGH : LOW);
#endif
  led(0, 0, 12); delay(300); led(0, 0, 0);          // brief blue blink = booted, then dark for the night
  g_queue  = xQueueCreate(120, sizeof(Msg));
  g_events = xEventGroupCreate();
  xTaskCreate(captureTask, "capture", 8192, nullptr, 5, nullptr);
  xTaskCreate(commsTask,   "comms",   8192, nullptr, 3, nullptr);
}
void loop() { vTaskDelete(nullptr); }

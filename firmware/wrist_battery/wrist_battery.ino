// wrist_battery.ino: MAX30102 pulse + SpO2 on the separate battery-powered ESP32-S3 (no hub). Contains a password: do not share.
// ---- Your settings: only WIFI_PASS needs filling in ----
#define WIFI_SSID "ACSO"
#define WIFI_PASS "YOUR-WIFI-PASSWORD"
#define MQTT_HOST "10.0.0.127"
#define MQTT_USER "sleep"
#define MQTT_PASS "YOUR-MQTT-PASSWORD"
#define NODE_ID   "wrist"
#define WIFI_MODEM_SLEEP true   // battery powered: Wi-Fi naps between sends
// ---------------------------------------------------------

// Wrist bench test: MAX30102 pulse + SpO2 on an ESP32-S3-DevKitC-1, before the battery XIAO wrist node exists.
// Publishes the same topic the wrist node will use: sleep/bedroom/wrist/spo2 {hr_bpm, spo2, confidence, ir}
//
// SAFETY: this sensor touches your skin. For this bench test, run the laptop on BATTERY (charger unplugged)
// while your finger is on the sensor. For overnight use it moves to the battery-only XIAO wrist node.
//
// Wiring (MAX30102 module, 3.3 V):
//   Directly:          VIN -> 3V3, GND -> GND, SDA -> GPIO8, SCL -> GPIO9      (set USE_MUX 0)
//   Through the hub:   plug into a free hub channel, default 3                (set USE_MUX 1)
//   INT pin: not needed.
// Arduino: "ESP32S3 Dev Module", Flash 16MB, PSRAM OPI, USB CDC On Boot Enabled.
// Library: "SparkFun MAX3010x Pulse and Proximity Sensor Library" (+ PubSubClient, ArduinoJson).
// Put a fingertip on the sensor with light, steady pressure; readings settle after ~5-10 s.
#define USE_MUX    0          // MAX30102 wired straight to GPIO8 (SDA) / GPIO9 (SCL), no hub
#define MUX_ADDR   0x70
#define MUX_CH_PPG 3

#include <Wire.h>
#include <MAX30105.h>          // same driver covers the MAX30102
#include <spo2_algorithm.h>
// ===== Shared plumbing =====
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

// ===== Wrist bench =====

static MAX30105 ppg;
static const int N = 100;      // 4 s window at 25 samples/s (what the Maxim algorithm expects)
static uint32_t irBuf[N], redBuf[N];
static int head = 0, filled = 0;
static const uint32_t FINGER_IR = 50000;   // IR level that means "something is on the sensor"

// Beat LED: flashes the board's RGB LED (GPIO48 on the DevKitC-1) dim red on every detected pulse.
// Set to 0 for overnight use: a blinking light on your wrist in a dark room is exactly what we're trying to avoid.
#define BEAT_LED 1
static float bDc = 0, bEnv = 0; static bool bArmed = true; static uint32_t bLast = 0, ledOffAt = 0;
static void beatSample(uint32_t irv, bool finger) {   // called for every sample (25 Hz)
  if (!finger) { bDc = irv; bEnv = 0; return; }
  if (bDc == 0) bDc = irv;
  bDc += 0.08f * ((float)irv - bDc);                  // slow baseline (~0.5 s)
  float ac = (float)irv - bDc;                        // pulse wave: IR dips sharply at each heartbeat
  bEnv = fmaxf(fabsf(ac), bEnv * 0.97f);              // recent pulse size
  uint32_t now = millis();
  if (bArmed && bEnv > 50 && ac < -0.4f * bEnv && now - bLast > 330) {   // max 180 bpm
    bArmed = false; bLast = now;
#if BEAT_LED && defined(RGB_BUILTIN)
    rgbLedWrite(RGB_BUILTIN, 12, 0, 0); ledOffAt = now + 80;
#endif
  }
  if (ac > 0) bArmed = true;                          // re-arm once the wave comes back up
}
static void beatLedTick() {
#if BEAT_LED && defined(RGB_BUILTIN)
  if (ledOffAt && (int32_t)(millis() - ledOffAt) >= 0) { rgbLedWrite(RGB_BUILTIN, 0, 0, 0); ledOffAt = 0; }
#endif
}

// The Maxim algorithm is jumpy second to second, so publish the median of the last 7 good readings.
static const int K = 7;
static int32_t hrHist[K], spHist[K]; static bool okHist[K]; static int hIdx = 0;
static int32_t median(int32_t* v, int n) {
  int32_t t[K]; memcpy(t, v, n * sizeof(int32_t));
  for (int i = 1; i < n; i++) for (int j = i; j > 0 && t[j - 1] > t[j]; j--) { int32_t x = t[j]; t[j] = t[j - 1]; t[j - 1] = x; }
  return t[n / 2];
}

static bool muxSelect(uint8_t ch) {
#if USE_MUX
  Wire.beginTransmission(MUX_ADDR); Wire.write((uint8_t)(1u << ch));
  return Wire.endTransmission() == 0;
#else
  return true;
#endif
}

static void captureTask(void*) {
  Wire.begin(8, 9, 400000);
#if USE_MUX
  LOGF(muxSelect(MUX_CH_PPG) ? "[mux] hub found, MAX30102 on channel %d\n" : "[mux] hub NOT FOUND (channel %d)\n", MUX_CH_PPG);
#endif
  bool ok = ppg.begin(Wire, I2C_SPEED_FAST);
  if (!ok) LOGF("[max30102] NOT FOUND: check wiring. Some cheap purple boards pull I2C up to 1.8 V; tell Claude.\n");
  else LOGF("[max30102] found, part id 0x%02X\n", ppg.readPartID());
  // LED 0x3C (~12 mA), avg 4, red+IR, 100 Hz -> 25 samples/s, 411 us pulse (18 bit), ADC range 4096 nA
  ppg.setup(0x3C, 4, 2, 100, 411, 4096);
  waitForTime();

  uint32_t tick = 0;
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(40));       // poll the FIFO at 25 Hz
    ppg.check();
    while (ppg.available()) {
      redBuf[head] = ppg.getFIFORed(); irBuf[head] = ppg.getFIFOIR(); ppg.nextSample();
      beatSample(irBuf[head], irBuf[head] > FINGER_IR);
      head = (head + 1) % N; if (filled < N) filled++;
    }
    beatLedTick();
    if (++tick % 25 || filled < N) continue;         // once a second, with a full 4 s window
    static uint32_t ir[N], red[N];
    for (int i = 0; i < N; i++) { ir[i] = irBuf[(head + i) % N]; red[i] = redBuf[(head + i) % N]; }
    int32_t spo2 = 0, hr = 0; int8_t spo2Ok = 0, hrOk = 0;
    maxim_heart_rate_and_oxygen_saturation(ir, N, red, &spo2, &spo2Ok, &hr, &hrOk);
    bool finger = ir[N - 1] > FINGER_IR;
    bool good = finger && spo2Ok && hrOk && hr >= 35 && hr <= 200 && spo2 >= 70 && spo2 <= 100;
    hrHist[hIdx] = hr; spHist[hIdx] = spo2; okHist[hIdx] = good; hIdx = (hIdx + 1) % K;
    int32_t hv[K], sv[K]; int n = 0;
    for (int i = 0; i < K; i++) if (okHist[i]) { hv[n] = hrHist[i]; sv[n] = spHist[i]; n++; }
    int32_t hrMed = n ? median(hv, n) : 0, spMed = n ? median(sv, n) : 0;
    bool steady = finger && n >= 4;                   // at least 4 of the last 7 s were clean
    JsonDocument d;
    d["hr_bpm"] = steady ? hrMed : 0;                 // 0 = no valid reading (dashboard hides zeros)
    d["spo2"] = steady ? spMed : 0;
    d["confidence"] = steady ? (n >= 6 ? 95 : 85) : 0;  // scorer ignores confidence < 80
    d["hr_raw"] = good ? hr : 0; d["spo2_raw"] = good ? spo2 : 0;
    d["ir"] = ir[N - 1];
    enqueue("sleep/bedroom/wrist/spo2", d);
    if (!finger) { LOGF("[ppg] no finger (IR %lu)\n", (unsigned long)ir[N - 1]); for (int i = 0; i < K; i++) okHist[i] = false; }
    else if (steady) LOGF("[ppg] HR %ld bpm, SpO2 %ld %%  (raw %ld / %ld, %d of 7 clean)\n", (long)hrMed, (long)spMed, (long)hr, (long)spo2, n);
    else LOGF("[ppg] finger on, settling (%d of 7 clean); keep still\n", n);
  }
}

void setup() { startNode(captureTask, 120); }
void loop()  { vTaskDelete(nullptr); }

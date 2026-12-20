// test_heartbeat_single.ino: one-file version of firmware/test_heartbeat for a quick first flash.
// Board: XIAO "XIAO_ESP32S3", or ESP32-S3-DevKitC-1 N16R8 "ESP32S3 Dev Module" (Flash 16MB, PSRAM OPI).
// Tools > USB CDC On Boot: Enabled (Serial over the USB port).
// Libraries: PubSubClient (Nick O'Leary), ArduinoJson 7.x (Benoit Blanchon).
// Serial Monitor 115200. Data shows in Grafana: Dashboards > Sleep monitor > Pipeline test.
// This file contains a password: don't share or commit it.

// ---- Your settings: only WIFI_PASS needs filling in ----
#define WIFI_SSID "ACSO"              // its 2.4 GHz band is used automatically
#define WIFI_PASS "YOUR-WIFI-PASSWORD"
#define MQTT_HOST "10.0.0.127"        // the Pi
#define MQTT_USER "sleep"
#define MQTT_PASS "YOUR-MQTT-PASSWORD"  // MQTT_PASSWORD in ~/sleep-monitor/.env on the Pi
#define NODE_ID   "test"
#define WIFI_MODEM_SLEEP false        // USB powered
// ---------------------------------------------------------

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

// ===== Test sketch =====

static void captureTask(void*) {
#ifndef RGB_BUILTIN
  pinMode(LED_BUILTIN, OUTPUT);              // XIAO S3 user LED (GPIO21), lit when LOW
#endif
  waitForTime();                             // no data until NTP gives real timestamps
  uint32_t n = 0;
  TickType_t last = xTaskGetTickCount();
  for (;;) {
    float t = millis() / 1000.0f;
    JsonDocument d;
    d["count"]       = n++;
    d["fake_breath"] = 14.0f + 3.0f * sinf(2 * PI * t / 60.0f);   // slow 1-minute wave
    d["fake_temp_c"] = 21.0f + 0.5f * sinf(2 * PI * t / 600.0f);  // 10-minute wave
    d["core"]        = xPortGetCoreID();                           // should be 0
    d["temp_chip_c"] = temperatureRead();                          // ESP32-S3 internal sensor
    enqueue("sleep/bedroom/test/heartbeat", d);
#ifdef RGB_BUILTIN                                                 // DevKitC-1: RGB LED on GPIO48
    rgbLedWrite(RGB_BUILTIN, 0, (n & 1) ? 6 : 0, 0);               // dim green blink (bedroom-friendly)
#else
    digitalWrite(LED_BUILTIN, (n & 1) ? LOW : HIGH);               // XIAO: blink = capture alive
#endif
    vTaskDelayUntil(&last, pdMS_TO_TICKS(1000));
  }
}

void setup() { startNode(captureTask, 120); }   // 2 minutes of buffer if Wi-Fi drops
void loop()  { vTaskDelete(nullptr); }

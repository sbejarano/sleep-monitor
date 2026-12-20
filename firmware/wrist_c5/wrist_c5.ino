// wrist_c5.ino: MAX30102 pulse + SpO2 on a Seeed XIAO ESP32-C5 running on its own LiPo. Contains a password: do not share.
// ---- Your settings: only WIFI_PASS needs filling in ----
#define WIFI_SSID "ACSO"
#define WIFI_PASS "YOUR-WIFI-PASSWORD"
#define MQTT_HOST "10.0.0.127"
#define MQTT_USER "sleep"
#define MQTT_PASS "YOUR-MQTT-PASSWORD"
#define NTP_HOST  "10.0.0.127"         // the Pi serves the time (chrony)
#define NODE_ID   "wrist"               // same as the old wrist node: dashboards, scorer and AI review need no change
#define WIFI_MODEM_SLEEP true           // battery powered: Wi-Fi naps between sends
#define WIFI_BAND 2                     // 0 = auto (picks 2.4 or 5 GHz), 2 = 2.4 GHz only, 5 = 5 GHz only
#define BEAT_LED 0                      // 1 = yellow LED blinks on each pulse (bench testing only; keep 0 for sleeping)
#define BATT_CAL 1.000f                 // battery reading correction: set to 4.20 / (batt_v while charging is flat), see README
#define LOW_BATT_V 3.40f                // below this (3 steady readings in a row) the node sleeps; it wakes by itself once recharged
// ---------------------------------------------------------
//
// Same MQTT output as wrist_battery.ino:
//   sleep/bedroom/wrist/spo2     every 1 s  {hr_bpm, spo2, confidence, hr_raw, spo2_raw, ir, ts}
//   sleep/bedroom/wrist/status   every 60 s {queued, dropped, published, rssi, heap, uptime_s, ts}
// New:
//   sleep/bedroom/wrist/battery  every 60 s {batt_v, batt_pct, rssi, wifi_ch, ts}   (wifi_ch > 14 means 5 GHz)
//
// Board: Seeed Studio XIAO ESP32-C5 (single core RISC-V, 2.4 + 5 GHz Wi-Fi, LiPo charger on board).
// Arduino: Boards Manager "esp32" by Espressif 3.3.5 or newer, board "XIAO_ESP32C5", USB CDC On Boot: Enabled.
// Libraries: "SparkFun MAX3010x Pulse and Proximity Sensor Library", PubSubClient (Nick O'Leary), ArduinoJson 7.x.
//
// Wiring (MAX30102 module, 3.3 V):
//   VIN -> 3V3   GND -> GND   SDA -> D4 (GPIO23)   SCL -> D5 (GPIO24)   INT: not needed
//   LiPo: + and - to the BAT+ / BAT- pads on the back of the XIAO (check polarity twice; reversed = dead board).
//   Battery voltage is read on board (GPIO6 through a 1:2 divider, switched on by GPIO26): no extra wiring.
//
// Single core: there is no core 0 / core 1 split on the C5. Both tasks share the one core and the
// scheduler gives the sensor task higher priority, so it always runs on time. The MAX30102 keeps
// 32 samples (1.3 s) in its own FIFO, so even a long Wi-Fi hiccup does not lose pulse data.
//
// SAFETY: the sensor touches your skin. Run the node from its battery only while you wear it, never
// from a wall charger or a laptop on its charger.

#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <soc/soc_caps.h>      // SOC_WIFI_SUPPORT_5G
#include <esp_sleep.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <sys/time.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/event_groups.h>
#include <Wire.h>
#include <MAX30105.h>          // same driver covers the MAX30102
#include <spo2_algorithm.h>

// ---- XIAO ESP32-C5 pins (Seeed wiki); the board package defines most of these already ----
#ifndef BAT_VOLT_PIN
#define BAT_VOLT_PIN 6         // ADC_BAT: battery through a 100k/100k divider
#endif
#ifndef BAT_VOLT_PIN_EN
#define BAT_VOLT_PIN_EN 26     // ADC_CRL: HIGH switches the divider on
#endif
#ifndef LED_BUILTIN
#define LED_BUILTIN 27         // yellow user LED, active LOW
#endif
// I2C pins tried in order: D4/D5 (the XIAO's I2C pins), then D8/D9 (GPIO8/9, the old DevKitC habit).
static const int I2C_PINS[][2] = { {23, 24}, {8, 9} };
static const char* I2C_NAMES[] = { "D4/D5", "D8/D9" };

#define MQTT_PORT 1883
#define ROOM "bedroom"
#define NODE_LOG 1             // serial log at 115200 over USB
#if NODE_LOG
#define LOGF(...) Serial.printf(__VA_ARGS__)
#else
#define LOGF(...) do {} while (0)
#endif

// ===== Shared plumbing (single core version of xiao_rtos_mqtt.h) =====
struct Msg { char topic[48]; char payload[240]; };   // room for the diagnostic fields
// Result of one second of PPG processing. Defined up here, before any function, because the Arduino
// IDE inserts auto-generated function prototypes above the first function, and ppgSecond() returns it.
struct PpgOut { int hr, spo2, conf, spNow, nOk; };

static QueueHandle_t      g_queue;
static EventGroupHandle_t g_events;
static const EventBits_t  TIME_SYNCED  = BIT0;
static const EventBits_t  LOW_BATT_REQ = BIT1;   // comms -> capture: shut the sensor down
static const EventBits_t  SENSOR_OFF   = BIT2;   // capture -> comms: done, safe to sleep
static volatile uint32_t g_dropped = 0, g_published = 0;
static volatile bool     g_sensorOk = false;
static volatile uint32_t g_lastIr = 0;
static volatile int      g_lastHr = 0, g_lastSpo2 = 0, g_clean = 0;
static volatile float    g_battV = 0;

static WiFiClient   g_net;
static PubSubClient g_mqtt(g_net);

static inline uint64_t nowMs() {
  struct timeval tv; gettimeofday(&tv, nullptr);
  return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static inline bool timeKnown() { return xEventGroupGetBits(g_events) & TIME_SYNCED; }

// Called from the capture task: stamp, serialize, enqueue. Never blocks, never waits for the clock.
// Clock known: normal topic with "ts". Clock not known yet: same topic + "/nots" without "ts", and
// Telegraf stamps it on arrival (telegraf.conf has a second input for those).
static inline void enqueue(const char* topic, JsonDocument& d) {
  Msg m;
  if (timeKnown()) { d["ts"] = nowMs(); strlcpy(m.topic, topic, sizeof(m.topic)); }
  else snprintf(m.topic, sizeof(m.topic), "%s/nots", topic);
  if (measureJson(d) >= sizeof(m.payload)) { g_dropped++; LOGF("[node] payload too big for %s\n", topic); return; }
  serializeJson(d, m.payload, sizeof(m.payload));
  if (xQueueSend(g_queue, &m, 0) != pdTRUE) g_dropped++;   // queue full: Wi-Fi down too long
}

// ---- Battery ----
static float readBattery() {
  digitalWrite(BAT_VOLT_PIN_EN, HIGH);
  vTaskDelay(pdMS_TO_TICKS(5));                    // let the divider settle
  uint32_t mv = 0;
  for (int i = 0; i < 16; i++) mv += analogReadMilliVolts(BAT_VOLT_PIN);
  digitalWrite(BAT_VOLT_PIN_EN, LOW);              // divider off between readings
  return BATT_CAL * 2.0f * mv / 16 / 1000.0f;      // 1:2 divider; BATT_CAL fixes divider/ADC tolerance (~1-3 %)
}
// Rough LiPo charge curve (voltage while running). A full cell rests at ~4.15-4.18 V once the charger
// stops (4.20 V only while charging), so 4.15 V counts as 100 %. A "charge me" warning, not a fuel gauge.
static int battPct(float v) {
  static const float V[] = {3.30f, 3.50f, 3.60f, 3.70f, 3.75f, 3.80f, 3.85f, 3.95f, 4.05f, 4.15f};
  static const int   P[] = {0,     5,     10,    20,    30,    40,    50,    65,    85,    100};
  if (v <= V[0]) return 0;
  for (int i = 1; i < 10; i++)
    if (v <= V[i]) return P[i - 1] + (int)((P[i] - P[i - 1]) * (v - V[i - 1]) / (V[i] - V[i - 1]));
  return 100;
}
static bool batteryPresent(float v) { return v > 2.8f; }   // ~0 V = no LiPo attached (USB only)

static const char* bandName() { return WiFi.channel() > 14 ? "5 GHz" : "2.4 GHz"; }

static void setBand() {
#if defined(SOC_WIFI_SUPPORT_5G) && SOC_WIFI_SUPPORT_5G
  wifi_band_mode_t m = WIFI_BAND_MODE_AUTO;
  if (WIFI_BAND == 2) m = WIFI_BAND_MODE_2G_ONLY;
  if (WIFI_BAND == 5) m = WIFI_BAND_MODE_5G_ONLY;
  esp_err_t e = esp_wifi_set_band_mode(m);
  LOGF("[wifi] band mode %s (%s)\n", WIFI_BAND == 0 ? "auto" : WIFI_BAND == 2 ? "2.4 GHz only" : "5 GHz only",
       e == ESP_OK ? "ok" : esp_err_to_name(e));
#endif
}

// Why the access point turned us away, in plain words (ESP-IDF wifi_err_reason_t codes).
static volatile uint8_t g_lastReason = 0;
static const char* reasonText(uint8_t r) {
  switch (r) {
    case 2:   return "auth expired";
    case 4:   return "AP dropped us (inactivity)";
    case 8:   return "left the network";
    case 15:  case 204: return "WPA handshake timed out: usually a WRONG PASSWORD";
    case 201: return "AP not found: SSID not visible on this band (antenna? range? name?)";
    case 202: return "authentication failed: wrong password or security mode";
    case 203: return "association failed";
    case 205: return "connection failed";
    case 210: return "AP found but its security mode is not supported";
    case 211: return "AP found but its security is below the required minimum";
    case 212: return "AP found but the signal is too weak";
    default:  return "see ESP-IDF wifi_err_reason_t";
  }
}
static void onWifiEvent(arduino_event_id_t ev, arduino_event_info_t info) {
  if (ev == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    uint8_t r = info.wifi_sta_disconnected.reason;
    if (r != g_lastReason) LOGF("[wifi] disconnected, reason %u: %s\n", r, reasonText(r));
    g_lastReason = r;
  }
}

// Scan once and say whether the network is visible at all. Zero networks = radio/antenna problem.
static void wifiScanReport() {
  int n = WiFi.scanNetworks();
  if (n <= 0) { LOGF("[scan] NO networks visible at all: check the U.FL antenna is clicked in\n"); WiFi.scanDelete(); return; }
  int best = -1;
  for (int i = 0; i < n; i++) if (WiFi.SSID(i) == WIFI_SSID && (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best))) best = i;
  if (best < 0) LOGF("[scan] %d networks visible, but not \"%s\" (check the name, or the band setting)\n", n, WIFI_SSID);
  else LOGF("[scan] \"%s\" seen: RSSI %d dBm, channel %d (%s), security type %d\n", WIFI_SSID, WiFi.RSSI(best),
            WiFi.channel(best), WiFi.channel(best) > 14 ? "5 GHz" : "2.4 GHz", (int)WiFi.encryptionType(best));
  WiFi.scanDelete();
}

// Stop any attempt in progress, wait for the driver to settle, then start a fresh one.
// (Calling begin() while the driver is still connecting gives "sta is connecting, cannot set config".)
static void wifiRestart() {
  WiFi.disconnect();
  for (int i = 0; i < 20 && WiFi.status() == WL_CONNECTED; i++) vTaskDelay(pdMS_TO_TICKS(100));
  vTaskDelay(pdMS_TO_TICKS(500));
  WiFi.begin(WIFI_SSID, WIFI_PASS);
}

static void wifiConnect() {
  LOGF("[wifi] connecting to %s\n", WIFI_SSID);
  WiFi.setAutoReconnect(false);                // we retry ourselves while connecting the first time
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    vTaskDelay(pdMS_TO_TICKS(250));
    batteryTick();
    if (millis() - start > 20000) {            // wrong password, antenna, out of range, wrong band...
      LOGF("[wifi] still not connected after 20 s (last reason %u: %s)\n", g_lastReason, reasonText(g_lastReason));
      WiFi.disconnect(); vTaskDelay(pdMS_TO_TICKS(500));
      wifiScanReport();
      wifiRestart(); start = millis();
    }
  }
  WiFi.setAutoReconnect(true);                 // from now on the driver reconnects by itself
  g_lastReason = 0;
  LOGF("[wifi] connected, IP %s, %s channel %d, RSSI %d dBm\n",
       WiFi.localIP().toString().c_str(), bandName(), WiFi.channel(), WiFi.RSSI());
}

static void lowBatteryShutdown(const char* statusTopic);
// Battery check every 10 s. Called from the main comms loop AND while waiting for Wi-Fi, so a node that
// can't reach the network still protects its LiPo.
static void batteryTick() {
  static uint32_t lastBatt = 0; static int lowCount = 0; static float prevV = 0;
  if (lastBatt && millis() - lastBatt < 10000) return;
  lastBatt = millis();
  g_battV = readBattery();
  // Count only steady low readings: a missing or faulty cell on USB makes the charger output jump around.
  bool steadyLow = batteryPresent(g_battV) && g_battV < LOW_BATT_V && fabsf(g_battV - prevV) < 0.05f;
  prevV = g_battV;
  lowCount = steadyLow ? lowCount + 1 : 0;
  if (lowCount >= 3) lowBatteryShutdown("sleep/" ROOM "/" NODE_ID "/status");
}

static void lowBatteryShutdown(const char* statusTopic) {
  LOGF("[batt] %.2f V is below %.2f V: sleeping to protect the battery; it restarts by itself once charged.\n",
       (float)g_battV, LOW_BATT_V);
  xEventGroupSetBits(g_events, LOW_BATT_REQ);
  xEventGroupWaitBits(g_events, SENSOR_OFF, pdFALSE, pdTRUE, pdMS_TO_TICKS(2000));
  if (g_mqtt.connected()) {
    char buf[96];
    char st[72];
    if (timeKnown()) {
      snprintf(buf, sizeof buf, "{\"ts\":%llu,\"low_battery\":1,\"batt_v\":%.2f}", (unsigned long long)nowMs(), (float)g_battV);
      strlcpy(st, statusTopic, sizeof st);
    } else {
      snprintf(buf, sizeof buf, "{\"low_battery\":1,\"batt_v\":%.2f}", (float)g_battV);
      snprintf(st, sizeof st, "%s/nots", statusTopic);
    }
    g_mqtt.publish(st, buf); g_mqtt.loop(); vTaskDelay(pdMS_TO_TICKS(300));
    g_mqtt.disconnect();
  }
  WiFi.disconnect(true); WiFi.mode(WIFI_OFF);
#if BEAT_LED
  digitalWrite(LED_BUILTIN, HIGH);
#endif
  Serial.flush();
  esp_sleep_enable_timer_wakeup(10ULL * 60 * 1000000);   // wake every 10 min; setup() goes back to sleep until it's charged
  esp_deep_sleep_start();
}

// Clock from the Pi without NTP: ask Grafana (always running on the Pi, port 3000) for its HTTP "Date:"
// header. Accurate to about 1 s, which is plenty for 1 s readings. Returns true if the clock was set.
static bool httpTimeFromPi() {
  WiFiClient c;
  if (!c.connect(MQTT_HOST, 3000, 2000)) return false;   // 2 s connect timeout (milliseconds)
  c.print("HEAD /api/health HTTP/1.0\r\nHost: pi\r\nConnection: close\r\n\r\n");
  uint32_t t0 = millis(); String line; bool ok = false;
  while (millis() - t0 < 2500 && (c.connected() || c.available())) {
    if (!c.available()) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
    char ch = c.read();
    if (ch != '\n') { if (ch != '\r' && line.length() < 80) line += ch; continue; }
    if (line.length() == 0) break;                    // end of headers
    if (line.startsWith("Date:") || line.startsWith("date:")) {   // Date: Wed, 17 Dec 2026 03:17:22 GMT
      int d, y, hh, mm, ss; char mon[4] = {0};
      if (sscanf(line.c_str() + 5, " %*3s, %d %3s %d %d:%d:%d", &d, mon, &y, &hh, &mm, &ss) == 6) {
        static const char* M = "JanFebMarAprMayJunJulAugSepOctNovDec";
        const char* p = strstr(M, mon); int mo = p ? (int)(p - M) / 3 + 1 : 0;
        if (mo && y >= 2025) {
          // days since 1970-01-01 (civil calendar, UTC)
          int yy = y - (mo <= 2); int era = yy / 400; int yoe = yy - era * 400;
          int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
          int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
          long days = (long)era * 146097 + doe - 719468;
          struct timeval tv = { (time_t)(days * 86400L + hh * 3600L + mm * 60L + ss), 0 };
          settimeofday(&tv, nullptr);
          ok = true;
        }
      }
    }
    line = "";
  }
  c.stop();
  return ok;
}

static void commsTask(void*) {
  WiFi.onEvent(onWifiEvent);
  WiFi.mode(WIFI_STA);
  setBand();
  WiFi.setSleep(WIFI_MODEM_SLEEP);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);         // full transmit power: the wrist is often at the edge of range
  batteryTick();
  wifiConnect();

  // Time comes from the Pi only (chrony NTP, or the Pi's web server as a fallback); no internet NTP.
  // Never blocks anything: sensor data publishes from the first second, with or without a clock.
  configTime(0, 0, NTP_HOST);   // UTC; Grafana shows local time
  uint32_t ntpStart = millis(), lastNtpLog = 0;

  g_mqtt.setServer(MQTT_HOST, MQTT_PORT);
  g_mqtt.setBufferSize(512);
  g_mqtt.setKeepAlive(30);
  char statusTopic[64], battTopic[64];
  snprintf(statusTopic, sizeof statusTopic, "sleep/%s/%s/status", ROOM, NODE_ID);
  snprintf(battTopic, sizeof battTopic, "sleep/%s/%s/battery", ROOM, NODE_ID);
  uint32_t lastStatus = 0, lastWifiTry = 0, lastReport = 0;
  for (;;) {
    if (!timeKnown()) {                         // data flows meanwhile (Pi stamps it); this only adds exact timestamps
      struct tm t;
      if (getLocalTime(&t, 0) && t.tm_year + 1900 >= 2025) {
        LOGF("[time] set by NTP after %lu s: %04d-%02d-%02d %02d:%02d:%02d UTC\n", (unsigned long)((millis() - ntpStart) / 1000),
             t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
        xEventGroupSetBits(g_events, TIME_SYNCED);
      } else if ((!lastNtpLog || millis() - lastNtpLog > 15000) && WiFi.status() == WL_CONNECTED) {
        lastNtpLog = millis();
        if (httpTimeFromPi()) {
          getLocalTime(&t, 0);
          LOGF("[time] set from the Pi's web server: %04d-%02d-%02d %02d:%02d:%02d UTC (NTP keeps refining it)\n",
               t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
          xEventGroupSetBits(g_events, TIME_SYNCED);
        } else LOGF("[time] no clock yet (NTP and Pi web server silent); data still flows, the Pi stamps it\n");
      }
    }
    batteryTick();                              // every 10 s, even while Wi-Fi is down
    // Health report on serial every 30 s
    if (millis() - lastReport >= 30000) {
      lastReport = millis();
      LOGF("[report] ---- wrist node (uptime %lu s) ----\n", (unsigned long)(millis() / 1000));
      LOGF("[report] MAX30102: %s, IR %lu (%s), last HR %d, SpO2 %d, %d of 7 SpO2 readings agree\n",
           g_sensorOk ? "OK" : "NOT FOUND", (unsigned long)g_lastIr, g_lastIr > 50000 ? "skin contact" : "no contact",
           g_lastHr, g_lastSpo2, g_clean);
      if (batteryPresent(g_battV)) LOGF("[report] battery: %.2f V, about %d %%\n", (float)g_battV, battPct(g_battV));
      else LOGF("[report] battery: none detected (%.2f V), running on USB\n", (float)g_battV);
      if (WiFi.status() == WL_CONNECTED)
        LOGF("[report] Wi-Fi: %s channel %d, RSSI %d dBm; MQTT %s; queued %u, dropped %u, published %u\n",
             bandName(), WiFi.channel(), WiFi.RSSI(), g_mqtt.connected() ? "connected" : "DOWN",
             (unsigned)uxQueueMessagesWaiting(g_queue), (unsigned)g_dropped, (unsigned)g_published);
      else LOGF("[report] Wi-Fi: DOWN\n");
    }
    if (WiFi.status() != WL_CONNECTED) {
      // The driver retries on its own; only force a fresh attempt if it has been down for 30 s.
      if (!lastWifiTry) { lastWifiTry = millis(); LOGF("[wifi] lost, driver reconnecting\n"); }
      else if (millis() - lastWifiTry > 30000) { lastWifiTry = millis(); LOGF("[wifi] still down, restarting Wi-Fi\n"); wifiRestart(); }
      vTaskDelay(pdMS_TO_TICKS(500)); continue;
    }
    lastWifiTry = 0;
    if (!g_mqtt.connected()) {
      LOGF("[mqtt] connecting to %s:%d as %s\n", MQTT_HOST, MQTT_PORT, NODE_ID);
      if (!g_mqtt.connect(NODE_ID, MQTT_USER, MQTT_PASS)) {
        // -2 = can't reach broker (wrong IP, Docker down, firewall), 4 = bad user/password, 5 = not authorized
        LOGF("[mqtt] failed, state %d; retry in 2 s\n", g_mqtt.state());
        vTaskDelay(pdMS_TO_TICKS(2000)); continue;
      }
      LOGF("[mqtt] connected\n");
      lastStatus = millis() - 60000;            // send status + battery right away
    }
    g_mqtt.loop();
    Msg m;                                      // drain what capture produced, 50 at a time so loop() keeps running
    int n = 0;
    while (n < 50 && xQueueReceive(g_queue, &m, pdMS_TO_TICKS(n ? 0 : 50)) == pdTRUE) {
      if (!g_mqtt.publish(m.topic, m.payload)) { xQueueSendToFront(g_queue, &m, 0); break; }
      g_published++; n++;
    }
    if (millis() - lastStatus >= 60000) {     // health: queue depth, drops, RSSI, heap (same fields as before)
      lastStatus = millis();
      bool tk = timeKnown();
      char buf[176], tsField[32] = "", st[72], bt[72];
      if (tk) snprintf(tsField, sizeof tsField, "\"ts\":%llu,", (unsigned long long)nowMs());
      snprintf(st, sizeof st, "%s%s", statusTopic, tk ? "" : "/nots");
      snprintf(bt, sizeof bt, "%s%s", battTopic, tk ? "" : "/nots");
      snprintf(buf, sizeof buf,
               "{%s\"queued\":%u,\"dropped\":%u,\"published\":%u,\"rssi\":%d,\"heap\":%u,\"uptime_s\":%u}",
               tsField, (unsigned)uxQueueMessagesWaiting(g_queue), (unsigned)g_dropped,
               (unsigned)g_published, (int)WiFi.RSSI(), (unsigned)ESP.getFreeHeap(), (unsigned)(millis() / 1000));
      g_mqtt.publish(st, buf);
      LOGF("[status] %s\n", buf);
      if (batteryPresent(g_battV)) {            // no battery (USB only): publish nothing, so the tile doesn't show a fake 0 %
        snprintf(buf, sizeof buf, "{%s\"batt_v\":%.3f,\"batt_pct\":%d,\"rssi\":%d,\"wifi_ch\":%d}",
                 tsField, (float)g_battV, battPct(g_battV), (int)WiFi.RSSI(), (int)WiFi.channel());
        g_mqtt.publish(bt, buf);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(10));              // single core: always give the CPU back
  }
}

// ===== MAX30102 capture =====
static MAX30105 ppg;
static const int N = 100;      // 4 s window at 25 samples/s (what the Maxim algorithm expects)
static uint32_t irBuf[N], redBuf[N];
static int head = 0, filled = 0;
static const uint32_t FINGER_IR = 50000;   // IR level that means "something is on the sensor"

// ==== PPG ALGORITHM BEGIN (self-contained: also compiled by the desktop test harness) ====
// Heart rate by autocorrelation. The wrist pulse is small next to slow drifts (pressure, breathing,
// blood-flow waves), so:
//  1. IR and red are band-passed 0.6-3 Hz (4th-order high-pass + 2nd-order low-pass). The steep
//     high-pass removes slow waves that a gentle one lets through; 0.6 Hz still keeps 36 bpm.
//  2. Every second, the last 8 s of the IR pulse's SLOPE (sample-to-sample change, which favours the
//     sharp heartbeat over slow waves) is compared with itself at every shift from 8 to 43 samples
//     (188 to 35 bpm). The shift where it matches best is one heartbeat; q = match quality 0-1.
//  3. HR = median of the last 5 estimates, published only when 3 of them agree within 10 %.
// SpO2 from the "ratio of ratios" R = (AC_red / DC_red) / (AC_ir / DC_ir), with Maxim's calibration
// curve. AC_red = the part of the red signal that moves WITH the IR pulse (regression over 8 s), so
// noise that doesn't follow the heartbeat averages out. Only while HR is valid.
static const int FS = 25;                             // samples per second
static const int FB = 200;                            // 8 s analysis window
static const int WARMUP = 75;                         // 3 s for the filters to settle after contact
static const float Q_MIN = 0.35f;                     // weakest self-match we accept as a pulse
static const float MOTION_MAX = 3.5f;                 // energy ratio between 2 s quarters. Real data: still 1.1-2.1, moving 7-99
static float fbuf[FB], dbuf[FB], rdbuf[FB];           // filtered IR, IR slope, red slope (circular, same samples)
static int fHead = 0, fCount = 0;
static float g_lastQ = 0, g_lastR = 0, g_lastPi = 0, bEnv = 0, g_motion = 0;
static uint32_t g_lastRed = 0;
static int g_agree = 0;
static uint32_t sampleIdx = 0, bLastIdx = 0, ledOffAt = 0;
static bool bArmed = true;

struct Biquad {                                       // RBJ biquad, Butterworth Q
  float b0, b1, b2, a1, a2, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
  void set(bool high, float f0, float fs) {
    float w = 2 * (float)M_PI * f0 / fs, c = cosf(w), al = sinf(w) / (2 * 0.7071f), a0 = 1 + al;
    if (high) { b0 = (1 + c) / 2; b1 = -(1 + c); } else { b0 = (1 - c) / 2; b1 = 1 - c; }
    b2 = b0; b0 /= a0; b1 /= a0; b2 /= a0; a1 = -2 * c / a0; a2 = (1 - al) / a0;
  }
  void reset(float x) {                               // start settled at a constant input x
    float g = (b0 + b1 + b2) / (1 + a1 + a2);         // DC gain: 0 for high-pass, 1 for low-pass
    x1 = x2 = x; y1 = y2 = g * x;
  }
  float step(float x) {
    float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
    x2 = x1; x1 = x; y2 = y1; y1 = y; return y;
  }
};
struct BandPass {                                     // 0.6-3 Hz: two high-pass stages + one low-pass
  Biquad h1, h2, lp;
  void init() { h1.set(true, 0.6f, FS); h2.set(true, 0.6f, FS); lp.set(false, 3.0f, FS); }
  void reset(float x) { h1.reset(x); h2.reset(0); lp.reset(0); }
  float step(float x) { return lp.step(h2.step(h1.step(x))); }
};
static BandPass bpIr, bpRed; static bool bpInit = false; static int bpWarm = 0; static float prevAc = 0, prevRed = 0;

static float hrEst[5]; static int hrEstIdx = 0;
static void hrReset() { for (int i = 0; i < 5; i++) hrEst[i] = 0; fCount = 0; fHead = 0; g_agree = 0; g_motion = 0; }

// Feed every sample (25 Hz). contact = IR level says the sensor is on skin.
static void ppgSample(uint32_t irv, uint32_t redv, bool contact) {
  sampleIdx++;
  if (!bpInit) { bpIr.init(); bpRed.init(); bpInit = true; }
  if (!contact) { bEnv = 0; bpWarm = 0; hrReset(); return; }
  if (bpWarm == 0) { bpIr.reset(irv); bpRed.reset(redv); prevAc = prevRed = 0; }
  float ac = bpIr.step((float)irv), acRed = bpRed.step((float)redv);
  float slope = ac - prevAc, slopeRed = acRed - prevRed; prevAc = ac; prevRed = acRed;
  if (bpWarm < WARMUP) { bpWarm++; return; }
  fbuf[fHead] = ac; dbuf[fHead] = slope; rdbuf[fHead] = slopeRed;
  fHead = (fHead + 1) % FB; if (fCount < FB) fCount++;
  bEnv = fmaxf(fabsf(ac), bEnv * 0.98f);              // recent pulse size, for the LED and the "amp" field
  if (bArmed && bEnv > 15 && ac < -0.4f * bEnv && sampleIdx - bLastIdx > 8) {   // beat LED only
    bArmed = false; bLastIdx = sampleIdx;
#if BEAT_LED
    digitalWrite(LED_BUILTIN, LOW); ledOffAt = millis() + 80;
#endif
  }
  if (ac > 0.2f * bEnv) bArmed = true;
}

// One HR estimate from the last 8 s of IR slope. Returns bpm, 0 = no clean pulse. Sets g_lastQ.
static float autocorrHr() {
  g_lastQ = 0;
  if (fCount < FB) return 0;
  // Motion check: a heartbeat keeps a steady size, a movement doesn't. Compare the pulse energy of the
  // four 2 s quarters of the window; if one is much bigger than another, skip this second.
  float qe[4] = {0, 0, 0, 0};
  for (int i = 0; i < FB; i++) { float v = fbuf[(fHead + i) % FB]; qe[i * 4 / FB] += v * v; }
  float qmin = qe[0], qmax = qe[0];
  for (int k = 1; k < 4; k++) { qmin = fminf(qmin, qe[k]); qmax = fmaxf(qmax, qe[k]); }
  g_motion = qmin > 0 ? qmax / qmin : 99;
  if (g_motion > MOTION_MAX) return 0;
  static float x[FB]; float mean = 0, e = 0;
  for (int i = 0; i < FB; i++) { x[i] = dbuf[(fHead + i) % FB]; mean += x[i]; }
  mean /= FB;
  for (int i = 0; i < FB; i++) { x[i] -= mean; e += x[i] * x[i]; }
  if (e <= 0) return 0;
  const int LMIN = 7, LMAX = 44;                      // r[] needs one lag either side of 8..43
  float r[LMAX + 1] = {0};
  for (int lag = LMIN; lag <= LMAX; lag++) {
    float acc = 0;
    for (int i = 0; i < FB - lag; i++) acc += x[i] * x[i + lag];
    r[lag] = acc / e * FB / (FB - lag);
  }
  int best = 0;                                       // strongest interior peak
  for (int lag = LMIN + 1; lag < LMAX; lag++)
    if (r[lag] > r[lag - 1] && r[lag] >= r[lag + 1] && (!best || r[lag] > r[best])) best = lag;
  if (!best) return 0;
  // A shift of 2 beats matches almost as well as 1 beat, so take the SHORTEST shift whose match is
  // close to the best one (otherwise a fast heart rate can read as half).
  for (int lag = LMIN + 1; lag < best; lag++)
    if (r[lag] > r[lag - 1] && r[lag] >= r[lag + 1] && r[lag] >= 0.85f * r[best]) { best = lag; break; }
  g_lastQ = r[best];
  if (r[best] < Q_MIN) return 0;
  float a = r[best - 1], b = r[best], c = r[best + 1], den = a - 2 * b + c;
  float lag = best + (den != 0 ? 0.5f * (a - c) / den : 0);   // sub-sample peak position
  return 60.0f * FS / lag;
}

// Median of the last 5 estimates, returned only when 3+ agree within 10 % of it.
static int stableHr(float est) {
  hrEst[hrEstIdx] = est; hrEstIdx = (hrEstIdx + 1) % 5;
  float v[5]; int n = 0;
  for (int i = 0; i < 5; i++) if (hrEst[i] > 0) v[n++] = hrEst[i];
  g_agree = 0;
  if (n == 0) return 0;
  for (int i = 1; i < n; i++) for (int j = i; j > 0 && v[j - 1] > v[j]; j--) { float t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
  float med = v[n / 2];
  for (int i = 0; i < n; i++) if (fabsf(v[i] - med) <= 0.1f * med) g_agree++;
  return g_agree >= 3 ? (int)lroundf(med) : 0;
}

// SpO2 from the last 8 s (needs the raw 4 s window only for the light levels). 0 = not usable. Sets g_lastR, g_lastPi.
static int ratioSpo2(const uint32_t* ir, const uint32_t* red, int n) {
  g_lastR = 0; g_lastPi = 0;
  double dcIr = 0, dcRed = 0;
  for (int i = 0; i < n; i++) { dcIr += ir[i]; dcRed += red[i]; }
  dcIr /= n; dcRed /= n; g_lastRed = (uint32_t)dcRed;
  if (fCount < FB || dcIr <= 0 || dcRed <= 0) return 0;
  double sff = 0, sdd = 0, srd = 0;
  for (int i = 0; i < FB; i++) { sff += (double)fbuf[i] * fbuf[i]; sdd += (double)dbuf[i] * dbuf[i]; srd += (double)rdbuf[i] * dbuf[i]; }
  double piIr = sqrt(sff / FB) / dcIr;                // IR pulse size relative to its light level
  g_lastPi = (float)(piIr * 100);
  // Limits from Saul's real wrist data (Dec 17): still = 0.013 %, moving = 0.07-0.24 %. The lower limit
  // only rejects "no pulse at all"; whether the pulse is clean is decided by q, motion and agree.
  if (piIr < 0.00003 || piIr > 0.05 || sdd <= 0) return 0;  // < 0.003 %: no usable pulse
  // Regression on the slopes: the same filter on both channels leaves the ratio unchanged, but the
  // slope favours the sharp heartbeat over leftover slow waves (which would pull R towards 1).
  float R = (float)((srd / sdd) * dcIr / dcRed); g_lastR = R;
  if (R < 0.3f || R > 1.25f) return 0;               // outside the calibration curve
  float sp = -45.060f * R * R + 30.354f * R + 94.845f;
  if (sp > 100) sp = 100;
  return sp < 70 ? 0 : (int)lroundf(sp);
}

// Once a second: combine everything into what gets published.
static const int K = 7;                               // SpO2: last 7 seconds
static int spHist[K]; static bool okHist[K]; static int hIdx = 0;
static int heldHr = 0, heldSp = 0; static uint32_t heldHrAt = 0, heldSpAt = 0;
static int jumpSecs = 0;                              // how long a big jump from the last good HR has lasted
static PpgOut ppgSecond(const uint32_t* ir, const uint32_t* red, int n, bool contact, uint32_t nowS) {
  PpgOut o = {0, 0, 0, 0, 0};
  if (!contact) {                                     // band off: clear everything now
    for (int i = 0; i < K; i++) okHist[i] = false;
    heldHr = heldSp = 0; jumpSecs = 0; g_lastQ = g_lastR = g_lastPi = 0; g_agree = 0;
    return o;
  }
  float est = autocorrHr();                           // this second's estimate (0 = no clean pulse or motion)
  int hr = stableHr(est);
  // A steady movement (scratching, rocking) can look like a pulse at the wrong rate. If the rate jumps
  // more than 20 % from the last good one (seen in the last 30 s), believe it only after 10 s in a row.
  if (hr && heldHr && nowS - heldHrAt <= 30 && abs(hr - heldHr) > heldHr / 5) {
    if (++jumpSecs < 10) hr = 0;
  } else jumpSecs = 0;
  bool pulseOk = hr > 0 && est > 0;                   // SpO2 only from seconds that are clean themselves
  if (hr) { heldHr = hr; heldHrAt = nowS; }
  else if (heldHr && nowS - heldHrAt <= 10) hr = heldHr;   // bridge short gaps
  o.hr = hr;
  int spRaw = ratioSpo2(ir, red, n);
  o.spNow = pulseOk ? spRaw : 0;                      // fresh value only with a live, steady pulse
  spHist[hIdx] = o.spNow; okHist[hIdx] = o.spNow > 0; hIdx = (hIdx + 1) % K;
  int v[K]; int m = 0;
  for (int i = 0; i < K; i++) if (okHist[i]) v[m++] = spHist[i];
  o.nOk = m;
  if (m >= 3) {                                       // 3 good seconds out of 7: fresh value
    for (int i = 1; i < m; i++) for (int j = i; j > 0 && v[j - 1] > v[j]; j--) { int t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
    o.spo2 = v[m / 2]; heldSp = o.spo2; heldSpAt = nowS; o.conf = m >= 5 ? 95 : 85;
  } else if (heldSp && nowS - heldSpAt <= 45) {       // hold the last good value up to 45 s for the display,
    o.spo2 = heldSp; o.conf = 70;                     // with confidence 70 so the nightly scoring (>= 80) ignores repeats
  }
  return o;
}
// ==== PPG ALGORITHM END ====

static void beatLedTick() {
#if BEAT_LED
  if (ledOffAt && (int32_t)(millis() - ledOffAt) >= 0) { digitalWrite(LED_BUILTIN, HIGH); ledOffAt = 0; }
#endif
}

// Look for the MAX30102 (I2C 0x57) on each pin pair; print every I2C address seen so wiring problems are obvious.
static bool findSensor(bool verbose) {
  for (int p = 0; p < 2; p++) {
    Wire.end();
    Wire.begin(I2C_PINS[p][0], I2C_PINS[p][1], 100000);
    char seen[64] = ""; int count = 0;
    for (uint8_t a = 0x08; a < 0x78; a++) {
      Wire.beginTransmission(a);
      if (Wire.endTransmission() == 0) { count++; size_t l = strlen(seen); if (l < 58) snprintf(seen + l, sizeof seen - l, " 0x%02X", a); }
    }
    if (verbose) LOGF("[i2c] %s (SDA GPIO%d, SCL GPIO%d): %s%s\n", I2C_NAMES[p], I2C_PINS[p][0], I2C_PINS[p][1],
                      count ? "found" : "nothing answers", seen);
    Wire.setClock(400000);
    if (ppg.begin(Wire, I2C_SPEED_FAST)) {
      LOGF("[max30102] found on %s, part id 0x%02X%s\n", I2C_NAMES[p], ppg.readPartID(),
           p ? "  (works, but D4/D5 are the XIAO's I2C pins)" : "");
      // LED 0x3C (~12 mA), avg 4, red+IR, 100 Hz -> 25 samples/s, 411 us pulse (18 bit), ADC range 4096 nA
      ppg.setup(0x3C, 4, 2, 100, 411, 4096);
      return true;
    }
  }
  if (verbose) LOGF("[max30102] NOT FOUND. Check: VIN -> 3V3, GND -> GND, SDA -> D4, SCL -> D5 (pins counted from the USB end: "
                    "D0..D6 on one side, D7..D10 on the other). Nothing at all on the bus = power or wiring; "
                    "other addresses but no 0x57 = wrong module.\n");
  return false;
}

static void captureTask(void*) {
  g_sensorOk = findSensor(true);

  uint32_t tick = 0;
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(40));       // poll the FIFO at 25 Hz
    if (xEventGroupGetBits(g_events) & LOW_BATT_REQ) {
      ppg.shutDown();                                // LEDs off, sensor draws ~1 uA
      xEventGroupSetBits(g_events, SENSOR_OFF);
      vTaskSuspend(nullptr);
    }
    if (!g_sensorOk) {                               // retry every 5 s (loose wire, sensor plugged in late)
      ++tick;
      if (tick % 125 == 0) g_sensorOk = findSensor(tick % 750 == 0);   // full I2C report every 30 s
      if (g_sensorOk) { filled = 0; hrReset(); wake = xTaskGetTickCount(); }
      continue;
    }
    ppg.check();
    static uint32_t idleTicks = 0;
    if (!ppg.available()) {
      // No new samples for 3 s: the sensor stopped answering (loose wire, I2C glitch). Don't keep
      // re-analysing the old window, which would publish the same stale HR/SpO2 every second.
      if (++idleTicks >= 75) {
        LOGF("[max30102] no samples for 3 s: sensor lost, searching again\n");
        g_sensorOk = false; idleTicks = 0; filled = 0; hrReset(); bpWarm = 0; tick = 0;
        continue;
      }
    } else idleTicks = 0;
    while (ppg.available()) {
      redBuf[head] = ppg.getFIFORed(); irBuf[head] = ppg.getFIFOIR(); ppg.nextSample();
      ppgSample(irBuf[head], redBuf[head], irBuf[head] > FINGER_IR);
      head = (head + 1) % N; if (filled < N) filled++;
    }
    beatLedTick();
    if (++tick % 25 || filled < N) continue;         // once a second, with a full 4 s window
    static uint32_t ir[N], red[N];
    for (int i = 0; i < N; i++) { ir[i] = irBuf[(head + i) % N]; red[i] = redBuf[(head + i) % N]; }
    int32_t spo2 = 0, hr = 0; int8_t spo2Ok = 0, hrOk = 0;
    maxim_heart_rate_and_oxygen_saturation(ir, N, red, &spo2, &spo2Ok, &hr, &hrOk);
    bool finger = ir[N - 1] > FINGER_IR;
    bool maximOk = finger && spo2Ok && hrOk && hr >= 35 && hr <= 200 && spo2 >= 70 && spo2 <= 100;
    PpgOut o = ppgSecond(ir, red, N, finger, millis() / 1000);
    JsonDocument d;
    d["hr_bpm"] = o.hr;                               // 0 = no valid reading (dashboard hides zeros)
    d["spo2"] = o.spo2;
    d["confidence"] = o.conf;                         // 95/85 fresh, 70 held; scorer trusts SpO2 only at >= 80
    d["hr_raw"] = maximOk ? hr : 0; d["spo2_raw"] = o.spNow;   // Maxim's HR (comparison only), this second's SpO2
    d["ir"] = ir[N - 1];
    // Diagnostics, so a sealed node can be debugged from the Pi:
    //   pi = pulse strength (IR AC/DC, %), r = red/IR ratio behind SpO2, q = pulse self-match 0-1 (0.35+ usable),
    //   agree = how many of the last 5 HR estimates agree (3+ = HR published), amp = filtered pulse size, red = red level
    //   mot = motion check (pulse energy ratio between 2 s quarters; above 3 = movement, second skipped)
    char tmp[16];                                     // values clamped so the JSON number always fits
    snprintf(tmp, sizeof tmp, "%.3f", fminf(fmaxf(g_lastPi, 0), 99.999f)); d["pi"] = serialized(String(tmp));
    snprintf(tmp, sizeof tmp, "%.2f", fminf(fmaxf(g_lastR, -9.99f), 9.99f)); d["r"] = serialized(String(tmp));
    snprintf(tmp, sizeof tmp, "%.2f", fminf(fmaxf(g_lastQ, -1), 1));         d["q"] = serialized(String(tmp));
    snprintf(tmp, sizeof tmp, "%.1f", fminf(g_motion, 99.9f));               d["mot"] = serialized(String(tmp));
    d["agree"] = g_agree; d["amp"] = (int)bEnv; d["red"] = g_lastRed;
    enqueue("sleep/bedroom/wrist/spo2", d);
    g_lastIr = ir[N - 1]; g_lastHr = o.hr; g_lastSpo2 = o.spo2; g_clean = o.nOk;
    if (!finger) LOGF("[ppg] no contact (IR %lu)\n", (unsigned long)ir[N - 1]);
    else if (o.hr) LOGF("[ppg] HR %d (q %.2f, %d/5 agree)  SpO2 %d%s (now %d, R %.2f, PI %.3f %%, %d of 7 ok)\n", o.hr, g_lastQ, g_agree,
                        o.spo2, o.conf == 70 ? " held" : "", o.spNow, g_lastR, g_lastPi, o.nOk);
    else LOGF("[ppg] contact OK, looking for a steady pulse (q %.2f, %d/5 agree, PI %.3f %%); keep still\n", g_lastQ, g_agree, g_lastPi);
  }
}

void setup() {
#if NODE_LOG
  Serial.begin(115200);
  uint32_t t0 = millis(); while (!Serial && millis() - t0 < 2000) delay(10);   // give USB a moment, never hang
  LOGF("\n[node] %s starting on XIAO ESP32-C5 (single core)\n", NODE_ID);
#endif
  pinMode(BAT_VOLT_PIN, INPUT);
  pinMode(BAT_VOLT_PIN_EN, OUTPUT); digitalWrite(BAT_VOLT_PIN_EN, LOW);
  pinMode(LED_BUILTIN, OUTPUT); digitalWrite(LED_BUILTIN, HIGH);   // active LOW: HIGH = off
  // Woken from a low-battery sleep: carry on only once the cell is clearly recharged, else sleep 10 more minutes.
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER) {
    float v = readBattery();
    if (batteryPresent(v) && v < LOW_BATT_V + 0.15f) {
      LOGF("[batt] %.2f V, still low: sleeping 10 more minutes\n", v);
      esp_sleep_enable_timer_wakeup(10ULL * 60 * 1000000);
      esp_deep_sleep_start();
    }
  }
  g_queue  = xQueueCreate(120, sizeof(Msg));                       // ~2 min of readings while Wi-Fi is down
  g_events = xEventGroupCreate();
  // One core: no pinning. Capture outranks comms so the 25 Hz sensor loop always runs on time.
  xTaskCreate(captureTask, "capture", 8192, nullptr, 5, nullptr);
  xTaskCreate(commsTask,   "comms",   8192, nullptr, 3, nullptr);
}
void loop() { vTaskDelete(nullptr); }

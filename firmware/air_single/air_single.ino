// air_single.ino: one-file version of firmware/air (room air node). Contains a password: do not share.
// ---- Your settings: only WIFI_PASS needs filling in ----
#define WIFI_SSID "ACSO"
#define WIFI_PASS "YOUR-WIFI-PASSWORD"
#define MQTT_HOST "10.0.0.127"
#define MQTT_USER "sleep"
#define MQTT_PASS "YOUR-MQTT-PASSWORD"
#define NODE_ID   "air"
#define WIFI_MODEM_SLEEP false        // USB powered
// ---------------------------------------------------------

// Room air node: ESP32-S3-DevKitC-1 N16R8 (default) or XIAO ESP32S3, on USB power, placed 1-2 m from the bed at head height,
// away from windows/vents and away from the bedside mics (the PMS5003 has a fan).
//   SCD41   - true CO2 (photoacoustic NDIR), 400-5000 ppm, plus T/RH     I2C, addr 0x62
//   SGP41   - VOC and NOx indexes (Sensirion gas index algorithm)       I2C, addr 0x59
//   PMS5003 - PM1 / PM2.5 / PM10 (laser, fan)                           UART 9600, VCC from the board's 5V pin
//             Plug the 8-pin 1.25 mm cable into the sensor; pin 1 is marked on the sensor's label/connector.
//             Only 4 wires are used: pin1 VCC, pin2 GND, pin4 RX, pin5 TX. Pin3 SET and pin6 RESET stay
//             unconnected (pulled up inside = awake); pins 7 and 8 are not connected inside the sensor.
//             Never plug its cable into USB: it is a 5 V UART device, not USB.
//   TSL2591 - room light in lux, 0.0002 to 88,000 lux, plus IR share    I2C, addr 0x29, any free hub channel (found automatically)
//             Breakout pins: VIN -> 3.3V, GND -> GND, SDA -> SDA, SCL -> SCL (INT and 3vo unused).
//             Qwiic cable colors: red 3.3V, black GND, blue SDA, yellow SCL.
//             Point it at the room (not at a lamp or window directly); tape over the DevKitC's red power LED.
//   O2      - DFRobot Gravity electrochemical oxygen sensor (SEN0322), 0-25 %Vol   I2C, addr 0x71-0x73, any free hub channel
//             (found automatically). Its DIP switches A0/A1 pick the address: 00 = 0x70 CLASHES with the hub, so use
//             01 (0x71), 10 (0x72) or 11 (0x73). Room air is 20.9 %; the cell needs ~3 min to settle after power-up.
//             Calibrate once: leave it in a ventilated room for 10+ min, then type "o2cal" in Serial Monitor (sets 20.9 %).
//             No extra library needed (plain I2C, same registers as DFRobot's library).
// Pins                      DevKitC-1            XIAO ESP32S3
//   I2C SDA / SCL           GPIO8 / GPIO9        D4 (GPIO5) / D5 (GPIO6)   (to the Modulino Hub main input)
//   PMS pin5 TX -> board RX GPIO18               D7 (GPIO44)
//   PMS pin4 RX <- board TX GPIO17               D6 (GPIO43)
//   PMS pin1 VCC            5V pin               5V pin                    (needs 4.5-5.5 V, ~100 mA with the fan on)
//   PMS pin2 GND            GND                  GND
//   PMS pin3 SET            not connected        not connected             (optional: GPIO16, then set PIN_PMS_SET 16)
//             Its logic is 3.3 V, so no level shifter is needed.
// The PMS5003 sleeps between readings (UART sleep command, so SET can stay unconnected): it wakes for
// 30 s every 5 min (the datasheet's settling time), which keeps its fan quiet most of the night and
// extends laser life. Until the first good reading it stays awake and is checked every 30 s.
// The protocol is handled in this sketch (no PMS library needed).
// Arduino: board "ESP32S3 Dev Module" (Flash 16MB, PSRAM OPI) or "XIAO_ESP32S3"; "USB CDC On Boot: Enabled". Libraries: "Sensirion I2C SCD4x" (1.x),
//   "Adafruit SHT31 Library", "Adafruit TSL2591 Library", "Sensirion I2C SGP41", "Sensirion Gas Index Algorithm",
//   PubSubClient, ArduinoJson. Copy ../common/xiao_rtos_mqtt.h and secrets.h (NODE_ID "air").
// VOC/NOx indexes learn the room's baseline over ~hours to days: keep the node powered.
//
// Sensors are switched on below as they arrive. With only the SCD41 you need just the
// "Sensirion I2C SCD4x" and "Adafruit SHT31 Library" (plus PubSubClient, ArduinoJson).
#define HAVE_SCD41   1     // CO2 on hub channel 0
#define HAVE_SHT31   1     // room temperature + humidity (more accurate than the SCD41's self-heated reading)
#define HAVE_SGP41   1     // VOC + NOx index (no CO2: the SGP41 cannot measure CO2)
#define HAVE_PMS5003 0     // 0 = the PMS5003 runs on its own board (firmware/pms_node); 1 = wired here (TXD -> GPIO18, RXD -> GPIO17)
#define HAVE_TSL2591 1     // room light (lux), on any free hub channel
#define HAVE_O2      1     // DFRobot Gravity O2 % (SEN0322), on any free hub channel, DIP address 0x71-0x73

// I2C sensors go through the Arduino Modulino Hub (TCA9548A mux, address 0x70 with its 3 jumpers open).
// Hub main input on GPIO8 (SDA) / GPIO9 (SCL); each sensor on its own hub channel (0-7).
// Vertical hub connectors = channels 0, 1, 4, 5; horizontal = 2, 3, 6, 7.
#define USE_MUX      1
#define MUX_ADDR     0x70
#define MUX_CH_SCD41 0
#define MUX_CH_SHT31 1     // SHT31-D at address 0x44 (ADR pin unconnected)
#define MUX_CH_SGP41 5     // SGP41 at address 0x59
#define MUX_CH_TSL   -1    // TSL2591 at 0x29: -1 = search every hub channel for it (or set 0-7 to pin it)
#define MUX_CH_O2    -1    // O2 sensor at 0x71-0x73: -1 = search every hub channel for it (or set 0-7 to pin it)

#include <Wire.h>
#if HAVE_SCD41
#include <SensirionI2cScd4x.h>
#endif
#if HAVE_SHT31
#include <Adafruit_SHT31.h>
#endif
#if HAVE_SGP41
#include <SensirionI2CSgp41.h>
#include <VOCGasIndexAlgorithm.h>
#include <NOxGasIndexAlgorithm.h>
#endif
#if HAVE_TSL2591
#include <Adafruit_TSL2591.h>
#endif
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

struct Msg { char topic[48]; char payload[320]; };   // diag grew past 176 bytes with the O2 field (queue of 120 = ~43 KB, plenty of heap)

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
  uint32_t lastStatus = 0, lastWifiTry = 0, mqttDownSince = 0, wifiDownSince = 0; int mqttFails = 0;
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      if (!wifiDownSince) wifiDownSince = millis();
      if (millis() - lastWifiTry > 5000) { lastWifiTry = millis(); LOGF("[wifi] lost, reconnecting\n"); WiFi.reconnect(); }
      if (millis() - wifiDownSince > 5UL * 60 * 1000) {     // 5 min without Wi-Fi: full restart (reconnect alone can stall)
        LOGF("[node] no Wi-Fi for 5 min: restarting\n"); vTaskDelay(pdMS_TO_TICKS(200)); ESP.restart();
      }
      vTaskDelay(pdMS_TO_TICKS(500)); continue;
    }
    wifiDownSince = 0;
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

// ===== Air node =====

#if HAVE_SCD41
static SensirionI2cScd4x scd;
#endif
#if HAVE_SHT31
static Adafruit_SHT31 sht;
#endif
#if HAVE_SGP41
static SensirionI2CSgp41 sgp;
static VOCGasIndexAlgorithm vocAlgo;
static NOxGasIndexAlgorithm noxAlgo;
#endif
#define BOARD_DEVKITC 1                       // 0 = XIAO ESP32S3
#if BOARD_DEVKITC
static const int PIN_SDA = 8, PIN_SCL = 9, PIN_PMS_RX = 18, PIN_PMS_TX = 17;
#else
static const int PIN_SDA = 5, PIN_SCL = 6, PIN_PMS_RX = 44, PIN_PMS_TX = 43;
#endif
#define PIN_PMS_SET -1                        // -1 = SET unconnected (sleep by UART command); or the GPIO wired to SET
#define PMS_MAX_UG 1000                       // above this the reading is garbage (the PMS5003's range is 0-500, max 1000)
#if HAVE_PMS5003
// PMS5003 protocol done here (no library): it streams a 32-byte frame every 1-2.3 s while awake
// ("active mode", its power-up default), so reading needs only its TX wire; our TX is only for sleep/wake.
static HardwareSerial pmsSerial(1);
static uint8_t  pmsBuf[32], pmsLen = 0, pmsRaw[8], pmsRawN = 0;
static uint32_t pmsBytes = 0, pmsFrames = 0, pmsBadSum = 0, pmsFrameSec = 0;
static uint16_t pmsPm1 = 0, pmsPm25 = 0, pmsPm10 = 0;
static bool     pmsEverOk = false;
static void pmsCmd(uint8_t c, uint8_t hi, uint8_t lo) {   // 42 4D cmd dataH dataL sumH sumL
  uint8_t f[7] = {0x42, 0x4D, c, hi, lo, 0, 0};
  uint16_t sum = 0; for (int i = 0; i < 5; i++) sum += f[i];
  f[5] = sum >> 8; f[6] = sum & 0xFF;
  pmsSerial.write(f, 7); pmsSerial.flush();
}
static void pmsFeed(uint8_t b, uint32_t sec) {
  pmsBytes++; pmsRaw[pmsRawN++ % 8] = b;
  if (pmsLen == 0) { if (b == 0x42) pmsBuf[pmsLen++] = b; return; }
  if (pmsLen == 1) { if (b == 0x4D) pmsBuf[pmsLen++] = b; else pmsLen = (b == 0x42) ? 1 : 0; return; }
  pmsBuf[pmsLen++] = b;
  if (pmsLen == 4 && ((pmsBuf[2] << 8) | pmsBuf[3]) != 28) { pmsLen = 0; return; }   // command reply, not data
  if (pmsLen < 32) return;
  pmsLen = 0;
  uint16_t sum = 0; for (int i = 0; i < 30; i++) sum += pmsBuf[i];
  if (sum != ((pmsBuf[30] << 8) | pmsBuf[31])) { pmsBadSum++; return; }
  // bytes 10-15: PM1 / PM2.5 / PM10 "atmospheric environment" (meant for room air, not the factory CF=1 values)
  pmsPm1 = (pmsBuf[10] << 8) | pmsBuf[11]; pmsPm25 = (pmsBuf[12] << 8) | pmsBuf[13]; pmsPm10 = (pmsBuf[14] << 8) | pmsBuf[15];
  pmsFrames++; pmsFrameSec = sec;
}
#endif

static inline float r2(float x) { return roundf(x * 100.0f) / 100.0f; }   // keep payloads short

// ---------- Sensor health: every sensor keeps its own status, printed every 30 s ----------
// state: -1 = switched off in code, 0 = missing/failing, 1 = OK. Published every 60 s on sleep/bedroom/air/diag.
// (Member functions, not free functions: the Arduino IDE auto-generates prototypes for free functions
//  above the struct, which breaks compilation.)
struct Health {
  const char* name; int ch; uint8_t addr; int state;
  uint32_t ok, fail; int lastErr; char last[128];
  void good(const char* fmt, ...) {
    state = 1; ok++; lastErr = 0;
    va_list a; va_start(a, fmt); vsnprintf(last, sizeof(last), fmt, a); va_end(a);
  }
  void bad(int err, const char* fmt, ...) {
    state = 0; fail++; lastErr = err;
    va_list a; va_start(a, fmt); vsnprintf(last, sizeof(last), fmt, a); va_end(a);
  }
  void report() const {
    const char* st = state < 0 ? "OFF    " : state ? "OK     " : "PROBLEM";
    if (ch >= 0) LOGF("[%-7s] ch%d %s %s  (good %lu, failed %lu)\n", name, ch, st, last, (unsigned long)ok, (unsigned long)fail);
    else         LOGF("[%-7s]     %s %s  (good %lu, failed %lu)\n", name, st, last, (unsigned long)ok, (unsigned long)fail);
  }
};
static Health hSht = {"sht31",   MUX_CH_SHT31, 0x44, -1, 0, 0, 0, ""};
static Health hSgp = {"sgp41",   MUX_CH_SGP41, 0x59, -1, 0, 0, 0, ""};
static Health hScd = {"scd41",   MUX_CH_SCD41, 0x62, -1, 0, 0, 0, ""};
static Health hPms = {"pms5003", -1,           0,    -1, 0, 0, 0, ""};
static Health hTsl = {"tsl2591", MUX_CH_TSL,   0x29, -1, 0, 0, 0, ""};
static Health hO2  = {"o2",      MUX_CH_O2,    0x73, -1, 0, 0, 0, ""};

// Enable one mux channel (one bit per channel). All channels are off after power-up.
static bool muxSelect(uint8_t ch) {
#if USE_MUX
  Wire.beginTransmission(MUX_ADDR); Wire.write((uint8_t)(1u << ch));
  return Wire.endTransmission() == 0;
#else
  return true;
#endif
}
static bool answers(uint8_t addr) { Wire.beginTransmission(addr); return Wire.endTransmission() == 0; }

// Boot: list every device on every hub channel, so a sensor on the wrong channel is obvious.
static void busScan() {
#if USE_MUX
  if (!answers(MUX_ADDR)) { LOGF("[scan] hub NOT FOUND at 0x%02X: check the cable from GPIO%d/%d to the hub input\n", MUX_ADDR, PIN_SDA, PIN_SCL); return; }
  LOGF("[scan] hub found at 0x%02X\n", MUX_ADDR);
  for (uint8_t ch = 0; ch < 8; ch++) {
    muxSelect(ch);
    char line[96] = ""; int n = 0;
    for (uint8_t a = 1; a < 127; a++)
      if (a != MUX_ADDR && answers(a)) n += snprintf(line + n, sizeof(line) - n, " 0x%02X", a);
    LOGF("[scan] channel %u:%s\n", ch, n ? line : " (empty)");
  }
  LOGF("[scan] expected: SCD41 0x62 on ch%d, SHT31 0x44 on ch%d, SGP41 0x59 on ch%d, TSL2591 0x29 and O2 0x71-0x73 on any free channel\n",
       MUX_CH_SCD41, MUX_CH_SHT31, MUX_CH_SGP41);
  LOGF("[scan] (an O2 sensor left at address 0x70 hides behind the hub and never shows up: set its DIP switches to 01, 10 or 11)\n");
#else
  char line[96] = ""; int n = 0;
  for (uint8_t a = 1; a < 127; a++) if (answers(a)) n += snprintf(line + n, sizeof(line) - n, " 0x%02X", a);
  LOGF("[scan] I2C bus:%s\n", n ? line : " (empty)");
#endif
}

// ---------- Per-sensor start-up (also re-run every 30 s for a missing sensor, so a fixed cable is picked up live) ----------
#if HAVE_SHT31
static void shtInit() {
  muxSelect(hSht.ch);
  if (sht.begin(0x44)) { hSht.state = 1; snprintf(hSht.last, sizeof(hSht.last), "found at 0x44"); LOGF("[sht31] found on channel %d\n", hSht.ch); }
  else hSht.bad(-1, "no reply at 0x44: check its cable to hub channel %d", hSht.ch);
}
#endif

#if HAVE_SGP41
static uint32_t sgpSince = 0;                // second the SGP41 was found (it needs 10 s of conditioning)
static void sgpInit(uint32_t sec) {
  muxSelect(hSgp.ch); sgp.begin(Wire);
  uint16_t sn[3] = {0}, test = 0;
  uint16_t e = sgp.getSerialNumber(sn);
  if (e) { hSgp.bad(e, "no reply at 0x59 (err %u): check SDA/SCL, hub socket %d, 3.3 V", e, hSgp.ch); return; }
  uint16_t et = sgp.executeSelfTest(test);   // ~320 ms
  bool ok = (et == 0 && test == 0xD400);
  LOGF("[sgp41] found on channel %d, serial %04x%04x%04x, self-test 0x%04X (err %u) %s\n",
       hSgp.ch, sn[0], sn[1], sn[2], test, et, ok ? "OK" : "FAILED");
  if (!ok) { hSgp.bad(et ? et : test, "self-test FAILED (0x%04X, err %u): the sensor chip is faulty", test, et); return; }
  hSgp.state = 1; sgpSince = sec; snprintf(hSgp.last, sizeof(hSgp.last), "found, warming up");
}
#endif

#if HAVE_TSL2591
// Auto-range: start at the most sensitive setting (bedroom at night is ~0-1 lux) and step down
// when the sensor nears saturation (lamp, daylight). Every step uses 200 ms integration (one read ~0.25 s).
static Adafruit_TSL2591 tsl(2591);
static const tsl2591Gain_t TSL_GAINS[] = {TSL2591_GAIN_MAX, TSL2591_GAIN_HIGH, TSL2591_GAIN_MED, TSL2591_GAIN_LOW};
static const char* TSL_GAIN_NAMES[] = {"9876x", "428x", "25x", "1x"};
static int tslLevel = 0;
static float tslLux = NAN, tslIrPct = NAN;
static bool tslSaturated = false;
static void tslInit() {
  int found = -1;
#if USE_MUX
  if (MUX_CH_TSL >= 0) { if (muxSelect(MUX_CH_TSL) && answers(0x29)) found = MUX_CH_TSL; }
  else for (int ch = 0; ch < 8 && found < 0; ch++) if (muxSelect(ch) && answers(0x29)) found = ch;
#else
  if (answers(0x29)) found = 0;
#endif
  if (found < 0) {
    if (MUX_CH_TSL >= 0) hTsl.bad(-1, "no reply at 0x29 on hub channel %d: check its cable (VIN to 3.3V)", MUX_CH_TSL);
    else hTsl.bad(-1, "not found at 0x29 on any hub channel: check its cable (VIN to 3.3V, SDA/SCL not swapped)");
    return;
  }
  hTsl.ch = found; muxSelect(found);
  if (!tsl.begin(&Wire, 0x29)) { hTsl.bad(-2, "something answers at 0x29 on channel %d but it is not a TSL2591", found); return; }
  tslLevel = 0;
  tsl.setGain(TSL_GAINS[tslLevel]); tsl.setTiming(TSL2591_INTEGRATIONTIME_200MS);
  hTsl.state = 1; snprintf(hTsl.last, sizeof(hTsl.last), "found, waiting for first reading");
  LOGF("[tsl2591] found on hub channel %d\n", found);
}
// One reading (blocks ~250 ms). Returns true when tslLux holds a fresh value.
static bool tslRead() {
  if (!muxSelect(hTsl.ch)) { hTsl.bad(-1, "hub did not answer"); return false; }
  if (!answers(0x29)) { hTsl.bad(-1, "stopped answering on channel %d: cable loose?", hTsl.ch); return false; }
  uint32_t lum = tsl.getFullLuminosity();
  uint16_t ir = lum >> 16, full = lum & 0xFFFF;
  bool sat = full >= 60000 || ir >= 60000;
  if (sat && tslLevel < 3) {                    // too bright for this gain: less sensitive, read again next time
    tsl.setGain(TSL_GAINS[++tslLevel]); return false;
  }
  if (!sat && full < 300 && tslLevel > 0) {     // too dark for this gain: more sensitive (unless 0 even at max)
    tsl.setGain(TSL_GAINS[--tslLevel]); return false;
  }
  float lux = sat ? 88000.0f : tsl.calculateLux(full, ir);
  if (lux < 0) lux = 0;
  tslSaturated = sat;
  tslLux = lux;
  tslIrPct = full > 50 && !sat ? 100.0f * ir / full : NAN;   // share of infrared: LEDs low, daylight mid, bulbs/fire high
  hTsl.good("%.3f lux (gain %s, full %u, IR %u)%s", lux, TSL_GAIN_NAMES[tslLevel], full, ir, sat ? " SATURATED" : "");
  return true;
}
// Short numbers for the payload: 3 decimals in the dark, fewer when bright. Never 0, so a log-scale chart can show it.
static float luxRound(float l) {
  if (l < 0.001f) return 0.001f;
  if (l < 10) return roundf(l * 1000) / 1000;
  if (l < 1000) return roundf(l * 10) / 10;
  return roundf(l);
}
#endif

#if HAVE_O2
// DFRobot Gravity O2 (SEN0322) over plain I2C. Registers as in DFRobot_OxygenSensor: 0x03 = 3 data bytes
// (integer, tenths, hundredths), 0x0A = 2-byte calibration key (x1000), 0x08 = user calibration (vol x 10),
// 0x0F = version (0x01 new firmware, 0xFF old).
#define O2_REG_DATA 0x03
#define O2_REG_USER_CAL 0x08
#define O2_REG_KEY 0x0A
#define O2_REG_VERSION 0x0F
#define O2_WARMUP_S 180                       // electrochemical cell settling time after power-up (not sent before)
#define O2_MIN 15.0f                          // a bedroom is ~20.9 %: outside 15-25 % the reading is wrong
#define O2_MAX 25.0f
#define O2_AVG 12                             // moving average of the last 12 reads (one every 5 s = 1 min)
static float o2Key = 20.9f / 120.0f, o2Avg = NAN;
static float o2Buf[O2_AVG]; static int o2N = 0, o2Pos = 0;
static uint32_t o2Since = 0;
static uint8_t o2Version = 0;
// Failure handling (Dec 14 fix): one failed read used to count as "sensor lost", which re-ran the search and restarted
// the 3-min warm-up. With occasional read errors the warm-up never finished, so nothing was sent for hours.
// Now: each read retries once; the sensor counts as lost only after O2_LOST_AFTER failed reads in a row (~1 min);
// warm-up restarts only if it was gone long enough to have lost power; an implausible value is skipped, not "lost".
#define O2_LOST_AFTER 12
static bool o2Missing = true, o2EverFound = false, o2Plausible = false;
static int o2FailRun = 0; static uint32_t o2SoftFails = 0, o2LostAt = 0;
static bool o2ReadReg(uint8_t reg, uint8_t* buf, uint8_t n, uint16_t waitMs) {
  Wire.beginTransmission(hO2.addr); Wire.write(reg);
  if (Wire.endTransmission() != 0) return false;
  if (waitMs) delay(waitMs);
  if (Wire.requestFrom(hO2.addr, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}
static bool o2ReadKey() {
  uint8_t v[2];
  if (!o2ReadReg(O2_REG_KEY, v, 2, 50)) return false;
  uint16_t k = ((uint16_t)v[1] << 8) | v[0];
  o2Key = k == 0 ? 20.9f / 120.0f : k / 1000.0f;
  return true;
}
static void o2Init(uint32_t sec) {
  int found = -1; uint8_t addr = 0;
  for (int ch = (MUX_CH_O2 >= 0 ? MUX_CH_O2 : 0); ch < (MUX_CH_O2 >= 0 ? MUX_CH_O2 + 1 : 8) && found < 0; ch++) {
    if (!muxSelect(ch)) break;
    for (uint8_t a = 0x71; a <= 0x73; a++) if (answers(a)) { found = ch; addr = a; break; }
  }
  if (found < 0) {
    hO2.bad(-1, "not found at 0x71-0x73 on any hub channel: check its cable (VCC 3.3V) and DIP switches (not 00)");
    return;
  }
  hO2.ch = found; hO2.addr = addr; muxSelect(found);
  uint8_t v = 0; o2ReadReg(O2_REG_VERSION, &v, 1, 0); o2Version = v;
  if (!o2ReadKey()) { hO2.bad(-2, "answers at 0x%02X on channel %d but the calibration key read failed", addr, found); return; }
  bool coldStart = !o2EverFound || sec - o2LostAt > 120;     // gone 2+ min: treat as a fresh power-up
  if (coldStart) { o2N = 0; o2Pos = 0; o2Avg = NAN; o2Since = sec; }
  o2EverFound = true; o2Missing = false; o2FailRun = 0;
  hO2.state = 1; snprintf(hO2.last, sizeof(hO2.last), coldStart ? "found, warming up (%d s)" : "found again (no new warm-up)", O2_WARMUP_S);
  LOGF("[o2] found on hub channel %d at 0x%02X (firmware %s, key %.4f)\n", found, addr,
       v == 0x01 ? "new" : v == 0xFF ? "old" : "?", o2Key);
}
// One reading (blocks ~100 ms). Updates o2Avg; returns false on an I2C error.
static bool o2Read(uint32_t sec) {
  uint8_t b[3]; bool ok = false;
  for (int attempt = 0; attempt < 2 && !ok; attempt++) {
    if (attempt) delay(20);
    ok = muxSelect(hO2.ch) && o2ReadReg(O2_REG_DATA, b, 3, 100);
  }
  if (!ok) {
    o2SoftFails++; hO2.fail++;
    if (++o2FailRun >= O2_LOST_AFTER) {
      hO2.bad(-1, "%d reads in a row failed: lost (cable loose?), searching again", o2FailRun);
      o2Missing = true; o2LostAt = sec;
    }
    return false;
  }
  o2FailRun = 0;
  float v = o2Key * (b[0] + b[1] / 10.0f + b[2] / 100.0f);
  o2Buf[o2Pos] = v; o2Pos = (o2Pos + 1) % O2_AVG; if (o2N < O2_AVG) o2N++;
  float sum = 0; for (int i = 0; i < o2N; i++) sum += o2Buf[i];
  o2Avg = sum / o2N;
  o2Plausible = o2Avg >= O2_MIN && o2Avg <= O2_MAX;
  if (sec - o2Since < O2_WARMUP_S) hO2.good("warming up: %.2f %% (sent after %d s)", v, O2_WARMUP_S);
  else if (!o2Plausible)
    hO2.bad(-3, "%.2f %% is implausible for a room (expect ~20.9): not sent; run \"o2cal\" in fresh air, or the cell is dead", o2Avg);
  else hO2.good("%.2f %% O2 (1-min average; now %.2f; %lu read errors since boot)%s", o2Avg, v, (unsigned long)o2SoftFails,
                fabsf(o2Avg - 20.9f) > 0.6f ? "  far from 20.9: calibrate with \"o2cal\" in a ventilated room" : "");
  return true;
}
static bool o2Sendable(uint32_t sec) { return !o2Missing && o2Plausible && sec - o2Since >= O2_WARMUP_S && !isnan(o2Avg); }
// "o2cal": tell the sensor the air around it is 20.9 % (DFRobot's calibrate(20.9, 0)). Do it in a ventilated room
// (window open a while, nobody breathing right on it) after the sensor has been powered 10+ minutes.
static void o2Calibrate() {
  if (o2Missing) { LOGF("[o2] not found: nothing to calibrate\n"); return; }
  muxSelect(hO2.ch);
  Wire.beginTransmission(hO2.addr); Wire.write(O2_REG_USER_CAL); Wire.write((uint8_t)209);
  bool ok = Wire.endTransmission() == 0;
  delay(100); o2ReadKey(); o2N = 0; o2Pos = 0; o2Avg = NAN;
  LOGF("[o2] calibration to 20.9 %% %s (new key %.4f)\n", ok ? "done" : "FAILED", o2Key);
}
#endif

#if HAVE_SCD41
static bool scdStart() {
  for (int i = 0; i < 3; i++) {
    muxSelect(hScd.ch);
    int16_t e = scd.startPeriodicMeasurement();
    if (e == 0) { LOGF("[scd41] periodic measurement started\n"); return true; }
    LOGF("[scd41] start failed, error %d; retrying\n", e);
    delay(500);
  }
  return false;
}
// Trust: a passed self-test trusts the CO2 at once. Some SCD41s (seen: variant 0x1441, status 512) fail the
// self-test word yet read real CO2, so a failed self-test puts the sensor on probation instead: it is trusted
// after SCD_PROBATION readings in a row (~1 min) that are all plausible (SCD_MIN..SCD_MAX ppm) and not stuck
// on one value. Any implausible reading later (0, or out of range) drops trust and starts probation again.
#define SCD_MIN 350
#define SCD_MAX 6000
#define SCD_PROBATION 12
#define SCD_FRC_PPM 420                       // outdoor air, used by the "frc" Serial command
static bool scdDiagDone = false, scdFound = false, scdTrusted = false;
static bool scdSelfTestOk = false; static uint16_t scdSelfTest = 0xFFFF;
static int scdRun = 0; static uint16_t scdRunMin = 0xFFFF, scdRunMax = 0;
static void scdProbationReset() { scdRun = 0; scdRunMin = 0xFFFF; scdRunMax = 0; }
// Returns true when this reading may be published.
static bool scdCheck(uint16_t c) {
  bool plausible = c >= SCD_MIN && c <= SCD_MAX;
  if (!plausible) {
    if (scdTrusted) LOGF("[scd41] CO2 %u ppm is implausible: no longer trusted, back on probation\n", c);
    scdTrusted = false; scdProbationReset(); return false;
  }
  if (scdTrusted) return true;
  scdRun++; if (c < scdRunMin) scdRunMin = c; if (c > scdRunMax) scdRunMax = c;
  if (scdRun >= SCD_PROBATION) {
    if (scdRunMax - scdRunMin >= 2) {
      scdTrusted = true;
      LOGF("[scd41] TRUSTED: %d plausible readings (%u-%u ppm) despite self-test status %u; CO2 is now sent\n",
           scdRun, scdRunMin, scdRunMax, scdSelfTest);
      return true;
    }
    LOGF("[scd41] %d readings all stuck at %u ppm: not trusted, still on probation\n", scdRun, c);
    scdProbationReset();
  }
  return false;
}
// Forced recalibration: type "frc" in Serial Monitor after the sensor has sat in fresh outdoor air
// (or at an open window with a breeze, nobody breathing near it) for 3+ minutes.
static void scdForcedRecal() {
  LOGF("[scd41] forced recalibration to %d ppm...\n", SCD_FRC_PPM);
  muxSelect(hScd.ch);
  scd.stopPeriodicMeasurement(); delay(500);
  uint16_t corr = 0xFFFF;
  int16_t e = scd.performForcedRecalibration(SCD_FRC_PPM, corr);
  if (e || corr == 0xFFFF) LOGF("[scd41] recalibration FAILED (err %d): it must run in periodic mode for 3 min first\n", e);
  else LOGF("[scd41] recalibrated: offset changed by %d ppm\n", (int)corr - 0x8000);
  scdTrusted = scdSelfTestOk; scdProbationReset();
  scdStart();
}
static void scdInit() {
  muxSelect(hScd.ch);
  scd.begin(Wire, SCD41_I2C_ADDR_62);
  scd.wakeUp(); scd.stopPeriodicMeasurement(); delay(500);
  scd.reinit(); delay(30);
  uint64_t serial = 0;
  int16_t e = scd.getSerialNumber(serial);
  if (e) { hScd.bad(e, "no reply at 0x62 (err %d): check its cable to hub channel %d", e, hScd.ch); return; }
  scdFound = true;
  LOGF("[scd41] found, serial %llx\n", (unsigned long long)serial);
  if (!scdDiagDone) {                         // once per boot (~15 s): variant, self-test, single shot
    scdDiagDone = true;
    uint16_t v = 0, st = 0xFFFF, c = 0; float tt = 0, hh = 0;
    scd.getSensorVariantRaw(v);
    int16_t et = scd.performSelfTest(st);
    int16_t es = scd.measureSingleShot();
    if (es == 0) es = scd.readMeasurement(c, tt, hh);
    LOGF("[scd41] variant 0x%04X, self-test status %u (err %d), single-shot CO2 %u ppm %.1f C (err %d)\n", v, st, et, c, tt, es);
    scdSelfTest = st; scdSelfTestOk = (et == 0 && st == 0); scdTrusted = scdSelfTestOk;
    if (!scdSelfTestOk) {
      LOGF("[scd41] self-test status %u is not 0: on probation, CO2 is sent once ~1 min of readings look real\n", st);
      hScd.bad(et ? et : st, "self-test status %u: on probation, waiting for plausible readings", st);
      scdStart(); return;
    }
  }
  hScd.state = 1; snprintf(hScd.last, sizeof(hScd.last), "found, waiting for first reading");
  scdStart();
}
#endif

// Core 0: 1 Hz loop (the SGP41 index algorithm needs exactly 1 Hz); CO2 every 5 s; report + publish every 30 s.
static void captureTask(void*) {
  Wire.begin(PIN_SDA, PIN_SCL, 100000);
  Serial.setTimeout(50);                      // Serial commands must not stall the 1 Hz loop
  busScan();
#if HAVE_SHT31
  shtInit();
#else
  snprintf(hSht.last, sizeof(hSht.last), "switched off in code (HAVE_SHT31 0)");
#endif
#if HAVE_SGP41
  sgpInit(0);
#else
  snprintf(hSgp.last, sizeof(hSgp.last), "switched off in code (HAVE_SGP41 0)");
#endif
#if HAVE_SCD41
  scdInit();
#else
  snprintf(hScd.last, sizeof(hScd.last), "switched off in code (HAVE_SCD41 0; set 1 when the new SCD41 arrives)");
#endif
#if HAVE_TSL2591
  tslInit();
#else
  snprintf(hTsl.last, sizeof(hTsl.last), "switched off in code (HAVE_TSL2591 0)");
#endif
#if HAVE_O2
  o2Init(0);
#else
  snprintf(hO2.last, sizeof(hO2.last), "switched off in code (HAVE_O2 0)");
#endif
#if HAVE_PMS5003
  pmsSerial.begin(9600, SERIAL_8N1, PIN_PMS_RX, PIN_PMS_TX);
  if (PIN_PMS_SET >= 0) { pinMode(PIN_PMS_SET, OUTPUT); digitalWrite(PIN_PMS_SET, HIGH); }
  pmsCmd(0xE4, 0, 1);                         // wake (in case it was left asleep by a previous run)
  pmsCmd(0xE1, 0, 1);                         // active mode: it streams frames by itself
  hPms.state = 1; snprintf(hPms.last, sizeof(hPms.last), "waiting for first reading (checked every 30 s until one arrives)");
#else
  snprintf(hPms.last, sizeof(hPms.last), "not on this node (HAVE_PMS5003 0): its own pms_node board sends it");
#endif
  waitForTime();

  float t = 25, rh = 50;                      // room T/RH (SHT31, else SCD41): compensates the SGP41
  uint16_t co2 = 0;
  int32_t voc = 0, nox = 0; uint16_t rawVoc = 0, rawNox = 0;
  uint32_t sec = 0, lastScd = 0;
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(1000));
    sec++;
    if (Serial.available()) {                 // Serial Monitor commands (line ending "Newline")
      String cmd = Serial.readStringUntil('\n'); cmd.trim(); cmd.toLowerCase();
#if HAVE_SCD41
      if (cmd == "frc" && scdFound) scdForcedRecal(); else
#endif
#if HAVE_O2
      if (cmd == "o2cal") o2Calibrate(); else
#endif
      if (cmd.length()) LOGF("[cmd] unknown '%s' (commands: frc = recalibrate CO2 to 420 ppm in fresh outdoor air,"
                             " o2cal = calibrate O2 to 20.9 %% in a ventilated room)\n", cmd.c_str());
    }

#if HAVE_SCD41
    if (scdFound) {                           // read whenever it answers (even after a failed self-test, to show what it says)
      bool ready = false; uint16_t c = 0; float tt, hh;
      int16_t e = muxSelect(hScd.ch) ? scd.getDataReadyStatus(ready) : -1;
      if (e == 0 && ready) e = scd.readMeasurement(c, tt, hh);
      if (e) hScd.bad(e, "read error %d", e);
      else if (ready) {
        lastScd = sec;
        if (c == 0) { scdCheck(0); co2 = 0; hScd.bad(0, "CO2 reads 0 ppm (T %.1f C, RH %.0f %% fine): faulty CO2 cell", tt, hh); }
        else if (!scdCheck(c)) {
          co2 = 0;
          if (c < SCD_MIN || c > SCD_MAX) hScd.bad(0, "CO2 %u ppm is implausible (expect %d-%d): not sent", c, SCD_MIN, SCD_MAX);
          else hScd.bad(0, "CO2 %u ppm on probation (%d/%d plausible readings): not sent yet", c, scdRun, SCD_PROBATION);
        } else {
          co2 = c;
          if (scdSelfTestOk) hScd.good("CO2 %u ppm", c);
          else hScd.good("CO2 %u ppm (WARNING: self-test status %u, trusted on plausible readings)", c, scdSelfTest);
          if (hSht.state != 1) { t = tt; rh = hh; }
        }
      }
    }
#endif

#if HAVE_SGP41
    if (hSgp.state == 1 && muxSelect(hSgp.ch)) {
      uint16_t rhT = (uint16_t)(rh * 65535 / 100), tT = (uint16_t)((t + 45) * 65535 / 175);
      uint16_t e;
      if (sec - sgpSince < 10) e = sgp.executeConditioning(rhT, tT, rawVoc);   // required first 10 s
      else {
        e = sgp.measureRawSignals(rhT, tT, rawVoc, rawNox);
        if (e == 0) { voc = vocAlgo.process(rawVoc); nox = noxAlgo.process(rawNox); }
      }
      if (e) hSgp.bad(e, "read error %u", e);
      else if (rawVoc == 0 || rawVoc == 0xFFFF) hSgp.bad(0, "raw VOC stuck at %u: faulty sensor", rawVoc);
      else if (sec - sgpSince < 60) hSgp.good("warming up (raw VOC %u)", rawVoc);
      else hSgp.good("VOC index %ld (raw %u), NOx index %ld (raw %u)%s", (long)voc, rawVoc, (long)nox, rawNox,
                sec - sgpSince < 3600 ? ", still learning the room's baseline" : "");
    }
#endif

#if HAVE_PMS5003
    while (pmsSerial.available()) pmsFeed((uint8_t)pmsSerial.read(), sec);
    // Until the first good frame: check every 30 s and keep it awake. After that: wake at 0 s, read at 35 s
    // (30 s fan settling per the datasheet), then sleep until the next 5-min mark.
    uint32_t phase = sec % 300;
    bool pmsCheck = pmsEverOk ? (phase == 35) : (sec % 30 == 29);
    if (pmsEverOk && phase == 0) { if (PIN_PMS_SET >= 0) digitalWrite(PIN_PMS_SET, HIGH); pmsCmd(0xE4, 0, 1); }
    if (pmsCheck) {
      bool fresh = pmsFrames && sec - pmsFrameSec <= 5;
      if (!fresh) {
        char hex[30] = ""; int n = pmsRawN < 8 ? pmsRawN : 8;
        for (int i = 0; i < n; i++) snprintf(hex + strlen(hex), sizeof(hex) - strlen(hex), "%02X ", pmsRaw[(pmsRawN - n + i) % 8]);
        if (pmsBytes == 0)
          hPms.bad(-1, "0 bytes on GPIO%d: sensor pin5 TX must go to GPIO%d (try swapping the 17/18 wires); GND shared?", PIN_PMS_RX, PIN_PMS_RX);
        else if (pmsFrames == 0)
          hPms.bad(-3, "%lu bytes but no valid frame (%lu bad checksums), last: %s- loose GND or noise?",
                   (unsigned long)pmsBytes, (unsigned long)pmsBadSum, hex);
        else
          hPms.bad(-4, "silent for %lu s (had %lu frames): wake cmd not reaching pin4 RX from GPIO%d?",
                   (unsigned long)(sec - pmsFrameSec), (unsigned long)pmsFrames, PIN_PMS_TX);
        if (!pmsEverOk) pmsCmd(0xE4, 0, 1);   // ask it to wake, in case it is asleep
      } else if (pmsPm10 > PMS_MAX_UG || pmsPm1 > pmsPm25 || pmsPm25 > pmsPm10) {
        hPms.bad(-2, "implausible: PM1 %u, PM2.5 %u, PM10 %u ug/m3 (not sent)", pmsPm1, pmsPm25, pmsPm10);
      } else {
        JsonDocument d; d["pm1"] = pmsPm1; d["pm2_5"] = pmsPm25; d["pm10"] = pmsPm10;
        enqueue("sleep/bedroom/air/pm", d);
        const char* band = pmsPm25 < 5 ? "very clean" : pmsPm25 < 15 ? "fine" : pmsPm25 < 35 ? "elevated" : "high";
        hPms.good("PM1 %u, PM2.5 %u (%s), PM10 %u ug/m3 (%lu frames)", pmsPm1, pmsPm25, band, pmsPm10, (unsigned long)pmsFrames);
        pmsEverOk = true;
      }
      if (pmsEverOk && phase == 35) {         // sleep until the next 5-min mark (fan stops)
        pmsCmd(0xE4, 0, 0); if (PIN_PMS_SET >= 0) digitalWrite(PIN_PMS_SET, LOW);
      }
    }
#endif

#if HAVE_TSL2591
    if (hTsl.state == 1 && sec % 5 == 2 && tslRead() && sec % 10 == 7) {   // read every 5 s, send every 10 s
      JsonDocument l; l["lux"] = luxRound(tslLux);
      if (!isnan(tslIrPct)) l["ir_pct"] = roundf(tslIrPct);
      if (tslSaturated) l["saturated"] = 1;
      enqueue("sleep/bedroom/air/light", l);
    }
#endif

#if HAVE_O2
    if (!o2Missing && sec % 5 == 4) {     // read every 5 s (1-min average), send every 30 s
      o2Read(sec);
      if (sec % 30 == 29 && o2Sendable(sec)) {
        JsonDocument o; o["o2_pct"] = roundf(o2Avg * 100) / 100;
        enqueue("sleep/bedroom/air/o2", o);
      }
    }
#endif

    if (sec % 30 == 0) {
      JsonDocument d;
#if HAVE_SHT31
      if (hSht.state == 1) {
        float st = NAN, sh = NAN;
        if (muxSelect(hSht.ch)) { st = sht.readTemperature(); sh = sht.readHumidity(); }
        if (isnan(st) || isnan(sh)) hSht.bad(-1, "read failed (cable loose?)");
        else if (st < -10 || st > 60 || sh <= 0 || sh > 100) hSht.bad(-2, "implausible: %.1f C, %.0f %%RH", st, sh);
        else { hSht.good("%.1f C (%.1f F), %.0f %%RH", st, st * 1.8f + 32, sh);
               d["temp_c"] = r2(st); d["rh"] = r2(sh); t = st; rh = sh; }
      } else shtInit();                       // missing: look again
#endif
#if HAVE_SGP41
      if (hSgp.state != 1) sgpInit(sec);      // missing: look again
      else if (sec - sgpSince > 60) { d["voc_index"] = voc; d["nox_index"] = nox; }   // 100 = this room's normal VOC; 1 = clean NOx
#endif
#if HAVE_SCD41
      if (hScd.state == 1 && co2) d["co2_ppm"] = co2;   // CO2 only: room T/RH come from the SHT31
      if (!scdFound) scdInit();               // never found: look again
      else if (sec - lastScd >= 60) {         // found but silent for a minute: restart its measurement
        muxSelect(hScd.ch); scd.stopPeriodicMeasurement(); delay(500); scdStart(); lastScd = sec;
      }
#endif
#if HAVE_TSL2591
      if (hTsl.state != 1) tslInit();          // missing: look again (on any channel)
#endif
#if HAVE_O2
      if (o2Missing) o2Init(sec);              // missing: look again (on any channel)
#endif
      if (d.size()) enqueue("sleep/bedroom/air/env", d);

      LOGF("[report] ---- air node sensors (uptime %lu s) ----\n", (unsigned long)sec);
      hSht.report(); hSgp.report(); hScd.report(); hPms.report(); hTsl.report(); hO2.report();

      if (sec % 60 == 0) {                    // health for the System dashboard: 1 OK, 0 problem, -1 off
        JsonDocument h;
        h["sht31"] = hSht.state; h["sgp41"] = hSgp.state; h["scd41"] = hScd.state;
#if HAVE_PMS5003
        h["pms5003"] = hPms.state;      // when 0, the Pi's pms_usb service reports this field
#endif
        h["tsl2591"] = hTsl.state;
        h["o2"] = hO2.state;
#if HAVE_O2
        h["o2_err"] = o2SoftFails;              // read errors since boot (a few are fine; climbing fast = cable/sensor trouble)
#endif
        h["sgp41_err"] = hSgp.lastErr; h["scd41_err"] = hScd.lastErr;
#if HAVE_SCD41
        if (scdFound) { h["scd41_selftest"] = scdSelfTest; h["scd41_trusted"] = scdTrusted ? 1 : 0; }
#endif
#if HAVE_SGP41
        if (hSgp.state == 1) { h["voc_raw"] = rawVoc; h["nox_raw"] = rawNox; }
#endif
        enqueue("sleep/bedroom/air/diag", h);
      }
    }
  }
}

void setup() { startNode(captureTask, 120); }
void loop()  { vTaskDelete(nullptr); }

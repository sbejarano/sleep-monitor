// pms_node.ino: PMS5003 particle sensor as its own node (the air node is left alone). Contains a password: do not share.
// ---- Your settings: only WIFI_PASS needs filling in ----
#define WIFI_SSID "ACSO"
#define WIFI_PASS "YOUR-WIFI-PASSWORD"
#define MQTT_HOST "10.0.0.127"
#define MQTT_USER "sleep"
#define MQTT_PASS "YOUR-MQTT-PASSWORD"
#define NODE_ID   "pms"               // MQTT client id + its own status topic (sleep/bedroom/pms/status)
#define BOARD     0                   // 0 = ESP32-S3-DevKitC-1 (or clone), 1 = any Seeed XIAO (S3, C5, C3, C6)
// ---------------------------------------------------------
//
// Data goes to the same topics the air node would use, so the Bedroom panels, System health and the morning
// review work unchanged:
//   sleep/bedroom/air/pm     {"pm1","pm2_5","pm10"}  ug/m3 (atmospheric values), every 5 min
//   sleep/bedroom/air/diag   {"pms5003": 1 OK / 0 problem, "pms5003_err"}           (the air node must have HAVE_PMS5003 0)
//   sleep/bedroom/pms/status {"rssi","uptime_s","frames","bytes","bad_sum","heap"}  every 60 s
//
// Wiring (breakout labels are the SENSOR's side: its TXD sends, so it goes to the board's RX pin)
//   breakout          DevKitC-1 (BOARD 0)     XIAO (BOARD 1)
//   VCC(+5V)    ->    5V                       5V
//   GND         ->    GND                      GND
//   TXD         ->    GPIO18 (board RX)        D7 (board RX)
//   RXD         ->    GPIO17 (board TX)        D6 (board TX)
//   SET, RESET, NC    not connected (SET is pulled up inside = awake; sleep/wake are serial commands)
// Board on USB power. No libraries beyond PubSubClient and ArduinoJson (no PMS library needed).
// Arduino: "ESP32S3 Dev Module" (DevKitC) or your XIAO board; "USB CDC On Boot: Enabled"; Serial Monitor 115200.
//
// Cycle: until the first good reading it stays awake and checks every 30 s. After that it wakes on each
// 5-minute mark, lets the fan settle 30 s (datasheet), takes the latest frame at 35 s, and sleeps again.

#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <time.h>

#if BOARD == 0
static int PIN_RX = 18, PIN_TX = 17;
#else
static int PIN_RX = D7, PIN_TX = D6;
#endif
#define ROOM "bedroom"
#define PMS_MAX_UG 1000
#define PERIOD_S 300
#define WARMUP_S 35

static WiFiClient net;
static PubSubClient mqtt(net);
static HardwareSerial pms(1);

// ---------- PMS5003 protocol ----------
static uint8_t  buf[32], blen = 0, raw[8]; static uint32_t rawN = 0;
static uint32_t nBytes = 0, nFrames = 0, nBadSum = 0, frameMs = 0;
static uint16_t pm1 = 0, pm25 = 0, pm10 = 0;
static bool everOk = false;

static void pmsCmd(uint8_t c, uint8_t hi, uint8_t lo) {   // 42 4D cmd dataH dataL sumH sumL
  uint8_t f[7] = {0x42, 0x4D, c, hi, lo, 0, 0};
  uint16_t s = 0; for (int i = 0; i < 5; i++) s += f[i];
  f[5] = s >> 8; f[6] = s & 0xFF;
  pms.write(f, 7); pms.flush();
}
static void pmsWake()  { pmsCmd(0xE4, 0, 1); }
static void pmsSleep() { pmsCmd(0xE4, 0, 0); }

static void pmsFeed(uint8_t b) {
  nBytes++; raw[rawN++ % 8] = b;
  if (blen == 0) { if (b == 0x42) buf[blen++] = b; return; }
  if (blen == 1) { if (b == 0x4D) buf[blen++] = b; else blen = (b == 0x42) ? 1 : 0; return; }
  buf[blen++] = b;
  if (blen == 4 && ((buf[2] << 8) | buf[3]) != 28) { blen = 0; return; }   // command reply, not data
  if (blen < 32) return;
  blen = 0;
  uint16_t s = 0; for (int i = 0; i < 30; i++) s += buf[i];
  if (s != ((buf[30] << 8) | buf[31])) { nBadSum++; return; }
  pm1 = (buf[10] << 8) | buf[11]; pm25 = (buf[12] << 8) | buf[13]; pm10 = (buf[14] << 8) | buf[15];
  nFrames++; frameMs = millis();
}

// Wire check without the UART: sample a pin for 2.5 s (a frame comes every 1-2.3 s) with a pull-down. Nothing connected = always low.
// A sensor TXD line idles high (3.3 V) and drops low for each byte it sends.
// (Plain int out-parameters, no struct: the Arduino IDE's auto-prototypes break functions that use a struct.)
static void probe(int pin, int& highPct, int& edgesOut) {
  pms.end();
  pinMode(pin, INPUT_PULLDOWN);
  uint32_t n = 0, hi = 0, edges = 0; int last = digitalRead(pin);
  uint32_t t0 = micros();
  while (micros() - t0 < 2500000) {
    int v = digitalRead(pin); n++; hi += v; if (v != last) { edges++; last = v; }
    delayMicroseconds(10);
  }
  pms.begin(9600, SERIAL_8N1, PIN_RX, PIN_TX);
  highPct = (int)(hi * 100 / (n ? n : 1)); edgesOut = (int)edges;
}
static const char* probeText(int highPct, int edges) {
  if (highPct < 5) return "always LOW = no signal: wire not connected here (or sensor TXD dead)";
  if (edges < 4)     return "steady HIGH, no data: connected to something idle (wrong pin, or the sensor's RXD)";
  return "HIGH with data pulses = sensor TXD is here";
}
static void wireCheck() {
  int aHi, aEd, bHi, bEd;
  probe(PIN_RX, aHi, aEd); probe(PIN_TX, bHi, bEd);
  Serial.printf("[wires] GPIO%d (should be breakout TXD): %d%% high, %d edges -> %s\n", PIN_RX, aHi, aEd, probeText(aHi, aEd));
  Serial.printf("[wires] GPIO%d (should be breakout RXD): %d%% high, %d edges -> %s\n", PIN_TX, bHi, bEd, probeText(bHi, bEd));
  if (bEd >= 4 && aEd < 4) {
    int t = PIN_RX; PIN_RX = PIN_TX; PIN_TX = t;
    pms.end(); pms.begin(9600, SERIAL_8N1, PIN_RX, PIN_TX); pmsWake(); pmsCmd(0xE1, 0, 1);
    Serial.printf("[wires] data wires are SWAPPED: now listening on GPIO%d (swap the wires later and this message goes away)\n", PIN_RX);
  }
}

// ---------- Wi-Fi / MQTT / time ----------
static uint64_t nowMs() { struct timeval tv; gettimeofday(&tv, nullptr); return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000; }
static bool timeOk() { return time(nullptr) > 1700000000; }

static void keepConnected() {
  static uint32_t lastTry = 0;
  if (WiFi.status() != WL_CONNECTED) {
    if (millis() - lastTry > 15000) { lastTry = millis(); Serial.printf("[wifi] connecting to %s\n", WIFI_SSID); WiFi.disconnect(); WiFi.begin(WIFI_SSID, WIFI_PASS); }
    return;
  }
  if (!mqtt.connected() && millis() - lastTry > 5000) {
    lastTry = millis();
    Serial.printf("[mqtt] connecting to %s as %s\n", MQTT_HOST, NODE_ID);
    if (mqtt.connect(NODE_ID, MQTT_USER, MQTT_PASS)) Serial.println("[mqtt] connected");
    else Serial.printf("[mqtt] failed, state %d\n", mqtt.state());
  }
}

static void publish(const char* topic, JsonDocument& d) {
  if (!timeOk()) { Serial.printf("[mqtt] no time yet, %s not sent\n", topic); return; }
  d["ts"] = nowMs();
  char out[200]; serializeJson(d, out, sizeof(out));
  bool ok = mqtt.connected() && mqtt.publish(topic, out);
  Serial.printf("[mqtt] %s %s %s\n", ok ? "sent" : "NOT SENT (offline)", topic, out);
}

static void health(bool ok, int err, const char* fmt, ...) {
  char msg[160]; va_list a; va_start(a, fmt); vsnprintf(msg, sizeof(msg), fmt, a); va_end(a);
  Serial.printf("[pms5003] %s %s\n", ok ? "OK     " : "PROBLEM", msg);
  JsonDocument h; h["pms5003"] = ok ? 1 : 0; h["pms5003_err"] = err;
  publish("sleep/" ROOM "/air/diag", h);
}

// ---------- main ----------
void setup() {
  Serial.begin(115200); delay(1500);
  Serial.printf("\npms_node: PMS5003 on RX GPIO%d (from sensor TXD), TX GPIO%d (to sensor RXD)\n", PIN_RX, PIN_TX);
  pms.begin(9600, SERIAL_8N1, PIN_RX, PIN_TX);
  pmsWake(); pmsCmd(0xE1, 0, 1);              // awake + active mode (it streams a frame every 1-2.3 s)
  WiFi.mode(WIFI_STA); WiFi.setSleep(false);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  mqtt.setServer(MQTT_HOST, 1883); mqtt.setBufferSize(512);
}

void loop() {
  while (pms.available()) pmsFeed((uint8_t)pms.read());
  keepConnected(); mqtt.loop();

  static uint32_t lastSec = 0;
  uint32_t sec = millis() / 1000;
  if (sec == lastSec) { delay(10); return; }
  lastSec = sec;

  // Wall-clock 5-minute marks once time is known; uptime before that.
  uint32_t clock = timeOk() ? (uint32_t)time(nullptr) : sec;
  uint32_t phase = clock % PERIOD_S;
  bool check = everOk ? (phase == WARMUP_S) : (sec % 30 == 29);
  if (everOk && phase == 0) pmsWake();

  if (check) {
    bool fresh = nFrames && millis() - frameMs <= 5000;
    if (!fresh) {
      char hex[30] = ""; int n = rawN < 8 ? rawN : 8;
      for (int i = 0; i < n; i++) snprintf(hex + strlen(hex), sizeof(hex) - strlen(hex), "%02X ", raw[(rawN - n + i) % 8]);
      if (nBytes == 0) wireCheck();
      if (nBytes == 0) health(false, 1, "0 bytes on GPIO%d: breakout TXD must go to GPIO%d (try swapping the two data wires); GND shared?", PIN_RX, PIN_RX);
      else if (nFrames == 0) health(false, 3, "%lu bytes but no valid frame (%lu bad checksums), last: %s- loose GND or noise?", (unsigned long)nBytes, (unsigned long)nBadSum, hex);
      else health(false, 2, "silent for %lu s (had %lu frames): wake command not reaching breakout RXD from GPIO%d?", (unsigned long)((millis() - frameMs) / 1000), (unsigned long)nFrames, PIN_TX);
      if (!everOk) pmsWake();
    } else if (pm10 > PMS_MAX_UG || pm1 > pm25 || pm25 > pm10) {
      health(false, 4, "implausible: PM1 %u, PM2.5 %u, PM10 %u ug/m3 (not sent)", pm1, pm25, pm10);
    } else {
      JsonDocument d; d["pm1"] = pm1; d["pm2_5"] = pm25; d["pm10"] = pm10;
      publish("sleep/" ROOM "/air/pm", d);
      const char* band = pm25 < 5 ? "very clean" : pm25 < 15 ? "fine" : pm25 < 35 ? "elevated" : "high";
      health(true, 0, "PM1 %u, PM2.5 %u (%s), PM10 %u ug/m3 (%lu frames)", pm1, pm25, band, pm10, (unsigned long)nFrames);
      if (!everOk) Serial.println("[pms5003] first good reading: from now on it wakes every 5 min and sleeps in between");
      everOk = true;
    }
    if (everOk && phase == WARMUP_S) pmsSleep();   // fan stops until the next 5-min mark
  }

  if (sec % 60 == 0) {
    JsonDocument s;
    s["rssi"] = WiFi.RSSI(); s["uptime_s"] = sec; s["frames"] = nFrames; s["bytes"] = nBytes;
    s["bad_sum"] = nBadSum; s["heap"] = ESP.getFreeHeap(); s["queued"] = 0; s["dropped"] = 0;
    publish("sleep/" ROOM "/" NODE_ID "/status", s);
  }
}

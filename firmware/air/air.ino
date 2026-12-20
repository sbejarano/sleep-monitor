// Room air node: ESP32-S3-DevKitC-1 N16R8 (default) or XIAO ESP32S3, on USB power, placed 1-2 m from the bed at head height,
// away from windows/vents and away from the bedside mics (the PMS5003 has a fan).
//   SCD41   - true CO2 (photoacoustic NDIR), 400-5000 ppm, plus T/RH     I2C, addr 0x62
//   SGP41   - VOC and NOx indexes (Sensirion gas index algorithm)       I2C, addr 0x59
//   PMS5003 - PM1 / PM2.5 / PM10 (laser, fan)                           UART + SET pin, VCC from the board's 5V pin
// Pins                      DevKitC-1            XIAO ESP32S3
//   I2C SDA / SCL           GPIO8 / GPIO9        D4 (GPIO5) / D5 (GPIO6)   (to the Modulino Hub main input)
//   PMS TX -> board RX      GPIO18               D7 (GPIO44)
//   PMS RX <- board TX      GPIO17               D6 (GPIO43)
//   PMS SET                 GPIO16               D2 (GPIO3)
//   PMS VCC                 5V pin               5V pin
//             Its logic is 3.3 V, so no level shifter is needed.
// The PMS5003 sleeps between readings: it wakes for 30 s every 5 min, which keeps its fan quiet
// most of the night and extends laser life.
// Arduino: board "ESP32S3 Dev Module" (Flash 16MB, PSRAM OPI) or "XIAO_ESP32S3"; "USB CDC On Boot: Enabled". Libraries: "Sensirion I2C SCD4x" (1.x),
//   "Adafruit SHT31 Library", "Sensirion I2C SGP41", "Sensirion Gas Index Algorithm", "PMS Library" (Mariusz Kacki),
//   PubSubClient, ArduinoJson. Copy ../common/xiao_rtos_mqtt.h and secrets.h (NODE_ID "air").
// VOC/NOx indexes learn the room's baseline over ~hours to days: keep the node powered.
//
// Sensors are switched on below as they arrive. With only the SCD41 you need just the
// "Sensirion I2C SCD4x" and "Adafruit SHT31 Library" (plus PubSubClient, ArduinoJson).
#define HAVE_SCD41   1     // CO2 on hub channel 0
#define HAVE_SHT31   1     // room temperature + humidity (more accurate than the SCD41's self-heated reading)
#define HAVE_SGP41   1     // VOC + NOx index (no CO2: the SGP41 cannot measure CO2)
#define HAVE_PMS5003 0

// I2C sensors go through the Arduino Modulino Hub (TCA9548A mux, address 0x70 with its 3 jumpers open).
// Hub main input on GPIO8 (SDA) / GPIO9 (SCL); each sensor on its own hub channel (0-7).
// Vertical hub connectors = channels 0, 1, 4, 5; horizontal = 2, 3, 6, 7.
#define USE_MUX      1
#define MUX_ADDR     0x70
#define MUX_CH_SCD41 0
#define MUX_CH_SHT31 1     // SHT31-D at address 0x44 (ADR pin unconnected)
#define MUX_CH_SGP41 5     // SGP41 at address 0x59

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
#if HAVE_PMS5003
#include <PMS.h>
#endif
#include "xiao_rtos_mqtt.h"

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
static const int PIN_SDA = 8, PIN_SCL = 9, PIN_PMS_RX = 18, PIN_PMS_TX = 17, PIN_PMS_SET = 16;
#else
static const int PIN_SDA = 5, PIN_SCL = 6, PIN_PMS_RX = 44, PIN_PMS_TX = 43, PIN_PMS_SET = 3;
#endif
#if HAVE_PMS5003
static HardwareSerial pmsSerial(1);
static PMS pms(pmsSerial);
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
  LOGF("[scan] expected: SCD41 0x62 on ch%d, SHT31 0x44 on ch%d, SGP41 0x59 on ch%d\n", MUX_CH_SCD41, MUX_CH_SHT31, MUX_CH_SGP41);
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
static bool scdDiagDone = false, scdFound = false, scdTrusted = false;   // trusted = passed its self-test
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
    scdTrusted = (et == 0 && st == 0);
    if (et || st) { hScd.bad(et ? et : st, "self-test FAILED (status %u): the sensor is faulty", st); scdStart(); return; }
  }
  hScd.state = 1; snprintf(hScd.last, sizeof(hScd.last), "found, waiting for first reading");
  scdStart();
}
#endif

// Core 0: 1 Hz loop (the SGP41 index algorithm needs exactly 1 Hz); CO2 every 5 s; report + publish every 30 s.
static void captureTask(void*) {
  Wire.begin(PIN_SDA, PIN_SCL, 100000);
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
#if HAVE_PMS5003
  pmsSerial.begin(9600, SERIAL_8N1, PIN_PMS_RX, PIN_PMS_TX);
  pinMode(PIN_PMS_SET, OUTPUT); digitalWrite(PIN_PMS_SET, HIGH);
  pms.passiveMode();
  hPms.state = 1; snprintf(hPms.last, sizeof(hPms.last), "waiting for first reading (every 5 min)");
#else
  snprintf(hPms.last, sizeof(hPms.last), "switched off in code (HAVE_PMS5003 0)");
#endif
  waitForTime();

  float t = 25, rh = 50;                      // room T/RH (SHT31, else SCD41): compensates the SGP41
  uint16_t co2 = 0; float scdT = NAN, scdRh = NAN;
  int32_t voc = 0, nox = 0; uint16_t rawVoc = 0, rawNox = 0;
  uint32_t sec = 0, lastScd = 0;
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(1000));
    sec++;

#if HAVE_SCD41
    if (scdFound) {                           // read whenever it answers (even after a failed self-test, to show what it says)
      bool ready = false; uint16_t c = 0; float tt, hh;
      int16_t e = muxSelect(hScd.ch) ? scd.getDataReadyStatus(ready) : -1;
      if (e == 0 && ready) e = scd.readMeasurement(c, tt, hh);
      if (e) hScd.bad(e, "read error %d", e);
      else if (ready) {
        lastScd = sec;
        if (c && !scdTrusted) hScd.bad(0, "CO2 %u ppm NOT trusted: self-test failed, so it is not sent", c);
        else if (c) { co2 = c; scdT = tt; scdRh = hh; hScd.good("CO2 %u ppm, %.1f C, %.0f %%RH", c, tt, hh);
                 if (hSht.state != 1) { t = tt; rh = hh; } }
        else hScd.bad(0, "CO2 reads 0 ppm (T %.1f C, RH %.0f %% fine): faulty CO2 cell", tt, hh);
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
    uint32_t phase = sec % 300;               // PMS5003: wake at 0 s, read at 30 s, sleep
    if (phase == 0) { digitalWrite(PIN_PMS_SET, HIGH); pms.wakeUp(); }
    if (phase == 30) {
      PMS::DATA pm;
      while (pmsSerial.available()) pmsSerial.read();
      pms.requestRead();
      if (pms.readUntil(pm, 2000)) {
        JsonDocument d; d["pm1"] = pm.PM_AE_UG_1_0; d["pm2_5"] = pm.PM_AE_UG_2_5; d["pm10"] = pm.PM_AE_UG_10_0;
        enqueue("sleep/bedroom/air/pm", d);
        hPms.good("PM1 %u, PM2.5 %u, PM10 %u ug/m3", pm.PM_AE_UG_1_0, pm.PM_AE_UG_2_5, pm.PM_AE_UG_10_0);
      } else hPms.bad(-1, "no data within 2 s: check TX/RX wires and 5 V");
      pms.sleep(); digitalWrite(PIN_PMS_SET, LOW);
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
      if (hScd.state == 1 && co2) { d["co2_ppm"] = co2; d["scd_temp_c"] = r2(scdT); d["scd_rh"] = r2(scdRh); }
      if (!scdFound) scdInit();               // never found: look again
      else if (sec - lastScd >= 60) {         // found but silent for a minute: restart its measurement
        muxSelect(hScd.ch); scd.stopPeriodicMeasurement(); delay(500); scdStart(); lastScd = sec;
      }
#endif
      if (d.size()) enqueue("sleep/bedroom/air/env", d);

      LOGF("[report] ---- air node sensors (uptime %lu s) ----\n", (unsigned long)sec);
      hSht.report(); hSgp.report(); hScd.report(); hPms.report();

      if (sec % 60 == 0) {                    // health for the System dashboard: 1 OK, 0 problem, -1 off
        JsonDocument h;
        h["sht31"] = hSht.state; h["sgp41"] = hSgp.state; h["scd41"] = hScd.state; h["pms5003"] = hPms.state;
        h["sgp41_err"] = hSgp.lastErr; h["scd41_err"] = hScd.lastErr;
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

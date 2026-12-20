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
#define USE_MUX    1
#define MUX_ADDR   0x70
#define MUX_CH_PPG 3

#include <Wire.h>
#include <MAX30105.h>          // same driver covers the MAX30102
#include <spo2_algorithm.h>
#include "xiao_rtos_mqtt.h"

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

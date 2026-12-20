// Wearable node: Seeed XIAO ESP32S3 on a LiPo battery ONLY (never USB-connected while worn).
// I2C on D4 (SDA, GPIO5) / D5 (SCL, GPIO6): SpO2 sensor, ProtoCentral MAX30205, Adafruit LIS3DH.
// Arduino: board "XIAO_ESP32S3" (esp32 by Espressif 3.x). Libraries: PubSubClient, ArduinoJson,
//   Adafruit LIS3DH, ProtoCentral MAX30205, and either
//   "SparkFun MAX3010x Pulse and Proximity Sensor Library" (MAX30102, default) or
//   "SparkFun Bio Sensor Hub Library" (SparkFun MAX30101+MAX32664 board, more accurate).
// Copy ../common/xiao_rtos_mqtt.h and secrets.h into this sketch folder.

#define SPO2_MAX30102 1     // cheap module, SpO2 computed here (Maxim algorithm)
#define SPO2_MAX32664 2     // SparkFun hub board, SpO2 computed on the sensor
#define SPO2_SENSOR   SPO2_MAX30102

#include <Wire.h>
#include <Adafruit_LIS3DH.h>
#include "Protocentral_MAX30205.h"
#include "xiao_rtos_mqtt.h"

#if SPO2_SENSOR == SPO2_MAX30102
  #include <MAX30105.h>          // same driver covers MAX30102
  #include <spo2_algorithm.h>
  static MAX30105 ppg;
  static const int N = 100;      // 4 s window at 25 Hz
  static uint32_t irBuf[N], redBuf[N];
  static int head = 0, filled = 0;
#else
  #include <SparkFun_Bio_Sensor_Hub_Library.h>
  static SparkFun_Bio_Sensor_Hub bioHub(1 /*D0 reset*/, 2 /*D1 mfio*/);
#endif

static MAX30205 skin;
static Adafruit_LIS3DH lis;

static void spo2Init() {
#if SPO2_SENSOR == SPO2_MAX30102
  // If begin() fails on a cheap purple clone, its I2C pull-ups may go to 1.8 V: check with an I2C scanner.
  ppg.begin(Wire, I2C_SPEED_FAST);
  ppg.setup(60 /*LED*/, 4 /*avg*/, 2 /*red+IR*/, 100 /*Hz*/, 411 /*pulse us*/, 4096 /*range*/);  // 25 Hz effective
#else
  bioHub.begin(); bioHub.configBpm(MODE_ONE);
#endif
}

static void spo2Sample() {       // called at 25 Hz
#if SPO2_SENSOR == SPO2_MAX30102
  ppg.check();
  while (ppg.available()) {
    redBuf[head] = ppg.getFIFORed(); irBuf[head] = ppg.getFIFOIR(); ppg.nextSample();
    head = (head + 1) % N; if (filled < N) filled++;
  }
#endif
}

static void spo2Publish() {      // called every 1 s
  JsonDocument d;
#if SPO2_SENSOR == SPO2_MAX30102
  if (filled < N) return;
  static uint32_t ir[N], red[N];                       // unroll the ring buffer, oldest first
  for (int i = 0; i < N; i++) { ir[i] = irBuf[(head + i) % N]; red[i] = redBuf[(head + i) % N]; }
  int32_t spo2, hr; int8_t spo2Ok, hrOk;
  maxim_heart_rate_and_oxygen_saturation(ir, N, red, &spo2, &spo2Ok, &hr, &hrOk);
  bool finger = ir[N - 1] > 50000;                     // tune: below this, no finger/wrist contact
  d["hr_bpm"] = hrOk ? hr : 0; d["spo2"] = spo2Ok ? spo2 : 0;
  d["confidence"] = (finger && spo2Ok && hrOk) ? 90 : 0;  // scorer ignores confidence < 80
#else
  bioData b = bioHub.readBpm();
  d["hr_bpm"] = b.heartRate; d["spo2"] = b.oxygen; d["confidence"] = b.confidence;
#endif
  enqueue("sleep/bedroom/wrist/spo2", d);
}

// Core 0: all I2C lives in this one task, so no bus mutex is needed.
static void captureTask(void*) {
  Wire.begin(5, 6, 400000);
  spo2Init();
  skin.begin();
  lis.begin(0x18); lis.setRange(LIS3DH_RANGE_2_G); lis.setDataRate(LIS3DH_DATARATE_25_HZ);
  waitForTime();

  float lastMag = 1.0f, activity = 0;
  uint32_t tick = 0;
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(40));         // 25 Hz, jitter-free
    spo2Sample();
    sensors_event_t e; lis.getEvent(&e);
    float mag = sqrtf(e.acceleration.x * e.acceleration.x + e.acceleration.y * e.acceleration.y +
                      e.acceleration.z * e.acceleration.z) / 9.81f;
    activity = fmaxf(activity, fabsf(mag - lastMag)); lastMag = mag;

    if (++tick % 25 == 0) {                            // every 1 s
      spo2Publish();
      JsonDocument m; m["activity"] = activity; enqueue("sleep/bedroom/wrist/motion", m);
      activity = 0;
    }
    if (tick % 750 == 0) {                             // every 30 s
      JsonDocument d; d["temp_c"] = skin.getTemperature();
      d["batt_v"] = analogReadMilliVolts(A0) * 2 / 1000.0;   // only if a 2 x 100k divider is fitted
      enqueue("sleep/bedroom/wrist/skin_temp", d);
    }
  }
}

void setup() { startNode(captureTask, 300); }          // ~2.5 min of data buffered if Wi-Fi drops
void loop()  { vTaskDelete(nullptr); }

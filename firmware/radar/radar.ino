// Radar node: Seeed MR60BHA2 60 GHz mmWave board with a XIAO ESP32S3 seated in its XIAO socket
// (replaces the XIAO ESP32-C6 that ships with the kit). USB power is fine: no skin contact.
// Radar UART: XIAO D6 (TX, GPIO43) / D7 (RX, GPIO44) = ESP32-S3 UART0 default pins, 115200 baud.
// Onboard BH1750 light sensor on I2C D4/D5 gives room light level.
// Arduino: board "XIAO_ESP32S3" with "USB CDC On Boot: Enabled" (so Serial is USB and UART0 is free).
// Libraries: Seeed mmWave library (https://github.com/Love4yzp/Seeed-mmWave-library, add .ZIP),
//   BH1750 (claws), PubSubClient, ArduinoJson.
// Copy ../common/xiao_rtos_mqtt.h and secrets.h (NODE_ID "radar") into this sketch folder.
// Untested on an S3: Seeed documents this kit with the C6; the pin mapping is the same XIAO footprint.
#include <Wire.h>
#include <BH1750.h>
#include <HardwareSerial.h>
#include "Seeed_Arduino_mmWave.h"
#include "xiao_rtos_mqtt.h"

static HardwareSerial mmWaveSerial(0);   // UART0 on GPIO43/44 = D6/D7
static SEEED_MR60BHA2 mmWave;
static BH1750 lux;

// Core 0: poll the radar continuously, publish a 1 s summary.
static void captureTask(void*) {
  mmWave.begin(&mmWaveSerial);
  Wire.begin(5, 6);
  bool haveLux = lux.begin(BH1750::CONTINUOUS_LOW_RES_MODE);
  waitForTime();

  float breathSum = 0, heartSum = 0, dist = 0; int breathN = 0, heartN = 0; bool present = false;
  uint32_t t1 = millis(), t30 = millis();
  for (;;) {
    if (mmWave.update(100)) {             // blocks up to 100 ms waiting for a radar frame
      float v;
      if (mmWave.getBreathRate(v) && v > 0) { breathSum += v; breathN++; }
      if (mmWave.getHeartRate(v)  && v > 0) { heartSum  += v; heartN++; }
      if (mmWave.getDistance(v)) dist = v;
      present = present || mmWave.isHumanDetected();
    }
    if (millis() - t1 >= 1000) {
      t1 += 1000;
      JsonDocument d;
      d["present"] = present ? 1 : 0;
      if (breathN) d["breath_rpm"] = breathSum / breathN;
      if (heartN)  d["hr_bpm"]     = heartSum / heartN;
      d["distance_m"] = dist;
      enqueue("sleep/bedroom/radar/vitals", d);
      breathSum = heartSum = 0; breathN = heartN = 0; present = false;
    }
    if (haveLux && millis() - t30 >= 30000) {
      t30 += 30000;
      JsonDocument d; d["lux"] = lux.readLightLevel(); enqueue("sleep/bedroom/radar/light", d);
    }
    vTaskDelay(1);                        // let the idle task run
  }
}

void setup() { startNode(captureTask, 300); }
void loop()  { vTaskDelete(nullptr); }

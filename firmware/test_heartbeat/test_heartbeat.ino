// Pipeline test for one XIAO ESP32S3, no sensors needed.
// Core 0 (capture task) makes fake readings once a second; core 1 (comms task) sends them over Wi-Fi/MQTT.
// Topic sleep/bedroom/test/heartbeat  ->  Telegraf  ->  InfluxDB measurement "heartbeat"
//   -> Grafana dashboard "Pipeline test".
// The comms task also sends sleep/bedroom/test/status every 60 s (RSSI, queue, drops, heap).
//
// Arduino IDE 2.x:
//   Boards Manager: "esp32" by Espressif (3.x). Board: "XIAO_ESP32S3". Tools > USB CDC On Boot: Enabled.
//   Library Manager: PubSubClient (Nick O'Leary), ArduinoJson (Benoit Blanchon, 7.x).
//   Copy ../common/secrets.h.example to secrets.h in THIS folder and fill it in (NODE_ID "test").
//   xiao_rtos_mqtt.h is already copied here; recopy it from ../common if that file changes.
// Serial Monitor at 115200 shows Wi-Fi, NTP and MQTT progress.
#include "xiao_rtos_mqtt.h"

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

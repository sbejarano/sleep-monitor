// Bedside node: Seeed XIAO ESP32S3 Sense on USB power (no skin contact).
// Main mics: two INMP441 I2S MEMS mics (24-bit, 61 dB(A) SNR; from the 5-pack, use the two quietest) as a stereo pair on one I2S bus:
//   BCLK -> D1 (GPIO2), WS/LRCL -> D3 (GPIO4), SD (data, both mics) -> D6 (GPIO43)
//   Mic A: L/R pin to GND (left)   Mic B: L/R pin to 3V3 (right)   Both: 3V3 + GND.
//   Mount them on a printed arm 30-40 cm from your head, ~10 cm apart, with foam covers,
//   decoupled from the bed frame. D8-D10 stay free for the Sense board's microSD (record mode).
// Fallback: set MIC_SOURCE to MIC_ONBOARD_PDM to use the Sense's onboard PDM mic (GPIO42/41).
// SHT31-D (temp/humidity) on D4 (SDA) / D5 (SCL), address 0x44.
// Optional temperature map (TEMP_MAP 1): Arduino Modulino Hub (TCA9548A, 0x70) on D4/D5 with three
// SHT31-D on channels 0 (mattress level), 1 (head height), 2 (near the ceiling), all at 0x44.
// Bed pad mat (presence output) -> D2 (GPIO3). If the mat outputs 5 V, use a divider (10k top, 20k bottom).
// Pillow FSR: 3V3 -> FSR -> A0 (GPIO1) -> 10k -> GND.
// Arduino: board "XIAO_ESP32S3" (esp32 by Espressif 3.x). Libraries: PubSubClient, ArduinoJson, Adafruit SHT31 Library.
// Copy ../common/xiao_rtos_mqtt.h and secrets.h (NODE_ID "bedside") into this sketch folder.
#include <Wire.h>
#include <Adafruit_SHT31.h>
#include <ESP_I2S.h>
#include "xiao_rtos_mqtt.h"

#define MIC_INMP441_PAIR 1
#define MIC_ONBOARD_PDM   2
#define MIC_SOURCE        MIC_INMP441_PAIR
static const int SAMPLE_RATE = 32000;   // detail up to 16 kHz; snores/breaths sit mostly below 4 kHz
static const float SNORE_DB = 50.0;     // calibrate: your snoring level vs. room noise
static const int   SNORE_MIN_MS = 300;  // a snore lasts ~0.3-2 s
static const int PIN_BED = D2, PIN_FSR = A0;
static const bool BED_ACTIVE_HIGH = true;   // check your mat: flip if "in bed" reads LOW
#define TEMP_MAP 0                        // 1 = three SHT31 through the Modulino Hub
static const uint8_t HUB_ADDR = 0x70;     // set by the hub's solder jumpers (0x70-0x77)
static Adafruit_SHT31 sht;
static void hubSelect(uint8_t ch) { Wire.beginTransmission(HUB_ADDR); Wire.write(1 << ch); Wire.endTransmission(); }
static I2SClass i2s;

// Core 0: read 32 ms audio blocks continuously (DMA-backed), plus SHT45 every 30 s.
static void captureTask(void*) {
  Wire.begin(5, 6);
#if TEMP_MAP
  for (uint8_t ch = 0; ch < 3; ch++) { hubSelect(ch); sht.begin(0x44); sht.heater(false); }
#else
  sht.begin(0x44); sht.heater(false);
#endif
  pinMode(PIN_BED, INPUT_PULLDOWN);
  analogReadResolution(12);
#if MIC_SOURCE == MIC_INMP441_PAIR
  i2s.setPins(2 /*BCLK D1*/, 4 /*WS D3*/, -1, 43 /*DIN D6*/);
  i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
#else
  i2s.setPinsPdmRx(42, 41);
  i2s.begin(I2S_MODE_PDM_RX, 16000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
#endif
  waitForTime();

#if MIC_SOURCE == MIC_INMP441_PAIR
  static int32_t s[1024];                  // 512 stereo frames = 16 ms at 32 kHz
#else
  static int16_t s[512];
#endif
  double dcL = 0, dcR = 0;                 // running DC removal per mic
  double sumSq = 0; long n = 0; float peak = 0; bool snore = false;
  uint32_t loudSince = 0, t1 = millis(), t30 = millis();
  float fsrSum = 0, fsrSq = 0; int fsrN = 0; bool lastInBed = false;
  for (;;) {
    double blockSq = 0; size_t got = 0;
#if MIC_SOURCE == MIC_INMP441_PAIR
    size_t frames = i2s.readBytes((char*)s, sizeof(s)) / 8;   // blocks ~16 ms, yields the core
    for (size_t i = 0; i < frames; i++) {
      double l = (s[2 * i] >> 8) / 8388608.0, r = (s[2 * i + 1] >> 8) / 8388608.0;   // 24-bit, left-justified
      dcL += 0.0005 * (l - dcL); dcR += 0.0005 * (r - dcR);
      double v = 0.5 * ((l - dcL) + (r - dcR));  // sum of the pair: ~3 dB lower uncorrelated noise
      blockSq += v * v;
    }
    got = frames;
#else
    got = i2s.readBytes((char*)s, sizeof(s)) / 2;
    for (size_t i = 0; i < got; i++) { double v = s[i] / 32768.0; blockSq += v * v; }
#endif
    if (got) {
      float db = 20 * log10(sqrt(blockSq / got) + 1e-9) + 120;  // INMP441: -26 dBFS = 94 dB SPL (calibrate offset with a phone meter)
      sumSq += blockSq; n += got; peak = fmaxf(peak, db);
      if (db > SNORE_DB) { if (!loudSince) loudSince = millis(); if (millis() - loudSince > SNORE_MIN_MS) snore = true; }
      else loudSince = 0;
    }
    int f = analogRead(PIN_FSR); fsrSum += f; fsrSq += (float)f * f; fsrN++;   // ~30 Hz, once per audio block
    bool inBed = digitalRead(PIN_BED) == (BED_ACTIVE_HIGH ? HIGH : LOW);
    if (inBed != lastInBed) {                   // bed entry/exit marks the night: publish at once
      lastInBed = inBed;
      JsonDocument d; d["event"] = inBed ? "in_bed" : "out_of_bed"; enqueue("sleep/bedroom/bedside/session", d);
    }
    if (millis() - t1 >= 1000) {                // 1 s summary; raw audio never leaves the board
      t1 += 1000;
      JsonDocument d; d["rms_db"] = 20 * log10(sqrt(sumSq / max(n, 1L)) + 1e-9) + 120; d["peak_db"] = peak; d["snore"] = snore ? 1 : 0;
      enqueue("sleep/bedroom/bedside/audio", d);
      sumSq = 0; n = 0; peak = 0; snore = false;
      float mean = fsrSum / max(fsrN, 1), var = fsrSq / max(fsrN, 1) - mean * mean;
      JsonDocument b; b["in_bed"] = inBed ? 1 : 0; b["pillow"] = mean / 4095.0; b["pillow_motion"] = sqrtf(fmaxf(var, 0)) / 4095.0;
      enqueue("sleep/bedroom/bedside/bed", b);
      fsrSum = fsrSq = 0; fsrN = 0;
    }
    if (millis() - t30 >= 30000) {
      t30 += 30000;
      JsonDocument d;
#if TEMP_MAP
      const char* names[3] = {"t_mattress", "t_head", "t_ceiling"};
      for (uint8_t ch = 0; ch < 3; ch++) {
        hubSelect(ch); float t = sht.readTemperature();
        if (!isnan(t)) d[names[ch]] = t;
        if (ch == 1) { d["temp_c"] = t; d["rh"] = sht.readHumidity(); }   // head height = the room reading
      }
#else
      d["temp_c"] = sht.readTemperature(); d["rh"] = sht.readHumidity();
#endif
      enqueue("sleep/bedroom/bedside/env", d);
    }
  }
}

void setup() { startNode(captureTask, 300); }
void loop()  { vTaskDelete(nullptr); }

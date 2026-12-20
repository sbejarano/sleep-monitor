// mic_test.ino: bare INMP441 check for the Freenove ESP32-WROOM (no Wi-Fi, no MQTT).
// Prints the esp32 core version, whether I2S started, and every 2 s the raw samples and how many are non-zero
// for each mic. Board "ESP32 Dev Module", Serial Monitor 115200.
// Wiring (same as the mic node): SCK GPIO26, WS GPIO25, SD GPIO33, VDD 3.3V, GND; L/R: GND = left, 3.3V = right.
#include <ESP_I2S.h>

static const int PIN_BCLK = 26, PIN_WS = 25, PIN_SD = 33;
I2SClass i2s;

void setup() {
  Serial.begin(115200); delay(1500);
  Serial.printf("\n[test] esp32 core %d.%d.%d, chip %s rev %d, CPU %lu MHz\n",
                ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH,
                ESP.getChipModel(), ESP.getChipRevision(), (unsigned long)getCpuFrequencyMhz());
  // 1) SD pin before I2S starts: with no clock the mic leaves SD floating, so this mostly shows the pin is free.
  pinMode(PIN_SD, INPUT_PULLUP); delay(5); int up = digitalRead(PIN_SD);
  pinMode(PIN_SD, INPUT_PULLDOWN); delay(5); int down = digitalRead(PIN_SD);
  Serial.printf("[test] SD (GPIO%d) with pull-up reads %d, with pull-down reads %d (1/0 = pin free, 0/0 = shorted to GND, 1/1 = shorted to 3.3V)\n",
                PIN_SD, up, down);
  i2s.setPins(PIN_BCLK, PIN_WS, -1, PIN_SD);
  bool ok = i2s.begin(I2S_MODE_STD, 32000, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
  Serial.printf("[test] i2s.begin: %s (SCK GPIO%d, WS GPIO%d, SD GPIO%d)\n", ok ? "OK" : "FAILED", PIN_BCLK, PIN_WS, PIN_SD);
}

void loop() {
  static int32_t s[1024];
  uint32_t nzL = 0, nzR = 0, frames = 0; int32_t minL = 0, maxL = 0, minR = 0, maxR = 0;
  uint32_t t0 = millis();
  while (millis() - t0 < 2000) {
    size_t n = i2s.readBytes((char*)s, sizeof(s)) / 8;
    for (size_t i = 0; i < n; i++) {
      int32_t l = s[2 * i] >> 8, r = s[2 * i + 1] >> 8;
      if (l) nzL++; if (r) nzR++;
      if (l < minL) minL = l; if (l > maxL) maxL = l; if (r < minR) minR = r; if (r > maxR) maxR = r;
    }
    frames += n;
  }
  Serial.printf("[test] %lu frames in 2 s (expect ~64000) | left non-zero %lu, range %ld..%ld | right non-zero %lu, range %ld..%ld | first words %08lx %08lx %08lx %08lx\n",
                (unsigned long)frames, (unsigned long)nzL, (long)minL, (long)maxL, (unsigned long)nzR, (long)minR, (long)maxR,
                (unsigned long)s[0], (unsigned long)s[1], (unsigned long)s[2], (unsigned long)s[3]);
}

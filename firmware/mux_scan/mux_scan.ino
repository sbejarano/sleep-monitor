// Scans every channel of the Modulino Hub (TCA9548A at 0x70) and lists the I2C devices on each.
// Board: ESP32S3 Dev Module, hub input on GPIO8 (SDA) / GPIO9 (SCL). Open Serial Monitor at 115200.
// Expected: ch1 0x44 (SHT31), ch2 0x59 (SGP41), ch0 0x62 (SCD41, when connected). 0x70 shows on every channel (the hub itself).
#include <Wire.h>
const uint8_t MUX = 0x70;

const char* name(uint8_t a) {
  switch (a) { case 0x44: case 0x45: return "SHT31"; case 0x59: return "SGP41"; case 0x62: return "SCD41";
               case 0x57: return "MAX30102"; case 0x70: return "hub"; default: return "?"; }
}

void setup() {
  Serial.begin(115200); delay(1500);
  Wire.begin(8, 9, 100000);
}

void loop() {
  Wire.beginTransmission(MUX);
  if (Wire.endTransmission() != 0) { Serial.println("hub NOT FOUND at 0x70: check GPIO8/9 cable"); delay(3000); return; }
  for (uint8_t ch = 0; ch < 8; ch++) {
    Wire.beginTransmission(MUX); Wire.write(1 << ch); Wire.endTransmission();
    Serial.printf("channel %u:", ch);
    int n = 0;
    for (uint8_t a = 1; a < 127; a++) {
      if (a == MUX) continue;
      Wire.beginTransmission(a);
      if (Wire.endTransmission() == 0) { Serial.printf("  0x%02X (%s)", a, name(a)); n++; }
    }
    Serial.println(n ? "" : "  (nothing)");
  }
  Wire.beginTransmission(MUX); Wire.write(0); Wire.endTransmission();
  Serial.println("---- rescanning in 5 s ----");
  delay(5000);
}

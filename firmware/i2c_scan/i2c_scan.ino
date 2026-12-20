// I2C check for any ESP32-S3 board: line levels + address scan on SDA=GPIO8, SCL=GPIO9.
// Board "ESP32S3 Dev Module", USB CDC On Boot Enabled, Serial Monitor 115200. Re-runs every 5 s.
#include <Wire.h>
const int SDA_PIN = 8, SCL_PIN = 9;

void setup() {
  Serial.begin(115200);
  uint32_t t0 = millis(); while (!Serial && millis() - t0 < 3000) delay(10);
}

void loop() {
  // 1) Idle levels with NO internal pull-ups: both must read HIGH (pulled up to 3.3 V by the module).
  pinMode(SDA_PIN, INPUT); pinMode(SCL_PIN, INPUT); delay(5);
  int sda = digitalRead(SDA_PIN), scl = digitalRead(SCL_PIN);
  Serial.printf("\nIdle levels: SDA(GPIO%d)=%s  SCL(GPIO%d)=%s\n", SDA_PIN, sda ? "HIGH" : "LOW", SCL_PIN, scl ? "HIGH" : "LOW");
  if (!sda || !scl) Serial.println("  -> LOW means no pull-up to 3.3 V: wire not connected, pins swapped, or the board pulls up to 1.8 V.");

  // 2) Scan at 100 kHz
  Wire.begin(SDA_PIN, SCL_PIN, 100000);
  int found = 0;
  for (uint8_t a = 1; a < 127; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      found++;
      Serial.printf("  found 0x%02X%s\n", a, a == 0x57 ? "  <- MAX30102" : a == 0x70 ? "  <- Modulino Hub" : "");
    }
  }
  Serial.printf("Scan done: %d device(s)\n", found);
  Wire.end();
  delay(5000);
}

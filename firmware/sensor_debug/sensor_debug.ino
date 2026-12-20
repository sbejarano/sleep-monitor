// Sensor debug for the air node: no Wi-Fi, no MQTT. Every 5 s it checks each hub channel and prints
// what every sensor reports, with raw values and error codes. Serial Monitor at 115200.
// Board: ESP32S3 Dev Module (USB CDC On Boot: Enabled), hub input on GPIO8 (SDA) / GPIO9 (SCL).
// Libraries: Adafruit SHT31, Sensirion I2C SGP41, Sensirion I2C SCD4x (1.x).
#include <Wire.h>
#include <Adafruit_SHT31.h>
#include <SensirionI2CSgp41.h>
#include <SensirionI2cScd4x.h>

const uint8_t MUX = 0x70;
Adafruit_SHT31 sht;
SensirionI2CSgp41 sgp;
SensirionI2cScd4x scd;
bool sgpTested = false, scdTested = false;

bool muxSelect(uint8_t ch) { Wire.beginTransmission(MUX); Wire.write(1 << ch); return Wire.endTransmission() == 0; }
bool present(uint8_t a) { Wire.beginTransmission(a); return Wire.endTransmission() == 0; }
const char* name(uint8_t a) {
  switch (a) { case 0x44: case 0x45: return "SHT31"; case 0x59: return "SGP41"; case 0x62: return "SCD41";
               case 0x57: return "MAX30102"; default: return "unknown"; }
}

void readSht(uint8_t a) {
  if (!sht.begin(a)) { Serial.println("    SHT31: begin() failed"); return; }
  float t = sht.readTemperature(), h = sht.readHumidity();
  Serial.printf("    SHT31: %.2f C (%.1f F), %.1f %%RH, heater %s  %s\n", t, t * 1.8 + 32, h,
                sht.isHeaterEnabled() ? "ON" : "off",
                (isnan(t) || isnan(h)) ? "-> READ FAILED" : (t < -10 || t > 60) ? "-> implausible" : "-> OK");
}

void readSgp() {
  sgp.begin(Wire);
  uint16_t sn[3] = {0}, e;
  e = sgp.getSerialNumber(sn);
  Serial.printf("    SGP41: serial %04x%04x%04x (err %u)\n", sn[0], sn[1], sn[2], e);
  if (!sgpTested) {                          // self-test once (~320 ms), then condition for 10 s
    uint16_t r = 0; e = sgp.executeSelfTest(r);
    Serial.printf("    SGP41: self-test 0x%04X (err %u) %s\n", r, e, (e == 0 && r == 0xD400) ? "-> OK" : "-> FAILED");
    uint16_t v = 0;
    for (int i = 0; i < 10; i++) { sgp.executeConditioning(0x8000, 0x6666, v); delay(1000); }
    sgpTested = true;
  }
  uint16_t voc = 0, nox = 0;
  e = sgp.measureRawSignals(0x8000, 0x6666, voc, nox);   // 50 %RH, 25 C defaults
  Serial.printf("    SGP41: raw VOC %u, raw NOx %u (err %u)  %s\n", voc, nox, e,
                e ? "-> READ FAILED" : (voc == 0 || voc == 0xFFFF) ? "-> stuck value" : "-> OK (raw ~25000-35000 is typical)");
}

void readScd() {
  scd.begin(Wire, SCD41_I2C_ADDR_62);
  scd.wakeUp(); scd.stopPeriodicMeasurement(); delay(500);
  uint64_t sn = 0; int16_t e = scd.getSerialNumber(sn);
  Serial.printf("    SCD41: serial %llx (err %d)\n", (unsigned long long)sn, e);
  if (!scdTested) {
    uint16_t st = 0xFFFF; e = scd.performSelfTest(st);   // ~10 s
    Serial.printf("    SCD41: self-test status %u (err %d) %s\n", st, e, (e == 0 && st == 0) ? "-> OK" : "-> FAILED");
    scdTested = true;
  }
  uint16_t c = 0; float t = 0, h = 0;
  e = scd.measureSingleShot();               // ~5 s
  if (e == 0) e = scd.readMeasurement(c, t, h);
  Serial.printf("    SCD41: CO2 %u ppm, %.1f C, %.0f %%RH (err %d)  %s\n", c, t, h, e,
                e ? "-> READ FAILED" : (c < 300) ? "-> CO2 invalid (0 = faulty sensor)" : "-> OK");
}

void setup() {
  Serial.begin(115200); delay(1500);
  Wire.begin(8, 9, 100000);
  Serial.println("\n==== sensor debug ====");
}

void loop() {
  if (!present(MUX)) { Serial.println("hub NOT FOUND at 0x70: check the cable from GPIO8/9 to the hub input"); delay(3000); return; }
  for (uint8_t ch = 0; ch < 8; ch++) {
    muxSelect(ch);
    Serial.printf("channel %u:", ch);
    uint8_t found[8]; int n = 0;
    for (uint8_t a = 1; a < 127; a++) if (a != MUX && present(a) && n < 8) { found[n++] = a; Serial.printf(" 0x%02X(%s)", a, name(a)); }
    Serial.println(n ? "" : " nothing");
    for (int i = 0; i < n; i++) {
      muxSelect(ch);
      if (found[i] == 0x44 || found[i] == 0x45) readSht(found[i]);
      else if (found[i] == 0x59) readSgp();
      else if (found[i] == 0x62) readScd();
    }
  }
  muxSelect(0); Wire.beginTransmission(MUX); Wire.write(0); Wire.endTransmission();
  Serial.println("---- next pass in 5 s ----");
  delay(5000);
}

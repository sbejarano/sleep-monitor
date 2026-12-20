// PMS5003 wiring test for the air node DevKitC. No libraries, no Wi-Fi.
// Flash it, open Serial Monitor at 115200. It listens 10 s on GPIO18, then 10 s on GPIO17 (in case the two
// wires are swapped), prints every byte in hex, and decodes frames. Then it tests sleep/wake on the pin that works:
// the fan should stop for 10 s and start again.
//   PMS5003 pin1 VCC -> 5V, pin2 GND -> GND, pin5 TX -> GPIO18, pin4 RX -> GPIO17 (pins 3, 6, 7, 8 not connected)
// A healthy sensor sends "42 4D 00 1C ..." about once a second.
HardwareSerial pms(1);

static int listen(int rxPin, int txPin, uint32_t ms) {
  pms.end(); pms.begin(9600, SERIAL_8N1, rxPin, txPin);
  Serial.printf("\n=== listening on GPIO%d (sensor pin5 TX should be wired here) for %lu s ===\n", rxPin, (unsigned long)(ms / 1000));
  uint8_t f[32]; int len = 0, bytes = 0, frames = 0, col = 0;
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    while (pms.available()) {
      uint8_t b = pms.read(); bytes++;
      Serial.printf("%02X ", b); if (++col == 32) { Serial.println(); col = 0; }
      if (len == 0 && b != 0x42) continue;
      if (len == 1 && b != 0x4D) { len = (b == 0x42); continue; }
      f[len++] = b;
      if (len == 32) {
        len = 0; uint16_t s = 0; for (int i = 0; i < 30; i++) s += f[i];
        if (s == ((f[30] << 8) | f[31])) {
          frames++;
          Serial.printf("\n  -> good frame: PM1 %u, PM2.5 %u, PM10 %u ug/m3\n", (f[10] << 8) | f[11], (f[12] << 8) | f[13], (f[14] << 8) | f[15]);
          col = 0;
        } else Serial.printf("\n  -> bad checksum\n");
      }
    }
    delay(5);
  }
  Serial.printf("\n=== GPIO%d: %d bytes, %d good frames ===\n", rxPin, bytes, frames);
  return frames;
}

static void cmd(uint8_t c, uint8_t hi, uint8_t lo) {
  uint8_t f[7] = {0x42, 0x4D, c, hi, lo, 0, 0}; uint16_t s = 0;
  for (int i = 0; i < 5; i++) s += f[i];
  f[5] = s >> 8; f[6] = s & 0xFF; pms.write(f, 7); pms.flush();
}

void setup() {
  Serial.begin(115200); delay(2000);
  Serial.println("\nPMS5003 wiring test");
}

void loop() {
  int rx = 18, tx = 17;
  pms.begin(9600, SERIAL_8N1, rx, tx); cmd(0xE4, 0, 1); cmd(0xE1, 0, 1);   // wake + active mode, just in case
  if (listen(18, 17, 10000) == 0) {
    pms.begin(9600, SERIAL_8N1, 17, 18); cmd(0xE4, 0, 1); cmd(0xE1, 0, 1);
    if (listen(17, 18, 10000) > 0) {
      Serial.println("\nRESULT: the wires are SWAPPED. Swap the GPIO17 and GPIO18 wires (pin5 TX -> GPIO18), then reflash air_single.");
      rx = 17; tx = 18;
    } else {
      Serial.println("\nRESULT: no data on either pin. Check: GND from sensor pin2 to the board's GND, pin numbering (pin1 = VCC),");
      Serial.println("        5 V on pin1 (fan spinning), and the wires firmly seated in the 1.25 mm connector.");
      delay(5000); return;
    }
  } else Serial.println("\nRESULT: receiving OK on GPIO18 (wiring for reading is right).");
  pms.end(); pms.begin(9600, SERIAL_8N1, rx, tx);
  Serial.printf("Sending SLEEP on GPIO%d: the fan should stop within a few seconds...\n", tx);
  cmd(0xE4, 0, 0); delay(10000);
  Serial.println("Sending WAKE: the fan should start again. If it never stopped, the sensor's pin4 RX wire isn't reaching the board TX.");
  cmd(0xE4, 0, 1); delay(5000);
  Serial.println("\n(test repeats)\n");
}

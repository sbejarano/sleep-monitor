# Wrist node on the XIAO ESP32-C5

`wrist_c5.ino` is `wrist_battery.ino` moved to a Seeed XIAO ESP32-C5 on its own LiPo. It measures the same heart rate and SpO2 and sends the same MQTT messages. The Bedroom dashboard, the scorer and the morning AI review keep working with no change. It adds a battery reading and a low-battery shutdown.

## 1. Arduino IDE setup

1. **File > Preferences > Additional boards manager URLs**: make sure this line is there:
   `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
2. **Tools > Board > Boards Manager**: search `esp32` (by Espressif) and install or update to **3.3.5 or newer**. Older versions do not have the XIAO C5 board.
3. **Tools > Board > esp32 > XIAO_ESP32C5**.
4. **Tools > USB CDC On Boot: Enabled**, if the menu shows it. Without it, Serial Monitor stays empty.
5. **Library Manager**: the same three libraries as before. They are probably already installed:
   - SparkFun MAX3010x Pulse and Proximity Sensor Library
   - PubSubClient (Nick O'Leary)
   - ArduinoJson 7.x (Benoit Blanchon)
6. Open `wrist_c5.ino` and put the Wi-Fi password in `WIFI_PASS`. Everything else is already filled in.
7. Plug the XIAO in with a USB-C **data** cable, pick its port, and upload. If the upload can't connect, hold **BOOT**, tap **RESET**, release **BOOT**, then upload again.
8. Serial Monitor at **115200**.

## 2. Wiring

| MAX30102 module | XIAO ESP32-C5 |
|---|---|
| VIN | 3V3 |
| GND | GND |
| SDA | D4 (GPIO23) |
| SCL | D5 (GPIO24) |
| INT | not connected |

**Battery**: a 3.7 V single-cell LiPo goes on the **BAT+ / BAT−** pads on the back of the board. Check the polarity twice before soldering, because a reversed cell kills the board. The battery charges whenever USB is plugged in. You don't need any wiring to read the battery voltage, because the board reads it on GPIO6 by itself.

**Antenna**: the XIAO C5 comes with a U.FL antenna. Plug it into the U.FL connector before you power the board, or Wi-Fi will be weak.

Unplug or turn off the old wrist DevKitC first. Both boards log in to MQTT as `wrist`, so with both on, they keep kicking each other off.

## 2b. Time from the Pi (one-time Pi setup)

The node gets its clock only from the Pi (10.0.0.127), not from internet NTP. The Pi needs to serve NTP once:

```
sudo apt update && sudo apt install -y chrony        # replaces systemd-timesyncd
echo "allow 10.0.0.0/24" | sudo tee /etc/chrony/conf.d/lan.conf
sudo systemctl restart chrony
chronyc tracking | head -4                            # Pi's own sync; "Leap status: Normal" = good
```

Add `local stratum 10` to the same file, so chrony answers even when the Pi itself hasn't synced:
`echo "local stratum 10" | sudo tee -a /etc/chrony/conf.d/lan.conf && sudo systemctl restart chrony`.
After the node boots, `sudo chronyc clients` on the Pi lists 10.0.0.x.

The clock never holds anything up. If NTP doesn't answer, the node reads the time from Grafana's web server on the Pi. If that fails too, it still publishes every reading on `.../<signal>/nots` without `ts`, and Telegraf stamps it when it arrives. That needs the current `telegraf/telegraf.conf` on the Pi. If the Pi ever loses internet, chrony keeps serving its last good time, so the nodes still agree with each other.

## 3. What a good start looks like

```
[node] wrist starting on XIAO ESP32-C5 (single core)
[wifi] band mode auto (ok)
[i2c] D4/D5 (SDA GPIO23, SCL GPIO24): found 0x57
[max30102] found on D4/D5, part id 0x15
[wifi] connected, IP 10.0.0.x, 5 GHz channel 36, RSSI -55 dBm
[ntp] time synced after 1 s: ...
[mqtt] connected
[ppg] HR 64 bpm, SpO2 97 %  (raw 63 / 97, 6 of 7 clean)
[report] ---- wrist node (uptime 30 s) ----
[report] MAX30102: OK, IR 112345 (skin contact), last HR 64, SpO2 97, 6 of 7 clean
[report] battery: 3.98 V, about 68 %
[report] Wi-Fi: 5 GHz channel 36, RSSI -55 dBm; MQTT connected; queued 0, dropped 0, published 312
```

Without a battery the report says `battery: none detected ... running on USB`, and nothing is sent on the battery topic. That keeps the dashboard tile from showing a fake 0 %.

## 4. Settings at the top of the sketch

- `WIFI_BAND`: `0` auto (default), `2` = 2.4 GHz only, `5` = 5 GHz only. The C5 is the first node that can use 5 GHz. Check the RSSI in the report at the bed. If 5 GHz is weaker there than 2.4 GHz, set `2`.
- `BEAT_LED`: `0` (off) by default. Set `1` only for bench testing, to see the yellow LED blink on each pulse.
- `LOW_BATT_V`: `3.40`. After three steady readings in a row below this (30 s), the node turns the sensor off, sends `low_battery` on its status topic and sleeps. It wakes every 10 minutes and starts again by itself once the battery is above about 3.55 V. Jumpy readings, like the ones from a missing or faulty cell on USB, no longer trigger it.

- `BATT_CAL`: `1.000`. Corrects the battery reading, because the divider resistors and the ADC can each be off by 1-3 %. While charging, the charger holds the cell at 4.20 V. Look at the highest flat `batt_v` from a long charge and set `BATT_CAL = 4.20 / that value`. For example, a flat 4.11 gives `1.022`. A multimeter on the battery pads works too: `BATT_CAL = meter / batt_v`.

## 5. MQTT

| Topic | Every | Fields |
|---|---|---|
| `sleep/bedroom/wrist/spo2` | 1 s | hr_bpm, spo2, confidence (95/85 fresh, 70 = held repeat that nightly scoring ignores), hr_raw (Maxim HR, comparison only), spo2_raw (this second's SpO2), ir; diagnostics: pi (pulse strength %; still wrist ~0.013, SpO2 needs 0.003+), r (red/IR ratio; SpO2 shows for 0.3-1.15), q (pulse self-match, 0.35+ usable; still wrist ~0.8-0.9), agree (of last 5 HR estimates; 3+ = HR shown), mot (movement check; above 3.5 = second skipped; still 1-2, moving 7-99), amp (filtered pulse size), red (red light level) |
| `sleep/bedroom/wrist/status` | 60 s | queued, dropped, published, rssi, heap, uptime_s (unchanged) |
| `sleep/bedroom/wrist/battery` | 60 s | batt_v, batt_pct, rssi, wifi_ch (new; wifi_ch above 14 means 5 GHz) |

## 6. Dashboard

`grafana/dashboards/bedroom.json` now has a **Wrist battery** tile next to Heart rate and SpO2. It turns red below 20 %. Copy the file to `~/sleep-monitor/grafana/dashboards/` on the Pi. Grafana picks it up within a few seconds, so you don't need to restart anything.

## Notes

- The C5 has a single core. Both tasks share it, and the sensor task has the higher priority. The MAX30102 also buffers 1.3 s of samples itself, so Wi-Fi activity can't make it lose pulse data.
- The battery percentage is estimated from voltage only. It is good for a "charge me" warning, not a precise fuel gauge, and it reads high right after unplugging the charger.
- Safety: wear it on battery only. Don't wear it while it's plugged into a wall charger.

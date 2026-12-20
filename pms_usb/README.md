# PMS5003 on the Pi's USB (optional, off by default)

Not used now: the PMS5003 is wired to the air node (air_single.ino, HAVE_PMS5003 1). This service is only for
a PMS5003 on a USB-to-serial adapter. Start it with `docker compose --profile pms-usb up -d --build pms5003`,
and set HAVE_PMS5003 0 on the air node so both don't report.

The PMS5003 plugs into its USB-to-serial adapter, and the adapter into any USB port on the Pi.
The `pms5003` service reads it every 5 minutes and publishes PM1 / PM2.5 / PM10 on
`sleep/bedroom/air/pm`, the same topic the Bedroom panels and the morning review already use.

## 1. Check the Pi sees it

    ls -l /dev/ttyUSB* /dev/ttyACM* /dev/serial/by-id/ 2>/dev/null
    sudo dmesg | tail -20      # look for "cp210x", "ch341" or "ftdi_sio ... now attached to ttyUSB0"

The sensor's fan should spin as soon as it's plugged in.

## 2. Install (on the Pi, in ~/sleep-monitor)

Copy the new `pms_usb/` folder, `docker-compose.yml`, `grafana/dashboards/` and `reviewer/` over, then:

    cd ~/sleep-monitor
    docker compose --profile pms-usb up -d --build pms5003
    docker compose logs -f pms5003

Within ~10 s you should see `[pms5003] found on /dev/...` and a first reading, then one every 5 minutes
(:00, :05, ...). `PROBLEM` lines say what to check. Dashboards reload by themselves within a minute.

Watch the raw MQTT messages:

    ./scripts/watch_mqtt.sh      # or: docker compose exec mosquitto mosquitto_sub -u sleep -P <pw> -t 'sleep/bedroom/air/#' -v

## Notes

- Port: auto-detected (the first USB serial port that answers like a PMS5003), so an ESP32 plugged into
  the Pi for flashing is skipped. To pin it, set `PMS_PORT=/dev/serial/by-id/...` in `.env`.
- Duty cycle: awake 30 s every 5 min (the fan is quiet the rest of the time and the laser lasts longer);
  median of 3 reads per cycle. Change with `PMS_PERIOD_S` / `PMS_WARMUP_S`.
- Health shows on the System screen as "PMS5003 particles" (field `pms5003` in `sleep/bedroom/air/diag`).
- Place the sensor near the bed at head height, not on the floor, with its inlet/outlet unobstructed.

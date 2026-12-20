#!/usr/bin/env bash
# End-to-end check on the Pi: MQTT -> Telegraf -> InfluxDB, no ESP32 needed.
# Publishes 5 fake heartbeats as device "pitest", waits for Telegraf to flush, reads them back.
set -euo pipefail
cd "$(dirname "$0")/.."
set -a; . ./.env; set +a
DOCKER="docker"; docker info >/dev/null 2>&1 || DOCKER="sudo docker"

for i in 1 2 3 4 5; do
  ts=$(date +%s%3N)
  $DOCKER compose exec -T mosquitto mosquitto_pub -u "$MQTT_USER" -P "$MQTT_PASSWORD" \
    -t sleep/bedroom/pitest/heartbeat -m "{\"ts\":$ts,\"count\":$i,\"fake_temp_c\":21.$i}"
  sleep 1
done
echo "Published 5 messages. Waiting 15 s for Telegraf to flush..."
sleep 15
n=$($DOCKER compose exec -T influxdb influx query --org home --token "$INFLUX_TOKEN" --raw \
  'from(bucket:"sleep") |> range(start:-5m) |> filter(fn:(r)=> r._measurement=="heartbeat" and r.device=="pitest" and r._field=="count") |> count()' \
  | tr -d '\r' | awk -F, '/_value/{for(i=1;i<=NF;i++) if($i=="_value") c=i; next} c && NF>=c && $c ~ /^[0-9]+/ {s+=$c} END{print s+0}')
if [ "${n:-0}" -ge 5 ]; then
  echo "PASS: InfluxDB has $n pitest points. MQTT -> Telegraf -> InfluxDB works."
else
  echo "FAIL: found ${n:-0} points. Check: $DOCKER compose logs telegraf mosquitto influxdb"; exit 1
fi

#!/usr/bin/env bash
# Show every message the sensor nodes send, live. Run on the Pi: ./scripts/watch_mqtt.sh  (Ctrl+C to stop)
# Optional filter: ./scripts/watch_mqtt.sh air   (only the air node)   or   ./scripts/watch_mqtt.sh wrist
set -euo pipefail
cd "$(dirname "$0")/.."
set -a; . ./.env; set +a
DOCKER="docker"; docker info >/dev/null 2>&1 || DOCKER="sudo docker"
TOPIC="sleep/#"; [ $# -ge 1 ] && TOPIC="sleep/+/$1/#"
echo "Listening on $TOPIC ..."
$DOCKER compose exec -T mosquitto mosquitto_sub -u "$MQTT_USER" -P "$MQTT_PASSWORD" -v -t "$TOPIC" \
  | while IFS= read -r line; do printf '%s  %s\n' "$(date +%H:%M:%S)" "$line"; done

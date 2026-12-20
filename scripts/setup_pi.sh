#!/usr/bin/env bash
# One-time setup of the sleep monitor stack on the Raspberry Pi. Safe to re-run.
# Usage (from the sleep-monitor folder):  bash scripts/setup_pi.sh
set -euo pipefail
cd "$(dirname "$0")/.."

say() { printf '\n\033[1;36m== %s\033[0m\n' "$*"; }

say "Checking the Pi"
arch=$(uname -m)
if [ "$arch" != "aarch64" ]; then
  echo "This OS is $arch. InfluxDB 2 needs 64-bit Raspberry Pi OS (aarch64). Reflash with the 64-bit image."; exit 1
fi
. /etc/os-release && echo "OS: $PRETTY_NAME ($arch)"
grep -m1 -o 'Raspberry Pi [^ ]* *[^ ]*' /proc/device-tree/model 2>/dev/null || true
echo "Root filesystem:"; df -h / | tail -1

say "Docker"
if ! command -v docker >/dev/null; then
  curl -fsSL https://get.docker.com | sudo sh
  sudo usermod -aG docker "$USER"
  echo "Docker installed. You were added to the docker group (takes effect next login); this run uses sudo."
fi
DOCKER="docker"; docker info >/dev/null 2>&1 || DOCKER="sudo docker"
$DOCKER compose version

say "Secrets (.env)"
if [ ! -f .env ]; then
  {
    echo "INFLUX_USER=admin"
    echo "INFLUX_PASSWORD=$(openssl rand -hex 16)"
    echo "INFLUX_TOKEN=$(openssl rand -hex 32)"
    echo "MQTT_USER=sleep"
    echo "MQTT_PASSWORD=$(openssl rand -hex 12)"
    echo "GRAFANA_PASSWORD=$(openssl rand -hex 8)"
  } > .env
  chmod 600 .env
  echo "Created .env with random passwords."
else
  echo ".env already exists, keeping it."
fi
set -a; . ./.env; set +a

say "MQTT user"
$DOCKER compose run --rm --no-deps -e U="$MQTT_USER" -e P="$MQTT_PASSWORD" mosquitto sh -c \
  'mosquitto_passwd -b -c /mosquitto/config/passwd "$U" "$P" && chown mosquitto:mosquitto /mosquitto/config/passwd && chmod 0700 /mosquitto/config/passwd'
echo "MQTT user '$MQTT_USER' written to mosquitto/config/passwd"

say "Starting the stack (first run pulls images, a few minutes)"
$DOCKER compose up -d --build
$DOCKER compose restart mosquitto >/dev/null   # load the new password file (not "kill -s HUP": Docker then treats it as manually stopped and skips it on reboot)
echo -n "Waiting for InfluxDB"
for i in $(seq 60); do $DOCKER compose exec -T influxdb influx ping >/dev/null 2>&1 && break; echo -n .; sleep 2; done; echo
sleep 10   # let Telegraf (re)connect to MQTT
$DOCKER compose ps

say "Self-test: fake data from the Pi itself"
bash scripts/test_pipeline.sh

ip=$(hostname -I | awk '{print $1}')
say "Done"
cat <<MSG
Grafana:      http://$ip:3000   user admin / password $GRAFANA_PASSWORD
              Dashboards > Sleep monitor > Pipeline test
InfluxDB UI:  http://$ip:8086   user $INFLUX_USER / password $INFLUX_PASSWORD
Habit form:   http://$ip:8080

For the ESP32 secrets.h:
  #define MQTT_HOST "$ip"
  #define MQTT_USER "$MQTT_USER"
  #define MQTT_PASS "$MQTT_PASSWORD"
(All passwords live in $(pwd)/.env)
Tip: give the Pi a fixed IP (DHCP reservation in your router) so the ESP32s always find it.
MSG

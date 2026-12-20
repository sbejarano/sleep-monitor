#!/usr/bin/env bash
# Read-only crash report: what happened on the Pi and on every ESP32 node around a given time.
# Usage (on the Pi, in ~/sleep-monitor):
#   bash scripts/crash_report.sh                     # around 2:00 AM today (local time), 01:00-03:00
#   bash scripts/crash_report.sh 2026-12-15 02:00 90 # date, time, +/- minutes
#   ... | tee ~/crash_report.txt                     # then send crash_report.txt to Claude
# Changes nothing. May ask for sudo once (kernel log, throttling).
DAY=${1:-$(date +%F)}; AT=${2:-02:00}; PAD=${3:-60}
cd "$(dirname "$0")/.." || exit 1
S_LOCAL=$(date -d "$DAY $AT $PAD minutes ago" '+%F %T'); E_LOCAL=$(date -d "$DAY $AT $PAD minutes" '+%F %T')
S_ISO=$(date -d "$S_LOCAL" --iso-8601=seconds);        E_ISO=$(date -d "$E_LOCAL" --iso-8601=seconds)
h() { printf '\n===== %s =====\n' "$*"; }
run() { echo "\$ $*"; eval "$@" 2>&1 || true; }
echo "Window: $S_LOCAL -> $E_LOCAL ($(date +%Z))"

h "PI: UPTIME, REBOOTS, POWER"
run "uptime; date"
run "journalctl --list-boots --no-pager | tail -5"
run "last -x -F reboot shutdown 2>/dev/null | head -8"
run "vcgencmd get_throttled; vcgencmd measure_temp"
run "free -h; df -h / | tail -1"

h "PI: LAST 40 LINES OF THE PREVIOUS BOOT (only matters if the Pi rebooted)"
run "sudo journalctl -b -1 -n 40 --no-pager -o short-iso"

h "PI: KERNEL PROBLEMS IN THE WINDOW (USB disk, OOM, power, Wi-Fi)"
run "sudo journalctl -k --since '$S_LOCAL' --until '$E_LOCAL' --no-pager -o short-iso | grep -iE 'oom|killed process|usb|uas|sd[a-z]|i/o error|ext4|blk_|voltage|throttl|watchdog|brcmf|wlan0|panic|segfault|hung' | tail -60"

h "PI: SYSTEM LOG WARNINGS IN THE WINDOW"
run "sudo journalctl --since '$S_LOCAL' --until '$E_LOCAL' -p warning --no-pager -o short-iso | tail -60"
run "sudo journalctl --since '$S_LOCAL' --until '$E_LOCAL' --no-pager -o short-iso | grep -iE 'NetworkManager|wpa_supplicant|dockerd|containerd|chromium|labwc|swayidle|wlopm|cron' | tail -60"

h "DOCKER CONTAINERS (restarts, OOM kills, exit codes)"
run "docker ps -a --format 'table {{.Names}}\t{{.Status}}'"
run "docker inspect -f '{{.Name}} restarts={{.RestartCount}} started={{.State.StartedAt}} oom={{.State.OOMKilled}} exit={{.State.ExitCode}} err={{.State.Error}}' \$(docker ps -aq)"
for svc in mosquitto influxdb telegraf grafana snorelab habits; do
  h "LOG: $svc (window, last 40 lines)"
  run "docker compose logs --no-color --timestamps --since '$S_ISO' --until '$E_ISO' $svc | tail -40"
done

h "MOSQUITTO: NODE CONNECTS / DISCONNECTS IN THE WINDOW"
run "docker compose logs --no-color --timestamps --since '$S_ISO' --until '$E_ISO' mosquitto | grep -iE 'connect|disconnect|timeout|exceeded' | tail -60"

# --- Node side, from InfluxDB ---
TOKEN=$(grep -E '^INFLUX_TOKEN=' .env | cut -d= -f2-)
flux() { docker compose exec -T influxdb influx query --org home --token "$TOKEN" --raw "$1" 2>&1 | grep -vE '^#|^\s*$' | cut -d, -f4- ; }

h "NODES: MESSAGES PER 5 MIN, BY DEVICE (0 = node silent)"
flux "import \"types\"
from(bucket:\"sleep\") |> range(start: $S_ISO, stop: $E_ISO)
 |> filter(fn:(r)=> exists r.device and types.isType(v: r._value, type: \"float\"))
 |> group(columns:[\"device\"]) |> aggregateWindow(every: 5m, fn: count, createEmpty: true)
 |> keep(columns:[\"_time\",\"device\",\"_value\"])"

h "NODES: UPTIME / HEAP / RSSI FROM STATUS (uptime dropping = that node rebooted)"
flux "from(bucket:\"sleep\") |> range(start: $S_ISO, stop: $E_ISO)
 |> filter(fn:(r)=> r._measurement==\"status\" and (r._field==\"uptime_s\" or r._field==\"heap\" or r._field==\"rssi\" or r._field==\"dropped\"))
 |> aggregateWindow(every: 5m, fn: last, createEmpty: false)
 |> pivot(rowKey:[\"_time\"], columnKey:[\"_field\"], valueColumn:\"_value\")
 |> keep(columns:[\"_time\",\"device\",\"uptime_s\",\"heap\",\"rssi\",\"dropped\"])"

h "NODES: LAST MESSAGE SEEN FROM EACH DEVICE (now)"
flux "import \"types\"
from(bucket:\"sleep\") |> range(start: -24h) |> filter(fn:(r)=> exists r.device and types.isType(v: r._value, type: \"float\"))
 |> group(columns:[\"device\"]) |> sort(columns:[\"_time\"]) |> last() |> keep(columns:[\"device\",\"_time\",\"_measurement\"])"

h "DONE"

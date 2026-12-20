#!/usr/bin/env bash
# Pi Wi-Fi watchdog. Runs once a minute from net-watchdog.timer (installed by setup_net_watchdog.sh).
# Checks the Pi is on ACSO, can ping the router and still has 10.0.0.127 (the nodes' MQTT address).
# If not:
#   2 min down        : reconnects ACSO
#   1st failed minute : logs Wi-Fi diagnostics (what we were missing on Dec 15)
#   3 min down        : turns Wi-Fi off and on
#   6 min down        : restarts NetworkManager and reloads the Wi-Fi driver
#   10 min down       : logs diagnostics again and reboots (never within 15 min of boot)
# Also checks Grafana (restarts it if stuck), IP conflicts on 10.0.0.127 and Pi power warnings. Everything goes to the journal (tag net-watchdog) and /var/log/net-watchdog.log.
STATE=/run/net-watchdog.fails
LOG=/var/log/net-watchdog.log
ROUTER=${ROUTER:-10.0.0.1}
PI_IP=${PI_IP:-10.0.0.127}   # the address every node sends MQTT to
SSID=${SSID:-ACSO}           # the only Wi-Fi the Pi should be on
log() { local m="$(date '+%F %T') $*"; echo "$m" >> "$LOG"; logger -t net-watchdog -- "$m"; }
diag() {
  { echo "--- diagnostics ($1) ---"
    ip -br addr show wlan0; ip route
    nmcli -t -f DEVICE,STATE,CONNECTION dev 2>&1
    iw dev wlan0 link 2>&1
    dmesg | grep -iE 'brcm|wlan|ieee80211|usb' | tail -25
  } 2>&1 | while IFS= read -r l; do log "  $l"; done
}

# Power: log any new under-voltage/throttle flags (0x50005 etc.), a common cause of Pi resets.
thr=$(vcgencmd get_throttled 2>/dev/null | cut -d= -f2)
if [ -n "$thr" ] && [ "$thr" != "0x0" ] && [ "$thr" != "$(cat /run/net-watchdog.thr 2>/dev/null)" ]; then
  log "power warning: get_throttled=$thr (0x1/0x10000 = under-voltage, 0x4/0x40000 = throttled)"; echo "$thr" > /run/net-watchdog.thr
fi

# Grafana: the Dec 18 outage was port 3000 not answering while MQTT kept working.
# Check it locally; after 3 failed minutes restart the container (again every 10 min if still down).
gf=$(cat /run/net-watchdog.gfails 2>/dev/null || echo 0)
if curl -s -m 8 -o /dev/null -w '%{http_code}' http://127.0.0.1:3000/api/health 2>/dev/null | grep -q '^200$'; then
  [ "$gf" -gt 0 ] && log "grafana answering again after $gf min"; echo 0 > /run/net-watchdog.gfails
else
  gf=$((gf + 1)); echo "$gf" > /run/net-watchdog.gfails
  log "grafana not answering on :3000 ($gf min)"
  if [ "$gf" -eq 1 ]; then
    docker ps --format '{{.Names}} {{.Status}}' 2>&1 | while IFS= read -r l; do log "  $l"; done
    docker logs --since 10m --tail 30 sleep-monitor-grafana-1 2>&1 | while IFS= read -r l; do log "  $l"; done
  fi
  if [ "$gf" -ge 3 ] && [ $(( (gf - 3) % 10 )) -eq 0 ]; then log "action: restart grafana"; docker restart sleep-monitor-grafana-1 >/dev/null 2>&1; fi
fi

# IP conflict: another device answering for 10.0.0.127 would steal the laptop's traffic.
if command -v arping >/dev/null 2>&1; then
  dup=$(arping -D -I wlan0 -c 2 -w 3 "$PI_IP" 2>/dev/null | grep -i 'reply from')
  [ -n "$dup" ] && log "IP CONFLICT: another device also uses $PI_IP: $dup"
fi

fails=$(cat "$STATE" 2>/dev/null || echo 0)
ips=$(hostname -I 2>/dev/null)
cur=$(iw dev wlan0 link 2>/dev/null | sed -n 's/^[[:space:]]*SSID: //p')   # no scan, just reads the link
# saved profile for $SSID (its name may differ from the SSID, e.g. "preconfigured")
prof=$(nmcli -t -f NAME,TYPE con show 2>/dev/null | awk -F: '$2=="802-11-wireless"{print $1}' |
       while IFS= read -r n; do [ "$(nmcli -g 802-11-wireless.ssid con show "$n" 2>/dev/null)" = "$SSID" ] && { echo "$n"; break; }; done)
ssid_up() { [ -n "$prof" ] && { log "action: nmcli con up '$prof' ($SSID)"; nmcli con up "$prof" 2>&1 | while IFS= read -r l; do log "  $l"; done; }; }
if [ "$cur" != "$SSID" ]; then why="Wi-Fi is on '${cur:-nothing}', not $SSID"
elif ! ping -c 3 -W 2 "$ROUTER" >/dev/null 2>&1; then why="router $ROUTER unreachable"
elif ! echo " $ips " | grep -q " $PI_IP "; then why="Pi lost $PI_IP (now: ${ips:-none}), nodes cannot reach MQTT"
else
  [ "$fails" -gt 0 ] && log "network back after $fails min (IPs: $ips)"
  echo 0 > "$STATE"; exit 0
fi

fails=$((fails + 1)); echo "$fails" > "$STATE"
log "$why ($fails min)"
case $fails in
  1) diag "first failure" ;;
  2) ssid_up ;;
  3) log "action: Wi-Fi off/on"; nmcli radio wifi off; sleep 5; nmcli radio wifi on; sleep 10; ssid_up ;;
  6) log "action: restart NetworkManager + reload brcmfmac"
     modprobe -r brcmfmac_wcc 2>/dev/null; modprobe -r brcmfmac; sleep 3; modprobe brcmfmac
     systemctl restart NetworkManager; sleep 15; ssid_up ;;
esac
if [ "$fails" -ge 10 ]; then
  up=$(cut -d. -f1 /proc/uptime)
  if [ "$up" -lt 900 ]; then log "would reboot, but uptime is only ${up}s; waiting"; exit 0; fi
  diag "before reboot"
  log "action: reboot"; sync; systemctl reboot
fi
exit 0

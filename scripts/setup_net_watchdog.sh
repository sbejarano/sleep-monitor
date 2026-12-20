#!/usr/bin/env bash
# One-time setup after the Dec 15 2 AM outage (Pi dropped off Wi-Fi, nodes could not reach MQTT).
#  1. Keeps the system journal across reboots, so the next problem leaves logs.
#  2. Pins the Pi to the ACSO Wi-Fi: highest priority, retries forever, and the other saved
#     Wi-Fi networks stop auto-connecting (kept, not deleted; it lists them).
#     Turns off Wi-Fi power saving on the Pi (a known cause of Pi 4 Wi-Fi dropouts).
#  3. Installs the Wi-Fi watchdog (scripts/net_watchdog.sh) as a 1-minute systemd timer.
# Usage, on the Pi:  cd ~/sleep-monitor && sudo bash scripts/setup_net_watchdog.sh
# Undo:  sudo systemctl disable --now net-watchdog.timer; sudo rm /etc/systemd/system/net-watchdog.* /etc/systemd/journald.conf.d/50-persistent.conf
set -e
[ "$(id -u)" -eq 0 ] || { echo "Run with sudo"; exit 1; }
DIR=$(cd "$(dirname "$0")" && pwd)

echo "== 1. Persistent journal =="
mkdir -p /etc/systemd/journald.conf.d /var/log/journal
printf '[Journal]\nStorage=persistent\nSystemMaxUse=300M\n' > /etc/systemd/journald.conf.d/50-persistent.conf
systemd-tmpfiles --create --prefix /var/log/journal
systemctl restart systemd-journald
journalctl --flush
journalctl --list-boots --no-pager | tail -2

SSID=${SSID:-ACSO}
echo "== 2. Pin Wi-Fi to $SSID, power saving off =="
echo "Saved Wi-Fi networks before:"
nmcli -f NAME,TYPE,AUTOCONNECT,AUTOCONNECT-PRIORITY con show | awk 'NR==1 || /wifi|wireless/'
wifi_profiles() { nmcli -t -f NAME,TYPE con show | awk -F: '$2=="802-11-wireless"{print $1}'; }
CON=""
while IFS= read -r n; do
  [ "$(nmcli -g 802-11-wireless.ssid con show "$n")" = "$SSID" ] && { CON=$n; break; }
done < <(wifi_profiles)
if [ -n "$CON" ]; then
  nmcli con modify "$CON" connection.autoconnect yes connection.autoconnect-priority 100 \
        connection.autoconnect-retries 0 802-11-wireless.powersave 2
  echo "  '$CON' (SSID '$SSID'): autoconnect yes, priority 100, retries forever, powersave off"
  while IFS= read -r n; do
    [ "$n" = "$CON" ] && continue
    echo "  '$n' (SSID '$(nmcli -g 802-11-wireless.ssid con show "$n")'): autoconnect off"
    nmcli con modify "$n" connection.autoconnect no
  done < <(wifi_profiles)
else
  echo "  WARNING: no saved profile for SSID '$SSID'; nothing changed. Send Claude the list above."
fi
echo "Saved Wi-Fi networks after:"
nmcli -f NAME,TYPE,AUTOCONNECT,AUTOCONNECT-PRIORITY con show | awk 'NR==1 || /wifi|wireless/' 
iw dev wlan0 set power_save off 2>/dev/null || true
iw dev wlan0 get power_save 2>/dev/null || true

echo "== 3. Wi-Fi watchdog =="
if ! command -v arping >/dev/null; then
  apt-get install -y iputils-arping >/dev/null && echo "arping installed (IP conflict check)" || echo "arping install failed; IP conflict check skipped"
fi
install -m 755 "$DIR/net_watchdog.sh" /usr/local/sbin/net_watchdog.sh
cat > /etc/systemd/system/net-watchdog.service <<'EOF'
[Unit]
Description=Sleep monitor Wi-Fi watchdog (pings the router, repairs Wi-Fi)
After=NetworkManager.service

[Service]
Type=oneshot
ExecStart=/usr/local/sbin/net_watchdog.sh
EOF
cat > /etc/systemd/system/net-watchdog.timer <<'EOF'
[Unit]
Description=Run the Wi-Fi watchdog every minute

[Timer]
OnBootSec=3min
OnUnitActiveSec=1min
AccuracySec=5s

[Install]
WantedBy=timers.target
EOF
systemctl daemon-reload
systemctl enable --now net-watchdog.timer
systemctl start net-watchdog.service
systemctl --no-pager status net-watchdog.service | sed -n 1,6p || true
echo
echo "Done. Watchdog log: /var/log/net-watchdog.log  (or: journalctl -t net-watchdog)"

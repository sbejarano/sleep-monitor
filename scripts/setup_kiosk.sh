#!/usr/bin/env bash
# Boot the Pi's touchscreen straight into the Grafana dashboard (Raspberry Pi OS Trixie, labwc desktop).
# Usage: bash scripts/setup_kiosk.sh [dashboard-uid]     (default: bedroom). Then reboot.
# Leave kiosk: plug a keyboard and press Alt+F4, or over SSH: pkill chromium
set -euo pipefail
# The three --disable-background* flags stop Chromium from slowing the dashboard's refresh timer
# when it thinks the window is hidden (e.g. after the night screen-off).
UID_DASH="${1:-bedroom}"
URL="http://localhost:3000/d/${UID_DASH}?orgId=1&kiosk&refresh=15s"   # kiosk refreshes every 15 s (laptop default is 30 s)
command -v labwc >/dev/null || { echo "labwc not found: is this the desktop version of Raspberry Pi OS?"; exit 1; }
command -v chromium >/dev/null || sudo apt-get install -y chromium

AS=~/.config/labwc/autostart
mkdir -p "$(dirname "$AS")"; touch "$AS"
sed -i '/# sleep-monitor kiosk/d' "$AS"
echo "sh -c 'until curl -sf http://localhost:3000/api/health >/dev/null; do sleep 3; done; exec chromium \"$URL\" --kiosk --noerrdialogs --disable-infobars --no-first-run --disable-session-crashed-bubble --password-store=basic --start-maximized --disable-background-timer-throttling --disable-renderer-backgrounding --disable-backgrounding-occluded-windows' & # sleep-monitor kiosk" >> "$AS"

# Screen off 22:00-07:00, touch wakes it for 60 s (see screen_schedule.sh)
mkdir -p ~/.local/bin && cp "$(dirname "$0")/screen_schedule.sh" ~/.local/bin/ && chmod +x ~/.local/bin/screen_schedule.sh
sed -i '/screen_schedule.sh/d' "$AS"; echo "~/.local/bin/screen_schedule.sh &" >> "$AS"

sudo raspi-config nonint do_boot_behaviour B4   # desktop, auto-login
sudo raspi-config nonint do_blanking 1          # no screen blanking
echo "Kiosk set to $URL. Reboot to start it: sudo reboot"

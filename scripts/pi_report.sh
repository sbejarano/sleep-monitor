#!/usr/bin/env bash
# Read-only report of the Pi: model, memory, storage, network, Bluetooth, ports, health.
# Usage:  bash scripts/pi_report.sh | tee ~/pi_report.txt     (then send pi_report.txt to Claude)
# Changes nothing. Asks for sudo once (PCIe link speed, power status); Ctrl-C at the prompt skips those.
h() { printf '\n===== %s =====\n' "$*"; }
run() { echo "\$ $*"; eval "$@" 2>&1 || true; }

h "BOARD"
run "tr -d '\0' < /proc/device-tree/model; echo"
run "grep -E 'Revision|Serial' /proc/cpuinfo | sed 's/Serial.*/Serial: (hidden)/'"
run "nproc; lscpu | grep -E 'Model name|Architecture|CPU max MHz'"
run "free -h"
run "vcgencmd version | head -1; vcgencmd measure_temp; vcgencmd get_throttled; vcgencmd pmic_read_adc EXT5V_V 2>/dev/null"
run "sudo -n true 2>/dev/null || sudo -v"
run "sudo rpi-eeprom-update 2>/dev/null | head -4"
run "sudo rpi-eeprom-config 2>/dev/null | grep -E 'BOOT_ORDER|PCIE_PROBE|PSU_MAX_CURRENT'"

h "OS"
run ". /etc/os-release; echo \$PRETTY_NAME"
run "uname -m; uname -r"
run "getconf LONG_BIT"
run "hostname; hostname -I"
run "timedatectl | grep -E 'Local time|Time zone|synchronized|NTP'"

h "STORAGE"
run "lsblk -o NAME,SIZE,TYPE,FSTYPE,MOUNTPOINT,MODEL,TRAN"
run "findmnt -no SOURCE /; findmnt -no SOURCE /boot/firmware"
run "df -h / /boot/firmware"
run "cat /proc/cmdline | tr ' ' '\n' | grep -E '^root='"
run "sudo lspci -vv 2>/dev/null | grep -E 'Non-Volatile|LnkCap:|LnkSta:'"
run "dtparam_lines=\$(grep -E '^dtparam=(pciex1|nvme)' /boot/firmware/config.txt); echo \"\${dtparam_lines:-no pciex1/nvme dtparam in config.txt}\""
run "sudo smartctl -H -A /dev/nvme0 2>/dev/null | grep -E 'result|Temperature:|Percentage Used|Data Units Written' || echo 'smartctl not installed (sudo apt install smartmontools)'"

h "NETWORK"
run "ip -br link; ip -br addr"
run "ip route | grep default"
run "cat /sys/class/net/eth0/carrier /sys/class/net/eth0/speed 2>/dev/null | paste -sd' ' | sed 's/^/eth0 carrier,speed(Mb\/s): /'"
run "nmcli -t -f DEVICE,TYPE,STATE,CONNECTION dev"
run "nmcli -f IN-USE,SSID,CHAN,FREQ,RATE,SIGNAL,SECURITY dev wifi list 2>/dev/null | grep -E '^\\*|IN-USE'"
run "iw dev wlan0 link 2>/dev/null | grep -E 'SSID|freq|signal|bitrate'"
run "iw reg get 2>/dev/null | grep country | head -1"
run "rfkill list"
run "resolvectl dns 2>/dev/null || grep nameserver /etc/resolv.conf"
run "ping -c 3 -W 2 1.1.1.1 | tail -2"
run "getent hosts pool.ntp.org | head -1"
run "ping -c 3 -W 2 \$(ip route | awk '/default/{print \$3; exit}') | tail -2"

h "BLUETOOTH (for the Polar H10 / EEG bridge)"
run "bluetoothctl show | grep -E 'Controller|Powered|Name' | sed 's/Controller [0-9A-F:]*/Controller (present)/'"
run "systemctl is-active bluetooth"

h "PORTS + SERVICES the stack needs (1883 MQTT, 3000 Grafana, 8086 InfluxDB, 8080 habits)"
run "ss -tlnH | awk '{print \$4}' | grep -E ':(1883|3000|8086|8080)\$' || echo 'none in use yet'"
run "command -v docker && docker --version && docker compose version"
run "systemctl is-active ufw 2>/dev/null; sudo iptables -S INPUT 2>/dev/null | head -3"

h "DONE"

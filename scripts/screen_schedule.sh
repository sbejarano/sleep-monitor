#!/bin/sh
# Bedside touchscreen: off at night, a touch wakes it for 60 s, back on in the morning.
# Runs from ~/.config/labwc/autostart (labwc/Wayland, uses swayidle + wlopm that ship with Raspberry Pi OS).
# Change the times with SCREEN_OFF / SCREEN_ON (HHMM), e.g. in the autostart line: SCREEN_OFF=2230 ...
OFF=${SCREEN_OFF:-2200}; ON=${SCREEN_ON:-0700}
night() {
  t=$(date +%H%M)
  if [ "$OFF" -gt "$ON" ]; then [ "$t" -ge "$OFF" ] || [ "$t" -lt "$ON" ]
  else [ "$t" -ge "$OFF" ] && [ "$t" -lt "$ON" ]; fi
}
case "${1:-}" in
  idle) night && wlopm --off '*' ;;          # 60 s without touch at night: off again
  *)
    swayidle -w timeout 60 "$0 idle" resume "wlopm --on '*'" &
    last=""
    while :; do                                # switch at OFF and ON times
      if night; then n=1; else n=0; fi
      if [ "$n" != "$last" ]; then
        if [ "$n" = 1 ]; then wlopm --off '*'; else wlopm --on '*'; fi
        last=$n
      fi
      sleep 30
    done ;;
esac

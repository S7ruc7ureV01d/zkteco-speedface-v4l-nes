#!/bin/sh
# Launches InfoNES WITHOUT freezing the stock app - no kill -STOP, no
# 55-60 second watchdog reboot. This only works cleanly if the stock
# app is sitting on a static (non-redrawing) screen and its own
# screen-blanking/slideshow timers are disabled first - see the
# "Avoiding the reboot entirely" section of the main README for the
# exact device-settings steps (Settings -> Personalize -> Menu Screen
# Timeout / Idle Time to Slide Show -> Disabled, then park on
# Settings -> System Info or similar before running this).
#
# Since main is left running, InfoNES's framebuffer writes just draw
# directly over the live UI. Quitting InfoNES hands the display back
# to the stock app's own next redraw - no resume.sh needed.
#
# Usage: ./play_overlay.sh <rom.nes>
if [ -z "$1" ]; then
    echo "usage: $0 <rom.nes>" >&2
    exit 1
fi
cd /root/nes
./infones "$1"

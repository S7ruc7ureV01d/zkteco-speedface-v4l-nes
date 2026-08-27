#!/bin/sh
# Resume the ZKTeco app after play_stop.sh froze it - run this (and
# quit infones) before the ~55-60s watchdog window closes if you
# don't want the device to reboot.
MAINPID=$(pgrep -f app/main/main)
MGINITPID=$(pgrep -f mginit/mginit)
echo "Resuming main=$MAINPID mginit=$MGINITPID"
kill -CONT $MAINPID $MGINITPID

#!/bin/sh
# Freeze (not kill) the ZKTeco app so its file descriptors (including
# /dev/vo, the actual video-output hardware channel) stay open,
# pinning whatever framebuffer configuration it set up - instead of
# killing it, which lets the VO driver reset to a bogus default
# resolution/format once main's fd closes. Same rationale as the
# sibling fbDOOM project's play_stop.sh.
#
# The device will hard-reboot on its own roughly 55-60 seconds after
# this runs (see the fbDOOM project's docs/WATCHDOG_AUDIT.md). Resume
# main with `kill -CONT` (resume.sh) before that window closes if you
# want your session back instead.
#
# Usage: ./play_stop.sh <rom.nes>
if [ -z "$1" ]; then
    echo "usage: $0 <rom.nes>" >&2
    exit 1
fi
MAINPID=$(pgrep -f app/main/main)
MGINITPID=$(pgrep -f mginit/mginit)
echo "Freezing (SIGSTOP) main=$MAINPID mginit=$MGINITPID instead of killing"
kill -STOP $MAINPID $MGINITPID
sleep 1
ps | grep -E "main|mginit"
cd /root/nes
./infones "$1"

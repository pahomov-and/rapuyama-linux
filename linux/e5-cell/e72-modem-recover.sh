#!/bin/sh
# e72-modem-recover.sh (e72-linux): reboot the phone when the modem runtime has died, so that the modem comes
# back without the user. The modem DSP can stop by itself (fatal error 0x2b039 -> ISASW reset 9 -> e72rt exit
# 121, docs: dsp-firmware.md); only a reboot (Symbian loads the modem images again) brings it back.
# e72-mobile-boot.sh's death watch starts this once e72rt has exited, if $CELL/autoreboot exists. By hand:
#   e72-modem-recover.sh --wait <e72rt pid>     waits for that process to end first
# It reboots once the screen is off (/run/e72-lights.state "off") and no call is up (/run/e72-phoned.call
# "idle") for $HOLD seconds in a row. It does not reboot if the runtime ran less than $MINRUN seconds (a
# start failure: a reboot would only repeat it) or after $MAXDAY automatic reboots within 24 hours.
# Every automatic reboot adds a line to $CELL/autoreboot.log (epoch, date, uptime, runtime, exit status).
CELL=${CELL:-/card/linux/cell}
RUN=${RUN:-/run/e72-mobile}
HOLD=${HOLD:-60}
MINRUN=${MINRUN:-600}
MAXDAY=${MAXDAY:-4}
LOG=$CELL/autoreboot.log
say() {
	{ printf 'e72: mobile: %s\n' "$*" > /dev/kmsg; } 2>/dev/null
	printf 'mobile: %s\n' "$*" >> "$RUN/boot.log"
}

if [ "$1" = --wait ]; then
	while kill -0 "$2" 2>/dev/null; do sleep 10; done
fi
# the runtime's start uptime, from e72-mobile-boot.sh's "modem runtime started (pid N, uptime S s)"
start=$(sed -n 's/.*modem runtime started (pid [0-9]*, uptime \([0-9]*\) s).*/\1/p' "$RUN/boot.log" | tail -n 1)
now=$(cut -d. -f1 /proc/uptime)
ran=$((now - ${start:-$now}))
if [ "$ran" -lt "$MINRUN" ]; then
	say "no automatic reboot: the modem runtime ran only $ran s"
	exit 0
fi
t=$(date +%s)
n=0
[ -r "$LOG" ] && n=$(awk -v t="$t" '$1 + 0 > t - 86400' "$LOG" | wc -l)
if [ "$n" -ge "$MAXDAY" ]; then
	say "no automatic reboot: already $n in the last 24 hours ($LOG)"
	exit 0
fi
# a flight recording closes first (e72-mobile-boot.sh's rec_end writes $RUN/rec.end)
i=0
while [ -e "$RUN/rec" ] && [ ! -e "$RUN/rec.end" ] && [ $i -lt 60 ]; do
	sleep 2
	i=$((i + 2))
done
say "the modem died after $ran s: automatic reboot once the screen is off and no call is up"
ok=0
while [ $ok -lt "$HOLD" ]; do
	scr=$(cat /run/e72-lights.state 2>/dev/null)
	call=$(cut -d' ' -f1 /run/e72-phoned.call 2>/dev/null)
	if [ "$scr" = off ] && [ "${call:-idle}" = idle ]; then
		ok=$((ok + 10))
	else
		ok=0
	fi
	sleep 10
done
echo "$t $(date '+%F %T') uptime $now ran $ran exit $(cat "$RUN/rec.end" 2>/dev/null || echo ?)" >> "$LOG"
say "automatic reboot (modem died, screen off, no call)"
sync
reboot

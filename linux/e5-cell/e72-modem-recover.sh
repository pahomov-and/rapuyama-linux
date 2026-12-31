#!/bin/sh
# e72-modem-recover.sh (e72-linux): reboot the phone when the modem runtime has died or its SIM link is lost, so
# that the modem comes back without the user. The modem DSP can stop by itself (fatal error 0x2b039 -> ISASW
# reset 9 -> e72rt exit 121, docs: dsp-firmware.md); only a reboot (Symbian loads the modem images again) brings
# it back. The SIM link can be lost while e72rt runs on (e72rt's $RUN/sim-stalled: the PMIC took the card down,
# PMIC SIM interrupt 13, or the card stopped answering); the firmware cannot bring the card back, a reboot can.
# e72-mobile-boot.sh's death watch starts this, if $CELL/autoreboot exists: once e72rt has exited, and with
# --sim <e72rt pid> once sim-stalled appears. By hand:
#   e72-modem-recover.sh --wait <e72rt pid>     waits for that process to end first
#   e72-modem-recover.sh --sim <e72rt pid>      the SIM link is lost: stops that e72rt cleanly before the reboot
#                                               (a flight recording gets its end), after the wait below
# It reboots once the screen is off (/run/e72-lights.state "off") and no call is up (/run/e72-phoned.call
# "idle") for $HOLD seconds in a row. It does not reboot if the runtime ran less than $MINRUN seconds (a
# start failure, or a card lost right after the start: a reboot would only repeat it), after $MAXDAY
# automatic reboots within 24 hours, or once e72rt was stopped by hand (e72-rec-stop.sh's $RUN/hand-stop: the
# user may be copying the recording off the card), also while it waits.
# Every automatic reboot adds a line to $CELL/autoreboot.log (epoch, date, uptime, runtime, exit status, or
# "sim" and sim-stalled's two values).
CELL=${CELL:-/card/linux/cell}
RUN=${RUN:-/run/e72-mobile}
HOLD=${HOLD:-60}
MINRUN=${MINRUN:-600}
MAXDAY=${MAXDAY:-4}
SLEEP=${SLEEP:-sleep}
REBOOT=${REBOOT:-reboot}
UPTIME=${UPTIME:-/proc/uptime}
LIGHTS=${LIGHTS:-/run/e72-lights.state}
CALL=${CALL:-/run/e72-phoned.call}
LOG=$CELL/autoreboot.log
say() {
	{ printf 'e72: mobile: %s\n' "$*" > /dev/kmsg; } 2>/dev/null
	printf 'mobile: %s\n' "$*" >> "$RUN/boot.log"
}
# e72rt with this pid that has not ended: kill -0 also sees an unreaped zombie, or whatever got the pid later
running() {
	case "$(cat "/proc/$1/stat" 2>/dev/null)" in
	"$1 (e72rt) Z "*) return 1 ;;
	"$1 (e72rt) "*) return 0 ;;
	esac
	return 1
}

why=died pid=
case "$1" in
--wait) while kill -0 "$2" 2>/dev/null; do $SLEEP 10; done ;;
--sim) why=sim pid=$2 ;;
esac
# a reboot is already on its way (the SIM case stops e72rt, and the death watch then starts this once more)
[ -e "$RUN/rebooting" ] && exit 0
by_hand() {
	[ -e "$RUN/hand-stop" ] || return 1
	say "no automatic reboot: the modem runtime was stopped by hand (e72-rec-stop.sh)"
}
by_hand && exit 0
# the runtime's start uptime, from e72-mobile-boot.sh's "modem runtime started (pid N, uptime S s)"
start=$(sed -n 's/.*modem runtime started (pid [0-9]*, uptime \([0-9]*\) s).*/\1/p' "$RUN/boot.log" | tail -n 1)
now=$(cut -d. -f1 "$UPTIME")
ran=$((now - ${start:-$now}))
if [ "$ran" -lt "$MINRUN" ]; then
	if [ $why = sim ]; then
		say "no automatic reboot: the SIM link was lost after only $ran s of the modem runtime"
	else
		say "no automatic reboot: the modem runtime ran only $ran s"
	fi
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
rec_wait() {
	i=0
	while [ -e "$RUN/rec" ] && [ ! -e "$RUN/rec.end" ] && [ $i -lt 60 ]; do
		$SLEEP 2
		i=$((i + 2))
	done
}
if [ $why = sim ]; then
	say "the SIM link is lost after $ran s: automatic reboot once the screen is off and no call is up"
else
	rec_wait
	say "the modem died after $ran s: automatic reboot once the screen is off and no call is up"
fi
ok=0
while [ $ok -lt "$HOLD" ]; do
	by_hand && exit 0
	scr=$(cat "$LIGHTS" 2>/dev/null)
	call=$(cut -d' ' -f1 "$CALL" 2>/dev/null)
	if [ "$scr" = off ] && [ "${call:-idle}" = idle ]; then
		ok=$((ok + 10))
	else
		ok=0
	fi
	$SLEEP 10
done
by_hand && exit 0
: > "$RUN/rebooting"
if [ $why = sim ]; then
	# e72rt's clean stop (SIGTERM): it flushes a flight recording, e72-mobile-boot.sh then closes meta.txt
	if [ -n "$pid" ] && running "$pid"; then
		kill -TERM "$pid"
		i=0
		while running "$pid" && [ $i -lt 10 ]; do $SLEEP 1; i=$((i + 1)); done
	fi
	rec_wait
	echo "$t $(date '+%F %T') uptime $now ran $ran sim $(cat "$RUN/sim-stalled" 2>/dev/null || echo ?)" >> "$LOG"
	say "automatic reboot (SIM link lost, screen off, no call)"
else
	echo "$t $(date '+%F %T') uptime $now ran $ran exit $(cat "$RUN/rec.end" 2>/dev/null || echo ?)" >> "$LOG"
	say "automatic reboot (modem died, screen off, no call)"
fi
sync
$REBOOT

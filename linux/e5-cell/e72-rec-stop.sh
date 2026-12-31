#!/bin/sh
# e72-linux: ends a flight recording of the modem runtime (E5RT_REC=1 in E:\linux\cell\debug.env, see
# e72-mobile-boot.sh) cleanly and says where it is. On SIGTERM e72rt leaves its loop, flushes the recording
# and writes its end record; e72-mobile-boot.sh then adds the exit status to meta.txt. The modem stays off
# until the next reboot. On the phone: sh /card/linux/cell/e72-rec-stop.sh
# $RUN/hand-stop marks the stop as the user's: e72-modem-recover.sh (E:\linux\cell\autoreboot) then does not
# reboot the phone, which would cut a copy of the recording off the card.
RUN=${RUN:-/run/e72-mobile}
SLEEP=${SLEEP:-sleep}

# e72rt with this pid that has not ended: kill -0 also sees an unreaped zombie, or whatever got the pid later
running() {
	case "$(cat "/proc/$1/stat" 2>/dev/null)" in
	"$1 (e72rt) Z "*) return 1 ;;
	"$1 (e72rt) "*) return 0 ;;
	esac
	return 1
}

rec=$(cat "$RUN/rec" 2>/dev/null)
[ -n "$rec" ] || { echo "no flight recording in this boot (E5RT_REC=1 in debug.env starts one at boot)"; exit 1; }
pid=$(cat "$RUN/e72rt.pid" 2>/dev/null)
if [ -n "$pid" ] && running "$pid"; then
	: > "$RUN/hand-stop"
	kill -TERM "$pid"
	n=0
	while running "$pid" && [ $n -lt 10 ]; do $SLEEP 1; n=$((n + 1)); done
fi
st=0
if [ -n "$pid" ] && running "$pid"; then
	echo "e72rt (pid $pid) still runs 10 s after SIGTERM: the recording has no end yet"
	st=1
else
	# e72-mobile-boot.sh waits for e72rt, then completes meta.txt and syncs
	n=0
	while [ ! -e "$RUN/rec.end" ] && [ $n -lt 10 ]; do $SLEEP 1; n=$((n + 1)); done
	[ -e "$RUN/rec.end" ] || echo "meta.txt: e72-mobile-boot.sh has not added the end yet (it does once it sees e72rt gone)"
fi
sync
echo "recording: $rec"
case "$rec" in /card/*) echo "  on the card: E:$(printf %s "${rec#/card}" | tr / '\\')" ;; esac
for f in "$rec"/*; do
	[ -f "$f" ] && echo "  ${f##*/}: $(wc -c < "$f") bytes"
done
[ -e "$rec/rec.e72rr" ] || echo "  no rec.e72rr: this e72rt does not record (it needs the build with the recorder)"
[ -e "$RUN/rec.end" ] && echo "e72rt exit status: $(cat "$RUN/rec.end"); the modem stays off until the next reboot"
echo "rec/ is private: it holds this phone's SIM and network traffic"
exit $st

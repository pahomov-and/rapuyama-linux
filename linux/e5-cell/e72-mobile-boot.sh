#!/bin/sh
# E72 3G boot step: the E72 version of initramfs/e5-mobile-boot.sh, kept on the card so that nothing is added
# to the initramfs (16 MB Image limit). NOT phone-tested. Start it from /card/linux/boot.sh:
#   grep -q 'e5\.mobile=1' /proc/cmdline && sh /card/linux/cell/e72-mobile-boot.sh &
# (e72-3g.dtb from kernel/build-e72-cell.sh sets e5.mobile=1; a by-hand start with CMDLINE=/dev/null FORCE=1
#  works too, within MAXUP seconds of boot). Card layout, E:\linux\cell\ = /card/linux/cell/:
#   e72rt            e5rt built with -DE72_FW091004 (checks fw 091.004 byte for byte before it patches anything)
#   pnping e5gprs    from e5-cell/build.sh
#   e72mem.ko        e5-cell/e72mem, built against build-e72-cell
#   rapuyama_sim.ko  build-e72-cell/drivers/misc/rapuyama_sim.ko (same kernel build as the Image)
#   imei             15 digits, written by hand; read only by e72rt (E5RT_IMEI_FILE), never printed here
#   e72-rec-stop.sh  e72-linux: ends a flight recording into rec/NNN/ (E5RT_REC=1 in debug.env, see below)
#   dsppatch         e72-linux: the modem DSP patch (written and hidden by the kernel), when this (empty) file exists
#   e72-modem-recover.sh, autoreboot   e72-linux: reboot when the modem died or its SIM link is lost (sim-stalled),
#                    if the (empty) file autoreboot exists
# Steps: same-boot ISASW images (e72mem debugfs) -> /run/e72img (8 MB tmpfs, removed once e72rt has
# loaded them), sim bridge, phonet0 up at >= 60 s uptime, e72rt live, registration (pnping 20 x 5 s).
# /run/e72-mobile/state = starting, registered, not-registered, no-imei, bad-imei, too-late, unavailable,
# stopped. From e72rt there: sim-stalled (the firmware's SIM link is lost until reboot), dsp-slip (e72-linux:
# "<count> <uptime>" of the DSP's f0/8c, apparently a paging failure after a frame slip; e72-gprsd restarts the
# radio when the service does not come back, e5rt-sim.c dsp_slip_report), cells (the neighbour cells measured).
# Optional: MEAS=<file|fifo under /run> turns the measurement tap on (E5RT_MEAS_TAP, meas_tap.h),
# MEAS_FILTER=dev:res,.. (default 7c:38). Debug traces stay off (they stall the DSP link on the E5).
CELL=${CELL:-/card/linux/cell}
RUN=${RUN:-/run/e72-mobile}
CMDLINE=${CMDLINE:-/proc/cmdline}
UPTIME=${UPTIME:-/proc/uptime}
SLEEP=${SLEEP:-sleep}
DBG=${DBG:-/sys/kernel/debug}
IMG=${IMG:-/run/e72img}
KMSG=${KMSG:-/dev/kmsg}
ALIGN=${ALIGN:-/proc/cpu/alignment}
MAXUP=${MAXUP:-90}
LOG_MAX=262144 LOG_KEEP=65536

[ -n "$FORCE" ] || grep -q 'e5\.mobile=1' "$CMDLINE" || exit 0
mkdir -p "$RUN"
log() {
	printf 'mobile: %s\n' "$*" >> "$RUN/boot.log"
	{ printf 'e72: mobile: %s\n' "$*" > "$KMSG"; } 2>/dev/null
}
state() { echo "$1" > "$RUN/state"; log "$1${2:+ ($2)}"; }
up() { cut -d. -f1 "$UPTIME"; }

[ -e "$RUN/started" ] && { log "the modem runtime already ran in this boot"; exit 0; }
[ -s "$CELL/imei" ] || { state no-imei "no $CELL/imei (15 digits)"; exit 0; }
case "$(tr -d '\r\n' < "$CELL/imei")" in
[0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]) ;;
*) state bad-imei "$CELL/imei is not 15 digits"; exit 0 ;;
esac
# tmpfs copy without CR (FAT editors), private to root; e72rt checks the Luhn digit itself
umask 077
tr -d '\r\n' < "$CELL/imei" > "$RUN/imei"
umask 022
[ "$(up)" -gt "$MAXUP" ] && { state too-late "uptime $(up) s, the modem must start within $MAXUP s of boot: reboot"; exit 0; }
for f in e72rt pnping e72mem.ko rapuyama_sim.ko; do
	[ -e "$CELL/$f" ] || { state unavailable "$CELL/$f missing"; exit 0; }
done
touch "$RUN/started"
state starting

# debug (e72-linux): E:\linux\cell\debug.env with E5RT_*=value lines (e.g. E5RT_TX_DUMP=1) turns the
# runtime's own traces on for this boot: no E5RT_QUIET, bigger log. Read here, before the image dump, for
# E5RT_REC (the flight recorder below): the runtime gets a file name in its place.
# E5RT_FIFO=50 always (e72-linux): without SCHED_FIFO a preemption overflows the 32-byte SIM RX FIFO and the
# firmware loses the SIM until reboot (docs: mobile.md); debug.env may set another priority.
# E5RT_IDLE_MS=100 always (e72-linux): two minutes after start a quiet runtime sleeps up to 100 ms instead of
# 2 ms (e5rt-sim.c loop_timeout; ~10x fewer wakeups in idle); debug.env E5RT_IDLE_MS=2 turns it off.
QUIET=E5RT_QUIET=1 FIFO=E5RT_FIFO=50 IDLE=E5RT_IDLE_MS=100 DBG_ENV= REC= REC_DIR= rt=
if [ -r "$CELL/debug.env" ]; then
	for v in $(tr -d '\r' < "$CELL/debug.env" | grep -E '^E5RT_[A-Z0-9_]+=[^ ]*$'); do
		case "$v" in
		E5RT_REC=*) REC=${v#E5RT_REC=} ;;	# the last one counts, as in env
		E5RT_FIFO=*) FIFO=$v ;;
		E5RT_IDLE_MS=*) IDLE=$v ;;
		*) DBG_ENV="$DBG_ENV$v " ;;
		esac
	done
	QUIET= LOG_MAX=4194304 LOG_KEEP=1048576
	log "debug env: $DBG_ENV${REC:+E5RT_REC=$REC}"
fi

# flight recorder (e72-linux): E5RT_REC=1 (or on) in debug.env records this run for the offline replayer
# (the same e72rt under qemu-arm) into $CELL/rec/NNN/: rec.e72rr from the runtime (E5RT_REC=<file>), and
# from here the 5 images of this boot (the replay needs exactly these, and they leave tmpfs once loaded),
# meta.txt and, at the end, e72rt.log. e72-rec-stop.sh ends a recording cleanly; this script stays until
# e72rt has ended, for its exit status. rec/ is private (this phone's SIM and network traffic); meta.txt
# and the log lines here carry no private values.
rec_start() {
	free=$(df -Pk "$CELL" | awk 'NR == 2 { print $4 }')
	[ "${free:-0}" -ge 65536 ] || { log "no recording: ${free:-?} KB free on the card, it needs 64 MB"; return 1; }
	# the copy and its sync take seconds; the wait for 60 s below absorbs them, unless the boot is late
	[ "$(up)" -lt $((MAXUP - 20)) ] || { log "no recording: uptime $(up) s, the copy could delay the start past $MAXUP s"; return 1; }
	n=0
	for d in "$CELL"/rec/[0-9][0-9][0-9]; do	# one above the highest: numbers follow time, also after deletes
		[ -e "$d" ] || continue
		d=${d##*/}; d=${d#0}; d=${d#0}	# 010 would be octal
		[ "$d" -gt $n ] && n=$d
	done
	[ $n -lt 999 ] || { log "no recording: $CELL/rec/999 exists"; return 1; }
	REC_DIR=$CELL/rec/$(printf %03d $((n + 1)))
	mkdir -p "$CELL/rec" && mkdir "$REC_DIR" || { log "no recording: cannot create $REC_DIR"; REC_DIR=; return 1; }
	cp "$IMG"/*.bin "$REC_DIR/" || { log "no recording: image copy into $REC_DIR failed"; rm -rf "$REC_DIR"; REC_DIR=; return 1; }
	{
		echo "e72rt flight recording $REC_DIR (e72-mobile-boot.sh)"
		echo "kernel: $(uname -srvm)"
		echo "date: $(date '+%Y-%m-%d %H:%M:%S %z')"
		echo "uptime: $(cut -d' ' -f1 "$UPTIME") s"
		echo "e72rt md5: $(md5sum < "$CELL/e72rt" | cut -d' ' -f1)"
		for f in "$REC_DIR"/*.bin; do echo "image: ${f##*/} $(wc -c < "$f") bytes"; done
		echo "debug.env:$(rec_env)"
		rec_align start
	} > "$REC_DIR/meta.txt"
	sync	# on the card before e72rt starts: no writeback competes with its start, and a crash keeps them
	echo "$REC_DIR" > "$RUN/rec"
	trap rec_end EXIT	# set here, so that an exit before e72rt runs is noted too
	trap 'exit 143' TERM HUP	# ash runs no EXIT trap when a signal kills it: a shutdown still closes meta.txt
	log "recording into $REC_DIR"
}
rec_env() {	# debug.env for meta.txt: values only of the switches (flags, numbers, firmware addresses)
	for v in $FIFO $IDLE $DBG_ENV E5RT_REC=$REC; do
		case "${v%%=*}" in
		E5RT_REC|E5RT_QUIET|E5RT_FIFO|E5RT_IDLE_MS|E5RT_*_TRACE|E5RT_*_TRACE_OFF|E5RT_[TR]X_DUMP|E5RT_DUMP_RES) printf ' %s' "$v" ;;
		E5RT_INV_LOG|E5RT_PERIPH_WATCH|E5RT_NO_*|E5RT_OS_CLOCK|E5RT_DSP_DIRECT|E5RT_MEAS_FILTER) printf ' %s' "$v" ;;
		*) printf ' %s=<hidden>' "${v%%=*}" ;;	# paths, E5RT_PEER_RX card bytes, anything new
		esac
	done
}
rec_align() {	# the kernel's count of unaligned accesses it fixed up (qemu faults on them instead)
	if [ -r "$ALIGN" ]; then sed "s/^/alignment $1: /" "$ALIGN" | tr -s '\t' ' '; else echo "alignment $1: -"; fi
}
rec_end() {	# EXIT trap: e72rt's exit status and the counters after it, on the card
	trap '' TERM HUP	# a shutdown's SIGTERM: e72rt ends on its own one, wait for that
	if [ -n "$rt" ]; then
		wait $rt
		st=$?
		end="uptime $(cut -d' ' -f1 "$UPTIME") s, e72rt exit status $st"
	else
		st="not started" end="e72rt not started ($(cat "$RUN/state"))"
	fi
	{ echo "end: $end"; rec_align end; } >> "$REC_DIR/meta.txt"
	[ -n "$rt" ] && cp "$RUN/e72rt.log" "$REC_DIR/"
	sync
	echo "$st" > "$RUN/rec.end"	# for e72-rec-stop.sh
	log "recording $REC_DIR closed (e72rt exit status: $st)"
}

mount -t debugfs debugfs "$DBG" 2>/dev/null
grep -q '^e72mem ' /proc/modules || insmod "$CELL/e72mem.ko" || { state unavailable "insmod e72mem.ko failed"; exit 0; }
mkdir -p "$IMG"
for f in 10480000 17d50000 17fe0000 17b60000 100db000; do
	cat "$DBG/e72mem/$f" > "$IMG/$f.bin" || { state unavailable "image $f unreadable"; exit 0; }
done
case "$REC" in
1|on|ON) rec_start && DBG_ENV="${DBG_ENV}E5RT_REC=$REC_DIR/rec.e72rr " ;;
""|0|off|OFF) ;;
*) log "E5RT_REC=$REC ignored: E5RT_REC=1 records into $CELL/rec/" ;;
esac
# e72mem stays loaded (the runtime reads the uplink puts back through it)
grep -q '^rapuyama_sim ' /proc/modules || insmod "$CELL/rapuyama_sim.ko" || { state unavailable "insmod rapuyama_sim.ko failed"; exit 0; }
while [ "$(up)" -lt 60 ]; do $SLEEP 2; done
ip link set phonet0 up

# modem DSP patch (e72-linux, docs: dsp-firmware.md), with $CELL/dsppatch present: the DSP's next-frame
# scheduler (DSP program address 0x4e2142 = pa 0x102e2140, firmware 091.004) logs its "next frame programmed
# too late" error 0x2b039 as a warning instead of a fatal error, which stops the DSP and the modem until a
# reboot: 'mov #0,t1' -> 'mov #1,t1', word 0x39483d05 -> 0x39483d15. Here, before the runtime starts: the
# DSP is idle (offline profile), no frame is being scheduled.
# The secure world checks the DSP code during its watchdog pets and resets the whole phone at the end of a
# check pass (~3 h) that saw the patch (found 2026-12-28). So the kernel writes the patch and puts the
# original word back for each pet (secure_wdt.c, rapuyama_swd.patch; confirmed 2026-12-29 over three passes,
# 8.6 h); a kernel without it gets no patch at all (a plain write to RAM resets the phone within 3 h).
SWD_PATCH=${SWD_PATCH:-/sys/module/rapuyama_swd/parameters/patch}
if [ -e "$CELL/dsppatch" ]; then
	if [ ! -e "$SWD_PATCH" ]; then
		log "DSP patch not applied: this kernel cannot hide it from the secure watchdog"
	elif out=$(echo "102e2140 39483d05 39483d15" 2>&1 > "$SWD_PATCH"); then
		log "DSP patch: a late frame schedule is a warning now, hidden from the pets"
	else
		log "DSP patch not applied: ${out:-unexpected word or no secure watchdog}"
	fi
fi

# own session (CPU autogroup) + nice -10, like the E5 (DSP answers within its 1 s budget at boot)
cp "$CELL/e72rt" "$RUN/e72rt" && chmod 700 "$RUN/e72rt"	# run from tmpfs: vfat exec bits depend on the mount options
setsid nice -n -10 env -i PATH="$PATH" $QUIET $FIFO $IDLE $DBG_ENV E5RT_IMEI_FILE="$RUN/imei" \
	E5RT_SIM_DEVICE=/dev/rapuyama-sim E5RT_OS_CLOCK=1 E5RT_SIM_STALL_FILE="$RUN/sim-stalled" \
	E5RT_DSP_SLIP_FILE="$RUN/dsp-slip" \
	${MEAS:+E5RT_MEAS_TAP="$MEAS"} ${MEAS_FILTER:+E5RT_MEAS_FILTER="$MEAS_FILTER"} \
	"$RUN/e72rt" "$IMG" --mdi /dev/rapuyama-mdi --backend /dev/rapuyama-isi --seconds 0 \
	>> "$RUN/e72rt.log" 2>&1 &
rt=$!
echo $rt > "$RUN/e72rt.pid"
log "modem runtime started (pid $rt, uptime $(up) s)"
# mobile data (e72-linux utils/e72-gprsd.c): connects by itself once this script writes "registered",
# reconnects after a loss; on/off and the APN in e72shell Settings (/etc/e72-mobile.conf). It forks.
[ -x /usr/bin/e72-gprsd ] && /usr/bin/e72-gprsd && log "mobile data daemon e72-gprsd started"
# SMS (e72-linux utils/e72-phoned.c): takes the SMS server's incoming route (Phonet object 0x07), stores
# messages under /var/lib/e72-phone/sms; `e72-phoned send <number> <text>` sends. It forks.
[ -x /usr/bin/e72-phoned ] && /usr/bin/e72-phoned && log "SMS daemon e72-phoned started"
[ -n "$REC_DIR" ] && echo "start: uptime $(cut -d' ' -f1 "$UPTIME") s, e72rt pid $rt" >> "$REC_DIR/meta.txt"

# log cap + death watch for the whole boot
(
	sim=
	while kill -0 $rt 2>/dev/null; do
		if [ "$(wc -c < "$RUN/e72rt.log")" -gt $LOG_MAX ]; then
			tail -c $LOG_KEEP "$RUN/e72rt.log" > "$RUN/e72rt.log.tmp"
			cat "$RUN/e72rt.log.tmp" > "$RUN/e72rt.log"
			rm -f "$RUN/e72rt.log.tmp"
		fi
		# e72-linux: the SIM link lost until reboot (e72rt's sim-stalled): the same automatic reboot, asked once;
		# it stops e72rt itself before the reboot (a flight recording gets its end)
		if [ -z "$sim" ] && [ -e "$RUN/sim-stalled" ] && [ -e "$CELL/autoreboot" ] && [ -e "$CELL/e72-modem-recover.sh" ]; then
			sim=1
			CELL=$CELL RUN=$RUN sh "$CELL/e72-modem-recover.sh" --sim $rt
		fi
		$SLEEP 30
	done
	state stopped "the modem runtime exited (see $RUN/e72rt.log): reboot to try again"
	# e72-linux: automatic reboot (screen off, no call), if $CELL/autoreboot exists
	[ -e "$CELL/autoreboot" ] && [ -e "$CELL/e72-modem-recover.sh" ] && CELL=$CELL RUN=$RUN sh "$CELL/e72-modem-recover.sh"
) &

# once e72rt has its private copies (the RAM drive line comes after all image loads), give the 8 MB of
# tmpfs back (no swap on the E72)
n=0
while [ $n -lt 10 ] && ! grep -q 'SBIF RAM drives' "$RUN/e72rt.log"; do $SLEEP 1; n=$((n + 1)); done
grep -q 'SBIF RAM drives' "$RUN/e72rt.log" && rm -f "$IMG"/*.bin
$SLEEP 5
pnping=$RUN/pnping
cp "$CELL/pnping" "$pnping" && chmod 700 "$pnping"
# GSM needs an idle DSP at the handoff: boot Linux from Symbian's "Offline" profile, the modem is then
# RF_INACTIVE (MTC 0x0a); switch the radio on from here once the runtime serves ISI (e72-linux,
# docs/mobile.md). MTC_STATE_REQ does not persist; GSS (network mode) is never written.
case "$("$pnping" --send 15 020000 2>&1)" in
*"42 65 0a "*)
	"$pnping" --send 15 010100 > /dev/null 2>&1
	log "radio on (MTC normal, was offline)" ;;
esac
reg=
n=0
while [ $n -lt 20 ]; do
	n=$((n + 1))
	case "$("$pnping" --send 0a e000 2>&1)" in
	*"42 e1 00 "*" 00 24 00 "*|*"42 e1 00 "*" 00 24 01 "*) reg=1; break ;;
	*"42 e1 00 "??" 00 "??" 00 "*|*"42 e1 00 "??" 00 "??" 01 "*) reg=1; break ;;	# E72: sub-block length differs
	esac
	kill -0 $rt 2>/dev/null || exit 0
	$SLEEP 5
done
# sound (e72-linux utils/e72-audio-start.sh): the snd-aloop card, the ACodec clock and e72-audiod, which
# feeds ALSA playback into the modem DSP; here, once the runtime has served the DSP for a while (the
# DSP works without a SIM or a network too)
[ -x "$CELL/e72-audio-start.sh" ] && "$CELL/e72-audio-start.sh" > "$RUN/audio.log" 2>&1 && log "sound: e72-audiod started"
[ -n "$reg" ] || { state not-registered "no network after 20 tries (SIM, coverage?)"; exit 0; }
"$pnping" --send 0a 3600 > /dev/null 2>&1
state registered
[ -x /usr/bin/mobile ] && /usr/bin/mobile on >> "$RUN/boot.log" 2>&1
exit 0

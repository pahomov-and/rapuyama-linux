#!/bin/busybox sh
# E72 shutdown: `reboot` and `poweroff` signal pid 1 (busybox), and init.sh's shutdown_to calls this
# with "reboot" or "poweroff" (the hook is put in by build-e72.sh and e72-linux build-all.sh). The stock
# shutdown_to gives every process one second and resets with the card's filesystems still mounted;
# this, in order:
#   1. the radio off (MTC RF_INACTIVE, as flight mode): the modem detaches from the network, so it
#      stops routing calls to a phone that is gone. No answer within 3 s (a dead modem): go on
#   2. TERM to every process, up to 15 s for them to end: the modem runtime and its recording close
#      cleanly (e72-mobile-boot.sh waits for e72rt, then writes the recording's end to the card)
#   3. KILL to what is left
#   4. the swap file on the card off, the card's filesystems unmounted (/data exfat, /card vfat: no
#      dirty flag for the next mount) and the root read-only
#   5. reboot -f / poweroff -f: the kernel's restart or power off (rapuyama_wdt.c)
# Returns only if the last step fails; shutdown_to then goes on with its own.
# Each step is a line in the kernel log and, while the card is mounted, in E:\linux\shutdown.log (the
# kernel log is gone after the reset).
act=$1
case "$act" in
reboot|poweroff) ;;
*) echo "usage: e72-shutdown reboot|poweroff (pid 1 runs it; type reboot or poweroff instead)" >&2; exit 2 ;;
esac
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
cl=/card/linux/shutdown.log
log() {
	echo "e72-shutdown: $*" > /dev/kmsg
	[ -d /card/linux ] && echo "$(date '+%F %T') $*" >> "$cl" 2>/dev/null
}
# the log on the card: the last 200 lines once it passes 32 KB
[ -f "$cl" ] && [ "$(wc -c < "$cl")" -gt 32768 ] && tail -n 200 "$cl" > "$cl.new" && mv "$cl.new" "$cl"
t0=$(cut -d. -f1 /proc/uptime)
log "$act (uptime $t0 s)"

# 1. a 3 s window for the answer (pnping prints it as "res 15: 42 64 <status> ...")
pn=/run/e72-mobile/pnping
if [ -x "$pn" ] && pidof e72rt > /dev/null; then
	r=$("$pn" --send 15 010a00 3 2>&1 | head -n 1)
	log "radio off (MTC RF_INACTIVE): ${r:-no answer}"
fi

# 2. the processes still there, in $n and $names: kernel threads and zombies have an empty cmdline;
# pid 1 and this script aside. Builtins only (no fork, nothing of ours in the list)
left() {
	n=0 names=
	for d in /proc/[0-9]*; do
		case "${d#/proc/}" in 1|$$) continue ;; esac
		c=
		{ read -r c < "$d/cmdline"; } 2>/dev/null
		[ -n "$c" ] || continue
		n=$((n + 1))
		c=
		{ read -r c < "$d/comm"; } 2>/dev/null
		names="$names ${c:-?}"
	done
}
kill -TERM -1 2>/dev/null
i=0
while left; [ "$n" -gt 0 ] && [ "$i" -lt 60 ]; do
	sleep 0.25 2>/dev/null || sleep 1
	i=$((i + 1))
done

# 3.
if [ "$n" -gt 0 ]; then
	log "still running after 15 s:$names; KILL"
	kill -KILL -1 2>/dev/null
	sleep 1
else
	log "every process ended within $(((i + 3) / 4)) s"
fi

# 4. swap on the card off (zram stays: it is ram); then the card's filesystems, the last mounted first
while read -r f rest; do
	case "$f" in Filename|/dev/zram*) continue ;; esac
	swapoff "$f" 2>/dev/null || log "swapoff $f failed"
done < /proc/swaps
sync
mps=
while read -r dev mp type rest; do
	case "$type" in vfat|exfat|ext2|ext3|ext4|btrfs|f2fs) ;; *) continue ;; esac
	[ "$mp" = / ] || mps="$mp $mps"
done < /proc/mounts
for mp in $mps; do
	umount "$mp" 2>/dev/null && continue
	mount -o remount,ro "$mp" 2>/dev/null
	log "$mp busy: read-only instead of unmounted"
done
mount -o remount,ro / 2>/dev/null || log "/ busy: stays read-write (synced)"
sync

# 5.
log "$act now, $(($(cut -d. -f1 /proc/uptime) - t0)) s after the request"
"$act" -f
log "$act -f failed"

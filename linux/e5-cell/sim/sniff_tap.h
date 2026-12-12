/* e72-linux: a live copy of the DSP link for the sniffer (e72-linux utils/e72-sniff.c: GSMTAP for Wireshark). While
 * /run/e72-sniff.sock exists (looked at once a second: no syscall per message when nobody listens), every MDI message
 * goes there as one unix datagram, sent without waiting (a full queue drops it):
 *   [0] 'E' [1] 'T' [2] version 1 [3] direction (0 DSP -> firmware, 1 firmware -> DSP) [4..19] the descriptor, 4
 *   words as in memory [20..27] CLOCK_MONOTONIC in us (little-endian) [28..] the payload: DSP -> firmware types 16/17
 *   the window's copy (length + 10 bytes, the buffer tag first), firmware -> DSP type 6 the message (length + 6)
 * Kc never leaves: f0/14 (ciphering start) has its key bytes zeroed here (long form [12..19], short form d3).
 * A file of its own: e5rt-sim.c has a send() of its own and cannot include <sys/socket.h>. */
#ifndef E5RT_SNIFF_TAP_H
#define E5RT_SNIFF_TAP_H
#include <stdint.h>
extern int sniff_tap_on;
static inline int sniff_active(void) { return sniff_tap_on; }
void sniff_tap_check(uint64_t now_us);	/* the main loop: looks for the socket once a second */
void sniff_tap_msg(uint64_t now_us, int dir, const uint32_t d[4], const uint8_t *p, uint32_t len);
#endif

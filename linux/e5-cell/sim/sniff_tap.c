/* e72-linux: see sniff_tap.h */
#include "sniff_tap.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

#define SNIFF_SOCK "/run/e72-sniff.sock"
#define SNIFF_MAX 1536
int sniff_tap_on;
static int fd = -1;
static uint64_t checked;

void sniff_tap_check(uint64_t now)
{
	if (now - checked < 1000000)
		return;
	checked = now;
	sniff_tap_on = access(SNIFF_SOCK, F_OK) == 0;
	if (sniff_tap_on && fd < 0)
		fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
}

void sniff_tap_msg(uint64_t now, int dir, const uint32_t d[4], const uint8_t *p, uint32_t len)
{
	if (!sniff_tap_on || fd < 0)
		return;
	uint8_t b[28 + SNIFF_MAX];
	uint32_t n = len < SNIFF_MAX ? len : SNIFF_MAX;
	b[0] = 'E', b[1] = 'T', b[2] = 1, b[3] = (uint8_t)dir;
	memcpy(b + 4, d, 16);
	memcpy(b + 20, &now, 8);
	if (n)
		memcpy(b + 28, p, n);
	if (dir == 1 && (d[2] >> 24) == 6 && n >= 10 && b[28 + 3] == 0xf0 && b[28 + 9] == 0x14)
		memset(b + 28 + 12, 0, n > 20 ? 8 : n > 12 ? n - 12 : 0);	/* Kc */
	if (dir == 1 && (d[2] >> 24) == 4) {
		const uint8_t *q = (const uint8_t *)d;
		if (q[3] == 0xf0 && q[9] == 0x14)
			memset(b + 4 + 12, 0, 4);
	}
	struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = SNIFF_SOCK};
	if (sendto(fd, b, 28 + n, MSG_DONTWAIT, (struct sockaddr *)&a, sizeof(a)) < 0 && (errno == ENOENT || errno == ECONNREFUSED))
		sniff_tap_on = 0;	/* the sniffer went away: looked at again within a second */
}

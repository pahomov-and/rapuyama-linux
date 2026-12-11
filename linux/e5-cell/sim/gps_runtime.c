// SPDX-License-Identifier: GPL-2.0-only
/* e72-linux: the GPS5350 for the modem firmware under e72rt (see gps_runtime.h).
 * Switches: E5RT_GPS=0 leaves the firmware as before (HAL I2C "queue full", pins unpatched);
 * E5RT_GPS_TRACE=1 prints every AI2 transfer in hex (the receiver's reports carry the position:
 * private data, off by default); E5RT_GPS_FAKE_RX=<hex>, offline only (qemu): every write succeeds
 * and the chip "answers" these bytes, e.g. its real 35-byte reply to E6, to run the receive path. */
#define _GNU_SOURCE
#include "fwsel.h"
#if FW_E72
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "e72rr.h"
#include "fw_entry.h"
#include "gps_runtime.h"
#include "thumb_redirect.h"

/* fw 091.004 (docs/gps.md) */
#define GPS_HAL_WRITE	0xc63eedfau	/* HAL I2C write (port, mode, address, length, [sp] buffer, [sp+4] callback) = E72_I2C_REQ_1 */
#define GPS_HAL_RX	0xc63ef0cau	/* HAL I2C slave receive (port, callback, chain, parcel); callback 0 = off */
#define GPS_HAL_OA	0xc63ef194u	/* HAL I2C own address (port) */
#define GPS_PIN_LEVEL	0xc63dd2dcu	/* GPIO input level (pin): the GPS reads pin 21 with it */
#define GPS_INIT	0xc637e2d2u	/* pins: mux, 98 output, 21 interrupt input (handler GPS_REQ_IRQ), 51 low */
#define GPS_ON		0xc637e310u	/* 98 = 1, pin 21 armed for the falling edge, [GPS_REQ_STATE] = 1 */
#define GPS_OFF		0xc637e33au	/* pin 21 interrupt off, 98 = 0 */
#define GPS_TS_GPIO	0xc637e284u	/* (level): pin 51 as GPIO output */
#define GPS_TS_ALT_A	0xc637e35au	/* pin 51 to alternate function 3 (two copies) */
#define GPS_TS_ALT_B	0xc637e36au
#define GPS_REQ_IRQ	0xc637e2a2u	/* pin 21 edge handler: starts (state 0) or stops (state 1) the slave receive */
#define GPS_REQ_STATE	0xc6832010u	/* [c683200c + 4]: 1 = receiving, armed for the falling edge; 0 = for the rising */
#define GPS_RX_CB	0xc637e5acu	/* the GPS's receive callback (what GPS_HAL_RX registers), for the log */
#define GPS_RX_WAKE	0xc637e97cu	/* sends task 0x1a its "parcels to parse" message (the callback's, on an empty queue) */
#define GPS_RX_SEQ	0xc6832422u	/* u8 next parcel number filled, u8 next to parse (c637e700) */
#define GPS_NODE	0x38u		/* parcel node: u16 state (1 free, 0 HAL, 2 full), u16 seq << 8 | length, next, data */
#define GPS_NODE_DATA	(GPS_NODE - 8u)
#define GPS_OWN_ADDRESS	0x1f8u		/* the kernel's slave address for port 2 (10-bit) */
#define FW_LO		0xc6300000u	/* code + data, where the firmware's buffers can be */
#define FW_HI		0xc6a80000u
#define DATA_LO		0xc6800000u
#define PIN_RESET	98
#define PIN_TS		51
#define PIN_REQ		21
#define GPIO_BASE	512		/* Linux gpio number of RAPUYAMA GPIO 0 */
#define MUX_PA		0x20031000u	/* pin mux: +4 sets, +8 clears the function bits of the register before */
#define WRITE_TRIES	40		/* the chip's ROM answers its address ~60 ms after the reset */
#define WRITE_RETRY_MS	10
#define LOG_MAX		2000

static int on, trace, io;	/* io: gps_live(), the phone; never the PC (qemu): its /dev/i2c-2, /dev/mem are not ours */
static unsigned logged, refused_busy, write_failures, rx_bytes, rx_parcels, irqs;
static int i2c_fd = -1, slave_fd = -1, req_fd = -1;
static volatile uint32_t *mux;
static int req_armed, req_last = -1;
static struct {
	uint32_t cb, chain, parcel;
} rx;
static struct {
	uint32_t cb;		/* 0: none pending */
	uint16_t addr, len;
	int done;		/* 0 not yet written, 1 written, -1 given up */
	unsigned tries, err;
	uint64_t next_ms;
	uint8_t buf[4096];
} wr;

static uint64_t now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}
__attribute__((format(printf, 1, 2))) static void gps_log(const char *fmt, ...)
{
	if (logged >= LOG_MAX)
		return;
	if (++logged == LOG_MAX) {
		printf("gps: log limit reached\n");
		return;
	}
	va_list a;
	va_start(a, fmt);
	printf("gps %u: ", (uint32_t)now_ms());
	vprintf(fmt, a);
	va_end(a);
}
static void gps_hex(const char *what, const uint8_t *b, unsigned n)
{
	if (!trace || logged >= LOG_MAX)
		return;
	logged++;
	printf("gps %u: %s %u:", (uint32_t)now_ms(), what, n);
	for (unsigned i = 0; i < n && i < 96; i++)
		printf(" %02x", b[i]);
	printf("%s\n", n > 96 ? " ..." : "");
}
void gps_live(void) { io = 1; }
/* offline test bench (qemu only): E5RT_GPS_FAKE_RX=<hex> makes every write succeed and queues these
 * bytes as the chip's answer, so the firmware's receive path runs without the phone */
static uint8_t fake_reply[256], fake[2048];
static unsigned fake_reply_len, fake_len, fake_pos;
static int hw(void) { return io && !e72rr_replaying(); }

static int fw_range(uint32_t a, uint32_t n, uint32_t lo)
{
	return a >= lo && n <= FW_HI - lo && a - lo <= FW_HI - lo - n;
}

/* ---- pins: sysfs GPIO, the mux through /dev/mem (set/clear registers, as the firmware writes them) ---- */
static int gpio_attr(int pin, const char *attr, const char *v)
{
	char p[64];
	snprintf(p, sizeof(p), "/sys/class/gpio/gpio%d", GPIO_BASE + pin);
	if (access(p, F_OK)) {
		char n[16];
		int fd = open("/sys/class/gpio/export", O_WRONLY | O_CLOEXEC);
		int k = snprintf(n, sizeof(n), "%d", GPIO_BASE + pin);
		if (fd >= 0) {
			if (write(fd, n, k) != k) {}
			close(fd);
		}
	}
	snprintf(p, sizeof(p), "/sys/class/gpio/gpio%d/%s", GPIO_BASE + pin, attr);
	int fd = open(p, O_WRONLY | O_CLOEXEC);
	ssize_t k = fd < 0 ? -1 : write(fd, v, strlen(v));
	int e = errno;
	if (fd >= 0)
		close(fd);
	if (k != (ssize_t)strlen(v)) {
		gps_log("gpio %d %s=%s: %s\n", pin, attr, v, strerror(fd < 0 || k < 0 ? e : EIO));
		return -1;
	}
	return 0;
}
static void gpio_out(int pin, int level) { gpio_attr(pin, "direction", level ? "high" : "low"); }
static int req_level(void)
{
	static int failed;	/* tried once: no retry on every main loop pass */
	char c;
	if (req_fd < 0) {
		if (failed)
			return -1;
		if (gpio_attr(PIN_REQ, "direction", "in") ||
		    (req_fd = open("/sys/class/gpio/gpio533/value", O_RDONLY | O_CLOEXEC)) < 0) {
			failed = 1;
			gps_log("pin 21 not readable: no clock request edges for the firmware\n");
			return -1;
		}
	}
	return pread(req_fd, &c, 1, 0) == 1 ? c == '1' : -1;
}
static void mux_write(unsigned offset, uint32_t value)
{
	static int failed;
	if (!mux && !failed) {
		int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
		void *p = fd < 0 ? MAP_FAILED : mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, MUX_PA);
		if (fd >= 0)
			close(fd);
		if (p == MAP_FAILED) {
			failed = 1;
			gps_log("pin mux: /dev/mem %08x: %s, not forwarded\n", MUX_PA, strerror(errno));
			return;
		}
		mux = p;
	}
	if (mux)
		mux[offset / 4] = value;
}

/* ---- the slave receive ---- */
static void slave_open(void)
{
	if (slave_fd >= 0)
		return;
	slave_fd = open("/dev/i2c2-slave", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (slave_fd < 0) {
		gps_log("/dev/i2c2-slave: %s (kernel without the port 2 slave: nothing from the GPS)\n", strerror(errno));
		return;
	}
	uint8_t b[512];
	unsigned stale = 0;
	for (ssize_t n; (n = read(slave_fd, b, sizeof(b))) > 0;)
		stale += (unsigned)n;
	if (stale)
		gps_log("slave: %u stale bytes dropped\n", stale);
}
static void slave_close(void)
{
	if (slave_fd >= 0)
		close(slave_fd);
	slave_fd = -1;
}
/* the first free node of the chain (the HAL's search, c63ef08e) and how many are free */
static uint32_t node_free(unsigned *count)
{
	uint32_t first = 0, n = rx.chain;
	*count = 0;
	for (unsigned i = 0; n && i < 64; i++) {
		if (!fw_range(n, GPS_NODE, DATA_LO)) {
			gps_log("parcel chain: bad node %08x, receive stopped\n", n);
			rx.cb = 0;
			return 0;
		}
		if (*(volatile uint16_t *)(uintptr_t)n == 1) {
			if (!first)
				first = n;
			++*count;
		}
		n = *(volatile uint32_t *)(uintptr_t)(n + 4);
	}
	return first;
}
/* bytes from the kernel's buffer into free parcels, cb(3, length, node) each, then cb(4): what the HAL
 * does per parcel and at the STOP of the chip's write. With no free parcel the bytes wait in the
 * kernel (4 KB) until the GPS task has parsed some: the HAL would drop them (cb 7, an error) */
static ssize_t rx_read(uint8_t *b, size_t want)
{
	if (hw())
		return read(slave_fd, b, want);
	size_t n = fake_len - fake_pos;
	if (!n) {
		errno = EAGAIN;
		return -1;
	}
	if (n > want)
		n = want;
	memcpy(b, fake + fake_pos, n);
	fake_pos += (unsigned)n;
	if (fake_pos == fake_len)
		fake_pos = fake_len = 0;
	return (ssize_t)n;
}
static void rx_deliver(void)
{
	static uint8_t b[64 * GPS_NODE_DATA];
	unsigned delivered = 0;
	while (rx.cb && (slave_fd >= 0 || !hw())) {
		unsigned free;
		if (!node_free(&free))
			break;
		size_t want = (size_t)free * rx.parcel;
		if (want > sizeof(b))
			want = sizeof(b);
		ssize_t n = rx_read(b, want);
		if (n <= 0) {
			if (n < 0 && errno != EAGAIN)
				gps_log("slave read: %s\n", strerror(errno));
			break;
		}
		gps_hex("rx", b, (unsigned)n);
		for (ssize_t off = 0; off < n && rx.cb;) {
			uint32_t node = node_free(&free);
			if (!node)
				break;	/* cannot happen: counted above */
			uint32_t k = (uint32_t)(n - off) < rx.parcel ? (uint32_t)(n - off) : rx.parcel;
			memcpy((void *)(uintptr_t)(node + 8), b + off, k);
			*(volatile uint16_t *)(uintptr_t)(node + 2) = (uint16_t)k;
			*(volatile uint16_t *)(uintptr_t)node = 0;
			fw_enter3(rx.cb, 3, k, node);
			off += k;
			rx_parcels++;
		}
		rx_bytes += (unsigned)n;
		delivered += (unsigned)n;
		if ((size_t)n < want)
			break;
	}
	if (delivered && rx.cb)
		fw_enter3(rx.cb, 4, 0, 0);
	/* The callback wakes the task (on an empty queue) before it marks the parcel full and counts it:
	 * from the HAL's interrupt the message waits until the interrupt returns, from here the task runs
	 * at once, finds nothing and is never woken again (offline with E5RT_GPS_FAKE_RX: the chip's answer
	 * to E6 never parsed, E6 resent every 2 s). So wake it again once the parcels are in; on an empty
	 * queue c637e700 returns at once. */
	const volatile uint8_t *seq = (const volatile uint8_t *)(uintptr_t)GPS_RX_SEQ;
	if (delivered && rx.cb && seq[0] != seq[1])
		fw_enter0(GPS_RX_WAKE | 1);
}

/* ---- hooks (firmware -> C) ---- */
static void write_try(void)
{
	struct i2c_msg m = {.addr = wr.addr, .flags = 0, .len = wr.len, .buf = wr.buf};
	struct i2c_rdwr_ioctl_data d = {.msgs = &m, .nmsgs = 1};
	wr.tries++;
	if (!hw() && fake_reply_len && !e72rr_replaying()) {
		wr.done = 1;
		gps_hex("tx", wr.buf, wr.len);
		if (fake_len + fake_reply_len <= sizeof(fake)) {
			memcpy(fake + fake_len, fake_reply, fake_reply_len);
			fake_len += fake_reply_len;
		}
		return;
	}
	if (!hw()) {	/* offline (qemu): the firmware sees a failed write, nothing is opened */
		static unsigned n;
		wr.done = -1;
		write_failures++;
		if (n++ < 20)
			gps_log("write of %u bytes to %02x: no GPS off the phone, failed\n", wr.len, wr.addr);
		return;
	}
	if (i2c_fd < 0)
		i2c_fd = open("/dev/i2c-2", O_RDWR | O_CLOEXEC);
	if (i2c_fd >= 0 && ioctl(i2c_fd, I2C_RDWR, &d) >= 0) {
		wr.done = 1;
		gps_hex("tx", wr.buf, wr.len);
		return;
	}
	wr.err = (unsigned)errno;
	if (wr.tries >= WRITE_TRIES) {
		wr.done = -1;
		write_failures++;
		gps_log("write of %u bytes to %02x failed %u times: %s\n", wr.len, wr.addr, wr.tries, strerror((int)wr.err));
		return;
	}
	wr.next_ms = now_ms() + WRITE_RETRY_MS;
}
/* r0-r3 = port, mode, address, length; buffer and callback are the caller's stack arguments */
static uint32_t hal_write(uint32_t port, uint32_t mode, uint32_t addr, uint32_t len)
{
	if (port != 2 || e72rr_replaying())
		return 2;	/* "queue full": every other port as before (patches()) */
	if (hook_ctl[0] != 1) {	/* nested: the firmware sp of this call is not kept */
		gps_log("write from a nested hook, refused\n");
		return 2;
	}
	const uint32_t *sp = (const uint32_t *)(uintptr_t)hook_ctl[1];
	uint32_t buf = sp[0], cb = sp[1];
	if (wr.cb) {
		refused_busy++;
		return 2;
	}
	if (!len || len > sizeof(wr.buf) || addr > 0x7f || !fw_range(buf, len, FW_LO) || !fw_range(cb & ~1u, 2, FW_LO)) {
		gps_log("write refused: mode %u address %02x length %u buffer %08x callback %08x\n", mode, addr, len, buf, cb);
		return 2;
	}
	memcpy(wr.buf, (const void *)(uintptr_t)buf, len);
	static unsigned writes;
	if (writes++ < 100)
		gps_log("write %u bytes to %02x (message %02x)\n", len, addr, len > 3 ? wr.buf[3] : 0);
	wr.cb = cb;
	wr.addr = (uint16_t)addr;
	wr.len = (uint16_t)len;
	wr.tries = 0;
	wr.done = 0;
	write_try();
	return 1;
}
static uint32_t hal_rx(uint32_t port, uint32_t cb, uint32_t chain, uint32_t parcel)
{
	if (port != 2) {
		gps_log("slave receive on port %u (only port 2 is forwarded), ignored\n", port);
		return 0;
	}
	if (!cb) {
		if (rx.cb)
			gps_log("receive off (%u bytes in %u parcels so far)\n", rx_bytes, rx_parcels);
		rx.cb = 0;
		return 0;
	}
	if (!fw_range(chain, GPS_NODE, DATA_LO) || !parcel || parcel > GPS_NODE_DATA || (parcel & 1)) {
		gps_log("receive refused: callback %08x chain %08x parcel %u\n", cb, chain, parcel);
		return 0;
	}
	if (cb != (GPS_RX_CB | 1))
		gps_log("receive with callback %08x (not the GPS's)\n", cb);
	rx.cb = cb;
	rx.chain = chain;
	rx.parcel = parcel;
	if (hw())
		slave_open();
	gps_log("receive on: parcels of %u\n", parcel);
	return 0;
}
static uint32_t hal_own_address(uint32_t port)
{
	if (port == 2)
		return GPS_OWN_ADDRESS;
	gps_log("own address of port %u asked, 0 given\n", port);
	return 0;
}
static uint32_t pin_level(uint32_t pin)
{
	if (pin == PIN_REQ && hw()) {
		int l = req_level();
		return l > 0;
	}
	static unsigned asked;
	if (pin != PIN_REQ && asked++ < 10)
		gps_log("level of pin %u asked (not forwarded), 0 given\n", pin);
	return 0;
}
static uint32_t ts_gpio(uint32_t level)
{
	if (hw()) {
		mux_write(0x878, 0x7000);
		gpio_out(PIN_TS, level != 0);
	}
	static unsigned n;
	if (n++ < 20)
		gps_log("timestamp pin: GPIO %u\n", level != 0);
	return 0;
}
static uint32_t ts_alt(void)
{
	if (hw()) {
		mux_write(0x878, 0x7000);
		mux_write(0x874, 0x3000);
	}
	static unsigned n;
	if (n++ < 20)
		gps_log("timestamp pin: function 3\n");
	return 0;
}
static uint32_t gps_init(void)
{
	if (hw()) {
		mux_write(0x8d8, 0x700);
		mux_write(0x8d4, 0x100);
		gpio_out(PIN_RESET, 0);
		req_level();
	}
	req_armed = 0;
	gps_log("init\n");
	ts_gpio(0);
	return 0;
}
static uint32_t gps_on(void)
{
	*(volatile uint32_t *)(uintptr_t)GPS_REQ_STATE = 1;
	if (hw()) {
		gpio_out(PIN_RESET, 1);
		slave_open();
		req_last = req_level();
		req_armed = 1;
	}
	gps_log("power on (clock request %d)\n", req_last);
	return 0;
}
static uint32_t gps_off(void)
{
	req_armed = 0;
	if (hw()) {
		gpio_out(PIN_RESET, 0);
		slave_close();
	}
	gps_log("power off (written %s, %u bytes received, %u edges)\n", write_failures ? "with failures" : "fine", rx_bytes, irqs);
	return 0;
}

/* ---- main loop ---- */
static void req_poll(void)
{
	if (!req_armed)
		return;
	int l = req_level(), prev = req_last;
	if (l < 0 || l == prev)
		return;
	req_last = l;
	uint32_t st = *(volatile uint32_t *)(uintptr_t)GPS_REQ_STATE;
	if (prev < 0 || (st == 1) != (l == 0))
		return;	/* not the edge it is armed for */
	irqs++;
	if (irqs <= 200)
		gps_log("clock request %s: receive %s\n", l ? "up" : "down", st ? "stops" : "starts");
	fw_enter0(GPS_REQ_IRQ | 1);
}
void gps_service(void)
{
	if (!on || e72rr_replaying())
		return;
	rx_deliver();	/* what came before an edge goes first */
	req_poll();
	rx_deliver();
	if (wr.cb && !wr.done && now_ms() >= wr.next_ms)
		write_try();
	if (wr.cb && wr.done) {
		uint32_t cb = wr.cb, len = wr.len;
		int ok = wr.done > 0;
		wr.cb = 0;
		fw_enter3(cb, ok ? 2 : 5, len, ok ? 0 : 2);	/* the HAL's completion: 2 = done, 5 = error */
	}
}
int gps_poll_timeout(int timeout)
{
	int busy = req_armed || rx.cb || wr.cb;
	return on && busy && (timeout < 0 || timeout > 5) ? 5 : timeout;
}

void gps_patch(void)
{
	static const struct {
		uint32_t at;
		unsigned char bytes[8];
		void *hook;
		unsigned flags;
		const char *name;
	} hooks[] = {
		/* GPS_HAL_WRITE: patches() made it "movs r0,#2; bx lr" (e72_fw_check checked the original) */
		{GPS_HAL_WRITE, {0x02, 0x20, 0x70, 0x47, 0x04, 0x46, 0x16, 0x46}, hal_write, 0, "HAL I2C write"},
		{GPS_HAL_RX, {0xff, 0xb5, 0x81, 0xb0, 0x1e, 0x46, 0x0f, 0x46}, hal_rx, ISI_HOOK_VOID, "HAL I2C slave receive"},
		{GPS_HAL_OA, {0x70, 0xb5, 0x01, 0x28, 0x04, 0x46, 0x05, 0xd1}, hal_own_address, 0, "HAL I2C own address"},
		{GPS_PIN_LEVEL, {0x10, 0xb5, 0x8a, 0x28, 0x04, 0x46, 0x04, 0xd3}, pin_level, 0, "GPIO level"},
		{GPS_INIT, {0x39, 0x48, 0x07, 0x21, 0x10, 0xb5, 0x09, 0x02}, gps_init, ISI_HOOK_VOID, "GPS pin init"},
		{GPS_ON, {0x01, 0x21, 0x62, 0x20, 0x10, 0xb5, 0x5e, 0xf0}, gps_on, ISI_HOOK_VOID, "GPS power on"},
		{GPS_OFF, {0x15, 0x20, 0x10, 0xb5, 0x5f, 0xf0, 0x3a, 0xfe}, gps_off, ISI_HOOK_VOID, "GPS power off"},
		{GPS_TS_GPIO, {0x10, 0xb5, 0x04, 0x46, 0x02, 0x21, 0x33, 0x20}, ts_gpio, ISI_HOOK_VOID, "timestamp GPIO"},
		{GPS_TS_ALT_A, {0x17, 0x48, 0x07, 0x21, 0x09, 0x03, 0x81, 0x67}, ts_alt, ISI_HOOK_VOID, "timestamp function"},
		{GPS_TS_ALT_B, {0x13, 0x48, 0x07, 0x21, 0x09, 0x03, 0x81, 0x67}, ts_alt, ISI_HOOK_VOID, "timestamp function"},
	};
	static const unsigned char irq[] = {0x10, 0xb5, 0x45, 0x4c, 0x60, 0x68, 0x00, 0x28};	/* the edge handler we call */
	const char *e = getenv("E5RT_GPS");
	if (e && !strcmp(e, "0")) {
		printf("gps: off (E5RT_GPS=0)\n");
		return;
	}
	trace = getenv("E5RT_GPS_TRACE") && !strcmp(getenv("E5RT_GPS_TRACE"), "1");
	for (const char *h = getenv("E5RT_GPS_FAKE_RX"); h && *h && fake_reply_len < sizeof(fake_reply);) {
		unsigned v;
		if (isspace((unsigned char)*h) || *h == ',') {
			h++;
			continue;
		}
		if (sscanf(h, "%2x", &v) != 1 || !isxdigit((unsigned char)h[1]))
			break;
		fake_reply[fake_reply_len++] = (uint8_t)v;
		h += 2;
	}
	static const unsigned char wake[] = {0x0f, 0x49, 0x1a, 0x20, 0x10, 0xb5};	/* ldr r1,=msg; movs r0,#0x1a; push */
	if (memcmp((const void *)(uintptr_t)GPS_REQ_IRQ, irq, sizeof(irq)) ||
	    memcmp((const void *)(uintptr_t)GPS_RX_WAKE, wake, sizeof(wake)) ||
	    *(const uint32_t *)(uintptr_t)0xc637e3bcu != GPS_REQ_STATE - 4) {	/* the handler's literal */
		fprintf(stderr, "gps: edge handler c637e2a2: unexpected code, GPS not forwarded\n");
		return;
	}
	for (unsigned i = 0; i < sizeof(hooks) / sizeof(hooks[0]); i++)
		if (memcmp((const void *)(uintptr_t)hooks[i].at, hooks[i].bytes, sizeof(hooks[i].bytes))) {
			fprintf(stderr, "gps: %s %08x: unexpected code, GPS not forwarded\n", hooks[i].name, hooks[i].at);
			return;
		}
	for (unsigned i = 0; i < sizeof(hooks) / sizeof(hooks[0]); i++)
		isi_hook_redirect((void *)(uintptr_t)hooks[i].at, (uintptr_t)hooks[i].hook, hooks[i].flags);
	on = 1;
	printf("gps: forwarded (HAL I2C port 2 -> /dev/i2c-2 + /dev/i2c2-slave, pins 98/51/21)%s\n", trace ? ", trace on" : "");
}
#endif

// SPDX-License-Identifier: GPL-2.0-only
/* e72-linux: the GPS receiver (TI GPS5350, AI2 protocol) for the modem firmware under e72rt.
 * The firmware keeps the whole GPS logic; these hooks give it the hardware back through Linux:
 *   - HAL I2C port 2 writes (host -> GPS, chip 0x14): /dev/i2c-2, done right away, completion
 *     callback from the main loop (the HAL's callbacks come from its interrupt, never inside the call);
 *   - HAL I2C port 2 slave receive (GPS -> host: the chip writes to our 10-bit own address 0x1f8):
 *     /dev/i2c2-slave (e72-kernel i2c-rapuyama-hs.c, nokia,slave), bytes into the firmware's parcel
 *     chain the way the HAL fills it;
 *   - the pins: 98 GPSResetX (power on/off), 51 TimeStamp (GPIO level or alternate function 3),
 *     21 A_GPS_CLK_REQ: Linux has no interrupt for it, the main loop polls its level and calls the
 *     firmware's edge handler on the edge it is armed for;
 *   - the own address reader (the chip learns it from the start-up message E6).
 * Not in the flight recorder: a replay does no I/O here (writes "queue full", no data, pins left
 * alone; the firmware state words are set as on the phone). Without E72_FW091004 nothing is built.
 * Details: docs/gps.md in the e72-linux tree. */
#ifndef GPS_RUNTIME_H
#define GPS_RUNTIME_H
/* in patches(), after the HAL I2C "queue full" patch (it replaces the first entry for port 2) */
void gps_patch(void);
/* live(), on the phone: the hooks may touch the hardware. Without it (qemu on the PC: --os-soak, the
 * self-tests) nothing is opened, writes fail, pins are left alone: the PC's /dev/i2c-2 and /dev/mem are
 * not the phone's */
void gps_live(void);
/* every main loop pass: pin 21 edges, received bytes, write completions */
void gps_service(void);
/* the main loop's poll timeout (ms), shortened while the GPS is powered */
int gps_poll_timeout(int timeout);
#endif

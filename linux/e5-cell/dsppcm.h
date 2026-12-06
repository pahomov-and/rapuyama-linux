// SPDX-License-Identifier: GPL-2.0
/* dsppcm: the modem DSP's PCM ring on the Nokia E72 (docs/audio.md, stage 5), after the E6 port's
 * linux/isi-runtime/audio.c. Used by e72pcm (test tone) and e72-audiod (ALSA loopback bridge). */
#ifndef DSPPCM_H
#define DSPPCM_H
#include <stdint.h>

#define DSPPCM_BLOCK 1920u		/* 2 planar channels x 240 frames x int32 (Q23) = 5 ms at 48 kHz */
#define DSPPCM_FRAMES 240u
#define DSPPCM_ADDRESS 0x176c54ul	/* buffer 0 of the DSP's answer to 0x30, Symbian's MDAIF table */
#define DSPPCM_SIZE 0xf000ul		/* 32 blocks */

struct dsppcm {
	volatile uint32_t *ring;	/* /dev/mem mapping of the ring (uncached) */
	unsigned size;			/* bytes, a multiple of DSPPCM_BLOCK */
	unsigned writepos, lastread;	/* byte offsets */
	uint64_t written, consumed;
	int fd, app, opened, channel, verbose;
	unsigned char tid;
};

/* map the ring, add the Phonet route to the DSP, open the socket; load the ACodec clock module */
int dsppcm_init(struct dsppcm *p, unsigned long address, unsigned long size, int verbose);
/* one 240-frame block from interleaved s16 stereo (NULL = silence) at the write position, volume 0..256 */
void dsppcm_put(struct dsppcm *p, const int16_t *frames, int volume);
/* open the PCM stream, the channel, the route and the output path (audio server); blocks queued with
 * dsppcm_put before are played first */
int dsppcm_open(struct dsppcm *p);
/* publish the write position; returns the bytes the DSP consumed since the last call, -1 on an error */
int dsppcm_publish(struct dsppcm *p);
/* bytes written and not yet consumed */
static inline unsigned dsppcm_queued(const struct dsppcm *p) { return (unsigned)(p->written - p->consumed); }
/* close everything dsppcm_open opened (also after a failed open); 0 = clean */
int dsppcm_close(struct dsppcm *p);
#endif

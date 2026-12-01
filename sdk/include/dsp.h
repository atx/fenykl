/*
 * Own DSP programs (sdk/docs/dsp.md): a kernel runs as a stock cmd 0xF job of the DSP driver whose
 * program address a CPU1 setup wrapper replaces, for that job only. Opt-in: linked only into plugins
 * whose plugin.toml has a [capabilities.dsp] table. E-M10 II only.
 *
 * The module owns one program image, outside the plugin (target.toml [dsp], docs/dsp.md 3); every
 * job runs the kernel loaded last. Every job's three request words are a safe copy request: param
 * -> reply, len bytes, both blocks in the plugin's .bss. If the wrapper does not act, the stock copy
 * program runs on them and copies the parameter block into the reply block (the job then ends
 * FENYKL_DSP_ENOTRUN). The kernel reads its
 * real arguments (image addresses, pitches, tables) from the parameter block.
 */
#ifndef FENYKL_DSP_H
#define FENYKL_DSP_H

#include <stdbool.h>
#include <fenykl.h>

#define FENYKL_DSP_WORD_U32 10u		/* u32 per DSP word (320 bits, little-endian bytes) */
#define FENYKL_DSP_SLOT_U32 16u		/* a word's 64-byte slot: the word, then 24 zero bytes */
#define FENYKL_DSP_FRAME 10u		/* firmware frame words 0..9; the body starts at word 10 */
#define FENYKL_DSP_TAIL 5u		/* the halt and four idle words appended after the body */
#define FENYKL_DSP_WORDS_MAX 2048u	/* words of a whole image (frame, body, tail) */
#define FENYKL_DSP_BODY_MAX (FENYKL_DSP_WORDS_MAX - FENYKL_DSP_FRAME - FENYKL_DSP_TAIL)
#define FENYKL_DSP_BLOCK_MIN 64u	/* parameter / reply block length bounds, a multiple of 64 */
#define FENYKL_DSP_BLOCK_MAX 4096u

enum fenykl_dsp_status {
	FENYKL_DSP_OK = 0,
	FENYKL_DSP_EINVAL = -1,		/* bad kernel, image, block or context: nothing posted */
	FENYKL_DSP_EBUSY = -2,		/* a job or load outstanding, the live-view stage's hold */
	FENYKL_DSP_EOFF = -3,		/* not started, start failed, or off for the boot (ETIMEOUT, EWEDGE) */
	FENYKL_DSP_EPOST = -4,		/* dsp_cmd refused the post (0xA100): nothing queued */
	FENYKL_DSP_EQUEUE = -5,		/* the driver's queue refused it (status 0xA102 / 0xA103, or unknown) */
	FENYKL_DSP_ETIMEOUT = -6,	/* the firmware's 8-tick timeout aborted the job (0xA111) */
	FENYKL_DSP_EWEDGE = -7,		/* no callback within the bound: the DSP is never touched again */
	FENYKL_DSP_ENOTRUN = -8,	/* done, but the wrapper did not start our program: the stock copy ran */
	FENYKL_DSP_EGATE = -9,		/* movie state (the firmware's own DSP users are active) */
};

/* A kernel body as fenykl.dsp assembles it at FENYKL_DSP_FRAME, n words, packed by
   py/fenykl/dsp_pack.py: its n 64-byte slots (the 40-byte word, then 24 zero bytes) compressed,
   and the zlib CRC-32 of the n * 40 word bytes. n = 0, len = 0: the empty body. */
struct fenykl_dsp_kernel {
	const uint8_t *lz;
	uint32_t len;		/* bytes at lz */
	uint32_t n;
	uint32_t crc;
};

/* Called once per job, in interrupt context on CPU0, with the job's status (enum fenykl_dsp_status).
   It may not call any fenykl_dsp_* function. */
typedef void (*fenykl_dsp_done_fn)(void *ctx, int status);

/* CPU0 task context, once, after the firmware loaded its DSP programs (live view is up). Writes the D-cache back (the program and block lines must not be dirty
   in it), checks the firmware's frame words and arms the CPU1 setup wrapper for the boot (waits up
   to 200 ms for CPU1's answer). queue_ms (clamped to 1..5000): how long a job may wait in the driver's
   queue behind other jobs before EWEDGE. 0 or FENYKL_DSP_EOFF. */
int fenykl_dsp_init(uint32_t queue_ms) FENYKL_CPU0_ONLY("fenykl_dsp_init");

/* CPU0 task context, never concurrently with a submit from another task. Decodes the kernel into
   the image, frame + body + tail, and admits the slot copy (size, CRCs, every control
   target below n, the halt and its four idle words). When k is already loaded nothing is done
   (cheap: call it before every post). EBUSY while a job is outstanding or the live-view stage
   holds the image (lvc1.h), EOFF before init or once off; a refused load leaves no kernel
   loaded. */
int fenykl_dsp_load(const struct fenykl_dsp_kernel *k) FENYKL_CPU0_ONLY("fenykl_dsp_load");

/* CPU0 task context, as fenykl_dsp_load. Runs the admission on the loaded image (it walks the
   whole uncached image: milliseconds) and rebuilds it from its kernel when that fails (counted in
   reloads_forced). For the arm points of a user, not per job. OK with nothing loaded; EINVAL when
   the rebuild fails (then nothing is loaded); EBUSY, EOFF as fenykl_dsp_load. */
int fenykl_dsp_verify(void) FENYKL_CPU0_ONLY("fenykl_dsp_verify");

/* CPU0 task context. Posts one job of kernel k, which must be the loaded one (else EINVAL), with
   the request (param, reply, len): param and reply 64-byte aligned (whole cache lines), inside the
   plugin's .bss, not overlapping, len a multiple of 64 in FENYKL_DSP_BLOCK_MIN..MAX. done (may be
   NULL) gets the status. 0 or an error (nothing posted): EBUSY while a job is outstanding, a load
   runs or the live-view stage holds the image (lvc1.h). */
int fenykl_dsp_submit(const struct fenykl_dsp_kernel *k, const void *param, void *reply,
		      uint32_t len, fenykl_dsp_done_fn done, void *ctx)
	FENYKL_CPU0_ONLY("fenykl_dsp_submit");

/* CPU0 task context. Sleep-polls (1 tick) until the outstanding job's callback, and returns its
   status, or FENYKL_DSP_EWEDGE when it is overdue (then the module is off for the boot). Without an
   outstanding job: the last job's status; before the first job FENYKL_DSP_EINVAL. */
int fenykl_dsp_wait(void) FENYKL_CPU0_ONLY("fenykl_dsp_wait");

/* CPU0 task context, never sleeps: the overdue check of fenykl_dsp_wait, once. FENYKL_DSP_EBUSY while
   the outstanding job is in time, FENYKL_DSP_EWEDGE when it is overdue (then the module is off for
   the boot), 0 (or the last status if the callback came meanwhile) with none outstanding. For
   callers that take results from the callback and must not block. */
int fenykl_dsp_check(void) FENYKL_CPU0_ONLY("fenykl_dsp_check");

/* fenykl_dsp_submit without a callback, then fenykl_dsp_wait. */
int fenykl_dsp_run(const struct fenykl_dsp_kernel *k, const void *param, void *reply, uint32_t len)
	FENYKL_CPU0_ONLY("fenykl_dsp_run");

/* Started, not off, no job outstanding, no load running, the image not held by the live-view
   stage (lvc1.h), not in a movie state. */
bool fenykl_dsp_ready(void);

struct fenykl_dsp_stats {
	int32_t off;		/* why the module is off (enum fenykl_dsp_status), 0 = on */
	uint32_t jobs, ok, errors;
	uint32_t stray;		/* callbacks for no outstanding job: late, second or foreign */
	uint32_t own, foreign;	/* CPU1: records the wrapper started our program for / left stock */
	uint32_t loads;		/* loads that rebuilt the image (failed ones and forced reloads too) */
	uint32_t reloads_forced;	/* verifies that found the image changed and rebuilt it */
};
void fenykl_dsp_get_stats(struct fenykl_dsp_stats *out);

#endif

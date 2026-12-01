/*
 * main: the pixel-art look on the Rec View (main_pixel_recview.h, docs/pixelart.md 6.4).
 *
 * REC_VIEW (priority 25) preempts the plugin task and REC_IMAGE (55) on CPU0. It never posts while
 * a still pass holds the DSP (mpxlv_still_runs: a load of ours would make the pass's next job
 * fail). It begins its part of the shot, which disarms the live-view stage (mpxlv_shot_begin),
 * and waits, sleeping, up to MPXRV_WAIT_MS for the stage's hold or an arm it preempted. From the
 * check to the submit nothing sleeps. One job of the look kernel, in place (each source strip is
 * read before any output row over it is written); the stats side output of Handheld-4 and
 * Arcade-32 goes to one 512-byte row (pitch 0), which nothing reads.
 *
 * The job's end comes only from its own callback (fenykl_dsp_wait would also wait on a still-pass
 * job posted while we sleep); fenykl_dsp_check declares it overdue. Once posted, the job is waited
 * for even when slow: the view is not developed again while the DSP may still write it. Worst
 * case: the module's bound (queue_ms + 20 ms in the queue, 20 ms after the start), after which the
 * DSP is off for the boot (EWEDGE; an ETIMEOUT turns it off too), and pixel stills with it.
 */
#include "main.h"
#include "main_pixel.h"
#include "main_pixel_recview.h"
#include <hud.h>
#include "main_pixel_lv.h"

#define MPXRV_W 640u
#define MPXRV_H 480u
#define MPXRV_RAN 1		/* mpxrv_run: the posted job ended OK */

static uint8_t mpxrv_param[MPX_LOOK_LEN] __attribute__((aligned(64)));
static uint8_t mpxrv_reply[MPX_LOOK_LEN] __attribute__((aligned(64)));
static uint8_t mpxrv_sink[MPX_STATS_PITCH] __attribute__((aligned(64)));

static const char *const mpxrv_skip_names[MPXRV_SKIPS] = {
	"off", "entry", "device", "size", "still", "dsp", "cap",
};

struct mpxrv_stats mpxrv_stats;

/* The posted job: its callback (CPU0 interrupt context) sets done. */
static struct {
	volatile bool done;
	volatile int status;
} mpxrv_job;

static uint32_t mpxrv_us(uint32_t t0)
{
	return FENYKL_TIMER_ELAPSED(t0, FENYKL_TIMER_NOW());
}

enum mpxrv_skip mpxrv_gate(bool on, enum mpx_look look, bool lcd, const struct fenykl_still_yc *v)
{
	if (!on)
		return MPXRV_SK_OFF;
	if (!look)
		return MPXRV_SK_ENTRY;
	if (!lcd)
		return MPXRV_SK_DEVICE;
	/* the kernel's rows: 16-byte aligned, as the live-view image at x 40 */
	if (v->w != MPXRV_W || v->h != MPXRV_H || v->pitch < MPXRV_W * 2u || (v->pitch & 15u) ||
	    (v->base & 15u))
		return MPXRV_SK_SIZE;
	return MPXRV_SKIPS;
}

/* The DSP free for us within MPXRV_WAIT_MS: MPXRV_SKIPS, else the skip reason. */
static enum mpxrv_skip mpxrv_wait(void)
{
	struct fenykl_dsp_stats d;

	for (unsigned int i = 0;; i++) {
		if (mpxlv_still_runs())
			return MPXRV_SK_STILL;
		if (fenykl_dsp_ready())
			return MPXRV_SKIPS;
		fenykl_dsp_get_stats(&d);
		if (d.off)
			return MPXRV_SK_DSP;
		if (i >= MPXRV_WAIT_MS) {
			fenykl_log_warn(&mpx_log, "view: DSP not ready in %u ms", MPXRV_WAIT_MS);
			return MPXRV_SK_DSP;
		}
		fenykl_task_sleep(1);
	}
}

/* The block straight into its uncached alias. */
static void mpxrv_fill(enum mpx_look look, const struct fenykl_still_yc *v)
{
	struct mpx_look_param *p = FENYKL_UNCACHED(mpxrv_param);
	volatile uint32_t *w = (volatile uint32_t *)p;
	struct mpx_look_params prm;

	for (unsigned int i = 0; i < MPX_LOOK_LEN / 4u; i++)
		w[i] = 0;
	mpxlv_view_params(look, &prm);
	mpx_pack_look(&p->look, look, &prm, MPX_GRID_W, MPX_GRID_H, 0, MPX_GRID_H);
	p->magic = MPX_LOOK_MAGIC;
	p->src = v->base;
	p->dst = v->base;
	p->src_pitch = v->pitch;
	p->dst_pitch = v->pitch;
	if (look != MPX_CRISP)
		p->stats = (uint32_t)FENYKL_UNCACHED(mpxrv_sink);
}

static void mpxrv_done(void *ctx, int status)
{
	(void)ctx;
	mpxrv_job.status = status;
	mpxrv_job.done = true;
}

/* Our posted job to its callback: its status, or EWEDGE when overdue. */
static int mpxrv_wait_done(void)
{
	while (!mpxrv_job.done) {
		if (fenykl_dsp_check() == FENYKL_DSP_EWEDGE)
			return FENYKL_DSP_EWEDGE;
		fenykl_task_sleep(1);
	}
	return mpxrv_job.status;
}

/* 0 after a skip (nothing posted), MPXRV_RAN, else the posted job's status (< 0). */
static int mpxrv_run(enum mpx_look look, const struct fenykl_still_yc *v, uint32_t t0)
{
	struct mpxrv_stats *s = &mpxrv_stats;
	const struct fenykl_dsp_kernel *k = mpx_kernels[MPX_K_LOOK + look - 1];
	enum mpxrv_skip why = mpxrv_wait();
	int r;

	if (why == MPXRV_SKIPS) {
		mpxrv_fill(look, v);
		r = fenykl_dsp_load(k);
		if (r) {
			s->last_err = r;
			why = MPXRV_SK_DSP;
		} else if (mpxrv_us(t0) >= MPXRV_CAP_US) {
			why = MPXRV_SK_CAP;
		}
	}
	if (why != MPXRV_SKIPS) {
		s->skips[why]++;
		fenykl_log_info(&mpx_log, "view: stock, %s, after %u us", mpxrv_skip_names[why],
				mpxrv_us(t0));
		return 0;
	}
	mpxrv_job.done = false;
	r = fenykl_dsp_submit(k, mpxrv_param, mpxrv_reply, MPX_LOOK_LEN, mpxrv_done, NULL);
	if (r) {
		/* nothing posted: the view is as developed */
		s->last_err = r;
		s->skips[MPXRV_SK_DSP]++;
		fenykl_log_info(&mpx_log, "view: stock, submit %d", r);
		return 0;
	}
	r = mpxrv_wait_done();
	return r ? r : MPXRV_RAN;
}

int mpxrv_view(const struct fenykl_still_yc *v)
{
	struct mpxrv_stats *s = &mpxrv_stats;
	uint32_t t0 = FENYKL_TIMER_NOW();
	enum mpx_look look = mpx_look_current();
	enum mpxrv_skip why;
	int r;

	s->views++;
	why = mpxrv_gate(main_pixel_recview, look, fenykl_hud_output() == FENYKL_HUD_OUT_LCD, v);
	if (why != MPXRV_SKIPS) {
		s->skips[why]++;
		fenykl_log_info(&mpx_log, "view: stock, %s (%u x %u)", mpxrv_skip_names[why], v->w,
				v->h);
		return 0;
	}
	mpxlv_shot_begin(MPX_SHOT_VIEW);
	r = mpxrv_run(look, v, t0);
	mpxlv_shot_end(MPX_SHOT_VIEW);
	if (r == MPXRV_RAN) {
		s->done++;
		fenykl_log_info(&mpx_log, "view look %d: %u us", look, mpxrv_us(t0));
		return 0;
	}
	if (!r)
		return 0;
	s->failed++;
	s->last_err = r;
	/* only an aborted job (ETIMEOUT) left a half-written view and no further writes; after
	   EWEDGE the job may still write, other statuses ran nothing on the view */
	if (r != FENYKL_DSP_ETIMEOUT) {
		fenykl_log_err(&mpx_log, "view look %d: %d after %u us: view kept", look, r,
			       mpxrv_us(t0));
		return 0;
	}
	fenykl_log_err(&mpx_log, "view look %d: %d after %u us: stock view", look, r, mpxrv_us(t0));
	return r;
}

void mpxrv_status(void)
{
	const struct mpxrv_stats *s = &mpxrv_stats;

	fenykl_log_info(&mpx_log, "  views %u done %u failed %u, last error %d", s->views, s->done,
			s->failed, s->last_err);
	fenykl_log_info(&mpx_log, "  view skips still %u dsp %u cap %u", s->skips[MPXRV_SK_STILL],
			s->skips[MPXRV_SK_DSP], s->skips[MPXRV_SK_CAP]);
}

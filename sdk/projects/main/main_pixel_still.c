/*
 * main: the pixel-art still pass (main_pixel.h), on the REC_IMAGE task inside the still hook's
 * callback. On the developed 4608 x 3456 YC:
 *   1. decimate  YC -> the 640 x 480 4x image in scratch (box widths 7,7,7,7,8)
 *   2. stats     the look kernel with neutral parameters, for its stats side output (not Crisp)
 *   3. params    the look's CPU parameters from the stats
 *   4. look      the look kernel with them, 4x image -> 4x4-pixel cells
 *   5. expand    the cells back over the YC
 * Every stage is DSP jobs of one kernel, one job at a time; the job plans are in
 * main_pixel_abi.h. Any failure returns < 0: the still hook then develops the still again from the
 * raw data, so a half-written YC never reaches the JPEG.
 */
#include "main_pixel.h"

#define MPX_ALIGN(x) (((x) + 63u) & ~63u)
/* scratch: stats side output, the still kernels' tables, the decimated image, the look's output */
#define MPX_SCR_STATS 0u
#define MPX_SCR_TBL_DEC MPX_ALIGN(MPX_SCR_STATS + MPX_STATS_MAX)
#define MPX_SCR_TBL_EXP (MPX_SCR_TBL_DEC + MPX_TABLE_MAX)
#define MPX_SCR_DEC (MPX_SCR_TBL_EXP + MPX_TABLE_MAX)
#define MPX_SCR_OUT MPX_ALIGN(MPX_SCR_DEC + MPX_DEC_PITCH * MPX_DEC_H)
#define MPX_SCR_SIZE MPX_ALIGN(MPX_SCR_OUT + MPX_DEC_PITCH * MPX_DEC_H)

/* The DSP request blocks: whole 64-byte lines in .bss, written and read only uncached; a still
   kernel's job uses the first MPX_STILL_LEN bytes. */
static uint8_t mpx_param_blk[MPX_LOOK_LEN] __attribute__((aligned(64)));
static uint8_t mpx_reply_blk[MPX_LOOK_LEN] __attribute__((aligned(64)));

struct mpx_still {
	enum mpx_look look;
	const struct fenykl_still_yc *yc;
	uint32_t dec, out, stats;		/* scratch, uncached */
	uint32_t tbl_dec, tbl_exp;
	uint32_t t0;
	struct mpx_look_params params;
	struct mpx_cpu_work work;
	union {
		struct mpx_look_param look;
		struct mpx_still_param still;
	} blk;				/* the next job's block, built here */
};

/* One stage's jobs: units (groups or grid rows) per job and in all; fill builds the block of the
   job for units [u0, u1) in s->blk and returns its length. MPX_K_LOOK is the pass's look kernel. */
struct mpx_plan {
	enum mpx_kernel_id kernel;
	uint32_t per_job, units;
	uint32_t (*fill)(struct mpx_still *s, uint32_t u0, uint32_t u1);
};

static struct mpx_still mpx_st;
FENYKL_LOG_MODULE(mpx_log, "pixel", FENYKL_LOG_INFO);
struct mpx_still_stats mpx_still_stats;

static uint32_t mpx_us(uint32_t t0)
{
	return FENYKL_TIMER_ELAPSED(t0, FENYKL_TIMER_NOW());
}

/* groups [g0, g1): still rows 36 g0.. -> 4x-image rows 5 g0.. */
static uint32_t mpx_fill_decimate(struct mpx_still *s, uint32_t g0, uint32_t g1)
{
	s->blk.still = (struct mpx_still_param){
		.magic = MPX_DECIMATE_MAGIC,
		.src = s->yc->base + g0 * MPX_PERIOD * s->yc->pitch,
		.dst = s->dec + g0 * MPX_PERIOD_DEC * MPX_DEC_PITCH,
		.src_pitch = s->yc->pitch,
		.dst_pitch = MPX_DEC_PITCH,
		.groups = g1 - g0,
		.tbl = s->tbl_dec,
	};
	return MPX_STILL_LEN;
}

/* groups [g0, g1): 4x-image rows 5 g0.. -> still rows 36 g0.. */
static uint32_t mpx_fill_expand(struct mpx_still *s, uint32_t g0, uint32_t g1)
{
	uint32_t src = s->out + g0 * MPX_PERIOD_DEC * MPX_DEC_PITCH;

	s->blk.still = (struct mpx_still_param){
		.magic = MPX_EXPAND_MAGIC,
		.src = src,
		.dst = s->yc->base + g0 * MPX_PERIOD * s->yc->pitch,
		.src_pitch = MPX_DEC_PITCH,
		.dst_pitch = s->yc->pitch,
		.groups = g1 - g0,
		.tbl = s->tbl_exp,
		.src_last = src + ((g1 - g0) * MPX_PERIOD_DEC - 1u) * MPX_DEC_PITCH,
	};
	return MPX_STILL_LEN;
}

/* grid rows [gy0, gy1) of the whole 4x image; Handheld-4 and Arcade-32 write the stats too */
static uint32_t mpx_fill_look(struct mpx_still *s, uint32_t gy0, uint32_t gy1)
{
	struct mpx_look_param *p = &s->blk.look;

	*p = (struct mpx_look_param){
		.magic = MPX_LOOK_MAGIC,
		.src = s->dec,
		.dst = s->out,
		.src_pitch = MPX_DEC_PITCH,
		.dst_pitch = MPX_DEC_PITCH,
	};
	mpx_pack_look(&p->look, s->look, &s->params, MPX_GRID_W, MPX_GRID_H, gy0, gy1);
	if (s->look != MPX_CRISP) {
		p->stats = s->stats;
		p->stats_pitch = MPX_STATS_PITCH;
	}
	return MPX_LOOK_LEN;
}

static int mpx_job(const struct mpx_still *s, const struct fenykl_dsp_kernel *k, uint32_t len)
{
	volatile uint32_t *blk = FENYKL_UNCACHED(mpx_param_blk);
	const uint32_t *w = (const uint32_t *)&s->blk;

	for (unsigned int i = 0; i < len / 4u; i++)
		blk[i] = w[i];
	return fenykl_dsp_run(k, mpx_param_blk, mpx_reply_blk, len);
}

/* The stage's kernel, then its jobs; 0 or the first error. */
static int mpx_run_plan(struct mpx_still *s, const struct mpx_plan *pl)
{
	const struct fenykl_dsp_kernel *k =
		mpx_kernels[pl->kernel == MPX_K_LOOK ? MPX_K_LOOK + s->look - 1 : pl->kernel];
	int r = fenykl_dsp_load(k);

	for (uint32_t u0 = 0; !r && u0 < pl->units; u0 += pl->per_job) {
		uint32_t u1 = u0 + pl->per_job < pl->units ? u0 + pl->per_job : pl->units;

		if (mpx_us(s->t0) >= MPX_STILL_CAP_US)
			return MPX_E_CAP;
		r = mpx_job(s, k, pl->fill(s, u0, u1));
	}
	return r;
}

/* The still kernels' tables into scratch (uncached), where the DSP reads them. */
static void mpx_put_tables(const struct mpx_still *s)
{
	const uint32_t dst[MPX_TABLES] = { s->tbl_dec, s->tbl_exp };

	for (unsigned int t = 0; t < MPX_TABLES; t++) {
		volatile uint8_t *d = (volatile uint8_t *)dst[t];

		for (uint32_t i = 0; i < mpx_tables[t].len; i++)
			d[i] = mpx_tables[t].data[i];
	}
}

static int mpx_params(struct mpx_still *s)
{
	const uint8_t *st = (const uint8_t *)s->stats;
	int r = 0;

	if (s->look == MPX_HANDHELD4)
		r = mpx_cpu_handheld4(st, MPX_GRID_W, MPX_GRID_H, MPX_STATS_PITCH, &s->work,
				      &s->params);
	else if (s->look == MPX_ARCADE32)
		r = mpx_cpu_arcade32(st, MPX_GRID_W, MPX_GRID_H, MPX_STATS_PITCH, &s->work,
				     &s->params);
	return r ? MPX_E_PARAMS : 0;
}

/* Waits up to MPX_READY_MS for the DSP (the stage's hold, an arm in progress). */
static int mpx_ready(void)
{
	struct fenykl_dsp_stats ds;

	for (unsigned int i = 0; i < MPX_READY_MS && !fenykl_dsp_ready(); i++) {
		fenykl_dsp_get_stats(&ds);
		if (ds.off)
			return FENYKL_DSP_EOFF;
		fenykl_task_sleep(1);
	}
	if (fenykl_dsp_ready())
		return 0;
	fenykl_log_warn(&mpx_log, "still: DSP not ready in %u ms", MPX_READY_MS);
	return MPX_E_READY;
}

static const struct mpx_plan mpx_plans[MPX_S_N] = {
	[MPX_S_DECIMATE] = { MPX_K_DECIMATE, MPX_DEC_JOB_GROUPS, MPX_GROUPS, mpx_fill_decimate },
	[MPX_S_STATS] = { MPX_K_LOOK, MPX_GRID_H, MPX_GRID_H, mpx_fill_look },
	[MPX_S_LOOK] = { MPX_K_LOOK, MPX_GRID_H, MPX_GRID_H, mpx_fill_look },
	[MPX_S_EXPAND] = { MPX_K_EXPAND, MPX_EXP_JOB_GROUPS, MPX_GROUPS, mpx_fill_expand },
};

static int mpx_stage(struct mpx_still *s, enum mpx_stage st)
{
	int r;

	switch (st) {
	case MPX_S_READY:
		mpx_put_tables(s);
		r = mpx_ready();
		/* the arm point of the image: the admission once per pass, not per load */
		return r ? r : fenykl_dsp_verify();
	case MPX_S_STATS:
		if (s->look == MPX_CRISP)
			return 0;
		mpx_default_params(&s->params);
		return mpx_run_plan(s, &mpx_plans[st]);
	case MPX_S_PARAMS:
		return mpx_params(s);
	default:
		return mpx_run_plan(s, &mpx_plans[st]);
	}
}

static const char *const mpx_stage_names[MPX_S_N] = {
	"ready", "decimate", "stats", "params", "look", "expand",
};

/* The stages in order; 0, else the error and *st the failed stage. */
static int mpx_pass(struct mpx_still *s, unsigned int *st)
{
	const struct fenykl_still_yc *yc = s->yc;

	*st = MPX_S_READY;
	if (s->look < MPX_CRISP || s->look > MPX_HANDHELD4 || yc->w != MPX_STILL_W ||
	    yc->h != MPX_STILL_H || yc->pitch != MPX_STILL_PITCH || yc->scratch_size < MPX_SCR_SIZE ||
	    (yc->base & 63u))
		return MPX_E_SIZE;
	for (; *st < MPX_S_N; ++*st) {
		int r = mpx_stage(s, (enum mpx_stage)*st);

		if (r)
			return r;
	}
	return 0;
}

int mpx_still_run(enum mpx_look look, const struct fenykl_still_yc *yc)
{
	struct mpx_still_stats *ss = &mpx_still_stats;
	struct mpx_still *s = &mpx_st;
	unsigned int st;
	int r;

	s->look = look;
	s->yc = yc;
	s->t0 = FENYKL_TIMER_NOW();
	s->stats = yc->scratch + MPX_SCR_STATS;
	s->dec = yc->scratch + MPX_SCR_DEC;
	s->out = yc->scratch + MPX_SCR_OUT;
	s->tbl_dec = yc->scratch + MPX_SCR_TBL_DEC;
	s->tbl_exp = yc->scratch + MPX_SCR_TBL_EXP;
	ss->runs++;
	mpxlv_shot_begin(MPX_SHOT_STILL);
	r = mpx_pass(s, &st);
	mpxlv_shot_end(MPX_SHOT_STILL);
	if (!r) {
		ss->done++;
		fenykl_log_info(&mpx_log, "still look %d: %u ms", look, mpx_us(s->t0) / 1000u);
		return 0;
	}
	ss->failed++;
	ss->last_err = r;
	ss->last_stage = st;
	fenykl_log_err(&mpx_log, "still: %s %d after %u ms: stock still", mpx_stage_names[st], r,
		       mpx_us(s->t0) / 1000u);
	return r;
}

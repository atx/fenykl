/* The pixel-art still pass (sdk/projects/main/main_pixel_still.c with main_pixel_cpu.c and
   main_pixel_kernels.c) in the GDB simulator, with fw.S and ../hooks_em10ii/sim_start.S. The DSP
   module is a stub that records every kernel load and every job's parameter block, writes the
   reference's stats side output (lv_640x480 vectors of tests/data/pixelart, compiled in by
   tests/test_pixelart.py) where a stats pass names it, advances the timer per job and fails a
   chosen job. plugin_main sets sim_exit_code to the failure bit mask (0 = pass):
     1   Handheld-4: one image verify, kernels decimate, look, look, expand; 12 + 1 + 1 + 6
         jobs; the second look pass carries the reference's look block (lo, gain, palette)
     2   Arcade-32: the same plan; the reference's palette
     4   Crisp: no stats pass, 12 + 1 + 6 jobs, header-only look blocks, no stats address
     8   every job's block and length (look 1 KiB, decimate / expand 256 B): magic, sources,
         destinations, pitches, groups, tables, expand's last source row; stages chained through
         scratch (decimate -> look -> expand), stats, tables and images apart and inside the
         scratch, the tables copied there, the expansion covering the YC group by group;
         the still part of the shot only during the pass
     16  a DSP error in each stage (decimate, stats, look, expand; ETIMEOUT, ENOTRUN, EWEDGE) and a
         refused load: that error returned at once, no further job, the stats counters
     32  the time cap: MPX_E_CAP before the job that would start past it
     64  the still part of the shot begun (mpxlv_shot_begin, the stage's disarm) before the DSP is
         polled; DSP off: EOFF without a load; a short busy wait passes, so does one for an arm
         the pass preempted (a 170 ms load and the 40 ms hold), one past MPX_READY_MS is
         MPX_E_READY; a failed verify (its rebuild) EINVAL without a load
     128 a YC other than LN 4:3, or too little scratch: MPX_E_SIZE, no load, no job */
#include "../../../sdk/projects/main/main_pixel.h"

#define T_YC 0xA8000000u		/* never read or written: the DSP is a stub */
#define T_SCRATCH 0xA9E60000u		/* in the alias region of the test */
#define T_SCRATCH_SIZE 0x1EFB851u
#define T_JOBS_MAX 32u
#define T_LOADS_MAX 8u
#define T_TIMER 0x98900074u

extern const uint8_t t_stats_hh[], t_block_hh[], t_stats_ar[], t_block_ar[];

uint32_t sim_exit_code = 99;

struct t_state {
	uint32_t now;			/* us */
	uint32_t job_us;		/* per job */
	unsigned int fail_job;		/* 1-based job that returns fail_status, 0 none */
	int fail_status;
	unsigned int fail_load;		/* 1-based load that fails, 0 none */
	bool fail_verify;		/* the verify's rebuild fails */
	int32_t off;
	unsigned int busy_polls;	/* fenykl_dsp_ready false this many times */
	unsigned int sleeps, loads, jobs, verifies;
	unsigned int shots, early_polls;	/* mpxlv_shot_begin calls, DSP polls before the first */
	bool shot_busy;			/* the still part begun at the shot */
	bool loaded;			/* the last load succeeded */
	const struct fenykl_dsp_kernel *loaded_k;
	bool busy_seen_outside, busy_seen_inside;
	int load_k[T_LOADS_MAX];
	int job_k[T_JOBS_MAX];		/* the kernel loaded at the job */
	uint32_t len[T_JOBS_MAX];
	union {
		struct mpx_look_param look;
		struct mpx_still_param still;
	} job[T_JOBS_MAX];
};

static struct t_state t;
static bool t_in_pass;			/* the still part of the shot begun, not ended */

static void t_set_time(uint32_t us)
{
	t.now = us;
	*(volatile uint32_t *)T_TIMER = FENYKL_TIMER_MASK - (us & FENYKL_TIMER_MASK);
}

uint32_t c_psw_get(void)
{
	return 0x0F00u;
}

void c_irq_disable_all(void)
{
}

void c_irq_mask_restore(void)
{
}

int c_OlyTaskSleep(void)
{
	t.sleeps++;
	t_set_time(t.now + 1000u);
	return 0;
}

/* --- the DSP module stub --- */

int fenykl_dsp_load(const struct fenykl_dsp_kernel *k)
{
	int id = -1;

	for (unsigned int i = 0; i < MPX_K_N; i++)
		if (k == mpx_kernels[i])
			id = (int)i;
	if (t.loads < T_LOADS_MAX)
		t.load_k[t.loads] = id;
	t.loaded = ++t.loads != t.fail_load;
	t.loaded_k = k;
	return t.loaded ? FENYKL_DSP_OK : FENYKL_DSP_EINVAL;
}

int fenykl_dsp_verify(void)
{
	t.verifies++;
	return t.fail_verify ? FENYKL_DSP_EINVAL : FENYKL_DSP_OK;
}

/* The rows [gy0, gy1) of the reference's stats where the block names them. */
static void t_write_stats(const struct mpx_look_param *p)
{
	unsigned int n = p->look.look == MPX_ARCADE32 ? 3u * MPX_GRID_W : MPX_GRID_W;
	const uint8_t *src = p->look.look == MPX_ARCADE32 ? t_stats_ar : t_stats_hh;
	uint8_t *dst = (uint8_t *)p->stats;

	for (uint32_t y = p->look.gy0; y < p->look.gy1; y++)
		for (uint32_t x = 0; x < p->stats_pitch; x++)
			dst[y * p->stats_pitch + x] = x < n ? src[y * n + x] : 0;
}

int fenykl_dsp_run(const struct fenykl_dsp_kernel *k, const void *param, void *reply, uint32_t len)
{
	const uint8_t *blk = FENYKL_UNCACHED(param);
	unsigned int j = t.jobs++;

	if (t_in_pass)
		t.busy_seen_inside = true;
	if (!t.loaded || k != t.loaded_k || (len != MPX_LOOK_LEN && len != MPX_STILL_LEN) ||
	    ((uint32_t)param & 63u) ||
	    ((uint32_t)reply & 63u) || j >= T_JOBS_MAX)
		return 99;
	t.len[j] = len;
	for (uint32_t i = 0; i < len; i++)
		((uint8_t *)&t.job[j])[i] = blk[i];
	t.job_k[j] = t.loads ? t.load_k[t.loads - 1u] : -1;
	t_set_time(t.now + t.job_us);
	if (t.jobs == t.fail_job)
		return t.fail_status;
	if (len == MPX_LOOK_LEN && t.job[j].look.stats)
		t_write_stats(&t.job[j].look);
	return FENYKL_DSP_OK;
}

void mpxlv_shot_begin(enum mpx_shot_part part)
{
	t.shots++;
	t_in_pass = part == MPX_SHOT_STILL;
	t.shot_busy = t_in_pass;
}

void mpxlv_shot_end(enum mpx_shot_part part)
{
	if (part == MPX_SHOT_STILL)
		t_in_pass = false;
}

bool fenykl_dsp_ready(void)
{
	if (!t.shots)
		t.early_polls++;
	if (t.busy_polls) {
		t.busy_polls--;
		return false;
	}
	return !t.off;
}

void fenykl_dsp_get_stats(struct fenykl_dsp_stats *out)
{
	*out = (struct fenykl_dsp_stats){ .off = t.off };
}

/* --- checks --- */

static const struct fenykl_still_yc t_yc = {
	.base = T_YC,
	.pitch = MPX_STILL_PITCH,
	.w = MPX_STILL_W,
	.h = MPX_STILL_H,
	.job = 0x61000000u,
	.scratch = T_SCRATCH,
	.scratch_size = T_SCRATCH_SIZE,
};

static void t_reset(void)
{
	t = (struct t_state){ .job_us = 2000u };
	t_set_time(5000000u);
	/* stale stats and tables from an earlier pass must not count */
	for (uint32_t i = 0; i < MPX_STATS_MAX + 2u * MPX_TABLE_MAX; i++)
		((volatile uint8_t *)T_SCRATCH)[i] = 0xEE;
}

static bool t_inside(uint32_t a, uint32_t size)
{
	return a >= T_SCRATCH && size <= T_SCRATCH_SIZE && a - T_SCRATCH <= T_SCRATCH_SIZE - size;
}

static bool t_apart(uint32_t a, uint32_t na, uint32_t b, uint32_t nb)
{
	return a + na <= b || b + nb <= a;
}

static bool t_zero(const void *p, unsigned int n)
{
	const uint8_t *b = p;

	for (unsigned int i = 0; i < n; i++)
		if (b[i])
			return false;
	return true;
}

static bool t_table_ok(uint32_t a, unsigned int t)
{
	for (uint32_t i = 0; i < mpx_tables[t].len; i++)
		if (((const volatile uint8_t *)a)[i] != mpx_tables[t].data[i])
			return false;
	return a % 64u == 0;
}

/* The blocks and the stage chain of a whole pass of look (jobs in t.job), see bit 8. */
static bool t_jobs_ok(enum mpx_look look)
{
	const uint32_t dec_size = MPX_DEC_PITCH * MPX_DEC_H, st_size = MPX_STATS_PITCH * MPX_GRID_H;
	unsigned int passes = look == MPX_CRISP ? 1u : 2u, j = 0;
	uint32_t dec = t.job[0].still.dst, out = t.job[12].look.dst, stats = 0;
	uint32_t tdec = t.job[0].still.tbl, texp;

	if (t.jobs != 12u + passes + 6u)
		return false;
	texp = t.job[12u + passes].still.tbl;
	for (; j < 12u; j++) {
		const struct mpx_still_param *p = &t.job[j].still;

		if (t.job_k[j] != MPX_K_DECIMATE || t.len[j] != MPX_STILL_LEN ||
		    p->magic != MPX_DECIMATE_MAGIC || p->src != T_YC + j * 8u * 36u * MPX_STILL_PITCH ||
		    p->src_pitch != MPX_STILL_PITCH || p->dst != dec + j * 8u * 5u * MPX_DEC_PITCH ||
		    p->dst_pitch != MPX_DEC_PITCH || p->groups != 8u || p->tbl != tdec || p->src_last ||
		    !t_zero(p->rsv, sizeof(p->rsv)))
			return false;
	}
	for (unsigned int pass = 0; pass < passes; pass++, j++) {
		const struct mpx_look_param *p = &t.job[j].look;

		if (t.job_k[j] != (int)(MPX_K_LOOK + look - 1) || t.len[j] != MPX_LOOK_LEN ||
		    p->magic != MPX_LOOK_MAGIC || p->look.look != look ||
		    p->look.grid_w != MPX_GRID_W || p->look.grid_h != MPX_GRID_H || p->look.gy0 ||
		    p->look.gy1 != MPX_GRID_H || p->src != dec || p->src_pitch != MPX_DEC_PITCH ||
		    p->dst != out || p->dst_pitch != MPX_DEC_PITCH || !t_zero(p->rsv, sizeof(p->rsv)))
			return false;
		if (look == MPX_CRISP ? p->stats || p->stats_pitch :
					!p->stats || p->stats_pitch != MPX_STATS_PITCH ||
						(stats && p->stats != stats))
			return false;
		stats = p->stats;
	}
	for (unsigned int i = 0; i < 6u; i++, j++) {
		const struct mpx_still_param *p = &t.job[j].still;
		uint32_t src = out + i * 16u * 5u * MPX_DEC_PITCH;

		if (t.job_k[j] != MPX_K_EXPAND || t.len[j] != MPX_STILL_LEN ||
		    p->magic != MPX_EXPAND_MAGIC || p->src != src || p->src_pitch != MPX_DEC_PITCH ||
		    p->dst != T_YC + i * 16u * 36u * MPX_STILL_PITCH ||
		    p->dst_pitch != MPX_STILL_PITCH || p->groups != 16u || p->tbl != texp ||
		    p->src_last != src + (16u * 5u - 1u) * MPX_DEC_PITCH ||
		    !t_zero(p->rsv, sizeof(p->rsv)))
			return false;
	}
	if (!t_inside(dec, dec_size) || !t_inside(out, dec_size) ||
	    !t_apart(dec, dec_size, out, dec_size) || !t_table_ok(tdec, MPX_T_DECIMATE) ||
	    !t_table_ok(texp, MPX_T_EXPAND) || !t_inside(tdec, MPX_TABLE_MAX) ||
	    !t_inside(texp, MPX_TABLE_MAX) || !t_apart(tdec, MPX_TABLE_MAX, texp, MPX_TABLE_MAX) ||
	    !t_apart(tdec, MPX_TABLE_MAX, dec, dec_size) || !t_apart(texp, MPX_TABLE_MAX, dec, dec_size))
		return false;
	if (stats && (!t_inside(stats, st_size) || !t_apart(stats, st_size, dec, dec_size) ||
		      !t_apart(stats, st_size, out, dec_size) ||
		      !t_apart(stats, st_size, tdec, MPX_TABLE_MAX) ||
		      !t_apart(stats, st_size, texp, MPX_TABLE_MAX)))
		return false;
	return true;
}

/* The loads of a whole pass: decimate, the look kernel once per look stage, expand. */
static bool t_loads_ok(enum mpx_look look)
{
	int lk = (int)(MPX_K_LOOK + look - 1);

	if (look == MPX_CRISP)
		return t.loads == 3u && t.load_k[0] == MPX_K_DECIMATE && t.load_k[1] == lk &&
		       t.load_k[2] == MPX_K_EXPAND;
	return t.loads == 4u && t.load_k[0] == MPX_K_DECIMATE && t.load_k[1] == lk &&
	       t.load_k[2] == lk && t.load_k[3] == MPX_K_EXPAND;
}

/* The final look jobs' look blocks against the reference's whole-frame block (gy0/gy1 aside). */
static bool t_params_ok(const uint8_t *ref, unsigned int first, unsigned int n)
{
	for (unsigned int i = 0; i < n; i++) {
		struct mpx_look_block b = t.job[first + i].look.look;

		b.gy0 = 0;
		b.gy1 = MPX_GRID_H;
		if (memcmp(&b, ref, sizeof(b)))
			return false;
	}
	return true;
}

static uint32_t t_look(enum mpx_look look, const uint8_t *ref)
{
	struct mpx_still_stats s0 = mpx_still_stats;
	unsigned int first = 13u, n = 1u;
	uint32_t bit = look == MPX_HANDHELD4 ? 1u : look == MPX_ARCADE32 ? 2u : 4u, fail = 0;

	t_reset();
	if (mpx_still_run(look, &t_yc) || !t_loads_ok(look) || t.verifies != 1u)
		return bit;
	if (!t_jobs_ok(look))
		fail |= 8u;
	if (ref && !t_params_ok(ref, first, n))
		fail |= bit;
	if (!ref) {
		const struct mpx_look_block *b = &t.job[12].look.look;

		if (!t_zero(&b->lo, sizeof(*b) - offsetof(struct mpx_look_block, lo)))
			fail |= bit;
	}
	if (mpx_still_stats.runs != s0.runs + 1u || mpx_still_stats.done != s0.done + 1u ||
	    mpx_still_stats.failed != s0.failed)
		fail |= bit;
	if (!t.busy_seen_inside || t_in_pass)
		fail |= 8u;
	return fail;
}

struct t_fail {
	enum mpx_look look;
	unsigned int job, load;	/* 1-based, 0 none */
	int status;
	enum mpx_stage stage;
};

/* Arcade-32 jobs: 1..12 decimate, 13 stats, 14 look, 15..20 expand; Crisp 13 look;
   Handheld-4 loads: 1 decimate, 4 expand (after 14 jobs). */
static const struct t_fail t_fails[] = {
	{ MPX_ARCADE32, 3, 0, FENYKL_DSP_ETIMEOUT, MPX_S_DECIMATE },
	{ MPX_ARCADE32, 13, 0, FENYKL_DSP_ENOTRUN, MPX_S_STATS },
	{ MPX_ARCADE32, 14, 0, FENYKL_DSP_EWEDGE, MPX_S_LOOK },
	{ MPX_ARCADE32, 20, 0, FENYKL_DSP_ETIMEOUT, MPX_S_EXPAND },
	{ MPX_CRISP, 13, 0, FENYKL_DSP_EQUEUE, MPX_S_LOOK },
	{ MPX_HANDHELD4, 0, 4, FENYKL_DSP_EINVAL, MPX_S_EXPAND },
	{ MPX_HANDHELD4, 0, 1, FENYKL_DSP_EINVAL, MPX_S_DECIMATE },
};

static uint32_t t_errors(void)
{
	for (unsigned int i = 0; i < sizeof(t_fails) / sizeof(t_fails[0]); i++) {
		const struct t_fail *f = &t_fails[i];
		struct mpx_still_stats s0 = mpx_still_stats;
		int r;

		t_reset();
		t.fail_job = f->job;
		t.fail_status = f->status;
		t.fail_load = f->load;
		r = mpx_still_run(f->look, &t_yc);
		if (r != f->status || (f->job && t.jobs != f->job) ||
		    (f->load && (t.loads != f->load || t.jobs != (f->load == 1u ? 0u : 14u))))
			return 16;
		if (mpx_still_stats.failed != s0.failed + 1u || mpx_still_stats.done != s0.done ||
		    mpx_still_stats.last_err != f->status || mpx_still_stats.last_stage != f->stage ||
		    t_in_pass)
			return 16;
	}
	return 0;
}

static uint32_t t_cap(void)
{
	int r;

	t_reset();
	t.job_us = 400000u;	/* the fourth job would start at 1.2 s */
	r = mpx_still_run(MPX_HANDHELD4, &t_yc);
	if (r != MPX_E_CAP || t.jobs != 3u || mpx_still_stats.last_stage != MPX_S_DECIMATE)
		return 32;
	return 0;
}

static uint32_t t_ready(void)
{
	t_reset();
	t.off = FENYKL_DSP_ETIMEOUT;
	if (mpx_still_run(MPX_CRISP, &t_yc) != FENYKL_DSP_EOFF || t.loads || t.jobs ||
	    mpx_still_stats.last_stage != MPX_S_READY)
		return 64;
	t_reset();
	t.busy_polls = 3;
	if (mpx_still_run(MPX_CRISP, &t_yc) || t.sleeps != 3u || t.jobs != 19u)
		return 64;
	if (t.shots != 1u || !t.shot_busy || t.early_polls)
		return 64;
	t_reset();
	t.busy_polls = 210;
	if (mpx_still_run(MPX_CRISP, &t_yc) || t.sleeps != 210u || t.jobs != 19u)
		return 64;
	t_reset();
	t.busy_polls = 1000;
	if (mpx_still_run(MPX_CRISP, &t_yc) != MPX_E_READY || t.sleeps != MPX_READY_MS || t.loads)
		return 64;
	t_reset();
	t.fail_verify = true;
	if (mpx_still_run(MPX_CRISP, &t_yc) != FENYKL_DSP_EINVAL || t.loads || t.jobs ||
	    mpx_still_stats.last_stage != MPX_S_READY)
		return 64;
	return 0;
}

static uint32_t t_size(void)
{
	static const struct {
		uint32_t w, h, pitch, scratch_size;
	} bad[] = {
		{ 4000, 3000, 8000, T_SCRATCH_SIZE },
		{ MPX_STILL_W, 3072, MPX_STILL_PITCH, T_SCRATCH_SIZE },
		{ MPX_STILL_W, MPX_STILL_H, MPX_STILL_PITCH + 64u, T_SCRATCH_SIZE },
		{ MPX_STILL_W, MPX_STILL_H, MPX_STILL_PITCH, 0x100000u },
	};

	for (unsigned int i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		struct fenykl_still_yc yc = t_yc;

		yc.w = bad[i].w;
		yc.h = bad[i].h;
		yc.pitch = bad[i].pitch;
		yc.scratch_size = bad[i].scratch_size;
		t_reset();
		if (mpx_still_run(MPX_HANDHELD4, &yc) != MPX_E_SIZE || t.loads || t.jobs ||
		    t.sleeps || t_in_pass)
			return 128;
	}
	return 0;
}

void plugin_main(uint32_t load_base, uint32_t image_size)
{
	uint32_t fail = 0;

	(void)load_base;
	(void)image_size;
	if (t_in_pass)
		fail |= 8u;
	fail |= t_look(MPX_HANDHELD4, t_block_hh);
	fail |= t_look(MPX_ARCADE32, t_block_ar);
	fail |= t_look(MPX_CRISP, NULL);
	fail |= t_errors();
	fail |= t_cap();
	fail |= t_ready();
	fail |= t_size();
	sim_exit_code = fail;
}

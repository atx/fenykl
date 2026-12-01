/* The pixel-art Rec View (sdk/projects/main/main_pixel_recview.c with main_pixel_cpu.c) in the GDB
   simulator, with fw.S and ../hooks_em10ii/sim_start.S. The DSP module, the Picture Mode entry and
   the preview's parameters are stubs; the output device is the firmware word. plugin_main sets sim_exit_code to the
   failure bit mask (0 = pass):
     1   the gate: option off, no entry, not the LCD, another size, pitch or alignment: each its
         reason; a 640 x 480 LCD view with an entry passes
     2   Handheld-4: the view part of the shot begun (mpxlv_shot_begin, the stage's disarm)
         before the DSP is polled, ended after the view; one load of its kernel, one job in place (src == dst == the view, its pitch,
         grid rows 0..120 of 160 x 120), the preview's lo / gain, the stats to a 64-byte aligned
         row at pitch 0; Crisp: no stats; no entry and the EVF skip without a load
     4   the DSP held: a still pass (no wait, no load), a short busy wait passes, so does one for
         an arm the view preempted (a 170 ms load and the 40 ms hold); one past MPXRV_WAIT_MS and
         DSP off skip after at most MPXRV_WAIT_MS sleeps, a refused load, the time cap and a
         refused submit skip without a job; all return 0 and count their reason
     8   a job error: ETIMEOUT returned (< 0: developed again); EWEDGE waited to the bound and
         ENOTRUN keep the view (0); all counted as failed; the job's end only from its own
         callback and fenykl_dsp_check, never fenykl_dsp_run / wait */
#include "../../../sdk/projects/main/main_pixel.h"
#include "../../../sdk/projects/main/main_pixel_recview.h"
#include <hud.h>

#define T_VIEW 0xA1C00050u		/* never read or written: the DSP is a stub */
#define T_PITCH 3840u
#define T_TIMER 0x98900074u

uint32_t sim_exit_code = 99;

/* What main_pixel_still.c, main_pixel_kernels.c and main_pixel_lv.c define. */
FENYKL_LOG_MODULE(mpx_log, "pixel", FENYKL_LOG_INFO);
int32_t main_pixel_recview = 1;
static const struct fenykl_dsp_kernel t_kernels[MPX_K_N];
const struct fenykl_dsp_kernel *const mpx_kernels[MPX_K_N] = {
	&t_kernels[0], &t_kernels[1], &t_kernels[2], &t_kernels[3], &t_kernels[4],
};

static struct {
	uint32_t now;
	int entry;
	unsigned int busy_polls;	/* fenykl_dsp_ready false this many times */
	int32_t off;
	int load_status, job_status, submit_status;
	bool wedge;
	unsigned int checks, done_checks, runs;
	fenykl_dsp_done_fn done;
	void *ctx;
	uint32_t load_us;
	unsigned int sleeps, loads, jobs;
	unsigned int shots, early_polls;	/* mpxlv_shot_begin calls, DSP polls before the first */
	bool shot_busy;			/* the view part begun at the shot */
	bool in_view;			/* the view part begun, not ended */
	bool still;			/* a still pass runs */
	const struct fenykl_dsp_kernel *load_k, *job_k;
	uint32_t len;
	struct mpx_look_param job;
} t;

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

enum mpx_look mpx_look_current(void)
{
	return (enum mpx_look)(t.entry + 1);
}

void mpxlv_shot_begin(enum mpx_shot_part part)
{
	t.shots++;
	t.in_view = part == MPX_SHOT_VIEW;
	t.shot_busy = t.in_view;
}

void mpxlv_shot_end(enum mpx_shot_part part)
{
	if (part == MPX_SHOT_VIEW)
		t.in_view = false;
}

bool mpxlv_still_runs(void)
{
	return t.still;
}

void mpxlv_view_params(enum mpx_look look, struct mpx_look_params *p)
{
	(void)look;
	mpx_default_params(p);
	p->lo = 7;
	p->gain = 900;
}

int fenykl_dsp_load(const struct fenykl_dsp_kernel *k)
{
	t.loads++;
	t.load_k = k;
	t_set_time(t.now + t.load_us);
	return t.load_status;
}

int fenykl_dsp_submit(const struct fenykl_dsp_kernel *k, const void *param, void *reply,
		      uint32_t len, fenykl_dsp_done_fn done, void *ctx)
{
	const uint8_t *blk = FENYKL_UNCACHED(param);

	t.jobs++;
	t.job_k = k;
	t.len = len;
	if (((uint32_t)param & 63u) || ((uint32_t)reply & 63u) || len != MPX_LOOK_LEN || !done)
		return 99;
	if (t.submit_status)
		return t.submit_status;
	for (uint32_t i = 0; i < len; i++)
		((uint8_t *)&t.job)[i] = blk[i];
	t.done = done;
	t.ctx = ctx;
	return FENYKL_DSP_OK;
}

/* The job's callback after done_checks overdue checks; EWEDGE instead with wedge. */
int fenykl_dsp_check(void)
{
	t.checks++;
	if (!t.done)
		return FENYKL_DSP_OK;
	if (t.wedge)
		return t.checks > t.done_checks ? FENYKL_DSP_EWEDGE : FENYKL_DSP_EBUSY;
	if (t.checks < t.done_checks)
		return FENYKL_DSP_EBUSY;
	t.done(t.ctx, t.job_status);
	t.done = NULL;
	return FENYKL_DSP_OK;
}

int fenykl_dsp_run(const struct fenykl_dsp_kernel *k, const void *param, void *reply, uint32_t len)
{
	(void)k;
	(void)param;
	(void)reply;
	(void)len;
	t.runs++;
	return 99;
}

int fenykl_dsp_wait(void)
{
	t.runs++;
	return 99;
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

static const struct fenykl_still_yc t_view = {
	.base = T_VIEW, .pitch = T_PITCH, .w = 640, .h = 480, .job = 0x6171FF60u,
};

static void t_reset(int entry)
{
	t.entry = entry;
	fenykl_wr32(FW_DISP_DEVICE, 1);		/* the rear LCD */
	t.busy_polls = 0;
	t.off = 0;
	t.load_status = 0;
	t.job_status = 0;
	t.submit_status = 0;
	t.wedge = false;
	t.checks = t.runs = 0;
	t.done_checks = 3;
	t.done = NULL;
	t.load_us = 0;
	t.sleeps = t.loads = t.jobs = 0;
	t.shots = t.early_polls = 0;
	t.shot_busy = false;
	t.load_k = t.job_k = NULL;
	t.still = false;
	main_pixel_recview = 1;
	mpxrv_stats = (struct mpxrv_stats){ 0 };
}

static uint32_t t_gate(void)
{
	struct fenykl_still_yc v = t_view;

	if (mpxrv_gate(false, MPX_CRISP, true, &v) != MPXRV_SK_OFF ||
	    mpxrv_gate(true, MPX_LOOK_NONE, true, &v) != MPXRV_SK_ENTRY ||
	    mpxrv_gate(true, MPX_CRISP, false, &v) != MPXRV_SK_DEVICE ||
	    mpxrv_gate(true, MPX_HANDHELD4, true, &v) != MPXRV_SKIPS)
		return 1;
	v.w = 720;
	if (mpxrv_gate(true, MPX_CRISP, true, &v) != MPXRV_SK_SIZE)
		return 1;
	v = t_view;
	v.h = 360;
	if (mpxrv_gate(true, MPX_CRISP, true, &v) != MPXRV_SK_SIZE)
		return 1;
	v = t_view;
	v.pitch = 1288;
	if (mpxrv_gate(true, MPX_CRISP, true, &v) != MPXRV_SK_SIZE)
		return 1;
	v = t_view;
	v.pitch = 1264;
	if (mpxrv_gate(true, MPX_CRISP, true, &v) != MPXRV_SK_SIZE)
		return 1;
	v = t_view;
	v.base += 8;
	if (mpxrv_gate(true, MPX_CRISP, true, &v) != MPXRV_SK_SIZE)
		return 1;
	return 0;
}

static uint32_t t_job(void)
{
	const struct mpx_look_param *p = &t.job;

	t_reset(2);
	if (mpxrv_view(&t_view) || t.loads != 1 || t.jobs != 1 || t.runs || t.checks != 3 ||
	    t.sleeps != 3 ||
	    t.load_k != mpx_kernels[MPX_K_LOOK + 2] || t.job_k != t.load_k ||
	    mpxrv_stats.done != 1)
		return 2;
	if (t.shots != 1 || !t.shot_busy || t.early_polls || t.in_view)
		return 2;
	if (p->magic != MPX_LOOK_MAGIC || p->src != T_VIEW || p->dst != T_VIEW ||
	    p->src_pitch != T_PITCH || p->dst_pitch != T_PITCH || p->look.look != MPX_HANDHELD4 ||
	    p->look.grid_w != MPX_GRID_W || p->look.grid_h != MPX_GRID_H || p->look.gy0 != 0 ||
	    p->look.gy1 != MPX_GRID_H || p->look.lo != 7 || p->look.gain != 900 || !p->stats ||
	    (p->stats & 63u) || p->stats_pitch != 0 || (p->stats >> 29) != 5u)
		return 2;
	t_reset(0);
	if (mpxrv_view(&t_view) || t.jobs != 1 || t.job.look.look != MPX_CRISP || t.job.stats ||
	    t.load_k != mpx_kernels[MPX_K_LOOK])
		return 2;
	t_reset(-1);
	if (mpxrv_view(&t_view) || t.loads || t.jobs || mpxrv_stats.skips[MPXRV_SK_ENTRY] != 1)
		return 2;
	t_reset(2);
	fenykl_wr32(FW_DISP_DEVICE, 6);		/* the EVF */
	if (mpxrv_view(&t_view) || t.loads || t.jobs || mpxrv_stats.skips[MPXRV_SK_DEVICE] != 1)
		return 2;
	return 0;
}

/* One view expected to be skipped for why, with at most max_sleeps sleeps and no job. */
static bool t_skipped(enum mpxrv_skip why, unsigned int loads, unsigned int max_sleeps)
{
	return !mpxrv_view(&t_view) && !t.jobs && t.loads == loads && t.sleeps <= max_sleeps &&
	       mpxrv_stats.skips[why] == 1 && !mpxrv_stats.done && !mpxrv_stats.failed;
}

static uint32_t t_held(void)
{
	t_reset(2);
	t.still = true;
	if (!t_skipped(MPXRV_SK_STILL, 0, 0))
		return 4;
	t_reset(2);
	t.busy_polls = 3;
	/* three for the DSP, three for the job's callback */
	if (mpxrv_view(&t_view) || t.jobs != 1 || t.sleeps != 6)
		return 4;
	t_reset(2);
	t.busy_polls = 210;
	if (mpxrv_view(&t_view) || t.jobs != 1 || t.sleeps != 213 || mpxrv_stats.done != 1)
		return 4;
	t_reset(2);
	t.busy_polls = MPXRV_WAIT_MS + 10u;
	if (!t_skipped(MPXRV_SK_DSP, 0, MPXRV_WAIT_MS) || t.in_view)
		return 4;
	t_reset(2);
	t.off = FENYKL_DSP_EWEDGE;
	if (!t_skipped(MPXRV_SK_DSP, 0, 0))
		return 4;
	t_reset(2);
	t.load_status = FENYKL_DSP_EBUSY;
	if (!t_skipped(MPXRV_SK_DSP, 1, 0) || mpxrv_stats.last_err != FENYKL_DSP_EBUSY)
		return 4;
	t_reset(2);
	t.load_us = MPXRV_CAP_US;
	if (!t_skipped(MPXRV_SK_CAP, 1, 0))
		return 4;
	/* a refused submit: nothing posted */
	t_reset(2);
	t.submit_status = FENYKL_DSP_EBUSY;
	if (mpxrv_view(&t_view) || t.jobs != 1 || mpxrv_stats.skips[MPXRV_SK_DSP] != 1 ||
	    mpxrv_stats.done || mpxrv_stats.failed)
		return 4;
	return 0;
}

static uint32_t t_error(void)
{
	t_reset(1);
	t.job_status = FENYKL_DSP_ETIMEOUT;
	if (mpxrv_view(&t_view) != FENYKL_DSP_ETIMEOUT || mpxrv_stats.failed != 1 ||
	    mpxrv_stats.done || mpxrv_stats.last_err != FENYKL_DSP_ETIMEOUT)
		return 8;
	/* overdue: waited to the bound, the view kept (the job may still write it) */
	t_reset(1);
	t.wedge = true;
	t.done_checks = 5;
	if (mpxrv_view(&t_view) || mpxrv_stats.failed != 1 || mpxrv_stats.done ||
	    mpxrv_stats.last_err != FENYKL_DSP_EWEDGE || t.checks != 6)
		return 8;
	/* ENOTRUN: the stock copy ran on our blocks, the view untouched */
	t_reset(1);
	t.job_status = FENYKL_DSP_ENOTRUN;
	if (mpxrv_view(&t_view) || mpxrv_stats.failed != 1 || mpxrv_stats.done)
		return 8;
	return 0;
}

void plugin_main(uint32_t load_base, uint32_t image_size)
{
	(void)load_base;
	(void)image_size;
	t_set_time(1000000u);
	sim_exit_code = t_gate() | t_job() | t_held() | t_error();
}

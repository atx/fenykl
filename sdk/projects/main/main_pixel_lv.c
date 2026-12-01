/*
 * main: the pixel-art live-view preview (main_pixel_lv.h, docs/pixelart.md 6), a controller of the
 * live-view DSP stage (lvc1.h).
 *
 * Plugin task, every main tick (50 ms, mpxlv_tick). The stage is armed with the current look's
 * program while every gate holds: the preview On with a pixel entry current, the DSP module up, no
 * shot, the live-view gate (lvfx) and the stage's MVR state (fenykl_lvc1_route). The arm arms the early-flip flag first and answers FENYKL_LVC1_WAIT until
 * it settled (reason busy, flag); after MPXLV_SETTLE_US of WAIT one warning with the settle's
 * state, disarm and the watchdog's 2 s pause. A failing gate disarms, every tick, so that lvc1
 * unarms the flag after its hold; each change of the reason logs one line. While armed:
 *   - the watchdog: the stage's setup count (one per frame) unchanged for 100 ms disarms, and the
 *     stage stays off for 2 s (live view stopped moving);
 *   - a lost run (a job past the cmd 0xE bound, lvc1.h): the stage starts no program until the
 *     next arm; disarm and the watchdog's 2 s pause. The arm after a second one within 10 s
 *     answers ELOST: off for the boot;
 *   - a look change disarms; each look has its own parameter block, so the arm of the new look
 *     answers EBUSY until the stage is idle, then arms;
 *   - Handheld-4 and Arcade-32: between two jobs (the last run's T flipped: its job ended) the look
 *     block's parameters are rewritten and the stats side output of that run is read from rows
 *     960.. of its T (T is not run again before the next setup but one); a run during the read
 *     is not checked for. Arcade-32's samples go to the palette task.
 * The shot: the still pass (REC_IMAGE, priority 55 as this task) and the Rec View (REC_VIEW, 25)
 * begin their part, which disarms the stage, and wait for the module (MPX_READY_MS). This task
 * arms only once no part runs and MPXLV_SHOT_US passed after the last end, and checks the shot
 * again after the arm: a part that preempted the arm (inside a kernel load) sees the stage
 * disarmed within its wait.
 */
#include "main.h"
#include "main_pixel.h"
#include "main_pixel_lv.h"
#include "main_pixel_recview.h"
#include <lvc1.h>
#include <lvfx.h>
#include <stddef.h>

#define MPXLV_PAL_PRIO 58		/* below the plugin task, REC_IMAGE and PER_WDT */
#define MPXLV_PAL_STACK 4096u
#define MPXLV_SHOT_TICKS (MPXLV_SHOT_US / 1000u / MAIN_TICK_MS)
#define MPXLV_SETTLE_TICKS (MPXLV_SETTLE_US / 1000u / MAIN_TICK_MS)
#define MPXLV_X 40u
#define MPXLV_W 640u
#define MPXLV_H 480u
#define MPXLV_CACHED(a) (((a) & 0x1FFFFFFFu) | 0x60000000u)

static const char *const mpxlv_why_names[MPXLV_WHYS] = {
	"armed", "off", "dsp", "shot", "live view", "route", "watchdog pause", "busy", "dead",
};

static FENYKL_CFG_GROUP(mpxlv_grp, "Pixel art", 6);
FENYKL_CFG_BOOL(main_pixel_preview, "main.pixel.preview", "Pixel preview", &mpxlv_grp, 1);
/* main_pixel_recview.c */
FENYKL_CFG_BOOL(main_pixel_recview, "main.pixel.recview", "Pixel Rec View", &mpxlv_grp, 1);

FENYKL_LOG_MODULE(mpxlv_log, "pxlv", FENYKL_LOG_INFO);
struct mpxlv_stats mpxlv_stats;

/* Arcade-32 before the first fit: DawnBringer 32, sorted by Y then Cb. */
static const uint8_t mpxlv_db32[3][MPX_PAL32] = {
	{ 1, 35, 51, 57, 69, 70, 73, 86, 86, 86, 89, 90, 100, 106, 112, 116, 117, 127, 129, 137,
	  140, 149, 150, 158, 169, 170, 175, 189, 203, 218, 223, 254 },
	{ 128, 138, 133, 128, 155, 116, 107, 107, 125, 153, 104, 155, 105, 128, 92, 125, 189, 112,
	  131, 72, 91, 71, 187, 144, 136, 89, 158, 66, 100, 147, 32, 128 },
	{ 128, 127, 141, 123, 124, 151, 135, 189, 130, 101, 118, 148, 159, 128, 147, 85, 109, 192,
	  130, 189, 130, 98, 92, 169, 118, 161, 71, 102, 153, 117, 148, 128 },
};

/* The stage's parameter blocks, one per look (a look change is another request), and the reply of
   the copy the setup prepares: whole lines in .bss, written only uncached. */
static uint8_t mpxlv_param[MPX_LOOKS][MPX_LOOK_LEN] __attribute__((aligned(64)));
static uint8_t mpxlv_reply[MPX_LOOK_LEN] __attribute__((aligned(64)));

static struct {
	enum mpx_look look;			/* the current entry's, 0 none */
	enum mpx_look armed;			/* the look armed, 0 none */
	enum mpx_look req;			/* the look whose request the stage has, 0 none */
	enum mpxlv_why why;
	const char *detail;			/* the lvfx or route reason */
	bool init, dead;
	bool paused;
	uint32_t pause_t;
	uint32_t lost;				/* the stage's lost runs seen */
	uint32_t setups, setups_t;		/* the watchdog's count and when it changed */
	uint32_t seen_ran;			/* the stage's ran at the arm or the last read */
	uint32_t shot_ends;			/* the shot parts' ends seen */
	uint32_t shot_tail;			/* ticks left without an arm after the shot */
	uint32_t waits;				/* the arm's WAITs in a row */
	uint32_t ticks, pal_tick;
	struct mpx_look_params prm;		/* Handheld-4 lo / gain */
	struct mpx_hh_track hh;
	int pal_task;
	/* palette task; the plugin task writes work and req_* only while pending is 0 */
	struct {
		volatile uint32_t pending;	/* sample count handed over, 0 = idle */
		uint32_t req_gen, gen;		/* look / tracking generation of the request, now */
		struct mpx_cpu_work work;
		struct mpx_pal_track tr;
		uint32_t tr_gen;
		struct mpx_look_params cand;
		uint8_t out[2][3][MPX_PAL32];
		volatile uint32_t out_i, out_gen;	/* published: out[out_i] of generation out_gen */
		bool out_valid;
	} pal;
} lv = { .why = MPXLV_W_OFF };

/* The shot's parts, each written by its own task only. */
static struct {
	volatile bool on[MPX_SHOT_PARTS];
	volatile uint32_t ends[MPX_SHOT_PARTS];
} mpxlv_sh;

static uint32_t mpxlv_since(uint32_t t)
{
	return FENYKL_TIMER_ELAPSED(t, FENYKL_TIMER_NOW());
}

/* --- parameters --- */

static void mpxlv_params_reset(void)
{
	mpx_default_params(&lv.prm);
	lv.hh.valid = false;
	lv.pal.gen++;
}

/* The look block's parameters: Handheld-4's tracked lo / gain, Arcade-32's published palette of
   this look generation, else DB32. */
static void mpxlv_params(struct mpx_look_params *p)
{
	const uint8_t(*pal)[MPX_PAL32] = mpxlv_db32;

	*p = lv.prm;
	if (lv.pal.out_valid && lv.pal.out_gen == lv.pal.gen)
		pal = lv.pal.out[lv.pal.out_i];
	for (unsigned int c = 0; c < 3u; c++)
		for (unsigned int k = 0; k < MPX_PAL32; k++)
			p->pal32[c][k] = pal[c][k];
}

/* Rec View (main_pixel_recview.c, REC_VIEW task): what the preview shows for look, else the
   defaults with DB32. REC_VIEW may preempt the plugin task inside a copy (one torn lo / gain
   pair). */
void mpxlv_view_params(enum mpx_look look, struct mpx_look_params *p)
{
	if (lv.look == look) {
		mpxlv_params(p);
		return;
	}
	mpx_default_params(p);
	for (unsigned int c = 0; c < 3u; c++)
		for (unsigned int k = 0; k < MPX_PAL32; k++)
			p->pal32[c][k] = mpxlv_db32[c][k];
}

/* The look block (bytes 0..0x7F) of look's parameter block, each word stored once. */
static void mpxlv_put_look(enum mpx_look look)
{
	volatile uint32_t *w = FENYKL_UNCACHED(mpxlv_param[look - 1]);
	struct mpx_look_params prm;
	struct mpx_look_block b;
	const uint32_t *src = (const uint32_t *)&b;

	mpxlv_params(&prm);
	mpx_pack_look(&b, look, &prm, MPX_GRID_W, MPX_GRID_H, 0, MPX_GRID_H);
	for (unsigned int i = 0; i < sizeof(b) / 4u; i++)
		w[i] = src[i];
}

/* The whole block, only while the stage has not its request: one job over the grid, in place on
   T + 80, the stats at T's row 960 (the wrapper's fixes). */
static void mpxlv_fill(enum mpx_look look)
{
	struct mpx_look_param *p = FENYKL_UNCACHED(mpxlv_param[look - 1]);
	volatile uint32_t *w = (volatile uint32_t *)p;

	for (unsigned int i = 0; i < MPX_LOOK_LEN / 4u; i++)
		w[i] = 0;
	mpxlv_put_look(look);
	p->magic = MPX_LOOK_MAGIC;
	p->src_pitch = MPXLV_PITCH;
	p->dst_pitch = MPXLV_PITCH;
	if (look != MPX_CRISP)
		p->stats_pitch = MPXLV_PITCH;
}

static void mpxlv_prog(enum mpx_look look, struct fenykl_lvc1_prog *p)
{
	*p = (struct fenykl_lvc1_prog){
		.kernel = mpx_kernels[MPX_K_LOOK + look - 1],
		.param = mpxlv_param[look - 1],
		.reply = mpxlv_reply,
		.len = MPX_LOOK_LEN,
		.pitch = MPXLV_PITCH,
		.x = MPXLV_X, .y = 0, .w = MPXLV_W, .h = MPXLV_H, .w640 = true,
		.n_fix = look == MPX_CRISP ? 2u : 3u,
		.off = { offsetof(struct mpx_look_param, src), offsetof(struct mpx_look_param, dst),
			 offsetof(struct mpx_look_param, stats) },
		.add = { MPXLV_IMAGE_X, MPXLV_IMAGE_X, MPXLV_STATS_OFF },
	};
}

/* --- the stage --- */

static void mpxlv_set_why(enum mpxlv_why why, const char *detail)
{
	if (why == lv.why && detail == lv.detail)
		return;
	lv.why = why;
	lv.detail = detail;
	if (!why)
		fenykl_log_info(&mpxlv_log, "armed look %d", lv.armed);
	else if (detail)
		fenykl_log_info(&mpxlv_log, "off: %s, %s", mpxlv_why_names[why], detail);
	else
		fenykl_log_info(&mpxlv_log, "off: %s", mpxlv_why_names[why]);
}

/* Every tick the stage is not wanted: lvc1 unarms the flag after its hold. */
static void mpxlv_disarm(enum mpxlv_why why, const char *detail)
{
	if (fenykl_lvc1_armed())
		mpxlv_stats.disarms++;
	fenykl_lvc1_disarm();
	fenykl_lvc1_device(false);
	lv.armed = 0;
	lv.waits = 0;
	mpxlv_set_why(why, detail);
}

/* The watchdog's pause: disarm, no arm for MPXLV_PAUSE_US. */
static void mpxlv_pause(const char *detail)
{
	lv.paused = true;
	lv.pause_t = FENYKL_TIMER_NOW();
	mpxlv_disarm(MPXLV_W_PAUSE, detail);
}

static void mpxlv_dead(const char *what, int r)
{
	fenykl_log_err(&mpxlv_log, "%s %d: off for the boot", what, r);
	lv.dead = true;
	mpxlv_disarm(MPXLV_W_DEAD, NULL);
}

/* --- the shot --- */

void mpxlv_shot_begin(enum mpx_shot_part part)
{
	mpxlv_sh.on[part] = true;
	fenykl_lvc1_disarm();
}

void mpxlv_shot_end(enum mpx_shot_part part)
{
	/* the count before the flag: a tick sees the part running or its end */
	mpxlv_sh.ends[part] = mpxlv_sh.ends[part] + 1u;
	mpxlv_sh.on[part] = false;
}

bool mpxlv_still_runs(void)
{
	return mpxlv_sh.on[MPX_SHOT_STILL];
}

static uint32_t mpxlv_shot_ends(void)
{
	return mpxlv_sh.ends[MPX_SHOT_STILL] + mpxlv_sh.ends[MPX_SHOT_VIEW];
}

/* A part runs, or one ended since the tick last looked. */
static bool mpxlv_shot_now(void)
{
	return mpxlv_sh.on[MPX_SHOT_STILL] || mpxlv_sh.on[MPX_SHOT_VIEW] ||
	       mpxlv_shot_ends() != lv.shot_ends;
}

/* Every tick: the shot seen restarts the tail. */
static void mpxlv_shot_tick(void)
{
	if (mpxlv_shot_now()) {
		lv.shot_ends = mpxlv_shot_ends();
		lv.shot_tail = MPXLV_SHOT_TICKS;
		return;
	}
	if (lv.shot_tail)
		lv.shot_tail--;
}

static bool mpxlv_shot_busy(void)
{
	return lv.shot_tail || mpxlv_shot_now();
}

/* Why the stage may not run now (MPXLV_W_ARMED: it may); detail the lvfx or route reason. */
static enum mpxlv_why mpxlv_gate(const char **detail)
{
	struct fenykl_dsp_stats d;
	enum fenykl_lvfx_why lvw;
	enum fenykl_lvc1_why route;

	*detail = NULL;
	if (lv.dead)
		return MPXLV_W_DEAD;
	if (!main_pixel_preview || !lv.look)
		return MPXLV_W_OFF;
	fenykl_dsp_get_stats(&d);
	if (!mpx_dsp_up() || d.off)
		return MPXLV_W_DSP;
	if (mpxlv_shot_busy())
		return MPXLV_W_SHOT;
	lvw = fenykl_lvfx_gate(FENYKL_TIMER_NOW());
	if (lvw) {
		*detail = fenykl_lvfx_why_name(lvw);
		return MPXLV_W_LV;
	}
	route = fenykl_lvc1_route();
	if (route) {
		*detail = fenykl_lvc1_why_name(route);
		return MPXLV_W_ROUTE;
	}
	if (lv.paused && mpxlv_since(lv.pause_t) < MPXLV_PAUSE_US)
		return MPXLV_W_PAUSE;
	lv.paused = false;
	return MPXLV_W_ARMED;
}

static void mpxlv_arm(void)
{
	struct fenykl_lvc1_prog p;
	struct fenykl_lvc1_stats s;
	int r;

	if (!lv.init) {
		/* the install may sleep: the shot is checked after it */
		lv.init = true;
		r = fenykl_lvc1_init();
		if (r) {
			mpxlv_dead("stage install", r);
			return;
		}
	}
	if (mpxlv_shot_busy())
		return;
	if (lv.req != lv.look)
		mpxlv_fill(lv.look);
	mpxlv_prog(lv.look, &p);
	fenykl_lvc1_device(true);
	r = fenykl_lvc1_arm(&p);
	if (r == FENYKL_LVC1_WAIT && ++lv.waits < MPXLV_SETTLE_TICKS) {
		mpxlv_set_why(MPXLV_W_BUSY, "flag");
		return;
	}
	if (r == FENYKL_LVC1_WAIT) {
		fenykl_lvc1_get_stats(&s);
		fenykl_log_warn(&mpxlv_log, "flag unsettled %u ms: streak %u, pool %u, in flight %x: pause",
				MPXLV_SETTLE_US / 1000u, s.streak, s.pool, s.early_recs);
		mpxlv_pause("flag");
		return;
	}
	lv.waits = 0;
	if (r == FENYKL_DSP_EBUSY) {
		mpxlv_stats.busy++;
		mpxlv_disarm(MPXLV_W_BUSY, NULL);
		return;
	}
	if (r) {
		mpxlv_dead(r == FENYKL_LVC1_ELOST ? "lost runs, arm" : "arm", r);
		return;
	}
	lv.req = lv.look;
	if (mpxlv_shot_busy()) {
		mpxlv_disarm(MPXLV_W_SHOT, NULL);
		return;
	}
	lv.armed = lv.look;
	mpxlv_stats.arms++;
	fenykl_lvc1_get_stats(&s);
	lv.setups = s.setups;
	lv.setups_t = FENYKL_TIMER_NOW();
	lv.seen_ran = s.ran;
	mpxlv_set_why(MPXLV_W_ARMED, NULL);
}

/* Between two jobs: the look block's parameters, then the last run's stats. */
static void mpxlv_feedback(const struct fenykl_lvc1_stats *s)
{
	bool hh = lv.armed == MPX_HANDHELD4;
	struct mpx_look_params raw;
	const uint8_t *st;
	unsigned int n = 0;
	int r = 0;

	if (lv.armed == MPX_CRISP || !s->ran_blk || fenykl_lvc1_shown() != s->ran_blk)
		return;
	mpxlv_put_look(lv.armed);
	if (s->ran == lv.seen_ran || lv.pal.pending)
		return;
	if (!hh && lv.ticks - lv.pal_tick < MPXLV_PAL_TICKS)
		return;
	lv.seen_ran = s->ran;
	fenykl_dcache_flush();
	/* not checked for a run during the read: it mixes two frames' stats, which differ little
	   and are smoothed by both looks */
	st = (const uint8_t *)MPXLV_CACHED(s->ran_blk + MPXLV_STATS_OFF);
	if (hh)
		r = mpx_cpu_handheld4(st, MPX_GRID_W, MPX_GRID_H, MPXLV_PITCH, &lv.pal.work, &raw);
	else
		n = mpx_cpu_arcade32_samples(st, MPX_GRID_W, MPX_GRID_H, MPXLV_PITCH, &lv.pal.work);
	mpxlv_stats.reads++;
	if (hh) {
		if (!r)
			mpx_hh_track(&lv.hh, raw.lo, raw.gain, &lv.prm);
		return;
	}
	if (!n)
		return;
	lv.pal_tick = lv.ticks;
	lv.pal.req_gen = lv.pal.gen;
	lv.pal.pending = n;
	if (lv.pal_task > 0)
		fenykl_task_wake(lv.pal_task);
}

/* Armed: the watchdog, then the feedback. */
static void mpxlv_run(void)
{
	struct fenykl_lvc1_stats s;
	uint32_t now = FENYKL_TIMER_NOW();

	fenykl_lvc1_get_stats(&s);
	if (s.setups != lv.setups) {
		lv.setups = s.setups;
		lv.setups_t = now;
	} else if (FENYKL_TIMER_ELAPSED(lv.setups_t, now) >= MPXLV_WATCHDOG_US) {
		mpxlv_stats.trips++;
		fenykl_log_warn(&mpxlv_log, "watchdog: setups %u unchanged %u us, trip %u", s.setups,
				FENYKL_TIMER_ELAPSED(lv.setups_t, now), mpxlv_stats.trips);
		mpxlv_pause(NULL);
		return;
	}
	mpxlv_feedback(&s);
}

/* A new lost run (the stage starts no program until the next arm): disarm and pause. */
static bool mpxlv_lost(void)
{
	struct fenykl_lvc1_stats s;

	fenykl_lvc1_get_stats(&s);
	if (s.lost == lv.lost)
		return false;
	lv.lost = s.lost;
	fenykl_log_warn(&mpxlv_log, "lost run on %08x (a job past the bound), lost %u: pause",
			s.lost_blk, s.lost);
	mpxlv_pause(NULL);
	return true;
}

static void mpxlv_follow(void)
{
	enum mpx_look look = mpx_look_current();

	if (look == lv.look)
		return;
	fenykl_log_info(&mpxlv_log, "look %d", look);
	lv.look = look;
	mpxlv_params_reset();
}

void mpxlv_tick(void)
{
	enum mpxlv_why why;
	const char *detail;

	lv.ticks++;
	mpxlv_follow();
	mpxlv_shot_tick();
	if (mpxlv_lost())
		return;
	why = mpxlv_gate(&detail);
	if (why) {
		mpxlv_disarm(why, detail);
		return;
	}
	if (lv.armed && lv.armed != lv.look)
		mpxlv_disarm(MPXLV_W_BUSY, "look change");
	if (!fenykl_lvc1_armed()) {
		mpxlv_arm();
		return;
	}
	mpxlv_run();
}

enum mpxlv_why mpxlv_why(void)
{
	return lv.why;
}

/* --- the palette task --- */

void mpxlv_pal_step(void)
{
	uint32_t n = lv.pal.pending;
	enum mpx_pal_kind kind;
	unsigned int i;

	if (!n)
		return;
	if (lv.pal.tr_gen != lv.pal.req_gen) {
		mpx_pal_track_reset(&lv.pal.tr);
		lv.pal.tr_gen = lv.pal.req_gen;
	}
	kind = mpx_pal_track_diff(&lv.pal.tr, &lv.pal.work, n);
	if (kind == MPX_PAL_KEEP) {
		mpxlv_stats.skips++;
		lv.pal.pending = 0;
		return;
	}
	mpx_cpu_arcade32_fit(&lv.pal.work, n, &lv.pal.cand);
	i = lv.pal.out_i ^ 1u;
	mpx_pal_track_apply(&lv.pal.tr, kind, lv.pal.cand.pal32, lv.pal.out[i]);
	lv.pal.out_i = i;
	lv.pal.out_gen = lv.pal.req_gen;
	lv.pal.out_valid = true;
	mpxlv_stats.fits++;
	lv.pal.pending = 0;
}

static void mpxlv_pal_task(void)
{
	for (;;) {
		fenykl_task_wait(1000);
		mpxlv_pal_step();
	}
}

void mpxlv_start(void)
{
	if (lv.pal_task)
		return;
	lv.pal_task = fenykl_task_create("FYKPXPAL", mpxlv_pal_task, MPXLV_PAL_PRIO,
					 MPXLV_PAL_STACK);
	fenykl_log_info(&mpxlv_log, "palette task %d", lv.pal_task);
	if (lv.pal_task <= 0)
		lv.pal_task = -1;
}

void mpxlv_status(void)
{
	const struct mpxlv_stats *m = &mpxlv_stats;
	struct fenykl_lvc1_stats s;

	fenykl_lvc1_get_stats(&s);
	fenykl_log_info(&mpxlv_log, "status: %s look %d armed %d, install %d",
			mpxlv_why_names[lv.why], lv.look, lv.armed, s.init);
	fenykl_log_info(&mpxlv_log, "  arms %u disarms %u busy %u trips %u", m->arms, m->disarms,
			m->busy, m->trips);
	fenykl_log_info(&mpxlv_log, "  stage setups %u ran %u refused %u lost %u", s.setups, s.ran,
			s.refused, s.lost);
	fenykl_log_info(&mpxlv_log, "  stats reads %u, lo %u gain %u", m->reads, lv.prm.lo,
			lv.prm.gain);
	fenykl_log_info(&mpxlv_log, "  palette fits %u skips %u", m->fits, m->skips);
}

/* The pixel-art live-view preview, the controller of the live-view DSP stage
   (sdk/projects/main/main_pixel_lv.c with main_pixel_track.c and main_pixel_cpu.c), in the GDB
   simulator with fw_lv.S and ../hooks_em10ii/sim_start.S. The stage (lvc1), the lvfx gate, the DSP
   module's stats and the Picture Mode side are stubs: the stage keeps the armed request and its
   counters, answers EBUSY for another request until 100 ms after its disarm, and the test plays
   its frames (a setup, the run of the armed look's "kernel" writing its stats side output into
   rows 960.. of T, the flip), by default one before every tick. Every tick is a call of
   mpxlv_tick, 50 ms apart. One
   scenario after the other on the same module state. plugin_main sets sim_exit_code to the
   failure bit mask (0 = pass):
     1   arm: Crisp with every gate holding arms once (install first), the device word set, its
         program (the Crisp kernel, its own block, pitch 3840, the 640 x 480 image at x 40, src =
         dst = T + 80 by two fixes) and block (magic, pitches, one job over the 160 x 120 grid, no
         stats); later ticks do not arm again
     2   gates: preview Off, no entry, the DSP down or off, the still or the view part of the
         shot, the lvfx gate, the route: each disarms (device word 0) with its reason; with
         the gates back it re-arms (the shot's parts MPXLV_SHOT_US after their end)
     4   the shot: the still part's begin disarms the stage; no arm while it runs nor for
         MPXLV_SHOT_US after its end, then one; none between the parts, the Rec View ~190 ms
         before the still pass and the still pass before the Rec View; a Rec View that begins
         inside the arm (its kernel load), or begins and ends there, finds the stage disarmed
         after the tick
     8   the watchdog: setups advancing never trip, nor a 150 ms stop (live view at AF end);
         250 ms without one disarms, the stage stays
         off for 2 s (no arm), then arms again
     16  a look change: Crisp to Arcade-32 disarms, the arm answers EBUSY until the stage is idle
         (no arm counted, reason busy), then arms Arcade-32 (three fixes: the stats at T + 960 x
         3840, pitch 3840; DB32 in its block); Crisp's block is not rewritten
     32  Arcade-32's stats: none read while the last run's T is not flipped or no run is new; read
         once T is flipped, the samples to the palette task, whose fit (the reference extractor
         on the same stats) is written into the block at the next tick between two jobs; the next
         read only MPXLV_PAL_TICKS ticks later
     64  Handheld-4: the defaults first, then lo / gain from the stats of the flipped frames in
         its block; the Rec View's parameters: these for Handheld-4, the defaults and DB32 for
         another look
     128 a lost run: disarmed with the watchdog's pause, armed again 2 s later; a second, whose
         arm answers ELOST: disarmed for the boot (reason dead), never armed again
     256 the early-flip flag: while the stage is not wanted (the movie gate, a shot) the
         disarm is called every tick (lvc1 unarms the flag after its hold); the arm's WAIT is
         no arm and no error (reason busy), the arm is called again every tick until it arms;
         HALF keeps the stage armed
     512 the WAIT bound: MPXLV_SETTLE_US of WAIT disarms with the watchdog's pause (no arm call
         in it, the disarm every tick), then WAIT counts from 0 again and the stage arms */
#include "../../../sdk/projects/main/main.h"
#include "../../../sdk/projects/main/main_pixel.h"
#include "../../../sdk/projects/main/main_pixel_lv.h"
#include "../../../sdk/projects/main/main_pixel_recview.h"
#include <lvc1.h>
#include <lvfx.h>

#define T_TIMER 0x98900074u
#define T_BLK0 0x01000000u		/* physical */
#define T_BLK1 0x01400000u
#define T_UNC(a) ((a) | 0xA0000000u)
#define T_TICK_US (MAIN_TICK_MS * 1000u)
#define T_IDLE_US 100000u
#define T_SHOT_TICKS (MPXLV_SHOT_US / T_TICK_US)

uint32_t sim_exit_code = 99;

/* the stubs of the plugin task's side, the still pass and the Rec View */
static const struct fenykl_dsp_kernel t_k[MPX_K_N];
const struct fenykl_dsp_kernel *const mpx_kernels[MPX_K_N] = { &t_k[0], &t_k[1], &t_k[2], &t_k[3],
							       &t_k[4] };

static struct {
	uint32_t now;
	int entry;			/* the look's entry index, -1 none */
	bool dsp_up;
	int32_t dsp_off;
	enum fenykl_lvfx_why gate;
	enum fenykl_lvc1_why route;
	uint8_t stats_y;		/* Handheld-4's stats Y */
	/* the stage */
	int init_r, arm_r;
	unsigned int inits, arm_calls, arms, disarms;
	unsigned int stops;		/* disarm calls */
	unsigned int wait;		/* arms that answer WAIT next */
	bool armed, dev;
	int in_arm;			/* inside the arm a Rec View: 1 begins, 2 begins and ends */
	bool lost_out;			/* the arm answers ELOST */
	struct fenykl_lvc1_prog prog;	/* the request */
	bool has_req;
	uint32_t off_t;
	uint32_t shown;			/* physical */
	bool frames;			/* a frame before every tick */
	uint32_t next;			/* its block */
	struct fenykl_lvc1_stats s;
} t;

static void t_set_time(uint32_t us)
{
	t.now = us;
	*(volatile uint32_t *)T_TIMER = FENYKL_TIMER_MASK - (us & FENYKL_TIMER_MASK);
}

uint32_t c_irq_lock(void)
{
	return 0;
}

void c_irq_unlock(void)
{
}

void c_dcache_flush_all(void)
{
}

bool mpx_dsp_up(void)
{
	return t.dsp_up;
}

enum mpx_look mpx_look_current(void)
{
	return (enum mpx_look)(t.entry + 1);
}

/* --- lvfx, the DSP module --- */

enum fenykl_lvfx_why fenykl_lvfx_gate(uint32_t now)
{
	(void)now;
	return t.gate;
}

const char *fenykl_lvfx_why_name(enum fenykl_lvfx_why why)
{
	(void)why;
	return "why";
}

void fenykl_dsp_get_stats(struct fenykl_dsp_stats *out)
{
	*out = (struct fenykl_dsp_stats){ .off = t.dsp_off };
}

/* --- the stage --- */

int fenykl_lvc1_init(void)
{
	t.inits++;
	return t.init_r;
}

int fenykl_lvc1_arm(const struct fenykl_lvc1_prog *p)
{
	bool same = t.has_req && p->param == t.prog.param;

	t.arm_calls++;
	if (t.lost_out)
		return FENYKL_LVC1_ELOST;
	if (t.arm_r)
		return t.arm_r;
	if (t.wait) {
		t.wait--;
		return FENYKL_LVC1_WAIT;
	}
	if (!same && t.has_req && (t.armed || t.now - t.off_t < T_IDLE_US))
		return FENYKL_DSP_EBUSY;
	t.prog = *p;
	t.has_req = true;
	t.armed = true;
	t.arms++;
	if (t.in_arm)
		mpxlv_shot_begin(MPX_SHOT_VIEW);
	if (t.in_arm == 2)
		mpxlv_shot_end(MPX_SHOT_VIEW);
	return 0;
}

void fenykl_lvc1_disarm(void)
{
	t.stops++;
	if (!t.armed)
		return;
	t.armed = false;
	t.off_t = t.now;
	t.disarms++;
}

void fenykl_lvc1_device(bool ok)
{
	t.dev = ok;
}

bool fenykl_lvc1_armed(void)
{
	return t.armed;
}

enum fenykl_lvc1_why fenykl_lvc1_route(void)
{
	return t.route;
}

const char *fenykl_lvc1_why_name(enum fenykl_lvc1_why why)
{
	(void)why;
	return "route";
}

uint32_t fenykl_lvc1_shown(void)
{
	return t.shown;
}

void fenykl_lvc1_get_stats(struct fenykl_lvc1_stats *out)
{
	*out = t.s;
}

/* --- driving --- */

/* The request's parameter block (uncached). */
static const struct mpx_look_param *t_block(void)
{
	return FENYKL_UNCACHED((const struct mpx_look_param *)t.prog.param);
}

/* The stats side output the armed look's kernel would write on T: Handheld-4 Y = t.stats_y;
   Arcade-32 planar gradients. */
static void t_write_stats(uint32_t blk)
{
	const struct mpx_look_param *p = FENYKL_UNCACHED((const struct mpx_look_param *)t.prog.param);

	for (uint32_t y = 0; y < MPX_GRID_H; y++) {
		volatile uint8_t *row = (volatile uint8_t *)T_UNC(blk + MPXLV_STATS_OFF +
								 y * MPXLV_PITCH);

		for (uint32_t x = 0; x < MPX_GRID_W; x++) {
			if (p->look.look == MPX_HANDHELD4) {
				row[x] = t.stats_y;
				continue;
			}
			row[x] = (uint8_t)(x + y);
			row[MPX_GRID_W + x] = (uint8_t)(96u + x % 64u);
			row[2u * MPX_GRID_W + x] = (uint8_t)(100u + y / 2u);
		}
	}
}

/* One frame of the stage: a setup on blk, the run while armed (its stats), the flip if flip. */
static void t_frame(uint32_t blk, bool flip)
{
	t.s.setups++;
	t.s.blk = blk;
	t.s.ran_blk = 0;
	if (!t.armed)
		return;
	t.s.ran++;
	t.s.ran_blk = blk;
	if (t.prog.n_fix > 2u)
		t_write_stats(blk);
	if (flip)
		t.shown = blk;
}

/* A setup the stage did not run (refused). */
static void t_refused(uint32_t blk)
{
	t.s.setups++;
	t.s.blk = blk;
	t.s.ran_blk = 0;
}

/* A tick, 50 ms on; with t.frames a frame before it on the other block, flipped. */
static void t_tick(void)
{
	t_set_time(t.now + T_TICK_US);
	if (t.frames) {
		t.next = t.next == T_BLK0 ? T_BLK1 : T_BLK0;
		t_frame(t.next, true);
	}
	mpxlv_tick();
}

static void t_ticks(unsigned int n)
{
	while (n--)
		t_tick();
}

/* --- scenarios --- */

static uint32_t t_arm(void)
{
	const struct mpx_look_param *p;
	unsigned int arms = t.arms;

	t_tick();
	p = t_block();
	if (t.inits != 1u || t.arms != arms + 1u || !t.armed || !t.dev ||
	    mpxlv_why() != MPXLV_W_ARMED || mpxlv_stats.arms != 1u)
		return 1;
	if (t.prog.kernel != mpx_kernels[MPX_K_LOOK] || t.prog.len != MPX_LOOK_LEN ||
	    t.prog.pitch != 3840u || t.prog.x != 40u || t.prog.y || t.prog.w != 640u ||
	    t.prog.h != 480u || !t.prog.w640 || t.prog.n_fix != 2u || t.prog.off[0] != 0x84u ||
	    t.prog.off[1] != 0x88u || t.prog.add[0] != 80u || t.prog.add[1] != 80u ||
	    t.prog.param == t.prog.reply)
		return 1;
	if (p->magic != MPX_LOOK_MAGIC || p->src_pitch != 3840u || p->dst_pitch != 3840u ||
	    p->stats || p->stats_pitch || p->look.look != MPX_CRISP || p->look.grid_w != 160u ||
	    p->look.grid_h != 120u || p->look.gy0 || p->look.gy1 != 120u)
		return 1;
	t_ticks(3);
	return t.arms == arms + 1u && t.arm_calls == 1u && t.inits == 1u ? 0 : 1;
}

/* One gate: set() fails it, the tick disarms with want; clear(), tail ticks without and a tick
   with the arm. */
static uint32_t t_gate(void (*set)(bool), enum mpxlv_why want, unsigned int tail)
{
	unsigned int arms = t.arms;

	set(true);
	t_tick();
	if (t.armed || t.dev || mpxlv_why() != want)
		return 2;
	t_tick();
	if (t.armed || t.arms != arms)
		return 2;
	set(false);
	t_set_time(t.now + T_IDLE_US);
	t_ticks(tail);
	if (t.armed)
		return 2;
	t_tick();
	return t.armed && t.dev && t.arms == arms + 1u && mpxlv_why() == MPXLV_W_ARMED ? 0 : 2;
}

static void t_g_preview(bool on)
{
	main_pixel_preview = !on;
}

static void t_g_entry(bool on)
{
	t.entry = on ? -1 : MPX_CRISP - 1;
}

static void t_g_up(bool on)
{
	t.dsp_up = !on;
}

static void t_g_off(bool on)
{
	t.dsp_off = on ? FENYKL_DSP_EWEDGE : 0;
}

static void t_g_part(enum mpx_shot_part part, bool on)
{
	if (on)
		mpxlv_shot_begin(part);
	else
		mpxlv_shot_end(part);
}

static void t_g_still(bool on)
{
	t_g_part(MPX_SHOT_STILL, on);
}

static void t_g_rv(bool on)
{
	t_g_part(MPX_SHOT_VIEW, on);
}

static void t_g_half(bool on)
{
	*(volatile uint8_t *)0xA1C1801Cu = on;
}

static void t_g_lv(bool on)
{
	t.gate = on ? FENYKL_LVFX_ZOOM : FENYKL_LVFX_OK;
}

static void t_g_route(bool on)
{
	t.route = on ? FENYKL_LVC1_PEAK : FENYKL_LVC1_OK;
}

static uint32_t t_gates(void)
{
	return t_gate(t_g_preview, MPXLV_W_OFF, 0) | t_gate(t_g_entry, MPXLV_W_OFF, 0) |
	       t_gate(t_g_up, MPXLV_W_DSP, 0) | t_gate(t_g_off, MPXLV_W_DSP, 0) |
	       t_gate(t_g_still, MPXLV_W_SHOT, T_SHOT_TICKS) |
	       t_gate(t_g_rv, MPXLV_W_SHOT, T_SHOT_TICKS) | t_gate(t_g_lv, MPXLV_W_LV, 0) |
	       t_gate(t_g_route, MPXLV_W_ROUTE, 0);
}

/* A part of the shot: begun, n ticks, ended. */
static void t_part(enum mpx_shot_part part, unsigned int n)
{
	mpxlv_shot_begin(part);
	t_ticks(n);
	mpxlv_shot_end(part);
}

/* After an end: no arm for T_SHOT_TICKS ticks, then one. */
static bool t_rearms(void)
{
	unsigned int arms = t.arms;

	t_ticks(T_SHOT_TICKS);
	if (t.armed || t.arms != arms || mpxlv_why() != MPXLV_W_SHOT)
		return false;
	t_tick();
	return t.armed && t.arms == arms + 1u;
}

/* A Rec View inside the arm (how: t.in_arm): the stage disarmed after the tick. */
static bool t_in_arm(int how)
{
	unsigned int arms = t.arms;

	t.armed = false;
	t.in_arm = how;
	t_tick();
	t.in_arm = 0;
	return !t.armed && t.arms == arms + 1u && mpxlv_why() == MPXLV_W_SHOT;
}

static uint32_t t_shot(void)
{
	unsigned int arms;

	if (!t.armed)
		return 4;
	/* the still pass: the disarm at its begin, before the tick sees it */
	mpxlv_shot_begin(MPX_SHOT_STILL);
	if (t.armed || !mpxlv_still_runs())
		return 4;
	t_ticks(2);
	mpxlv_shot_end(MPX_SHOT_STILL);
	if (t.armed || mpxlv_still_runs() || !t_rearms())
		return 4;
	/* the camera's order, the Rec View ~190 ms before the still pass; then the reverse */
	arms = t.arms;
	t_part(MPX_SHOT_VIEW, 1);
	t_ticks(4);
	t_part(MPX_SHOT_STILL, 4);
	if (t.arms != arms || !t_rearms())
		return 4;
	arms = t.arms;
	t_part(MPX_SHOT_STILL, 4);
	t_ticks(T_SHOT_TICKS - 1u);
	t_part(MPX_SHOT_VIEW, 1);
	if (t.arms != arms || !t_rearms())
		return 4;
	if (!t_in_arm(1))
		return 4;
	mpxlv_shot_end(MPX_SHOT_VIEW);
	if (!t_rearms() || !t_in_arm(2))
		return 4;
	return t_rearms() ? 0 : 4;
}

static uint32_t t_watchdog(void)
{
	unsigned int arms = t.arms;

	t_ticks(6);
	if (!t.armed || mpxlv_stats.trips)
		return 8;
	t.frames = false;
	t_ticks(150000u / T_TICK_US);
	t.frames = true;
	t_ticks(2);
	if (!t.armed || mpxlv_stats.trips)
		return 8;
	t.frames = false;
	t_ticks(MPXLV_WATCHDOG_US / T_TICK_US);
	if (t.armed || mpxlv_stats.trips != 1u || mpxlv_why() != MPXLV_W_PAUSE)
		return 8;
	t.frames = true;
	t_ticks(MPXLV_PAUSE_US / T_TICK_US - 2u);
	if (t.armed || t.arms != arms)
		return 8;
	t_ticks(2);
	return t.armed && t.arms == arms + 1u ? 0 : 8;
}

static bool t_pal_is(const struct mpx_look_param *p, const uint8_t pal[3][MPX_PAL32])
{
	for (unsigned int c = 0; c < 3u; c++)
		for (unsigned int k = 0; k < MPX_PAL32; k++)
			if (p->look.pal32[c][k] != pal[c][k])
				return false;
	return true;
}

static const struct mpx_look_param *t_crisp;
static uint8_t t_crisp_copy[MPX_LOOK_LEN];

static uint32_t t_look_change(void)
{
	const struct mpx_look_param *p;
	unsigned int arms = t.arms, busy = mpxlv_stats.busy;

	t_crisp = t_block();
	for (unsigned int i = 0; i < MPX_LOOK_LEN; i++)
		t_crisp_copy[i] = ((const volatile uint8_t *)t_crisp)[i];
	t.entry = MPX_ARCADE32 - 1;
	t_tick();
	if (t.armed || t.arms != arms || mpxlv_why() != MPXLV_W_BUSY ||
	    mpxlv_stats.busy != busy + 1u)
		return 16;
	t_ticks(T_IDLE_US / T_TICK_US - 1u);
	if (t.armed)
		return 16;
	t_tick();
	p = t_block();
	if (!t.armed || t.arms != arms + 1u || mpxlv_why() != MPXLV_W_ARMED ||
	    t.prog.kernel != mpx_kernels[MPX_K_LOOK + 1] || t.prog.n_fix != 3u ||
	    t.prog.off[2] != 0x94u || t.prog.add[2] != 960u * 3840u || p == t_crisp)
		return 16;
	if (p->magic != MPX_LOOK_MAGIC || p->look.look != MPX_ARCADE32 || p->stats ||
	    p->stats_pitch != 3840u || p->look.pal32[0][0] != 1u || p->look.pal32[0][31] != 254u ||
	    p->look.pal32[1][30] != 32u)
		return 16;
	for (unsigned int i = 0; i < MPX_LOOK_LEN; i++)
		if (((const volatile uint8_t *)t_crisp)[i] != t_crisp_copy[i])
			return 16;
	return 0;
}

static struct mpx_cpu_work t_work;

static uint32_t t_arcade(void)
{
	const struct mpx_look_param *p = t_block();
	struct mpx_look_params ref;
	uint8_t db32[3][MPX_PAL32];
	uint32_t reads = mpxlv_stats.reads;

	for (unsigned int c = 0; c < 3u; c++)
		for (unsigned int k = 0; k < MPX_PAL32; k++)
			db32[c][k] = p->look.pal32[c][k];
	/* T not flipped yet: its job may run */
	t.frames = false;
	t.shown = T_BLK1;
	t_frame(T_BLK0, false);
	t_tick();
	if (mpxlv_stats.reads != reads)
		return 32;
	t.shown = T_BLK0;
	t_tick();
	if (mpxlv_stats.reads != reads + 1u)
		return 32;
	/* no run: nothing to read, the block untouched */
	t_refused(T_BLK1);
	t_tick();
	if (mpxlv_stats.reads != reads + 1u || !t_pal_is(p, db32))
		return 32;
	mpxlv_pal_step();
	if (mpxlv_stats.fits != 1u)
		return 32;
	mpx_cpu_arcade32((const uint8_t *)T_UNC(T_BLK0 + MPXLV_STATS_OFF), MPX_GRID_W, MPX_GRID_H,
			 MPXLV_PITCH, &t_work, &ref);
	/* the next frame, between two jobs: the fit in the block; reads every PAL_TICKS */
	t.frames = true;
	t_tick();
	if (!t_pal_is(p, ref.pal32) || mpxlv_stats.reads != reads + 1u)
		return 32;
	t_ticks(MPXLV_PAL_TICKS);
	if (mpxlv_stats.reads != reads + 2u)
		return 32;
	/* the same scene: no fit */
	mpxlv_pal_step();
	return mpxlv_stats.fits == 1u && mpxlv_stats.skips == 1u ? 0 : 32;
}

static uint32_t t_handheld(void)
{
	const struct mpx_look_param *p;
	struct mpx_look_params prm;

	mpxlv_pal_step();
	t.entry = MPX_HANDHELD4 - 1;
	t.stats_y = 100;
	t_ticks(T_IDLE_US / T_TICK_US + 1u);
	p = t_block();
	if (!t.armed || t.prog.kernel != mpx_kernels[MPX_K_LOOK + 2] || p->look.lo != 0 ||
	    p->look.gain != 1020u || p->stats_pitch != 3840u)
		return 64;
	t_ticks(3);
	/* a flat 100: lo 100, the span at its 64 minimum */
	if (p->look.lo != 100u || p->look.gain != (255u << 10) / 64u)
		return 64;
	mpxlv_view_params(MPX_HANDHELD4, &prm);
	if (prm.lo != 100u || prm.gain != (255u << 10) / 64u)
		return 64;
	mpxlv_view_params(MPX_ARCADE32, &prm);
	return prm.lo == 0 && prm.gain == 1020u && prm.pal32[0][0] == 1u && prm.pal32[1][0] == 128u &&
	       prm.pal32[2][31] == 128u ? 0 : 64;
}

/* n ticks; each called the disarm. */
static bool t_stops(unsigned int n)
{
	unsigned int stops = t.stops;

	t_ticks(n);
	return t.stops == stops + n && !t.armed;
}

static uint32_t t_flag(void)
{
	unsigned int arms = t.arms, calls;

	if (!t.armed)
		return 256;
	t.gate = FENYKL_LVFX_MOVIE;
	if (!t_stops(3) || mpxlv_why() != MPXLV_W_LV)
		return 256;
	t.gate = FENYKL_LVFX_OK;
	t.wait = 2;
	calls = t.arm_calls;
	t_ticks(2);
	if (t.armed || t.arms != arms || t.arm_calls != calls + 2u || mpxlv_why() != MPXLV_W_BUSY)
		return 256;
	t_tick();
	if (!t.armed || t.arms != arms + 1u || mpxlv_why() != MPXLV_W_ARMED)
		return 256;
	mpxlv_shot_begin(MPX_SHOT_STILL);
	if (!t_stops(3))
		return 256;
	mpxlv_shot_end(MPX_SHOT_STILL);
	if (!t_stops(T_SHOT_TICKS))
		return 256;
	t_tick();
	if (!t.armed)
		return 256;
	t_g_half(true);
	t_ticks(3);
	if (!t.armed || mpxlv_why() != MPXLV_W_ARMED)
		return 256;
	t_g_half(false);
	t_tick();
	return t.armed && t.arms == arms + 2u ? 0 : 256;
}

static uint32_t t_unsettled(void)
{
	unsigned int settle = MPXLV_SETTLE_US / T_TICK_US, arms = t.arms, calls;

	if (!t.armed)
		return 512;
	t.gate = FENYKL_LVFX_MOVIE;
	t_tick();
	t.gate = FENYKL_LVFX_OK;
	t.wait = settle + 2u;
	t_ticks(settle - 1u);
	if (t.armed || mpxlv_why() != MPXLV_W_BUSY)
		return 512;
	/* the bound: disarm and the pause, no arm call in it, then the settle from the start */
	if (!t_stops(1) || mpxlv_why() != MPXLV_W_PAUSE)
		return 512;
	calls = t.arm_calls;
	if (!t_stops(MPXLV_PAUSE_US / T_TICK_US - 1u) || t.arm_calls != calls)
		return 512;
	t_ticks(2);
	if (t.armed || mpxlv_why() != MPXLV_W_BUSY)
		return 512;
	t_tick();
	return t.armed && t.arms == arms + 1u && mpxlv_why() == MPXLV_W_ARMED ? 0 : 512;
}

static uint32_t t_lost(void)
{
	unsigned int arms = t.arms;

	if (!t.armed)
		return 128;
	/* a one-off: the watchdog's pause, then armed again */
	t.s.lost = 1;
	t.s.lost_blk = T_BLK1;
	t_tick();
	if (t.armed || mpxlv_why() != MPXLV_W_PAUSE)
		return 128;
	t_ticks(MPXLV_PAUSE_US / T_TICK_US - 1u);
	if (t.armed || t.arms != arms)
		return 128;
	t_tick();
	if (!t.armed || t.arms != arms + 1u)
		return 128;
	/* the second: the arm after the pause answers ELOST */
	t.s.lost = 2;
	t.lost_out = true;
	t_ticks(MPXLV_PAUSE_US / T_TICK_US + 1u);
	if (t.armed || mpxlv_why() != MPXLV_W_DEAD)
		return 128;
	t.lost_out = false;
	t_ticks(T_IDLE_US / T_TICK_US + 2u);
	return !t.armed && t.arms == arms + 1u && mpxlv_why() == MPXLV_W_DEAD ? 0 : 128;
}

void plugin_main(uint32_t load_base, uint32_t image_size)
{
	uint32_t fail = 0;

	(void)load_base;
	(void)image_size;
	t_set_time(5000000u);
	t.entry = MPX_CRISP - 1;
	t.dsp_up = true;
	t.frames = true;
	fail |= t_arm();
	fail |= t_gates();
	fail |= t_shot();
	fail |= t_watchdog();
	fail |= t_look_change();
	fail |= t_arcade();
	fail |= t_handheld();
	fail |= t_flag();
	fail |= t_unsettled();
	fail |= t_lost();
	sim_exit_code = fail;
}

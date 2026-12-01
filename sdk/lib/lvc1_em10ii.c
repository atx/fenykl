/*
 * Own DSP programs in the live-view stage on the E-M10 II, the CPU0 part (lvc1.h, docs/dsp.md 7):
 * the gate leaf's bytes, the flag leaf and their install, the arm of the cmd 0xE wrapper on CPU1,
 * the arm and disarm of the flag and the stage, the MVR state it needs and its counters.
 *
 * Rules kept here: the gate leaf goes only into 0xFF padding and is never rewritten once the call
 * word points at it (a CPU2 line may hold it); the flag leaf is payload code, called only once its
 * DRAM bytes are CPU0's; the call words change only by fenykl_code_patch_word from the stock
 * words; the control block is used through the uncached alias only; the stage is armed only after
 * CPU1 confirmed the wrapper, with the program in the module's image and the flag settled; the
 * flag is unarmed only FENYKL_LVC1_FLAG_HOLD_US after the stage.
 */
#include <log.h>

#include "dsp_int.h"

#define FLVC1_LEAF FW_LVC1_PAD
#define FLVC1_CALL FW_GATE_CHK_CALL
#define FLVC1_CALL_STOCK 0xFF2C04DDu	/* dd 04 2c ff: call 0x6052F984,[],0 */
#define FLVC1_CALL_LEAF 0xB1F280DDu	/* dd 80 f2 b1: call 0x6005C000,[],0 */
#define FLVC1_SEL FW_MVR_SEL_CALL
#define FLVC1_SEL_STOCK 0x011428DDu	/* dd 28 14 01: call 0x6052F984,[],0 */
#define FLVC1_SEL_OP 0xDDu		/* call d32,[regs],imm8; the displacement in bytes 1..4 */
#define FLVC1_SEC3 0x04u		/* section_loaded bit of section 3 (gate_chk, the selector) */
#define FLVC1_SETTLE 6u			/* flips in a row the flag leaf saw before the stage arms */
#define FLVC1_REC_EARLY 0x25Bu		/* u8 record: 1 = the early flip */
#define FLVC1_ARM_WAIT_MS 200u
#define FLVC1_CPU2_WAIT_MS 100u
#define FLVC1_IDLE_US 100000u		/* a stored request posts at most a frame interval late */
#define FLVC1_LOST_US 10000000u		/* a second lost run within this: off for the boot */
#define FLVC1_REC_SIZE 0x260u
#define FLVC1_RECS 5u
#define FLVC1_NOT_RUN 1

FENYKL_LOG_MODULE(fenykl_lvc1_log, "lvc1", FENYKL_LOG_INFO);

/* lvc1/leaf.S linked at 0x6005C000 (tests/test_lvc1.py checks the two agree). */
const uint8_t flvc1_leaf[] = {
	0xfc, 0xa4, 0x00, 0xc1, 0x05, 0xa0, 0xa0, 0x00, 0xc8, 0x3c, 0xfc, 0xa8,
	0xb0, 0xee, 0xc2, 0xa1, 0xa0, 0x00, 0xc9, 0x32, 0xfc, 0xa4, 0x04, 0xc1,
	0x05, 0xa0, 0xa0, 0x00, 0xc8, 0x28, 0xfc, 0xa4, 0x08, 0xc1, 0x05, 0xa0,
	0x40, 0xfc, 0x81, 0x08, 0xc1, 0x05, 0xa0, 0xf8, 0x02, 0x28, 0xa0, 0x00,
	0xc9, 0x14, 0xfc, 0xa4, 0x0c, 0xc1, 0x05, 0xa0, 0x40, 0xfc, 0x81, 0x0c,
	0xc1, 0x05, 0xa0, 0xdc, 0x59, 0x0d, 0x4e, 0x00, 0xdc, 0x40, 0x39, 0x4d,
	0x00,
};
const uint32_t flvc1_leaf_size = sizeof(flvc1_leaf);

_Static_assert(sizeof(flvc1_leaf) <= 0x100u &&
		       FDSP_C1_BLOCK == (((FW_LVC1_PAD + 0x100u) & 0x3FFFFFFFu) | 0x80000000u),
	       "the leaf below its control block, 0x100 into the padding");
/* A call from the selector to any payload address keeps the displacement's top byte 0. */
_Static_assert(FENYKL_LOAD_BASE > FLVC1_SEL && FENYKL_REGION_END - FLVC1_SEL <= 0x1000000u,
	       "the flag leaf within 16 MiB above the selector's call");

/*
 * The flag leaf, called by the selector 0x6051E549 instead of the gate getter 0x6052F984 (the
 * call word at FW_MVR_SEL_CALL): entered with A0 = the selector's SP + 4 (its gate byte, 0 at
 * entry), MDR = (SP) = the return and SP unchanged by the call. Unarmed (+0x10 of the control
 * block 0): a tail jump to the getter, which stores the gate byte at (A0) and returns to MDR.
 * Armed: the entry counted (+0x14), the flip streak (+0x18: one more when mvr_shown differs from
 * +0x1C, the last armed entry's, else 0) and 1 at (A0), `retf [],0`: the selector stores record
 * +0x25B = 0. It keeps A0..A3, MDR and SP and clobbers D0, D1 and the flags; the selector
 * reloads D0 and writes D1 before reading them (tests/test_lvc1.py).
 */
__asm__("	.section .text.flvc1_flag,\"ax\"\n"
	"	.global	_flvc1_flag_leaf\n"
	"_flvc1_flag_leaf:\n"
	"	mov	(0xa005c110),d0\n"
	"	cmp	0,d0\n"
	"	beq	3f\n"
	"	mov	(0xa005c114),d0\n"
	"	inc	d0\n"
	"	mov	d0,(0xa005c114)\n"
	"	mov	(0xa1c2be00),d0\n"
	"	mov	(0xa005c11c),d1\n"
	"	cmp	d0,d1\n"
	"	beq	1f\n"
	"	mov	d0,(0xa005c11c)\n"
	"	mov	(0xa005c118),d1\n"
	"	inc	d1\n"
	"	bra	2f\n"
	"1:	clr	d1\n"
	"2:	mov	d1,(0xa005c118)\n"
	"	mov	1,d0\n"
	"	movbu	d0,(a0)\n"
	"	retf	[],0\n"
	/* jmp d32 to the getter, spelled out: `jmp 0x6052f984` drops the relocation of an absolute */
	"3:	.byte	0xdc\n"
	"	.long	0x6052f984 - 3b\n"
	"	.global	_flvc1_flag_leaf_end\n"
	"_flvc1_flag_leaf_end:\n"
	"	.previous\n");
extern const uint8_t flvc1_flag_leaf[], flvc1_flag_leaf_end[];

static struct {
	int init;
	int cpu2;
	bool dev;			/* the device word, kept for the install */
	bool stage;			/* armed by fenykl_lvc1_arm, not yet disarmed by this module */
	uint32_t off_t;			/* the last disarm */
	uint32_t flag_t;		/* the last arm call or disarm of the stage: the flag's hold */
	uint32_t disarms;
	uint32_t flag_arms, flag_offs;
	uint32_t lost_seen, lost_t;	/* the wrapper's lost count taken, the last one's time */
	bool lost_out;			/* two lost runs within FLVC1_LOST_US: ELOST for the boot */
} flvc1 = { .init = FLVC1_NOT_RUN, .cpu2 = FLVC1_NOT_RUN };

static volatile uint8_t *flvc1_at(uint32_t addr)
{
	return FENYKL_UNCACHED(addr);
}

static bool flvc1_holds(uint32_t addr, const uint8_t *bytes, uint32_t n)
{
	const volatile uint8_t *p = flvc1_at(addr);

	for (uint32_t i = 0; i < n; i++)
		if (p[i] != bytes[i])
			return false;
	return true;
}

static bool flvc1_blank(uint32_t addr, uint32_t n)
{
	const volatile uint8_t *p = flvc1_at(addr);

	for (uint32_t i = 0; i < n; i++)
		if (p[i] != 0xFF)
			return false;
	return true;
}

/* No core has fetched the padding: plain uncached stores between two D-cache write-backs (no
   dirty line may land on the leaf), the readback after the second. */
static int flvc1_put_leaf(void)
{
	volatile uint8_t *p = flvc1_at(FLVC1_LEAF);

	fenykl_dcache_flush();
	if (!flvc1_blank(FLVC1_LEAF, sizeof(flvc1_leaf)) ||
	    !flvc1_blank(FDSP_C1_BLOCK, FDSP_C1_BLOCK_SIZE))
		return FENYKL_LVC1_EPAD;
	for (uint32_t i = 0; i < FDSP_C1_BLOCK_SIZE; i += 4u)
		fenykl_wr32(FDSP_C1_BLOCK + i, 0);
	for (uint32_t i = 0; i < sizeof(flvc1_leaf); i++)
		p[i] = flvc1_leaf[i];
	fenykl_dcache_flush();
	return flvc1_holds(FLVC1_LEAF, flvc1_leaf, sizeof(flvc1_leaf)) ? 0 : FENYKL_LVC1_ELEAF;
}

/* The cmd 0xE wrapper on CPU1, waited for. */
static int flvc1_wrap(void)
{
	volatile struct fdsp_e_shared *e = fdsp_esp();
	uint32_t ms;
	int r;

	e->arm = FDSP_ARM_NONE;
	r = fw_cpucall_post((void *)fdsp_e_arm_addr(), 0, 1);
	for (ms = 0; !r && e->arm == FDSP_ARM_NONE && ms < FLVC1_ARM_WAIT_MS; ms++)
		fenykl_task_sleep(1);
	if (e->arm == FDSP_ARM_DONE)
		return 0;
	fenykl_log_err(&fenykl_lvc1_log, "cmd 0xE wrapper: post %d answer %u slot %x", r, e->arm,
		       e->arm_seen);
	return FENYKL_LVC1_EWRAP;
}

/* The selector's call of the flag leaf (the build keeps it within 16 MiB above the call). */
static uint32_t flvc1_sel_leaf(void)
{
	return FLVC1_SEL_OP | ((uint32_t)flvc1_flag_leaf - FLVC1_SEL) << 8;
}

/* The loader wrote the payload through CPU0's cached alias and wrote the D-cache back before the
   entry: the flag leaf's DRAM bytes (what CPU2 fetches) must equal CPU0's view of them. */
static bool flvc1_flag_in_dram(void)
{
	return flvc1_holds((uint32_t)flvc1_flag_leaf, flvc1_flag_leaf,
			   (uint32_t)(flvc1_flag_leaf_end - flvc1_flag_leaf));
}

static int flvc1_patch_word(uint32_t addr, uint32_t from, uint32_t to)
{
	int r = fenykl_code_patch_word(addr, from, to);

	if (r)
		fenykl_log_err(&fenykl_lvc1_log, "call word %08x: %d", addr, r);
	return r ? FENYKL_LVC1_EPATCH : 0;
}

/* Both leaves and their call words, every check before the first write; armed and flag 0 either
   way (the init writes dev after it). */
static int flvc1_patch(void)
{
	uint32_t gate = fenykl_rd32((uint32_t)FENYKL_UNCACHED(FLVC1_CALL));
	uint32_t sel = fenykl_rd32((uint32_t)FENYKL_UNCACHED(FLVC1_SEL));
	int r;

	if (gate != FLVC1_CALL_STOCK && gate != FLVC1_CALL_LEAF)
		return FENYKL_LVC1_EWORD;
	if (sel != FLVC1_SEL_STOCK && sel != flvc1_sel_leaf())
		return FENYKL_LVC1_EFWORD;
	if (!flvc1_flag_in_dram())
		return FENYKL_LVC1_EFLEAF;
	if (gate == FLVC1_CALL_LEAF && !flvc1_holds(FLVC1_LEAF, flvc1_leaf, sizeof(flvc1_leaf)))
		return FENYKL_LVC1_ELEAF;
	if (gate == FLVC1_CALL_STOCK) {
		r = flvc1_put_leaf();
		if (r)
			return r;
	}
	fenykl_wr32(FDSP_C1_ARMED, 0);
	fenykl_wr32(FDSP_C1_FLAG, 0);
	if (gate == FLVC1_CALL_LEAF && sel != FLVC1_SEL_STOCK)
		return 0;
	r = gate == FLVC1_CALL_STOCK ?
		    flvc1_patch_word(FLVC1_CALL, FLVC1_CALL_STOCK, FLVC1_CALL_LEAF) : 0;
	if (!r && sel == FLVC1_SEL_STOCK)
		r = flvc1_patch_word(FLVC1_SEL, FLVC1_SEL_STOCK, flvc1_sel_leaf());
	/* CPU2 may run a stock call from its I-cache until it refetches the line: only a delay */
	flvc1.cpu2 = fenykl_cpu2_call(FENYKL_CPU2_ICACHE, FLVC1_CPU2_WAIT_MS);
	return r;
}

int fenykl_lvc1_init(void)
{
	if (flvc1.init != FLVC1_NOT_RUN)
		return flvc1.init;
	if (!fdsp_task_ctx())
		return FENYKL_DSP_EINVAL;
	if (!fdsp_on())
		return FENYKL_DSP_EOFF;
	if (!(fenykl_rd8(FW_SECTION_LOADED) & FLVC1_SEC3))
		flvc1.init = FENYKL_LVC1_ESEC3;
	else
		flvc1.init = flvc1_wrap();
	if (!flvc1.init)
		flvc1.init = flvc1_patch();
	if (!flvc1.init)
		fenykl_wr32(FDSP_C1_DEV, flvc1.dev);
	fenykl_log_info(&fenykl_lvc1_log, "install %d, cpu2 clear %d", flvc1.init, flvc1.cpu2);
	return flvc1.init;
}

static bool flvc1_prog_ok(const struct fenykl_lvc1_prog *p)
{
	uint32_t src = (uint32_t)FENYKL_UNCACHED(p->param), dst = (uint32_t)FENYKL_UNCACHED(p->reply);

	if (!p->kernel || !fdsp_request_ok(src, dst, p->len) || p->n_fix > FENYKL_LVC1_FIXES || !p->pitch || !p->w || !p->h ||
	    2u * (p->x + p->w) > p->pitch || (p->y + p->h) * p->pitch > FDSP_LV_BLOCK_SIZE ||
	    (p->w640 && (p->w != 640u || p->h % 4u)))
		return false;
	/* every fix a byte of the rectangle, or a side output in the block's rows below it */
	for (uint32_t i = 0; i < p->n_fix; i++) {
		uint32_t row = p->add[i] / p->pitch, col = p->add[i] % p->pitch;
		bool side = row >= p->y + p->h && p->add[i] < FDSP_LV_BLOCK_SIZE;

		if (p->off[i] % 4u || p->off[i] + 4u > p->len)
			return false;
		if (!side && (row < p->y || row >= p->y + p->h || col < 2u * p->x ||
			      col >= 2u * (p->x + p->w)))
			return false;
	}
	return true;
}

static bool flvc1_same_request(const struct fenykl_lvc1_prog *p)
{
	volatile struct fdsp_e_shared *e = fdsp_esp();

	if (e->param != (uint32_t)FENYKL_UNCACHED(p->param) ||
	    e->reply != (uint32_t)FENYKL_UNCACHED(p->reply) || e->len != p->len ||
	    e->pitch != p->pitch || e->x != p->x || e->y != p->y || e->w != p->w || e->h != p->h ||
	    e->n_fix != p->n_fix)
		return false;
	for (uint32_t i = 0; i < p->n_fix; i++)
		if (e->fix_off[i] != p->off[i] || e->fix_add[i] != p->add[i])
			return false;
	return true;
}

/* No setup can read the request words any more: never set, or disarmed and no setup for
   FLVC1_IDLE_US (a request stored before the disarm posts within a frame interval). */
static bool flvc1_idle(void)
{
	volatile struct fdsp_e_shared *e = fdsp_esp();
	uint32_t now = FENYKL_TIMER_NOW();

	if (!e->param)
		return true;
	return !fenykl_rd32(FDSP_C1_ARMED) &&
	       FENYKL_TIMER_ELAPSED(flvc1.off_t, now) >= FLVC1_IDLE_US &&
	       (!e->setups || FENYKL_TIMER_ELAPSED(e->last_t, now) >= FLVC1_IDLE_US);
}

/* The wrapper's request words: only while no setup reads them (flvc1_idle). */
static void flvc1_set_request(const struct fenykl_lvc1_prog *p)
{
	volatile struct fdsp_e_shared *e = fdsp_esp();

	e->reply = (uint32_t)FENYKL_UNCACHED(p->reply);
	e->len = p->len;
	e->pitch = p->pitch;
	e->x = p->x;
	e->y = p->y;
	e->w = p->w;
	e->h = p->h;
	e->n_fix = p->n_fix;
	for (uint32_t i = 0; i < FENYKL_LVC1_FIXES; i++) {
		e->fix_off[i] = i < p->n_fix ? p->off[i] : 0;
		e->fix_add[i] = i < p->n_fix ? p->add[i] : 0;
	}
	/* param last: the wrapper takes a record as the stage's only once it is set */
	e->param = (uint32_t)FENYKL_UNCACHED(p->param);
}

/* The wrapper's new lost run, if any: a second one within FLVC1_LOST_US of the one before turns
   the stage off for the boot. A timeout repeats every armed frame; a one-off is not fatal. */
static bool flvc1_lost_out(void)
{
	volatile struct fdsp_e_shared *e = fdsp_esp();
	uint32_t lost = e->lost, t = e->lost_t;

	if (lost == flvc1.lost_seen)
		return flvc1.lost_out;
	if (flvc1.lost_seen && FENYKL_TIMER_ELAPSED(flvc1.lost_t, t) < FLVC1_LOST_US)
		flvc1.lost_out = true;
	flvc1.lost_seen = lost;
	flvc1.lost_t = t;
	return flvc1.lost_out;
}

/* The records in flight (bit i - 1: mvr_rec_idx i, MVR_MAIN's or an IMG handler's) still
   selected for the early flip. */
static uint32_t flvc1_early_in_flight(void)
{
	uint32_t mask = 0;

	for (uint32_t stage = 1; stage <= 3u; stage++) {
		uint32_t idx = fenykl_rd16(FW_MVR_REC_IDX + 2u * stage);

		if (idx < FLVC1_RECS && fenykl_rd8(FW_MVR_REC + FLVC1_REC_SIZE * idx + FLVC1_REC_EARLY))
			mask |= 1u << (stage - 1u);
	}
	return mask;
}

/* The flag armed (first the streak cleared and the shown block taken), and settled: the leaf saw
   FLVC1_SETTLE flips in a row while armed, the pool is complete and no record in flight is selected
   for the early flip. Live view restarting (MENU, playback) flips no block for some frames: the
   streak starts again there. */
static bool flvc1_flag_settled(void)
{
	if (!fenykl_rd32(FDSP_C1_FLAG)) {
		fenykl_wr32(FDSP_C1_STREAK, 0);
		fenykl_wr32(FDSP_C1_FSHOWN, fenykl_rd32(FW_MVR_SHOWN));
		fenykl_wr32(FDSP_C1_FLAG, 1);
		flvc1.flag_arms++;
		fenykl_log_info(&fenykl_lvc1_log, "flag on");
		return false;
	}
	return fenykl_rd32(FDSP_C1_STREAK) >= FLVC1_SETTLE &&
	       fenykl_rd16(FW_LV_POOL_COUNT) == FDSP_LV_POOL_N && !flvc1_early_in_flight();
}

int fenykl_lvc1_arm(const struct fenykl_lvc1_prog *p)
{
	int r = fenykl_lvc1_init();
	bool same;

	if (r)
		return r;
	if (flvc1_lost_out())
		return FENYKL_LVC1_ELOST;
	if (!flvc1_prog_ok(p))
		return FENYKL_DSP_EINVAL;
	flvc1.flag_t = FENYKL_TIMER_NOW();
	if (!flvc1_flag_settled())
		return FENYKL_LVC1_WAIT;
	same = flvc1_same_request(p);
	if (!same && !flvc1_idle())
		return FENYKL_DSP_EBUSY;
	r = fdsp_c1_hold(p->kernel);
	if (r)
		return r;
	/* a higher task (a shot) may have run during the load: live view restarted, the flag unarmed */
	flvc1.flag_t = FENYKL_TIMER_NOW();
	if (!flvc1_flag_settled())
		return FENYKL_LVC1_WAIT;
	if (!same)
		flvc1_set_request(p);
	if (!fenykl_rd32(FDSP_C1_ARMED)) {
		/* a run before the disarm may have had no setup after it: not checked; nor is the T
		   before it a repeat (live view moved on since); the lost runs taken: programs start
		   again */
		fdsp_esp()->ran_blk = 0;
		fdsp_esp()->blk = 0;
		fdsp_esp()->lost_arm = flvc1.lost_seen;
	}
	flvc1.stage = true;
	fenykl_wr32(FDSP_C1_ARMED, 1);
	return 0;
}

void fenykl_lvc1_disarm(void)
{
	uint32_t now = FENYKL_TIMER_NOW();

	if (flvc1.init)
		return;
	/* also when the module turned the stage off (the hold counts from here), and when the arm's
	   armed word landed after a disarm from a higher task between its two stores */
	if (flvc1.stage || fenykl_rd32(FDSP_C1_ARMED)) {
		flvc1.stage = false;
		fenykl_wr32(FDSP_C1_ARMED, 0);
		flvc1.off_t = now;
		flvc1.flag_t = now;
		fdsp_c1_disarmed();
		flvc1.disarms++;
	}
	if (fenykl_rd32(FDSP_C1_FLAG) &&
	    FENYKL_TIMER_ELAPSED(flvc1.flag_t, now) >= FENYKL_LVC1_FLAG_HOLD_US) {
		fenykl_wr32(FDSP_C1_FLAG, 0);
		flvc1.flag_offs++;
		fenykl_log_info(&fenykl_lvc1_log, "flag off, %u us after the stage's disarm",
				FENYKL_TIMER_ELAPSED(flvc1.off_t, now));
	}
}

void fenykl_lvc1_device(bool ok)
{
	flvc1.dev = ok;
	if (!flvc1.init)
		fenykl_wr32(FDSP_C1_DEV, ok);
}

bool fenykl_lvc1_armed(void)
{
	return !flvc1.init && fenykl_rd32(FDSP_C1_ARMED);
}

enum fenykl_lvc1_why fenykl_lvc1_route(void)
{
	uint32_t idx = fenykl_rd16(FW_MVR_REC_IDX + 2u), rec = FW_MVR_REC + FLVC1_REC_SIZE * idx;

	if (!fenykl_rd16(FW_LV_POOL_COUNT))
		return FENYKL_LVC1_NOPOOL;
	if (fenykl_rd8(FW_MVR_GATE))
		return FENYKL_LVC1_GATE;
	if (idx >= FLVC1_RECS)
		return FENYKL_LVC1_REC;
	if (fenykl_rd8(rec + 0x130u))
		return FENYKL_LVC1_PEAK;
	if (fenykl_rd8(rec + 0x21Du))
		return FENYKL_LVC1_POST;
	return FENYKL_LVC1_OK;
}

const char *fenykl_lvc1_why_name(enum fenykl_lvc1_why why)
{
	static const char *const names[FENYKL_LVC1_WHYS] = {
		"ok", "no pool", "movie gate", "stock peaking", "img_post route", "record index",
	};

	return why < FENYKL_LVC1_WHYS ? names[why] : "?";
}

uint32_t fenykl_lvc1_shown(void)
{
	return fenykl_rd32(FW_MVR_SHOWN) & 0x1FFFFFFFu;
}

void fenykl_lvc1_get_stats(struct fenykl_lvc1_stats *out)
{
	volatile struct fdsp_e_shared *e = fdsp_esp();
	bool on = !flvc1.init;

	out->init = flvc1.init;
	out->held = fdsp_c1_held();
	out->disarms = flvc1.disarms;
	out->entries = on ? fenykl_rd32(FDSP_C1_ENTRIES) : 0;
	out->taken = on ? fenykl_rd32(FDSP_C1_TAKEN) : 0;
	out->flag = on && fenykl_rd32(FDSP_C1_FLAG);
	out->flag_arms = flvc1.flag_arms;
	out->flag_offs = flvc1.flag_offs;
	out->flag_entries = on ? fenykl_rd32(FDSP_C1_FLAG_N) : 0;
	out->streak = on ? fenykl_rd32(FDSP_C1_STREAK) : 0;
	out->pool = on ? fenykl_rd16(FW_LV_POOL_COUNT) : 0;
	out->early_recs = on ? flvc1_early_in_flight() : 0;
	out->setups = e->setups;
	out->ran = e->ran;
	out->copies = e->copies;
	out->refused = e->refused;
	out->repeats = e->repeats;
	out->stock = e->stock;
	out->blk = e->blk;
	out->ran_blk = e->ran_blk;
	out->lost = e->lost;
	out->lost_blk = e->lost_blk;
	out->early = e->early;
}

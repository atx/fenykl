/*
 * main: a look's effects while its Picture Mode row is current (sdk/docs/looks.md), written into
 * the firmware tables of body.h look_tables, compiled from the look's parameters when it goes in.
 * The cheap stages are written by on_change, before the stock member write, so that live view
 * recomputes with them when the key changes: sharpness (the gain table, in place), Cb/Cr (the
 * eleven pair pointers, swapped to one of two pair sets) and six-axis (Natural's fn word, swapped
 * to one of two fragments, main_looks_frag.S, that load one of two array sets). One context writes
 * them at a time: the others record what they want and leave it to the holder (mla_settle). The
 * plugin tick reads the stock tables once the Picture Mode entries are installed, computes the
 * gate (no bracketing, the mode dial on P/A/S/M, not playback), applies what a set had to leave,
 * writes Y tone (the seven Natural tables, in place; only the tick writes them, mla_tone_tick),
 * feeds the matrix (main_cmx) and the WB fine-tune (main_looks_wb.c), checks the pointer words and
 * has live view recompute when a key-gated stage changed (body.h fenykl_look_lv_recompute: Natural
 * and the look rows share one develop key, so a switch between them recomputes nothing by itself).
 */
#include "main_looks.h"
#include "main_cmx.h"
#include <looks_compile.h>
#include <pmode.h>
#include <still.h>

#if MAIN_LOOKS_APPLY

/* Stages; the cheap ones go in in this order and come out in reverse. */
#define MLA_TONE 0x01u		/* the tick's (mla_tone_tick) */
#define MLA_SHARP 0x02u
#define MLA_CBCR 0x04u
#define MLA_SX 0x08u
#define MLA_MATRIX 0x10u	/* main_cmx, fed by the tick */
#define MLA_WB 0x20u		/* main_looks_wb.c, fed by the tick */

#define MLA_PASSES 3u		/* switch or tone passes per call; the rest is the next tick's */

/* The stages live view computes only at a recompute, and the posts per change of them. A lost post
   holds one of the 32 shared CPU0->CPU2 cpucall slots for the boot: posting stops after
   MLA_LV_LOST_MAX losses, or after MLA_LV_REFUSED_MAX refused posts in a row (1 s of ticks). */
#define MLA_LV_STAGES (MLA_SHARP | MLA_CBCR | MLA_SX)
#define MLA_LV_POSTS 3u
#define MLA_LV_LOST_MAX 3u
#define MLA_LV_REFUSED_MAX 20u

#define MLA_FNV_BASIS 0x811C9DC5u
#define MLA_FNV_PRIME 0x01000193u

_Static_assert(FENYKL_LOOK_SHARP_N == FENYKL_LOOKS_SHARP_N, "the compiler's sharpness table");
_Static_assert(FENYKL_LOOK_GAINS_N == FENYKL_LOOKS_CBCR_N, "the compiler's gain pairs");
_Static_assert(FENYKL_LOOK_SX_N == FENYKL_LOOKS_SIXAXIS_N, "the compiler's six-axis arrays");

/* The heap block: the stock tone tables, read once, and the look's tone map. */
struct mla_heap {
	uint16_t stock[FENYKL_LOOK_TONES][FENYKL_LOOKS_TONE_N];
	uint16_t map[FENYKL_LOOKS_TONE_MAP_N];
};

/* Read by the firmware on any core through the pair pointers: .shared lines, used uncached. */
struct mla_pairs {
	uint16_t p[2][FENYKL_LOOK_GAINS_N][2];
};

static FENYKL_SHARED struct mla_pairs mla_pairs;

/* Side k's six-axis arrays, loaded by fragment k (main_looks_frag.S) on any core, uncached. */
struct mla_sx {
	int16_t a1[FENYKL_LOOK_SX_N], d0[FENYKL_LOOK_SX_N];
};
_Static_assert(sizeof(struct mla_sx) == 24, "main_looks_frag.S strides mla_sx by 24");

FENYKL_SHARED struct mla_sx mla_sx[2];
/* The fragments' jump target, read by them (no firmware name in main's assembly). */
const uint32_t mla_sx_tail = FENYKL_LOOK_SX_TAIL;
extern const char mla_frag0[], mla_frag1[];

struct mla_state {
	const struct fenykl_look *looks;
	struct mla_heap *heap;
	bool ready;		/* stock tables read and checked */
	/* under fenykl_irq_save */
	int32_t want;		/* the look the current entry names, -1 none */
	bool gate;
	bool bracket_unread;	/* the bracketing prop was unreadable once */
	bool play;		/* playback closed the gate; live view opens it again */
	bool busy;		/* a context is writing the cheap stages */
	uint32_t seq;		/* +1 on every change of want or gate */
	uint32_t changed;	/* stages written since the tick last logged them */
	const struct fenykl_look_colour *matrix;	/* passed to main_cmx */
	/* the holder's: the cheap stages */
	int32_t in;		/* the look whose stages are in, -1 none */
	uint32_t stages;	/* stages holding look `in` */
	uint32_t sides;		/* stages whose pointer uses side 1 (Cb/Cr, six-axis) */
	uint32_t failed;	/* stages off for the boot */
	uint32_t gone;		/* stages with a word the firmware rewrote */
	uint16_t sharp[FENYKL_LOOK_SHARP_N];	/* our last write */
	/* the tick's: Y tone */
	int32_t tone_in;	/* the look the tone tables went to last, -1 none */
	bool tone_held;		/* the tables hold a look's write */
	bool tone_failed;	/* off for the boot */
	uint32_t tone_fnv[FENYKL_LOOK_TONES];	/* of our last write */
	/* the tick's: the live-view recompute */
	bool lv_want;		/* a post is due */
	bool lv_off;		/* no more posts this boot */
	uint32_t lv_tries;	/* posts since the stages last changed */
	uint32_t lv_refused_run;	/* refused posts since the last post */
	/* counters */
	uint32_t sets, deferred, switches, refreshes, max_us, tone_us, mask_us;
	uint32_t lv_posts, lv_forced, lv_retries, lv_lost, lv_refused;
	uint32_t settle_caps, tone_caps;	/* calls that stopped at MLA_PASSES */
};

static struct mla_state mla;

/* FNV-1a of n u16 in memory order (the image's bytes). */
static uint32_t mla_fnv(const volatile uint16_t *v, unsigned int n)
{
	uint32_t h = MLA_FNV_BASIS;

	for (unsigned int i = 0; i < n; i++) {
		uint16_t x = v[i];

		h = (h ^ (x & 0xFFu)) * MLA_FNV_PRIME;
		h = (h ^ (x >> 8)) * MLA_FNV_PRIME;
	}
	return h;
}

static volatile uint16_t *mla_tone(unsigned int s)
{
	return FENYKL_UNCACHED(fenykl_look_tone(s));
}

static volatile uint16_t *mla_sharp(void)
{
	return FENYKL_UNCACHED(fenykl_look_sharp());
}

static volatile uint32_t *mla_gains(void)
{
	return FENYKL_UNCACHED(fenykl_look_gains());
}

static uint32_t mla_pair(uint32_t side, unsigned int i)
{
	return (uint32_t)FENYKL_SHARED_PTR(mla_pairs)->p[side][i];
}

static const struct fenykl_look_params *mla_params(int32_t look)
{
	return &mla.looks[look].p;
}

/* The side a stage's pointer uses, and the one a new look is built into. */
static uint32_t mla_side(uint32_t stage)
{
	return !!(mla.sides & stage);
}

static uint32_t mla_standby(uint32_t stage)
{
	return mla.stages & stage ? !mla_side(stage) : mla_side(stage);
}

static void mla_set_side(uint32_t stage, uint32_t side)
{
	mla.sides = side ? mla.sides | stage : mla.sides & ~stage;
}

/* A stage whose parameters are all neutral stays stock. */
static bool mla_neutral(const struct fenykl_look_params *p, uint32_t stage)
{
	const struct fenykl_look_tone *t = &p->tone;
	const struct fenykl_look_colour *c = &p->colour;

	switch (stage) {
	case MLA_TONE:
		return !(t->blacks | t->shadows | t->midtones | t->highlights | t->whites |
			 t->contrast);
	case MLA_SHARP:
		return !p->look.sharpness;
	case MLA_CBCR:
		return !(c->saturation | c->cb | c->cr | c->mono);
	case MLA_MATRIX:
		return !(c->mix_r_g | c->mix_r_b | c->mix_g_r | c->mix_g_b | c->mix_b_r | c->mix_b_g);
	case MLA_WB:
		return !(c->warmth | c->tint);
	default:
		for (unsigned int i = 0; i < sizeof(p->sixaxis); i++)
			if (((const int8_t *)&p->sixaxis)[i])
				return false;
		return true;
	}
}

/* --- Y tone: the seven tables in place, written by the tick only --- */

/* One masked region per table, written through the uncached alias: a CPU0 reader through the
   cache may still mix two looks until the pass's closing flush (sdk/docs/looks.md 10.2). */
static void mla_tone_put(unsigned int s, const uint16_t *v)
{
	volatile uint16_t *t = mla_tone(s);
	uint32_t psw = fenykl_irq_save(), t0 = FENYKL_TIMER_NOW(), us;

	for (unsigned int i = 0; i < FENYKL_LOOKS_TONE_N; i++)
		t[i] = v[i];
	us = (FENYKL_TIMER_NOW() - t0) & FENYKL_TIMER_MASK;
	fenykl_irq_restore(psw);
	if (us > mla.mask_us)
		mla.mask_us = us;
}

/* Every table that holds our last write gets its stock back; one that holds neither is left. */
static void mla_tone_out(void)
{
	for (unsigned int s = 0; s < FENYKL_LOOK_TONES; s++) {
		uint32_t h = mla_fnv(mla_tone(s), FENYKL_LOOKS_TONE_N);

		if (h == mla.tone_fnv[s]) {
			mla_tone_put(s, mla.heap->stock[s]);
			mla.tone_fnv[s] = fenykl_look_tone_fnv(s);
		} else if (h != fenykl_look_tone_fnv(s))
			fenykl_log_err(&main_looks_log, "tone %08x: FNV %08x not ours: left",
				       fenykl_look_tone(s), h);
	}
}

/* Each table = A(its stock), composed unmasked and then copied; one holding neither stock nor
   our last write turns the stage off. */
static bool mla_tone_look(int32_t look)
{
	uint16_t v[FENYKL_LOOKS_TONE_N];

	fenykl_looks_tone_map(&mla_params(look)->tone, mla.heap->map);
	for (unsigned int s = 0; s < FENYKL_LOOK_TONES; s++) {
		uint32_t h;

		fenykl_looks_tone_compose(mla.heap->map, mla.heap->stock[s], v);
		h = mla_fnv(mla_tone(s), FENYKL_LOOKS_TONE_N);
		if (h != fenykl_look_tone_fnv(s) && !(mla.tone_held && h == mla.tone_fnv[s])) {
			fenykl_log_err(&main_looks_log, "tone %08x: FNV %08x: stage off",
				       fenykl_look_tone(s), h);
			mla_tone_out();
			return false;
		}
		mla_tone_put(s, v);
		mla.tone_fnv[s] = mla_fnv(v, FENYKL_LOOKS_TONE_N);
	}
	return true;
}

/* The tables from look tone_in to look `to` (-1 stock), directly look to look. */
static void mla_tone_to(int32_t to)
{
	bool before = mla.tone_held;
	bool look = to >= 0 && !mla.tone_failed && !mla_neutral(mla_params(to), MLA_TONE);
	uint32_t psw;

	mla.tone_in = to;
	/* stock stays stock: no write, no flush */
	if (!before && !look)
		return;
	fenykl_dcache_flush();
	if (look) {
		mla.tone_held = mla_tone_look(to);
		mla.tone_failed = !mla.tone_held;
	} else {
		mla_tone_out();
		mla.tone_held = false;
	}
	fenykl_dcache_flush();
	psw = fenykl_irq_save();
	if (before || mla.tone_held)
		mla.changed |= MLA_TONE;
	fenykl_irq_restore(psw);
	fenykl_log_info(&main_looks_log, "tone %d in: %02x, failed %02x", to,
			mla.tone_held ? MLA_TONE : 0, mla.tone_failed ? MLA_TONE : 0);
}

/* Tone follows the wanted look outside the busy protocol (no other context writes it): a set
   during a pass is taken by the next pass of the same tick, up to MLA_PASSES. */
static void mla_tone_tick(void)
{
	uint32_t t0 = FENYKL_TIMER_NOW(), us, psw;
	int32_t to;

	for (unsigned int pass = 0;; pass++) {
		psw = fenykl_irq_save();
		to = mla.gate ? mla.want : -1;
		fenykl_irq_restore(psw);
		if (to == mla.tone_in)
			break;
		if (pass == MLA_PASSES) {
			if (!mla.tone_caps++)
				fenykl_log_warn(&main_looks_log, "tone: %u passes, rest next tick",
						MLA_PASSES);
			break;
		}
		mla_tone_to(to);
	}
	us = (FENYKL_TIMER_NOW() - t0) & FENYKL_TIMER_MASK;
	if (us > mla.tone_us)
		mla.tone_us = us;
}

/* --- sharpness: the gain table in place --- */

static bool mla_sharp_holds(const uint16_t *v)
{
	volatile uint16_t *t = mla_sharp();

	for (unsigned int i = 0; i < FENYKL_LOOK_SHARP_N; i++)
		if (t[i] != (v ? v[i] : fenykl_look_sharp_stock(i)))
			return false;
	return true;
}

static void mla_sharp_put(const uint16_t *v)
{
	volatile uint16_t *t = mla_sharp();
	uint32_t psw = fenykl_irq_save();

	for (unsigned int i = 0; i < FENYKL_LOOK_SHARP_N; i++)
		t[i] = v ? v[i] : fenykl_look_sharp_stock(i);
	fenykl_irq_restore(psw);
}

static void mla_sharp_out(void)
{
	if (mla_sharp_holds(mla.sharp)) {
		mla_sharp_put(NULL);
		return;
	}
	if (!mla_sharp_holds(NULL))
		fenykl_log_err(&main_looks_log, "sharpness %08x not ours: left", fenykl_look_sharp());
}

static bool mla_sharp_in(int32_t look)
{
	uint16_t stock[FENYKL_LOOK_SHARP_N];

	if (!mla_sharp_holds(NULL) && !(mla.stages & MLA_SHARP && mla_sharp_holds(mla.sharp))) {
		fenykl_log_err(&main_looks_log, "sharpness %08x: [0] %u: stage off",
			       fenykl_look_sharp(), mla_sharp()[0]);
		return false;
	}
	for (unsigned int i = 0; i < FENYKL_LOOK_SHARP_N; i++)
		stock[i] = fenykl_look_sharp_stock(i);
	fenykl_looks_sharp_table(mla_params(look)->look.sharpness, stock, mla.sharp);
	mla_sharp_put(mla.sharp);
	mla.stages |= MLA_SHARP;
	return true;
}

/* --- Cb/Cr: the eleven pointers to one of two pair sets --- */

/* Word i holds stock or the active set's pair i (while the stage holds a look). */
static bool mla_gain_ours(unsigned int i, uint32_t v)
{
	return v == fenykl_look_gains_stock(i) ||
	       (mla.stages & MLA_CBCR && v == mla_pair(mla_side(MLA_CBCR), i));
}

/* Every word that holds a pair of ours gets its stock back; others are left. */
static void mla_cbcr_out(void)
{
	volatile uint32_t *g = mla_gains();
	unsigned int left = 0;
	uint32_t psw;

	fenykl_dcache_flush();
	psw = fenykl_irq_save();
	for (unsigned int i = 0; i < FENYKL_LOOK_GAINS_N; i++) {
		if (g[i] == mla_pair(0, i) || g[i] == mla_pair(1, i))
			g[i] = fenykl_look_gains_stock(i);
		left += g[i] != fenykl_look_gains_stock(i);
	}
	fenykl_irq_restore(psw);
	if (left)
		fenykl_log_err(&main_looks_log, "gains: %u words not ours: left", left);
}

/* The standby set from the look, then all eleven words to it in one masked region. */
static bool mla_cbcr_in(int32_t look)
{
	volatile uint16_t (*pairs)[2];
	volatile uint32_t *g = mla_gains();
	uint16_t stock[FENYKL_LOOK_GAINS_N][2], out[FENYKL_LOOK_GAINS_N][2];
	uint32_t to = mla_standby(MLA_CBCR), psw;
	unsigned int i;

	pairs = FENYKL_SHARED_PTR(mla_pairs)->p[to];
	for (i = 0; i < FENYKL_LOOK_GAINS_N; i++) {
		const volatile uint16_t *p = FENYKL_UNCACHED(fenykl_look_gains_stock(i));

		stock[i][0] = p[0];
		stock[i][1] = p[1];
	}
	fenykl_looks_cbcr_table(&mla_params(look)->colour, stock, out);
	for (i = 0; i < FENYKL_LOOK_GAINS_N; i++) {
		pairs[i][0] = out[i][0];
		pairs[i][1] = out[i][1];
	}
	/* no cache line of the pairs or the words is older than the stores */
	fenykl_dcache_flush();
	psw = fenykl_irq_save();
	for (i = 0; i < FENYKL_LOOK_GAINS_N && mla_gain_ours(i, g[i]); i++)
		g[i] = mla_pair(to, i);
	fenykl_irq_restore(psw);
	mla_set_side(MLA_CBCR, to);
	mla.stages |= MLA_CBCR;
	if (i == FENYKL_LOOK_GAINS_N)
		return true;
	fenykl_log_err(&main_looks_log, "gains [%u] = %08x: stage off", i, g[i]);
	mla_cbcr_out();
	return false;
}

/* --- six-axis: Natural's fn word to one of two fragments --- */

static uint32_t mla_frag(uint32_t side)
{
	return (uint32_t)(side ? mla_frag1 : mla_frag0);
}

static volatile uint32_t *mla_sx_fn(void)
{
	return FENYKL_UNCACHED(fenykl_look_sx_entry() + 4u);
}

/* A fragment of ours back to the stock fn; another word is left. */
static void mla_sx_out(void)
{
	volatile uint32_t *fn = mla_sx_fn();
	uint32_t psw = fenykl_irq_save(), v = *fn;
	bool ours = v == mla_frag(0) || v == mla_frag(1);

	if (ours)
		*fn = fenykl_look_sx_stock();
	fenykl_irq_restore(psw);
	if (!ours && v != fenykl_look_sx_stock())
		fenykl_log_err(&main_looks_log, "six-axis fn %08x not ours: left", v);
}

/* The standby arrays from the look and the stock ones (image constants), then the fn word from
   stock or the active fragment to the standby one. Stock is taken also while the stage holds a
   look (a word the firmware rewrote), as Cb/Cr takes a stock word. */
static bool mla_sx_in(int32_t look)
{
	volatile uint32_t *fn = mla_sx_fn();
	uint32_t to = mla_standby(MLA_SX), from, v, psw;
	struct mla_sx *x = (struct mla_sx *)&FENYKL_SHARED_PTR(mla_sx)[0][to];
	bool ok;

	fenykl_looks_sixaxis(&mla_params(look)->sixaxis, (const int16_t *)fenykl_look_sx_a1(),
			     (const int16_t *)fenykl_look_sx_d0(), x->a1, x->d0);
	from = mla.stages & MLA_SX ? mla_frag(mla_side(MLA_SX)) : fenykl_look_sx_stock();
	psw = fenykl_irq_save();
	v = *fn;
	ok = v == from || v == fenykl_look_sx_stock();
	if (ok)
		*fn = mla_frag(to);
	fenykl_irq_restore(psw);
	if (!ok) {
		fenykl_log_err(&main_looks_log, "six-axis fn %08x: stage off", v);
		return false;
	}
	mla_set_side(MLA_SX, to);
	mla.stages |= MLA_SX;
	return true;
}

/* --- the switch --- */

static void mla_stage_out(uint32_t stage)
{
	if (!(mla.stages & stage))
		return;
	if (stage == MLA_SHARP)
		mla_sharp_out();
	else if (stage == MLA_CBCR)
		mla_cbcr_out();
	else
		mla_sx_out();
	mla.stages &= ~stage;
	mla.gone &= ~stage;
}

/* The stage to look `to` (-1 stock); a failed check turns it off for the boot. */
static void mla_stage(uint32_t stage, int32_t to)
{
	bool ok;

	if (to < 0 || mla.failed & stage || mla_neutral(mla_params(to), stage)) {
		mla_stage_out(stage);
		return;
	}
	if (stage == MLA_SHARP)
		ok = mla_sharp_in(to);
	else if (stage == MLA_CBCR)
		ok = mla_cbcr_in(to);
	else
		ok = mla_sx_in(to);
	if (ok) {
		mla.gone &= ~stage;
		return;
	}
	mla.failed |= stage;
	mla.stages &= ~stage;
}

/* The cheap stages from look `in` to look `to`: in, six-axis last (the one stock word replaced);
   out, the reverse; look to look directly. Holder only. */
static void mla_switch(int32_t to)
{
	static const uint32_t order[] = { MLA_SHARP, MLA_CBCR, MLA_SX };
	uint32_t before = mla.stages, psw;
	unsigned int n = sizeof(order) / sizeof(order[0]);

	fenykl_dcache_flush();
	for (unsigned int k = 0; k < n; k++)
		mla_stage(order[to < 0 ? n - 1 - k : k], to);
	fenykl_dcache_flush();
	mla.in = to;
	mla.switches++;
	psw = fenykl_irq_save();
	mla.changed |= before | mla.stages;
	fenykl_irq_restore(psw);
	fenykl_log_info(&main_looks_log, "look %d in: %02x, failed %02x", to, mla.stages,
			mla.failed);
}

/*
 * Applies the wanted state, unless another context holds the stages (it sees seq and loops, up to
 * MLA_PASSES switches; the tick settles the rest) or the stock tables are not read yet (the tick
 * settles after mla_ready). CPU0 only.
 */
static void mla_settle(void)
{
	uint32_t psw, seq, capped = 0;
	int32_t to;

	if (FENYKL_CORE_ID() != 0)
		return;
	psw = fenykl_irq_save();
	if (mla.busy || !mla.ready) {
		mla.deferred++;
		fenykl_irq_restore(psw);
		return;
	}
	mla.busy = true;
	for (unsigned int pass = 1;; pass++) {
		seq = mla.seq;
		to = mla.gate ? mla.want : -1;
		fenykl_irq_restore(psw);
		if (to != mla.in)
			mla_switch(to);
		psw = fenykl_irq_save();
		if (mla.seq == seq)
			break;
		if (pass == MLA_PASSES) {
			capped = ++mla.settle_caps;
			break;
		}
	}
	mla.busy = false;
	fenykl_irq_restore(psw);
	if (capped == 1)
		fenykl_log_warn(&main_looks_log, "settle: %u passes, rest next tick", MLA_PASSES);
}

void main_looks_want(int32_t look)
{
	uint32_t t0 = FENYKL_TIMER_NOW(), us, psw;

	psw = fenykl_irq_save();
	mla.want = look;
	mla.seq++;
	mla.sets++;
	fenykl_irq_restore(psw);
	mla_settle();
	us = (FENYKL_TIMER_NOW() - t0) & FENYKL_TIMER_MASK;
	if (us > mla.max_us)
		mla.max_us = us;
}

/* --- the tick --- */

static uint32_t mla_failed(void)
{
	return mla.failed | (mla.tone_failed ? MLA_TONE : 0);
}

/* The stock tables: each tone table copied and checked against the image, the sharpness gains
   and the gain pointers checked. A stage whose check fails is off for the boot. */
static void mla_ready(void)
{
	volatile uint32_t *g = mla_gains();
	uint32_t key, fn;
	unsigned int i;

	for (unsigned int s = 0; s < FENYKL_LOOK_TONES; s++) {
		volatile uint16_t *t = mla_tone(s);
		uint32_t h;

		for (i = 0; i < FENYKL_LOOKS_TONE_N; i++)
			mla.heap->stock[s][i] = t[i];
		h = mla_fnv(mla.heap->stock[s], FENYKL_LOOKS_TONE_N);
		if (h == fenykl_look_tone_fnv(s))
			continue;
		mla.tone_failed = true;
		fenykl_log_err(&main_looks_log, "stock tone %08x: FNV %08x, image %08x",
			       fenykl_look_tone(s), h, fenykl_look_tone_fnv(s));
	}
	if (!mla_sharp_holds(NULL)) {
		mla.failed |= MLA_SHARP;
		fenykl_log_err(&main_looks_log, "stock sharpness %08x: [0] %u", fenykl_look_sharp(),
			       mla_sharp()[0]);
	}
	for (i = 0; i < FENYKL_LOOK_GAINS_N; i++) {
		if (g[i] == fenykl_look_gains_stock(i))
			continue;
		mla.failed |= MLA_CBCR;
		fenykl_log_err(&main_looks_log, "stock gains [%u] = %08x, want %08x", i, g[i],
			       fenykl_look_gains_stock(i));
		break;
	}
	key = fenykl_rd32(fenykl_look_sx_entry());
	fn = *mla_sx_fn();
	if (key != FENYKL_LOOK_SX_KEY || fn != fenykl_look_sx_stock() || !fenykl_look_sx_tail_ok()) {
		mla.failed |= MLA_SX;
		fenykl_log_err(&main_looks_log, "stock six-axis %08x %08x or its tail", key, fn);
	}
	main_looks_wb_ready();
	mla.ready = true;
	fenykl_log_info(&main_looks_log, "ready: failed stages %02x", mla_failed());
}

/* The pointer words while a look holds them: a word the firmware rewrote is logged once and
   left. */
static void mla_verify(void)
{
	volatile uint32_t *g = mla_gains();
	uint32_t psw = fenykl_irq_save(), v;
	bool held = mla.busy;

	mla.busy = true;
	fenykl_irq_restore(psw);
	if (held)
		return;
	for (unsigned int i = 0; mla.stages & MLA_CBCR && !(mla.gone & MLA_CBCR) &&
			    i < FENYKL_LOOK_GAINS_N; i++) {
		if (g[i] == mla_pair(mla_side(MLA_CBCR), i))
			continue;
		mla.gone |= MLA_CBCR;
		fenykl_log_err(&main_looks_log, "gains [%u] = %08x, not ours: left", i, g[i]);
	}
	v = *mla_sx_fn();
	if (mla.stages & MLA_SX && !(mla.gone & MLA_SX) && v != mla_frag(mla_side(MLA_SX))) {
		mla.gone |= MLA_SX;
		fenykl_log_err(&main_looks_log, "six-axis fn %08x, not ours: left", v);
	}
	mla.busy = false;
}

/*
 * The live-view recompute: posted in the tick after a key-gated stage changed (sets in one tick
 * or while a post is unanswered share one post), its answer collected in a later tick. An answer
 * that found a module but wrote none (its key was not Natural's at that moment: a job with
 * another key in flight, or still invalid) posts again, up to MLA_LV_POSTS posts per change; one
 * that found none is final (live view is not running, and its restart computes everything). A
 * lost post is not posted again: the next change posts.
 */
static void mla_lv_answer(void)
{
	struct fenykl_look_lv_answer a;
	int r = fenykl_look_lv_recompute_answer(&a);

	if (r == FENYKL_CPU2_ETIMEOUT) {
		mla.lv_lost++;
		fenykl_log_warn(&main_looks_log, "lv recompute: post lost (%u)", mla.lv_lost);
		if (mla.lv_lost < MLA_LV_LOST_MAX)
			return;
		mla.lv_off = true;
		fenykl_log_warn(&main_looks_log, "lv recompute: off, %u posts lost", mla.lv_lost);
		return;
	}
	if (r)
		return;
	if (a.written)
		mla.lv_forced++;
	fenykl_log_info(&main_looks_log, "lv recompute: ctx %04x, written %04x", a.found, a.written);
	/* lv_want already set: a change re-armed it, not a retry */
	if (a.found && !a.written && !mla.lv_want && mla.lv_tries < MLA_LV_POSTS) {
		mla.lv_want = true;
		mla.lv_retries++;
	}
}

static void mla_lv_tick(uint32_t changed)
{
	int r;

	if (changed & MLA_LV_STAGES) {
		mla.lv_want = true;
		mla.lv_tries = 0;
	}
	mla_lv_answer();
	if (!mla.lv_want || mla.lv_off)
		return;
	r = fenykl_look_lv_recompute();
	if (r == FENYKL_CPU2_EBUSY)
		return;
	if (r) {
		mla.lv_refused++;
		mla.lv_refused_run++;
		if (mla.lv_refused == 1)
			fenykl_log_warn(&main_looks_log, "lv recompute: post %d", r);
		if (mla.lv_refused_run < MLA_LV_REFUSED_MAX)
			return;
		mla.lv_off = true;
		fenykl_log_warn(&main_looks_log, "lv recompute: off, %u posts refused in a row",
				mla.lv_refused_run);
		return;
	}
	mla.lv_want = false;
	mla.lv_refused_run = 0;
	mla.lv_tries++;
	mla.lv_posts++;
}

void main_looks_apply_tick(void)
{
	const struct fenykl_look_colour *m;
	struct fenykl_pmode_stats ps;
	struct fenykl_shot_cond sc;
	uint32_t psw, changed;
	int32_t in;
	int bracket;
	bool gate, wb;

	if (!mla.heap)
		return;
	if (!mla.ready) {
		fenykl_pmode_get_stats(&ps);
		if (!ps.n)
			return;
		mla_ready();
	}
	bracket = fenykl_look_bracketing();
	if (bracket < 0 && !mla.bracket_unread) {
		mla.bracket_unread = true;
		fenykl_log_err(&main_looks_log, "bracketing unreadable: gate closed");
	}
	/* in-camera RAW edits develop stock: playback or an edit screen (the Playback Menu's Edit
	   skips playback) closes the gate once no still is in flight (none in the still pool, takes
	   not sent to another pool, those idle), and only a live-view super state opens it */
	if (FENYKL_GUI_SUPER(fenykl_gui_state()) == FENYKL_GUI_SS_LV) {
		mla.play = false;
	} else if (!mla.play && (fenykl_gui_playback() || fenykl_gui_edit())) {
		fenykl_shot_cond(&sc);
		mla.play = !sc.still_used && !sc.still_shared &&
			   !sc.other_used;
	}
	gate = !bracket && fenykl_still_dial_pasm() && !mla.play;
	if (gate != mla.gate) {
		psw = fenykl_irq_save();
		mla.gate = gate;
		mla.seq++;
		fenykl_irq_restore(psw);
		fenykl_log_info(&main_looks_log, "gate %s", gate ? "open" : "closed");
	}
	mla_verify();
	mla_settle();
	mla_tone_tick();
	in = mla.in;
	m = in >= 0 && !mla_neutral(mla_params(in), MLA_MATRIX) ? &mla_params(in)->colour : NULL;
#if FENYKL_HAS_WB_BASE
	main_cmx_set_look(m);
#endif
	wb = main_looks_wb_tick(in >= 0 && !mla_neutral(mla_params(in), MLA_WB) ?
				&mla_params(in)->colour : NULL);
	psw = fenykl_irq_save();
	if (wb)
		mla.changed |= MLA_WB;
	if (m != mla.matrix)
		mla.changed |= MLA_MATRIX;
	mla.matrix = m;
	changed = mla.changed;
	mla.changed = 0;
	fenykl_irq_restore(psw);
	if (changed) {
		mla.refreshes++;
		fenykl_log_info(&main_looks_log, "lv refresh: stages %02x", changed);
	}
	mla_lv_tick(changed);
}

void main_looks_apply_start(const struct fenykl_look *looks)
{
	mla.looks = looks;
	mla.want = -1;
	mla.in = -1;
	mla.tone_in = -1;
	mla.heap = fenykl_malloc(sizeof(*mla.heap));
	if (!mla.heap)
		fenykl_log_err(&main_looks_log, "heap %u B refused: no effects",
			       sizeof(*mla.heap));
}

void main_looks_apply_status(void)
{
	fenykl_log_info(&main_looks_log, "apply: in %d stages %02x failed %02x gone %02x", mla.in,
			mla.stages | (mla.tone_held ? MLA_TONE : 0), mla_failed(), mla.gone);
	fenykl_log_info(&main_looks_log, "  sets %u defer %u switch %u refresh %u", mla.sets,
			mla.deferred, mla.switches, mla.refreshes);
	fenykl_log_info(&main_looks_log, "  lv posts %u forced %u retries %u", mla.lv_posts,
			mla.lv_forced, mla.lv_retries);
	fenykl_log_info(&main_looks_log, "  lv lost %u refused %u, off %d", mla.lv_lost,
			mla.lv_refused, mla.lv_off);
	fenykl_log_info(&main_looks_log, "  set max %u us, gate %d, cap %u", mla.max_us, mla.gate,
			mla.settle_caps);
	fenykl_log_info(&main_looks_log, "  tone %d cap %u, max %u us, mask max %u us", mla.tone_in,
			mla.tone_caps, mla.tone_us, mla.mask_us);
	main_looks_wb_status();
}
#endif

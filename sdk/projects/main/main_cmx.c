/*
 * main: the colour-matrix bases' registry words, plugin task side (body.h wb_base). While a
 * transform is wanted (the R/B swap: rows 0 and 2 exchanged; with looks, also the current look's
 * matrix L, fitted against the per-light products of the stock bases), each base's registry word
 * points at a copy of the stock base under it, so every live-view and still matrix the firmware
 * computes from it follows; none wanted puts the stock words back. All registry work is done in
 * the tick (main_cmx_base.c), which re-asserts the copies against a rebuilt or moved registry. Logs
 * each base's registry word and stock coefficients (on the card before its first store) and every
 * store.
 */
#include "main.h"
#include "main_cmx.h"
#include "main_rbswap.h"
#if MAIN_LOOKS
#include <looks_compile.h>
#endif

#define MAIN_CMX_FLUSH_TRIES 20u	/* ticks a busy flusher may delay a first store */

struct main_cmx_state {
	bool swap;		/* main_cmx_set_swap */
	bool on;		/* copies wanted, as last applied */
	bool flush_due;		/* a stock was logged and is not on the card yet */
	bool refused;		/* a refused or waiting base was logged since the enable */
	bool logged[FENYKL_WB_BASE_N];	/* the base's stock was logged since the enable */
	unsigned int flush_tries;
	uint32_t stores, foreign, moves, lost;
#if MAIN_LOOKS
	const struct fenykl_look_colour *look;	/* main_cmx_set_look */
	const struct fenykl_look_colour *fit;	/* the look l was fitted for */
	bool fit_swap;		/* and the swap */
	bool l_on;		/* l is a fitted look matrix, not the identity */
	int16_t l[FENYKL_WB_MAT_N];
#endif
};

static struct main_cmx_state main_cmx_st;

void main_cmx_log_mat(const volatile int16_t *m)
{
	for (unsigned int r = 0; r < 3; r++)
		fenykl_log_info(&main_rbswap_log, "  r%u %d %d %d", r, m[3 * r], m[3 * r + 1],
				m[3 * r + 2]);
}

void main_cmx_set_swap(bool on)
{
	main_cmx_st.swap = on;
}

#if MAIN_LOOKS
void main_cmx_set_look(const struct fenykl_look_colour *c)
{
	main_cmx_st.look = c;
}

/* S x L x stock. */
static void main_cmx_look_xf(int16_t *out, const int16_t *stock)
{
	fenykl_looks_matrix_mul(main_cmx_st.l, stock, main_cmx_st.fit_swap, out);
}

/* The per-light products B x M >> 8 of the stock bases; false if an object is no matrix. */
static bool main_cmx_products(int16_t (*p)[FENYKL_WB_MAT_N])
{
	int16_t b[FENYKL_WB_BASE_N][FENYKL_WB_MAT_N];
	unsigned int i, n, r, c, k;

	for (i = 0; i < FENYKL_WB_BASE_N; i++) {
		uint32_t o = main_cmx_base_stock(i);
		const volatile int16_t *v = FENYKL_UNCACHED(o);

		if (!fenykl_dram_ptr(o, 2))
			return false;
		for (c = 0; c < FENYKL_WB_MAT_N; c++)
			b[i][c] = v[c];
	}
	for (n = 0; n < FENYKL_WB_LIGHT_N; n++) {
		uint32_t o = fenykl_wb_light(n);
		const volatile int16_t *m = FENYKL_UNCACHED(o);
		const int16_t *bi = b[fenykl_wb_light_base(n)];

		if (!fenykl_dram_ptr(o, 2))
			return false;
		for (r = 0; r < 3; r++) {
			for (c = 0; c < 3; c++) {
				int32_t s = 0;

				for (k = 0; k < 3; k++)
					s += bi[3 * r + k] * m[3 * k + c];
				p[n][3 * r + c] = (int16_t)(s >> 8);
			}
		}
	}
	return true;
}

/* L for the wanted look and swap: the look's mix fitted against the products, else I. */
static void main_cmx_refit(void)
{
	static const struct fenykl_look_colour none;
	struct main_cmx_state *st = &main_cmx_st;
	int16_t p[FENYKL_WB_LIGHT_N][FENYKL_WB_MAT_N];
	int t;

	st->fit = st->look;
	st->fit_swap = st->swap;
	st->l_on = false;
	fenykl_looks_mix_matrix(&none, st->l);
	if (!st->look)
		return;
	if (!main_cmx_products(p)) {
		fenykl_log_err(&main_rbswap_log, "matrix look: no base/light matrix: off");
		return;
	}
	fenykl_looks_mix_matrix(st->look, st->l);
	t = fenykl_looks_matrix_fit(st->l, (const int16_t (*)[FENYKL_WB_MAT_N])p,
				    FENYKL_WB_LIGHT_N, st->swap);
	st->l_on = t >= 0;
	fenykl_log(&main_rbswap_log, st->l_on ? FENYKL_LOG_INFO : FENYKL_LOG_ERROR,
		   "matrix look t %d swap %d", t, st->swap);
}
#else
#define main_cmx_look_xf main_rbswap_pxm
#endif

/* Base i's registry word and stock coefficients, once per enable; false while it has none. */
static bool main_cmx_log_stock(unsigned int i)
{
	struct main_cmx_state *st = &main_cmx_st;
	uint32_t slot = fenykl_wb_base_slot(i), obj = fenykl_rd32(slot);

	if (st->logged[i])
		return true;
	if (!fenykl_dram_ptr(obj, 2)) {
		if (!st->refused)
			fenykl_log_err(&main_rbswap_log, "base %u slot %08x obj %08x: waiting", i,
				       slot, obj);
		st->refused = true;
		return false;
	}
	fenykl_log_info(&main_rbswap_log, "base %u slot %08x head %08x stock %08x", i, slot,
			fenykl_wb_base_head(slot), obj);
	main_cmx_log_mat(FENYKL_UNCACHED(obj));
	st->logged[i] = true;
	st->flush_due = true;
	return true;
}

static void main_cmx_log_refused(unsigned int i, int r, uint32_t slot, uint32_t v)
{
	struct main_cmx_state *st = &main_cmx_st;

	if (r == MAIN_CMX_CHANGED) {
		fenykl_log_warn(&main_rbswap_log, "base %u slot %08x changed during the store", i, slot);
		return;
	}
	if (st->refused)
		return;
	st->refused = true;
	if (r == MAIN_CMX_ENTRY)
		fenykl_log_err(&main_rbswap_log, "base %u slot %08x entry %08x not the base's", i, slot,
			       fenykl_wb_base_head(slot));
	else
		fenykl_log_err(&main_rbswap_log, "base %u slot %08x obj %08x invalid", i, slot, v);
}

/* r: main_cmx_base_assert's result for base i, whose slot held v before. */
static void main_cmx_log_assert(unsigned int i, int r, uint32_t slot, uint32_t v)
{
	struct main_cmx_state *st = &main_cmx_st;
	const struct main_cmx_base *b = main_cmx_base_get(i);
	const volatile int16_t *copy = main_cmx_base_copy(i, b->side);

	if (r < 0) {
		main_cmx_log_refused(i, r, slot, v);
		return;
	}
	st->stores++;
	if (r == MAIN_CMX_FOREIGN) {
		st->foreign++;
		fenykl_log_warn(&main_rbswap_log, "base %u slot %08x held %08x: copy rebuilt", i, slot,
				v);
	} else if (r == MAIN_CMX_MOVED) {
		st->moves++;
		fenykl_log_warn(&main_rbswap_log, "base %u moved to slot %08x (held %08x)", i, slot, v);
	}
	fenykl_log_info(&main_rbswap_log, "base %u stored: slot %08x stock %08x copy %08x", i,
			b->slot, b->stock, (uint32_t)copy);
	main_cmx_log_mat(copy);
}

/* Each base whose stock is logged and on the card; the others wait for a later tick. */
static void main_cmx_assert(void)
{
	struct main_cmx_state *st = &main_cmx_st;
	bool ready[FENYKL_WB_BASE_N];
	unsigned int i;
	int r;

	for (i = 0; i < FENYKL_WB_BASE_N; i++)
		ready[i] = main_cmx_log_stock(i);
	if (st->flush_due) {
		r = fenykl_log_flush();
		if (r == FENYKL_LOG_EBUSY && ++st->flush_tries < MAIN_CMX_FLUSH_TRIES)
			return;
		st->flush_due = false;
		st->flush_tries = 0;
		if (r)
			fenykl_log_warn(&main_rbswap_log, "log flush %d before the store", r);
	}
	for (i = 0; i < FENYKL_WB_BASE_N; i++) {
		uint32_t slot = fenykl_wb_base_slot(i), v = fenykl_rd32(slot);

		if (!ready[i])
			continue;
		r = main_cmx_base_assert(i, main_cmx_look_xf);
		if (r != MAIN_CMX_KEPT)
			main_cmx_log_assert(i, r, slot, v);
	}
}

static void main_cmx_enable(void)
{
	struct main_cmx_state *st = &main_cmx_st;

	for (unsigned int i = 0; i < FENYKL_WB_BASE_N; i++)
		st->logged[i] = false;
	st->on = true;
	st->refused = false;
	st->flush_due = false;
	st->flush_tries = 0;
}

static void main_cmx_disable(void)
{
	struct main_cmx_state *st = &main_cmx_st;
	unsigned int restored = 0, left = 0;

	for (unsigned int i = 0; i < FENYKL_WB_BASE_N; i++) {
		uint32_t slot = main_cmx_base_get(i)->slot;
		uint32_t now = fenykl_wb_base_slot(i);

		if (main_cmx_base_restore(i)) {
			restored += slot != 0;
			continue;
		}
		left++;
		fenykl_log_warn(&main_rbswap_log, "base %u slot %08x, lookup %08x holds %08x: left", i,
				slot, now, fenykl_rd32(now));
	}
	st->lost += left;
	st->on = false;
	fenykl_log_info(&main_rbswap_log, "bases stock: %u restored, %u left", restored, left);
}

/* No transform wanted and never one: no registry write. */
void main_cmx_tick(void)
{
	struct main_cmx_state *st = &main_cmx_st;
	bool want = st->swap;

#if MAIN_LOOKS
	if (st->look != st->fit || st->swap != st->fit_swap)
		main_cmx_refit();
	want = want || st->l_on;
#endif
	if (want && !st->on)
		main_cmx_enable();
	else if (!want && st->on)
		main_cmx_disable();
	if (st->on)
		main_cmx_assert();
}

void main_cmx_status(void)
{
	const struct main_cmx_state *st = &main_cmx_st;

	fenykl_log_info(&main_rbswap_log, "bases %s: stores %u moves %u", st->on ? "copies" : "stock",
			st->stores, st->moves);
	fenykl_log_info(&main_rbswap_log, "  foreign %u lost %u", st->foreign, st->lost);
}

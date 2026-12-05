/*
 * main: the registry work on the colour-matrix bases (body.h wb_base), free of logging and options
 * so that the simulator test (tests/sim/main/) runs it alone. A registry word is changed only by a
 * single aligned 32-bit store, and only while it still holds the value checked (interrupts masked);
 * the stock object is only read; a copy is never written while the slot points at it: a new copy
 * goes into the set the slot does not point at.
 */
#include "main_cmx.h"

struct main_cmx_base_mat {
	int16_t m[FENYKL_WB_MAT_N];
} __attribute__((aligned(4)));

struct main_cmx_base_state {
	struct main_cmx_base base[FENYKL_WB_BASE_N];
};

static struct main_cmx_base_state main_cmx_base_st;

/* Read by the firmware on every core through the registry: .shared lines of their own, so no cached
   data shares them, used through the uncached alias only. */
static FENYKL_SHARED struct main_cmx_base_mat main_cmx_base_mats[MAIN_CMX_SIDES][FENYKL_WB_BASE_N];

static volatile int16_t *main_cmx_base_mat(unsigned int i, unsigned int side)
{
	return FENYKL_UNCACHED(main_cmx_base_mats[side][i].m);
}

const volatile int16_t *main_cmx_base_copy(unsigned int i, unsigned int side)
{
	return main_cmx_base_mat(i, side);
}

const struct main_cmx_base *main_cmx_base_get(unsigned int i)
{
	return &main_cmx_base_st.base[i];
}

/* The set whose copy of base i v is, -1 for none. */
static int main_cmx_base_side(unsigned int i, uint32_t v)
{
	for (unsigned int s = 0; s < MAIN_CMX_SIDES; s++)
		if (v == (uint32_t)main_cmx_base_mat(i, s))
			return (int)s;
	return -1;
}

uint32_t main_cmx_base_stock(unsigned int i)
{
	uint32_t v = fenykl_rd32(fenykl_wb_base_slot(i));

	return main_cmx_base_side(i, v) >= 0 ? main_cmx_base_st.base[i].stock : v;
}

/* Stores new in slot if it still holds old. */
static bool main_cmx_base_cas(uint32_t slot, uint32_t old, uint32_t new)
{
	uint32_t psw = fenykl_irq_save();
	bool same = fenykl_rd32(slot) == old;

	if (same)
		fenykl_wr32(slot, new);
	fenykl_irq_restore(psw);
	return same;
}

/* A stock base: a DRAM object of s16 outside our copies (either alias). */
static bool main_cmx_base_valid(uint32_t stock)
{
	uint32_t a = (uint32_t)FENYKL_UNCACHED(stock);
	uint32_t mats = (uint32_t)FENYKL_UNCACHED(main_cmx_base_mats);

	return fenykl_dram_ptr(stock, 2) && a - mats >= sizeof(main_cmx_base_mats);
}

/* xf of the stock base, read now through the uncached alias. */
static void main_cmx_base_xf(int16_t *s, uint32_t stock, main_cmx_xf xf)
{
	const volatile int16_t *b = FENYKL_UNCACHED(stock);
	int16_t m[FENYKL_WB_MAT_N];

	for (unsigned int i = 0; i < FENYKL_WB_MAT_N; i++)
		m[i] = b[i];
	xf(s, m);
}

static bool main_cmx_base_same(const volatile int16_t *copy, uint32_t stock, main_cmx_xf xf)
{
	int16_t s[FENYKL_WB_MAT_N];

	main_cmx_base_xf(s, stock, xf);
	for (unsigned int i = 0; i < FENYKL_WB_MAT_N; i++)
		if (copy[i] != s[i])
			return false;
	return true;
}

/* Writes xf(stock) into copy; false if it does not read back (stock changed). */
static bool main_cmx_base_fill(volatile int16_t *copy, uint32_t stock, main_cmx_xf xf)
{
	int16_t s[FENYKL_WB_MAT_N];

	main_cmx_base_xf(s, stock, xf);
	for (unsigned int i = 0; i < FENYKL_WB_MAT_N; i++)
		copy[i] = s[i];
	return main_cmx_base_same(copy, stock, xf);
}

/* Puts the stock word back into slot if it holds a copy of base i; true if slot holds the stock
   after. */
static bool main_cmx_base_put_back(unsigned int i, uint32_t slot, uint32_t stock)
{
	uint32_t v = fenykl_rd32(slot);

	if (main_cmx_base_side(i, v) >= 0 && main_cmx_base_cas(slot, v, stock))
		return true;
	return fenykl_rd32(slot) == stock;
}

/* The recorded slot only. */
static bool main_cmx_base_restore_slot(unsigned int i)
{
	struct main_cmx_base *b = &main_cmx_base_st.base[i];
	uint32_t slot = b->slot;

	b->slot = 0;
	if (!slot)
		return true;
	return main_cmx_base_put_back(i, slot, b->stock);
}

/*
 * Both the recorded slot and the one the lookup gives now: an override entry cloned from the
 * table word while it held a copy points at that copy without being recorded.
 */
bool main_cmx_base_restore(unsigned int i)
{
	struct main_cmx_base *b = &main_cmx_base_st.base[i];
	uint32_t slot = b->slot, now = fenykl_wb_base_slot(i);
	bool ok = main_cmx_base_restore_slot(i);

	if (b->stock && now != slot && main_cmx_base_side(i, fenykl_rd32(now)) >= 0)
		ok = main_cmx_base_put_back(i, now, b->stock) && ok;
	return ok;
}

/* A refused store over a copy of ours leaves that copy in: recorded, so a restore puts it back
   and counts it. */
static int main_cmx_base_keep(struct main_cmx_base *b, uint32_t slot, int held, int r)
{
	if (held >= 0) {
		b->slot = slot;
		b->side = held;
	}
	return r;
}

int main_cmx_base_assert(unsigned int i, main_cmx_xf xf)
{
	struct main_cmx_base *b = &main_cmx_base_st.base[i];
	uint32_t slot = fenykl_wb_base_slot(i), v = fenykl_rd32(slot);
	uint32_t had = b->slot, stock = b->stock;	/* last known: recovers an unrecorded copy */
	int held = main_cmx_base_side(i, v);
	bool moved = had && had != slot;
	bool foreign = had && !moved && held < 0 && v != stock;
	unsigned int to;

	if (had == slot && held == (int)b->side &&
	    main_cmx_base_same(main_cmx_base_mat(i, b->side), stock, xf))
		return MAIN_CMX_KEPT;
	if (!fenykl_wb_base_entry_ok(i, slot))
		return MAIN_CMX_ENTRY;
	if (moved)
		main_cmx_base_restore_slot(i);
	b->slot = 0;
	if (held >= 0 && moved && stock && main_cmx_base_same(main_cmx_base_mat(i, held), stock, xf)) {
		b->slot = slot;
		b->side = held;
		return MAIN_CMX_MOVED;
	}
	/* a copy in the slot that is not right: replaced from the last known stock */
	if (held < 0)
		stock = v;
	to = held == 0;
	if (!main_cmx_base_valid(stock) || !main_cmx_base_fill(main_cmx_base_mat(i, to), stock, xf))
		return main_cmx_base_keep(b, slot, held, MAIN_CMX_INVALID);
	if (!main_cmx_base_cas(slot, v, (uint32_t)main_cmx_base_mat(i, to)))
		return main_cmx_base_keep(b, slot, held, MAIN_CMX_CHANGED);
	b->slot = slot;
	b->stock = stock;
	b->side = to;
	return moved ? MAIN_CMX_MOVED : foreign ? MAIN_CMX_FOREIGN : MAIN_CMX_STORED;
}

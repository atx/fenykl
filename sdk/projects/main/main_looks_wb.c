/*
 * main: a look's WB fine-tune (sdk/docs/looks.md), plugin task only. While a look with warmth or
 * tint is in and the WB kind is not custom Kelvin, the registry words of the A-B and G-M
 * fine-tune props point at copies of the stored values (the bank) with the look's offsets on the
 * elements the takes and live view read; the bank is never written. Each tick the copies are
 * rebuilt from the bank and both words move to the other copy set in one masked region when they
 * differ (a WB or fine-tune change, another look) or when a word lost its copy. A setting-layer
 * cache word of any of the props' elements that points into a copy gets the bank object back while
 * the copies are in, and is cleared while they are out.
 */
#include "main_looks.h"
#include <looks_compile.h>

#if MAIN_LOOKS_APPLY

#define MLW_P FENYKL_LOOK_WB_PROPS
#define MLW_N FENYKL_LOOK_WB_N

/* Read by the firmware on any core through the registry: .shared lines, used uncached. */
static FENYKL_SHARED int8_t mlw_copy[2][MLW_P][MLW_N];

struct mlw_state {
	uint32_t bank[MLW_P];	/* the stored values' objects */
	uint32_t slot[MLW_P];	/* the words our copies were stored into, 0 none */
	uint32_t side;		/* the copy set they point at */
	bool in;
	bool off;		/* off for the boot */
	bool kind_unread;	/* the WB kind was unreadable once */
	uint32_t resyncs, repairs;
};

static struct mlw_state mlw;

static volatile int8_t *mlw_copy_at(uint32_t side, unsigned int p)
{
	return FENYKL_SHARED_PTR(mlw_copy)[0][side][p];
}

/* The prop whose copy a points into (either alias, either set), -1 for none. */
static int mlw_prop_of(uint32_t a)
{
	uint32_t off = (uint32_t)FENYKL_UNCACHED(a) - (uint32_t)mlw_copy_at(0, 0);

	return off < sizeof(mlw_copy) ? (int)(off / MLW_N % MLW_P) : -1;
}

void main_looks_wb_ready(void)
{
	int cache = fenykl_look_wb_cache_on();

	/* without the cache the setting layer would read and edit the copies */
	if (cache != 1) {
		fenykl_log_err(&main_looks_log, "wb cache flag %d: stage off", cache);
		mlw.off = true;
		return;
	}
	for (unsigned int p = 0; p < MLW_P; p++) {
		uint32_t slot = fenykl_look_wb_slot(p), o = fenykl_rd32(slot);

		if (fenykl_look_wb_entry_ok(p, slot) && fenykl_dram_ptr(o, 1)) {
			mlw.bank[p] = o;
			continue;
		}
		fenykl_log_err(&main_looks_log, "stock wb %u: slot %08x obj %08x", p, slot, o);
		mlw.off = true;
		return;
	}
}

/* Each cache word pointing into a copy: while in, its prop's bank object (counted), else 0. */
static void mlw_cache(void)
{
	for (unsigned int i = 0; i < FENYKL_LOOK_WB_CACHE_N; i++) {
		uint32_t a = fenykl_look_wb_cache(i), v, psw;
		int p;

		if (mlw_prop_of(fenykl_rd32(a)) < 0)
			continue;
		psw = fenykl_irq_save();
		v = fenykl_rd32(a);
		p = mlw_prop_of(v);
		if (p >= 0)
			fenykl_wr32(a, mlw.in ? mlw.bank[p] : 0);
		fenykl_irq_restore(psw);
		if (p < 0)
			continue;
		mlw.repairs += mlw.in;
		fenykl_log_warn(&main_looks_log, "wb cache %u held %08x (in %d)", i, v, mlw.in);
	}
}

/* Slot back to p's bank object if it holds a copy of p; interrupts masked by the caller. */
static void mlw_put_back(unsigned int p, uint32_t slot)
{
	if (mlw_prop_of(fenykl_rd32(slot)) == (int)p)
		fenykl_wr32(slot, mlw.bank[p]);
}

/*
 * The words our copies were stored into and those the lookup gives now (an override entry cloned
 * from the table word while it held a copy) back to the bank in one masked region, then the cache
 * words.
 */
static void mlw_out(void)
{
	uint32_t now[MLW_P], psw;
	unsigned int p;

	for (p = 0; p < MLW_P; p++)
		now[p] = fenykl_look_wb_slot(p);
	psw = fenykl_irq_save();
	for (p = 0; p < MLW_P; p++) {
		if (mlw.slot[p] && mlw.slot[p] != now[p])
			mlw_put_back(p, mlw.slot[p]);
		mlw_put_back(p, now[p]);
		mlw.slot[p] = 0;
	}
	fenykl_irq_restore(psw);
	mlw.in = false;
	mlw_cache();
}

/* The bank now with c's offsets on the elements read. */
static void mlw_build(const struct fenykl_look_colour *c, int8_t (*w)[MLW_N])
{
	for (unsigned int p = 0; p < MLW_P; p++)
		for (unsigned int i = 0; i < MLW_N; i++)
			w[p][i] = (int8_t)fenykl_rd8(mlw.bank[p] + i);
	for (unsigned int e = 0; e < FENYKL_LOOK_WB_ELS; e++) {
		unsigned int i = fenykl_look_wb_el(e);

		fenykl_looks_wb(c, w[0][i], w[1][i], &w[0][i], &w[1][i]);
	}
}

/* The words in slot still point at the active copies and those hold w. */
static bool mlw_holds(const uint32_t *slot, int8_t (*w)[MLW_N])
{
	for (unsigned int p = 0; p < MLW_P; p++) {
		volatile int8_t *a = mlw_copy_at(mlw.side, p);

		if (slot[p] != mlw.slot[p] || fenykl_rd32(slot[p]) != (uint32_t)a)
			return false;
		for (unsigned int i = 0; i < MLW_N; i++)
			if (a[i] != w[p][i])
				return false;
	}
	return true;
}

/* Both words to the other copy set, holding w, in one masked region (a word the lookup moved away
   from gets the bank back in it); false (nothing stored) if a word holds neither the bank nor a
   copy of ours. */
static bool mlw_store(const uint32_t *slot, int8_t (*w)[MLW_N])
{
	uint32_t to = !mlw.side, v[MLW_P], psw;
	unsigned int p, i;

	for (p = 0; p < MLW_P; p++) {
		if (!fenykl_look_wb_entry_ok(p, slot[p])) {
			fenykl_log_err(&main_looks_log, "wb %u: entry %08x: stage off", p, slot[p]);
			return false;
		}
		for (i = 0; i < MLW_N; i++)
			mlw_copy_at(to, p)[i] = w[p][i];
	}
	psw = fenykl_irq_save();
	for (p = 0; p < MLW_P; p++)
		if (mlw.slot[p] && mlw.slot[p] != slot[p])
			mlw_put_back(p, mlw.slot[p]);
	for (p = 0; p < MLW_P; p++) {
		v[p] = fenykl_rd32(slot[p]);
		if (v[p] != mlw.bank[p] && mlw_prop_of(v[p]) != (int)p)
			break;
	}
	for (i = 0; p == MLW_P && i < MLW_P; i++)
		fenykl_wr32(slot[i], (uint32_t)mlw_copy_at(to, i));
	fenykl_irq_restore(psw);
	if (p < MLW_P) {
		fenykl_log_err(&main_looks_log, "wb %u: %08x holds %08x: stage off", p, slot[p], v[p]);
		return false;
	}
	for (p = 0; p < MLW_P; p++)
		mlw.slot[p] = slot[p];
	mlw.resyncs += mlw.in;
	mlw.in = true;
	mlw.side = to;
	fenykl_log_info(&main_looks_log, "wb side %u: [0] %d %d", to, w[0][0], w[1][0]);
	return true;
}

/* Custom Kelvin; an unreadable kind counts as one (logged once). */
static bool mlw_cwb(void)
{
	int cwb = fenykl_look_wb_cwb();

	if (cwb < 0 && !mlw.kind_unread) {
		mlw.kind_unread = true;
		fenykl_log_err(&main_looks_log, "wb kind unreadable: as CWB");
	}
	return cwb != 0;
}

bool main_looks_wb_tick(const struct fenykl_look_colour *c)
{
	int8_t w[MLW_P][MLW_N];
	uint32_t slot[MLW_P];

	if (mlw.off || !c || mlw_cwb()) {
		if (!mlw.in) {
			mlw_cache();
			return false;
		}
		mlw_out();
		return true;
	}
	mlw_build(c, w);
	for (unsigned int p = 0; p < MLW_P; p++)
		slot[p] = fenykl_look_wb_slot(p);
	if (mlw.in && mlw_holds(slot, w)) {
		mlw_cache();
		return false;
	}
	if (!mlw_store(slot, w)) {
		/* the words that hold our copies go back; the one that held neither is left */
		bool was = mlw.in;

		mlw.off = true;
		mlw_out();
		return was;
	}
	mlw_cache();
	return true;
}

void main_looks_wb_status(void)
{
	fenykl_log_info(&main_looks_log, "  wb in %d off %d resyncs %u repairs %u", mlw.in,
			mlw.off, mlw.resyncs, mlw.repairs);
}
#endif

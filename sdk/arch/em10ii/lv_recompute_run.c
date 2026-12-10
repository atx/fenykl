/* The code CPU2 runs for fenykl_look_lv_recompute, in CPU2's CPUCALL task (0x2015, priority 51).
   The MVR handles and their ctx lines are CPU2's cached lines, so they are read and written here,
   cached. It touches only its stack, the uncached flvr_sh and link-time addresses, and calls no
   firmware function (as cpu2_run.c). */
#include "cpu2_int.h"
#include "lv_recompute_int.h"

#if FENYKL_HAS_LOOK_TABLES

FENYKL_SHARED struct flvr_answer flvr_sh;

static bool flvr_ptr(uint32_t a, uint32_t size)
{
	return fenykl_dram_ptr(a, 4) && fenykl_dram_ptr(a + size, 1);
}

/* Handle i's ctx, 0 if the handle or the ctx is not a plausible DRAM block. Resolved at every
   call: the ctx moves at every live-view restart. */
static uint32_t flvr_ctx(unsigned int i)
{
	uint32_t h = fenykl_rd32(FW_MVR_HANDLES + 8u * i), ctx;

	if (!flvr_ptr(h, FBODY_LV_MOD_CTX + 4u))
		return 0;
	ctx = fenykl_rd32(h + FBODY_LV_MOD_CTX);
	return flvr_ptr(ctx, FBODY_LV_CTX_SIZE) ? ctx : 0;
}

/* Handle i: 0 no ctx, 1 a ctx not Natural's, 2 a Natural-keyed ctx, now invalid. */
static unsigned int flvr_check(unsigned int i)
{
	uint32_t ctx = flvr_ctx(i);

	if (!ctx)
		return 0;
	if (fenykl_rd16(ctx + FBODY_LV_CTX_KEY) != 0 ||
	    fenykl_rd16(ctx + FBODY_LV_CTX_MODE) != FBODY_LV_NATURAL_MODE)
		return 1;
	fenykl_wr16(ctx + FBODY_LV_CTX_KEY, FBODY_LV_INVALID);
	fenykl_wr16(ctx + FBODY_LV_CTX_MODE, FBODY_LV_INVALID);
	return 2;
}

static void flvr_run(void *arg)
{
	volatile struct flvr_answer *a = flvr_shp();
	uint32_t found = 0, written = 0;

	for (unsigned int i = 0; i < FBODY_LV_HANDLES; i++) {
		/* masked: no job on CPU2 writes or moves the ctx between the check and the writes */
		uint32_t psw = fc2_irq_off();
		unsigned int r = flvr_check(i);

		fc2_irq_restore(psw);
		if (r)
			found |= 1u << i;
		if (r == 2)
			written |= 1u << i;
	}
	a->found = found;
	a->written = written;
	a->tag = (uint32_t)arg; /* the answer, last */
}
FENYKL_CALLBACK(cpucall_fn, flvr_run);

uint32_t flvr_run_addr(void)
{
	return FENYKL_CB(cpucall_fn, flvr_run);
}
#endif

/* fenykl_look_lv_recompute: posts lv_recompute_run.c's function to CPU2 with cpucall_post and
   leaves the answer to fenykl_look_lv_recompute_answer, with no wait. Its own answer block and
   pending post, apart from fenykl_cpu2_call's, so neither makes the other busy. */
#include "lv_recompute_int.h"

#if FENYKL_HAS_LOOK_TABLES

static struct {
	uint32_t seq;
	bool flushed;
	uint32_t pending;	/* the tag posted and not collected yet, 0 = none */
	uint32_t posted;	/* FENYKL_TIMER_NOW at the pending post */
} flvr;

int fenykl_look_lv_recompute(void)
{
	uint32_t tag;

	if (flvr.pending)
		return FENYKL_CPU2_EBUSY;
	if (!flvr.flushed) {
		/* the loaded image went through the cache: no dirty line may land on CPU2's answers */
		fenykl_dcache_flush();
		flvr.flushed = true;
	}
	tag = ++flvr.seq;
	if (fw_cpucall_post((void *)flvr_run_addr(), (void *)tag, 2))
		return FENYKL_CPU2_EPOST;
	flvr.pending = tag;
	flvr.posted = FENYKL_TIMER_NOW();
	return 0;
}

int fenykl_look_lv_recompute_answer(struct fenykl_look_lv_answer *out)
{
	volatile struct flvr_answer *a = flvr_shp();

	if (!flvr.pending)
		return FENYKL_CPU2_EINVAL;
	if (a->tag == flvr.pending) {
		out->found = a->found;
		out->written = a->written;
		flvr.pending = 0;
		return 0;
	}
	if (FENYKL_TIMER_ELAPSED(flvr.posted, FENYKL_TIMER_NOW()) < FBODY_LV_TIMEOUT_US)
		return FENYKL_CPU2_EBUSY;
	/* lost (a full cpucall ring drops a post yet returns 0); should it still run, its tag is
	   never pending again (tags are unique, only the pending one's answer is taken) */
	flvr.pending = 0;
	return FENYKL_CPU2_ETIMEOUT;
}
#endif

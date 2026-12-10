/* The live-view recompute (lv_recompute.c on CPU0, lv_recompute_run.c on CPU2): the answer block
   CPU2 writes. */
#ifndef FENYKL_LV_RECOMPUTE_INT_H
#define FENYKL_LV_RECOMPUTE_INT_H

#include <body.h>

struct flvr_answer {
	uint32_t tag;		/* the post's sequence, written last; 0 = none */
	uint32_t found, written;	/* struct fenykl_look_lv_answer's */
};

extern struct flvr_answer flvr_sh;

static inline volatile struct flvr_answer *flvr_shp(void)
{
	return FENYKL_SHARED_PTR(flvr_sh);
}

/* lv_recompute_run.c: the cpucall_post function, entered with A0 = the tag */
uint32_t flvr_run_addr(void);

#endif

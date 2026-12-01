/* Calls on CPU2 (cpu2.c on CPU0, cpu2_run.c on CPU2): the answer block CPU2 writes. */
#ifndef FENYKL_CPU2_INT_H
#define FENYKL_CPU2_INT_H

#include <fenykl.h>

extern struct fenykl_cpu2_answer fc2_sh;

static inline volatile struct fenykl_cpu2_answer *fc2_shp(void)
{
	return FENYKL_SHARED_PTR(fc2_sh);
}

/* cpu2_run.c: the cpucall_post function, entered with A0 = the tag */
uint32_t fc2_run_addr(void);

#endif

/* Calls on CPU2 (cpu2.c on CPU0, cpu2_run.c on CPU2): the answer block CPU2 writes, and the
   interrupt mask of code that calls no firmware function (cpu2_run.c, lv_recompute_run.c). */
#ifndef FENYKL_CPU2_INT_H
#define FENYKL_CPU2_INT_H

#include <fenykl.h>

extern struct fenykl_cpu2_answer fc2_sh;

static inline volatile struct fenykl_cpu2_answer *fc2_shp(void)
{
	return FENYKL_SHARED_PTR(fc2_sh);
}

/* PSW.IE off on the executing core, as irq_disable_all 0x6006D517 (with its nop); PSW back as
   irq_mask_restore 0x6006D540 (two nops). */
static inline uint32_t fc2_irq_off(void)
{
	uint32_t psw;

	__asm__ volatile("mov psw,%0\n\tand 0xf7ff,psw\n\tnop" : "=d"(psw) : : "memory");
	return psw;
}

static inline void fc2_irq_restore(uint32_t psw)
{
	__asm__ volatile("mov %0,psw\n\tnop\n\tnop" : : "d"(psw) : "memory");
}

/* cpu2_run.c: the cpucall_post function, entered with A0 = the tag */
uint32_t fc2_run_addr(void);

#endif

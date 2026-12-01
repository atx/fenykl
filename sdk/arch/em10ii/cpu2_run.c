/* The code CPU2 runs for fenykl_cpu2_call, in CPU2's CPUCALL task (0x2015, priority 51; its body
   is CPU1's with other slot tables). It touches only its stack, the uncached fc2_sh, link-time
   addresses and per-core registers: no cached .data/.bss, which CPU0 wrote, and no firmware call
   (the firmware's function records cover CPU0 and CPU1 only). */
#include "cpu2_int.h"
#include "icache_seq.h"

FENYKL_SHARED struct fenykl_cpu2_answer fc2_sh;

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

static void fc2_run(void *arg)
{
	volatile struct fenykl_cpu2_answer *a = fc2_shp();
	uint32_t tag = (uint32_t)arg, polls[2], psw;
	uint16_t chctr[4];
	int result;

	psw = fc2_irq_off();
	result = fenykl_icache_seq(polls, chctr);
	fc2_irq_restore(psw);
	a->result = result;
	a->tag = tag; /* the answer, last */
}
FENYKL_CALLBACK(cpucall_fn, fc2_run);

uint32_t fc2_run_addr(void)
{
	return FENYKL_CB(cpucall_fn, fc2_run);
}

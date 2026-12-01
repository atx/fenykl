/* The I-cache invalidate sequence of the executing core, shared by hooks.c (CPU0) and cpu2_run.c
   (CPU2). It writes its record through the pointers it is given and touches nothing else but
   CHCTR, so it can run on a core that must not write CPU0's cached data. Interrupts masked by the
   caller. */
#ifndef FENYKL_ICACHE_SEQ_H
#define FENYKL_ICACHE_SEQ_H

#include <fenykl.h>

/* CHCTR, the executing core's cache control: ICEN and ICINV as written by the CPU1/CPU2 entries
   (0x30 with the enables clear, then 3). ICBUSY is the I-side twin of DCBUSY 8 (dcache_flush_all),
   as in the E-PL3 cache driver; no stock code of this body reads it, so every wait is bounded. Like
   the stock entries, every write is an explicit value: the INV bits are never written back as read
   (a DCINV reading 1 would otherwise be re-asserted with dirty lines in the D-cache). */
#define CHCTR ((volatile uint16_t *)FW_CHCTR)
#define CHCTR_ICEN 0x01u
#define CHCTR_ICBUSY 0x04u
#define CHCTR_ICINV 0x10u
#define CHCTR_INV 0x30u /* ICINV | DCINV */
#define FENYKL_EM10II_ICBUSY_POLLS 20000u

static inline int fenykl_icache_wait(volatile uint32_t *polls)
{
	for (uint32_t i = 0; i < FENYKL_EM10II_ICBUSY_POLLS; i++) {
		if (!(*CHCTR & CHCTR_ICBUSY)) {
			*polls = i;
			return 0;
		}
	}
	*polls = FENYKL_EM10II_ICBUSY_POLLS;
	return -1;
}

/* ICEN off, wait for !ICBUSY, ICINV, wait, entry value back. polls[2]: busy polls before and
   after ICINV; chctr[4]: CHCTR at entry, ICEN off, after ICINV, at exit. 0 or FENYKL_ICACHE_E*. */
static inline int fenykl_icache_seq(volatile uint32_t *polls, volatile uint16_t *chctr)
{
	uint16_t entry = *CHCTR;
	uint16_t base = entry & ~CHCTR_INV; /* restored at exit: ICEN as at entry */
	uint16_t off = base & ~CHCTR_ICEN;
	int result = 0;

	chctr[0] = entry;
	chctr[2] = 0;
	polls[1] = 0;
	*CHCTR = off;
	chctr[1] = *CHCTR;
	if (fenykl_icache_wait(&polls[0])) {
		result = FENYKL_ICACHE_EBUSY;
	} else {
		*CHCTR = off | CHCTR_ICINV;
		chctr[2] = *CHCTR;
		if (fenykl_icache_wait(&polls[1]))
			result = FENYKL_ICACHE_ETIMEOUT;
	}
	*CHCTR = base;
	chctr[3] = *CHCTR;
	return result;
}

#endif

/* E-M10 II part of fenykl.h (included from there). FENYKL_LOAD_BASE and FENYKL_REGION_END come from
   target.toml via the build. Plugin code is started on CPU0 only (no cpu1 capability); hook wrappers
   run on the core of the firmware caller. */
#ifndef FENYKL_TARGET_H
#define FENYKL_TARGET_H

/* Uncached alias of a DRAM address, the rule of to_uncached 0x6007F686: for buffers handed to file or
   DMA code. */
#define FENYKL_UNCACHED(p) ((void *)(((uint32_t)(p) & 0x3FFFFFFFu) | 0x80000000u))

/* FENYKL_TASK(fn) declares `void fn(void)` and defines a task entry `fn_task` to pass to
   fw_OlyTaskCreate. The kernel enters a task with `calls (a2)`, D0 = exinf and SP 4 below the stack
   top (0x60032682..0x600326A1, 0x600329D6..0x600329E3); the entry ignores D0, gives the GCC function
   a stack frame of its own and, when fn returns, sleeps forever (the task is not deleted). */
#define FENYKL_TASK(fn)                                                                   \
	void fn(void);                                                                    \
	void fn##_task(void);                                                             \
	__asm__("\t.section .text.fenykl_task_" #fn ",\"ax\"\n"                           \
		"\t.global _" #fn "_task\n"                                               \
		"_" #fn "_task:\n"                                                        \
		"\tadd -12,sp\n"                                                          \
		"\tcall _" #fn ",[],0\n"                                                  \
		"1:\tmov 1000,d0\n"                                                       \
		"\tcall _fw_OlyTaskSleep,[],0\n"                                          \
		"\tbra 1b\n"                                                              \
		"\t.previous\n")

/* Priority of the library tasks (log flusher, cfg saver): PER_WDT's 55. The CPU0 tick ISR 0x600702A4
   rotates the priority-55 ready queue every 5 ticks (irot_rdq(55) at 0x600702D0), so a busy library
   task cannot starve the watchdog kicker; any priority below 55 could. */
#define FENYKL_LIB_TASK_PRIO 55

static inline uint32_t fenykl_irq_save(void)
{
	uint32_t psw = fw_psw_get();

	fw_irq_disable_all();
	return psw;
}

static inline void fenykl_irq_restore(uint32_t psw)
{
	fw_irq_mask_restore(psw);
}

/* Writes the D-cache back to DRAM and invalidates it, as the firmware's callers of dcache_flush_all do
   (0x60073886..0x60073897): there is no IRQ-safe wrapper on this body. Task context, CPU0. */
static inline void fenykl_dcache_flush(void)
{
	unsigned int cookie = fw_irq_lock(0);

	fw_dcache_flush_all();
	fw_irq_unlock(cookie);
}

/* tslp_tsk's result on a timeout */
#define FENYKL_TASK_ETIMEOUT (-50)

/* fenykl_malloc's largest block [firmware.toml malloc] */
#define FENYKL_MALLOC_MAX 0x4000u

/* malloc refuses more than 0x4000 bytes; OlyTaskCreate remaps priorities 8..11 to 45/46/54/55. */
static inline int fenykl_task_create(const char *name, void (*entry)(void), int prio,
				     uint32_t stack_bytes)
{
	void *stack = fw_malloc(stack_bytes);

	if (!stack)
		return -1;
	return fw_OlyTaskCreate(name, entry, 2, 0, prio, stack_bytes, stack);
}

static inline int fenykl_task_wait(int ticks)
{
	return fw_tslp_tsk(ticks);
}

static inline int fenykl_task_wake(int id)
{
	return fw_OlyTaskWakeup(id);
}

/* Descriptor of a slot (fenykl_slot_<name>, generated from firmware.toml by fwapi.slot_asm).
   Replaced with FENYKL_SLOT_REPLACE, restored with fenykl_slot_restore (lib/slots.c). */
struct fenykl_slot {
	uint32_t address;  /* the pointer word the firmware calls through */
	uint32_t expected; /* its stock value, also the original to call (0 = empty slot) */
	uint32_t current;  /* the replacement while replaced, else 0 */
};

/* Hooks (hooks.c): fenykl_hook_install/remove patch from CPU0 and invalidate CPU0's I-cache only; a
   hook whose target CPU1/CPU2 may run is safe only under the rules in sdk/README.md (Hooks). */
/* On FENYKL_HOOK_EVERIFY and FENYKL_HOOK_EICACHE the old bytes are written back. */
#define FENYKL_HOOK_EICACHE (-3) /* the I-cache invalidate timed out */

/* Replaces the n bytes of firmware code at addr with `to` if they hold `from`, the way a hook
   install does (CPU0 I-cache only). 0 or FENYKL_HOOK_E*; EBYTES writes nothing, and on EVERIFY and
   EICACHE `from` is written back. Task context, CPU0. */
int fenykl_code_patch(uint32_t addr, const uint8_t *from, const uint8_t *to, unsigned int n)
	FENYKL_CPU0_ONLY("fenykl_code_patch");

/* Replaces the aligned code word at addr with `to` if it holds `from` (values as a 32-bit load
   reads them: little-endian), with one aligned store through the uncached alias, the same masking
   and cache upkeep as fenykl_code_patch, and a readback. Safe for code another core may run at that
   moment: it fetches either the old or the new word, never a mix. Another core's I-cache may keep
   the old word until it refills or invalidates the line; and after any return, also an error,
   another core may already have fetched `to`, so its target must stay valid for the boot. 0 or
   FENYKL_HOOK_E*: EALIGN and EBYTES write nothing, on EVERIFY and EICACHE `from` is stored back
   (one store again). Task context, CPU0. */
#define FENYKL_HOOK_EALIGN (-4) /* addr is not 4-byte aligned: nothing was done */
int fenykl_code_patch_word(uint32_t addr, uint32_t from, uint32_t to)
	FENYKL_CPU0_ONLY("fenykl_code_patch_word");

/* I-cache invalidate of the executing core (hooks.c), with interrupts masked: CHCTR ICEN off, wait
   for !ICBUSY, ICINV, wait for !ICBUSY, entry value back; explicit values with the INV bits clear
   except the one ICINV write. Both waits are bounded; ICBUSY (bit 2) is inferred, no stock code of
   this body reads it. 0 or FENYKL_ICACHE_E*. Task context. */
#define FENYKL_ICACHE_EBUSY (-1)    /* busy before ICINV: nothing invalidated */
#define FENYKL_ICACHE_ETIMEOUT (-2) /* still busy after ICINV */
int fenykl_icache_invalidate(void);

struct fenykl_icache_stats {
	uint32_t runs;
	uint32_t timeouts;  /* runs that returned FENYKL_ICACHE_E* */
	uint32_t polls_max; /* most busy polls seen in one wait */
	uint32_t polls[2];  /* last run: busy polls before and after ICINV */
	uint16_t chctr[4];  /* last run: CHCTR at entry, ICEN off, after ICINV, at exit */
};
void fenykl_icache_get_stats(struct fenykl_icache_stats *out);

/* Calls on CPU2 (cpu2.c, cpu2_run.c): fenykl_cpu2_call posts a function to CPU2 with cpucall_post
   (CPUCALL_CPU2, task 0x2015, priority 51) and waits up to wait_ms (1 ms sleeps; 0 = no wait) for
   its answer in an uncached block. FENYKL_CPU2_ICACHE runs fenykl_icache_invalidate's sequence on
   CPU2, with CPU2's PSW.IE off, so CPU2 refetches code another core patched
   (fenykl_code_patch_word). It touches no cached plugin data. One call at a time: until a call has answered, the next one is
   refused (EBUSY); a lost post (the firmware's full cpucall ring returns 0 and drops it) is
   refused for the boot. Returns the CPU2 result (0 or FENYKL_ICACHE_E*) or FENYKL_CPU2_E*. Task
   context, CPU0. */
#define FENYKL_CPU2_ICACHE 1 /* invalidates CPU2's I-cache */

#define FENYKL_CPU2_EPOST (-3)    /* cpucall_post refused (all 32 slots in use): nothing posted */
#define FENYKL_CPU2_ETIMEOUT (-4) /* no answer within wait_ms: it may still run later */
#define FENYKL_CPU2_EBUSY (-5)    /* an earlier call has not answered: nothing posted */
#define FENYKL_CPU2_EINVAL (-6)   /* unknown op */
int fenykl_cpu2_call(unsigned int op, uint32_t wait_ms) FENYKL_CPU0_ONLY("fenykl_cpu2_call");

struct fenykl_cpu2_answer {
	uint32_t tag;		/* the call: sequence << 4 | op, written last; 0 = none */
	int32_t result;		/* 0 or FENYKL_ICACHE_E* */
};

/* Core id of the executing core: 0 = CPU0, 1 = CPU1, 2 = CPU2. */
#define FENYKL_CORE_ID() (*(volatile uint32_t *)FW_CORE_ID)

/* Data other cores may read (lib/log_rec.c's CPU1 ring, empty here): whole 64-byte lines, accessed only
   through FENYKL_SHARED_PTR, the uncached alias. */
#define FENYKL_SHARED __attribute__((section(".shared"), aligned(64)))
#define FENYKL_SHARED_PTR(var) ((volatile __typeof__(var) *)FENYKL_UNCACHED(&(var)))

#endif

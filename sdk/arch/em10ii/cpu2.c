/* fenykl_cpu2_call: posts cpu2_run.c's function to CPU2 with cpucall_post and waits a bounded time
   for its answer in the uncached fc2_sh, as fenykl_dsp_init arms its CPU1 wrapper. One call at a
   time: the answer block has one writer. */
#include "cpu2_int.h"

static struct {
	uint32_t seq;
	bool flushed;
	uint32_t pending;	/* the tag posted and not answered yet, 0 = none */
	int32_t result;		/* the last answer's */
} fc2;

/* True if no call is pending; picks up the pending call's answer. */
static bool fc2_answered(void)
{
	volatile struct fenykl_cpu2_answer *a = fc2_shp();

	if (!fc2.pending)
		return true;
	if (a->tag != fc2.pending)
		return false;
	fc2.result = a->result;
	fc2.pending = 0;
	return true;
}

int fenykl_cpu2_call(unsigned int op, uint32_t wait_ms)
{
	uint32_t tag;

	if (op != FENYKL_CPU2_ICACHE)
		return FENYKL_CPU2_EINVAL;
	if (!fc2_answered())
		return FENYKL_CPU2_EBUSY;
	if (!fc2.flushed) {
		/* the loaded image went through the cache: no dirty line may land on CPU2's answers */
		fenykl_dcache_flush();
		fc2.flushed = true;
	}
	tag = ++fc2.seq << 4 | op;
	if (fw_cpucall_post((void *)fc2_run_addr(), (void *)tag, 2))
		return FENYKL_CPU2_EPOST;
	fc2.pending = tag;
	for (uint32_t ms = 0; !fc2_answered() && ms < wait_ms; ms++)
		fenykl_task_sleep(1);
	if (fc2.pending)
		return FENYKL_CPU2_ETIMEOUT;
	return fc2.result;
}

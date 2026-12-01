/*
 * Own DSP programs (sdk/lib/dsp_em10ii.c, dsp_cpu1_em10ii.c) in the GDB simulator, against mocks of
 * dsp_cmd, cpucall_post (runs the function at once, as CPU1 would) and the stock cmd 0xF setup at its
 * real address (fw.S). The DSP task is played by t_task: the setup through the real slot word
 * 0x615DFB7C, then a fake DSP (the stock program copies param -> reply, any other program writes
 * T_MARK into reply word 0), then the record's callback. The stock words 0..65, the test kernels and
 * the mode come from the generated image.c. plugin_main sets sim_exit_code to the failure mask:
 * mode 0 (a working boot):
 *   1   init: not armed through cpucall_post to core 1, the slot not the wrapper, a second init
 *   2   load: the image (frame, decoded body, halt, idles, zero tails) wrong for the empty and a
 *       good kernel, a good kernel refused; a bad CRC, a target at n, a body over
 *       FENYKL_DSP_BODY_MAX, a malformed packed body or one of fewer words than n not refused (and
 *       a submit after a refused load or of another kernel than the loaded one not EINVAL); a
 *       second load of the loaded kernel touching the image; a verify with nothing loaded not OK,
 *       rewriting an image that passes the admission, or not rebuilding (and counting) one with a
 *       nonzero slot tail
 *   4   wait before any job not EINVAL; submit refusals: a block inside the image, short,
 *       unaligned (16 bytes) or overlapping blocks, a length not of whole lines, a block outside
 *       .bss, interrupt context, the movie gate; a second job or a load while one is outstanding
 *   8   a job: not posted as cmd 0xF with (callback, tag, param, reply, len), the request words not
 *       in local memory, our image not started, the callback not once with OK, wait not OK; a
 *       load not retiring the tag
 *   16  the wrapper on other records: a foreign callback and a stale tag must keep the stock program
 *   32  ENOTRUN (slot stock again: the stock copy ran), the wrapper's bound check (an address other
 *       than the image's uncached start, also its cached alias: stock program kept),
 *       EQUEUE (0xA102), EPOST (0xA100) with the tag retired
 *   128 the real kernels (the largest body): a load refused or
 *       its image not the one Python builds, the load not counted once, a second load counted
 *   64  job A's second callback (0 then 0xA111) after job B was posted: counted as stray, the module
 *       off with ETIMEOUT, the tag retired so B's setup keeps the stock copy (ENOTRUN), EOFF after
 * mode 1: 1 an overdue job not EWEDGE / off, check not EBUSY in time; 2 a late setup starting our image (the tag not
 *   retired), a late callback reaching the plugin, a submit or a load after it
 * mode 4: 1 the job's own callback with 0xA111 not ETIMEOUT to done and wait, a submit after it not EOFF
 * mode 5: 1 fenykl_dsp_check past the bound not EWEDGE / off, a submit after it not EOFF
 * mode 6: 1 job A's second callback (status 0) as job B's claim unmasks the interrupts not stray
 *   (A's callback a second time), B not posted or not ending OK
 * mode 2 (the slot is not the stock setup): 1 init not EOFF, slot touched, submit not EOFF
 * mode 3 (a frame word differs from the stock program): 1 init not EOFF, nothing posted to CPU1
 */
#include "../../../sdk/lib/dsp_int.h"

#define T_SLOT (*(volatile uint32_t *)0x615DFB7Cu)
#define T_STOCK_SETUP 0x6045D64Eu
#define T_STOCK_PROG 0xA3260C00u
#define T_PROG_REG (*(volatile uint32_t *)0x9D200010u)
#define T_LOCAL ((volatile uint32_t *)0x9D000000u)
#define T_ITEM ((volatile uint32_t *)0xA3260C00u)
#define T_MVR_GATE (*(volatile uint32_t *)0xA1C2EEB0u)
#define T_TIMER (*(volatile uint32_t *)0x98900074u)
#define T_KCB_TABLE (*(volatile uint32_t *)0x8FF00004u)
#define T_MARK 0x4B524E4Cu
#define T_LEN 128u
#define T_IMAGE ((uint32_t)FENYKL_UNCACHED(FENYKL_DSP_IMAGE_BASE))
#define T_SLOT_ADDR(i) ((volatile uint32_t *)(T_IMAGE + 64u * (i)))

uint32_t sim_exit_code = 99;
uint32_t mreg[4];
uint32_t t_stock_setups;

/* image.c */
extern const unsigned int t_mode;
#define T_ITEM_WORDS 66u
extern const uint32_t t_item16[T_ITEM_WORDS][FENYKL_DSP_WORD_U32];
extern const struct fenykl_dsp_kernel t_k_empty, t_k_good, t_k_good2, t_k_edge, t_k_far, t_k_badcrc,
	t_k_badlz, t_k_long;
extern const struct fenykl_dsp_kernel *const t_k_real[];
extern const uint32_t t_real_crc[][2];	/* the image's slots, the CRC-32 of their bytes */
extern const unsigned int t_nreal;

struct t_state {
	uint32_t kcb[16];
	uint8_t nest;
	uint32_t rec[19];	/* the driver's copy of the request */
	bool queued, post_fail;
	unsigned int posts, cpucalls, cpucall_core;
	uint32_t cmd, flag;
	unsigned int dones;
	int done_status;
	void *done_ctx;
	void (*irq_hook)(void);
	uint32_t late[2];	/* the callback and tag of a late callback the hook delivers */
};

static struct t_state t;
static uint8_t t_param[T_LEN] __attribute__((aligned(64)));
static uint8_t t_reply[T_LEN] __attribute__((aligned(64)));
static uint8_t t_big[2 * T_LEN] __attribute__((aligned(64)));
static uint32_t t_outside[64] __attribute__((aligned(64))) = { 1 };	/* .data, not .bss */

uint32_t c_psw_get(void) { return 0; }
uint32_t c_irq_disable_all(void) { return 0; }

/* The end of a claim's interrupt mask: a one-shot hook plays an interrupt pending there. */
uint32_t c_irq_mask_restore(void)
{
	void (*hook)(void) = t.irq_hook;

	t.irq_hook = NULL;
	if (hook)
		hook();
	return 0;
}
uint32_t c_irq_lock(void) { return 0; }
uint32_t c_irq_unlock(void) { return 0; }
uint32_t c_dcache_flush_all(void) { return 0; }

uint32_t c_OlyTaskSleep(void)
{
	T_TIMER = T_TIMER - 1000u * mreg[2];
	return 0;
}

uint32_t c_cpucall_post(void)
{
	t.cpucalls++;
	t.cpucall_core = mreg[2];
	fw_call_cpucall_fn(mreg[0], (void *)mreg[1]);
	return 0;
}

uint32_t c_dsp_cmd(void)
{
	const uint32_t *req = (const uint32_t *)mreg[0];

	t.posts++;
	t.cmd = mreg[2];
	t.flag = mreg[3];
	if (t.post_fail)
		return 0xA100;
	for (unsigned int i = 0; i < 17; i++)
		t.rec[i] = req[i];
	t.queued = true;
	return 0;
}

/* The DSP task on the queued record: setup through the slot, the fake DSP, the callback (not for a
   foreign record, whose callback is no code here). */
static void t_run(uint32_t status, bool callback)
{
	uint32_t prog;

	T_PROG_REG = 0;
	fw_call_dsp_setup(T_SLOT, &t.rec[2]);
	prog = T_PROG_REG;
	if (prog == T_STOCK_PROG) {
		volatile uint8_t *src = (volatile uint8_t *)T_LOCAL[0];
		volatile uint8_t *dst = (volatile uint8_t *)T_LOCAL[1];

		for (uint32_t i = 0; i < T_LOCAL[2]; i++)
			dst[i] = src[i];
	} else if (prog) {
		*(volatile uint32_t *)T_LOCAL[1] = T_MARK;
	}
	t.queued = false;
	if (callback)
		fw_call_dsp_done(t.rec[0], t.rec[1], status);
}

static void t_task(uint32_t status)
{
	t_run(status, true);
}

/* A record the driver queues without running the setup (post errors): the callback alone. */
static void t_callback(uint32_t status)
{
	t.queued = false;
	fw_call_dsp_done(t.rec[0], t.rec[1], status);
}

static void t_late(void)
{
	fw_call_dsp_done(t.late[0], t.late[1], 0);
}

static void t_done(void *ctx, int status)
{
	t.dones++;
	t.done_status = status;
	t.done_ctx = ctx;
}

static volatile uint32_t *t_u32(const void *p)
{
	return (volatile uint32_t *)FENYKL_UNCACHED(p);
}

static void t_fill(void)
{
	for (unsigned int i = 0; i < T_LEN / 4u; i++) {
		t_u32(t_param)[i] = 0x50000000u + i;
		t_u32(t_reply)[i] = 0xA5A5A5A5u;
	}
}

static int t_submit(void)
{
	return fenykl_dsp_submit(&t_k_good, t_param, t_reply, T_LEN, t_done, &t);
}

static void t_boot(void)
{
	t.kcb[0x1C / 4] = (uint32_t)&t.nest;
	T_KCB_TABLE = (uint32_t)t.kcb;
	T_TIMER = 0x3FFF0000u;
	T_MVR_GATE = 0;
	T_SLOT = t_mode == 2 ? 0x60001234u : T_STOCK_SETUP;
	for (unsigned int i = 0; i < T_ITEM_WORDS; i++)
		for (unsigned int j = 0; j < FENYKL_DSP_SLOT_U32; j++)
			T_ITEM[16 * i + j] = j < FENYKL_DSP_WORD_U32 ? t_item16[i][j] : 0;
	if (t_mode == 3)
		T_ITEM[16 * 7 + 2] ^= 1u;
}

static uint32_t t_init(void)
{
	uint32_t f = 0;

	f |= fenykl_dsp_init(50) != FENYKL_DSP_OK;
	f |= t.cpucalls != 1 || t.cpucall_core != 1;
	f |= T_SLOT == T_STOCK_SETUP || !T_SLOT;
	f |= fenykl_dsp_init(50) != FENYKL_DSP_OK || t.cpucalls != 1;
	return f;
}

/* Slot i of the image holds word w (NULL: zero) and zero tail bytes. */
static bool t_slot_is(unsigned int i, const uint32_t *w)
{
	for (unsigned int j = 0; j < FENYKL_DSP_SLOT_U32; j++)
		if (T_SLOT_ADDR(i)[j] != (w && j < FENYKL_DSP_WORD_U32 ? w[j] : 0))
			return false;
	return true;
}

static uint32_t t_load(void)
{
	/* the good kernel's words, as test_dsp.py builds them: idle, a control word, idle */
	extern const uint32_t t_k_good_words[3][FENYKL_DSP_WORD_U32];
	struct fenykl_dsp_kernel big = t_k_good;
	struct fenykl_dsp_stats s;
	uint32_t f = 0;

	big.n = FENYKL_DSP_BODY_MAX + 1u;
	f |= fenykl_dsp_load(&t_k_empty) != FENYKL_DSP_OK;
	f |= !t_slot_is(0, t_item16[0]) || !t_slot_is(9, t_item16[9]);
	f |= !t_slot_is(10, t_item16[5]) || !t_slot_is(14, t_item16[3]);
	f |= fenykl_dsp_load(&t_k_good) != FENYKL_DSP_OK;
	for (unsigned int i = 0; i < 3; i++)
		f |= !t_slot_is(10 + i, t_k_good_words[i]);
	f |= !t_slot_is(13, t_item16[5]) || !t_slot_is(17, t_item16[3]);
	f |= fenykl_dsp_load(&t_k_edge) != FENYKL_DSP_OK;		/* target n - 1 */
	f |= fenykl_dsp_load(&t_k_far) != FENYKL_DSP_EINVAL;		/* target n */
	f |= fenykl_dsp_submit(&t_k_far, t_param, t_reply, 64, 0, 0) != FENYKL_DSP_EINVAL; /* none */
	f |= fenykl_dsp_verify() != FENYKL_DSP_OK;			/* nothing loaded */
	f |= fenykl_dsp_load(&t_k_badcrc) != FENYKL_DSP_EINVAL;
	f |= fenykl_dsp_load(&t_k_badlz) != FENYKL_DSP_EINVAL;
	f |= fenykl_dsp_load(&t_k_long) != FENYKL_DSP_EINVAL;	/* n one more than packed */
	f |= fenykl_dsp_load(&big) != FENYKL_DSP_EINVAL;
	/* the loaded kernel again: load leaves the image alone, even a broken one; verify leaves an
	   image that passes the admission alone (a changed word bit the admission does not see
	   stays), rebuilds a nonzero slot tail and counts it; another kernel rewrites it */
	f |= fenykl_dsp_load(&t_k_good) != FENYKL_DSP_OK;
	T_SLOT_ADDR(11)[1] ^= 1u;
	f |= fenykl_dsp_verify() != FENYKL_DSP_OK || T_SLOT_ADDR(11)[1] == t_k_good_words[1][1];
	T_SLOT_ADDR(11)[12] = 0x5A5A5A5Au;
	f |= fenykl_dsp_load(&t_k_good) != FENYKL_DSP_OK || T_SLOT_ADDR(11)[12] != 0x5A5A5A5Au;
	f |= fenykl_dsp_verify() != FENYKL_DSP_OK || !t_slot_is(11, t_k_good_words[1]);
	fenykl_dsp_get_stats(&s);
	f |= s.reloads_forced != 1u;
	f |= fenykl_dsp_load(&t_k_good2) != FENYKL_DSP_OK || t_slot_is(11, t_k_good_words[1]);
	f |= fenykl_dsp_submit(&t_k_good, t_param, t_reply, 64, 0, 0) != FENYKL_DSP_EINVAL;
	f |= fenykl_dsp_load(&t_k_good) != FENYKL_DSP_OK || !t_slot_is(11, t_k_good_words[1]);
	return f;
}

static uint32_t t_crc32(const volatile uint8_t *p, uint32_t n)
{
	uint32_t h = 0xFFFFFFFFu;

	for (uint32_t i = 0; i < n; i++) {
		h ^= p[i];
		for (unsigned int k = 0; k < 8u; k++)
			h = h >> 1 ^ (0xEDB88320u & -(h & 1u));
	}
	return ~h;
}

static uint32_t t_real(void)
{
	struct fenykl_dsp_stats s;
	uint32_t f = 0, loads;

	for (unsigned int i = 0; i < t_nreal; i++) {
		fenykl_dsp_get_stats(&s);
		loads = s.loads;
		f |= fenykl_dsp_load(t_k_real[i]) != FENYKL_DSP_OK;
		f |= t_crc32((const volatile uint8_t *)T_IMAGE, 64u * t_real_crc[i][0]) !=
		     t_real_crc[i][1];
		f |= fenykl_dsp_load(t_k_real[i]) != FENYKL_DSP_OK;
		fenykl_dsp_get_stats(&s);
		f |= s.loads != loads + 1u;
	}
	f |= fenykl_dsp_load(&t_k_good) != FENYKL_DSP_OK;
	return f;
}

static uint32_t t_refusals(void)
{
	uint32_t f = 0;
	uint8_t stack[T_LEN] __attribute__((aligned(16)));

	f |= fenykl_dsp_wait() != FENYKL_DSP_EINVAL;	/* no job yet */
	f |= fenykl_dsp_submit(&t_k_good, (void *)T_SLOT_ADDR(2), t_reply, 64, 0, 0) != FENYKL_DSP_EINVAL;
	f |= fenykl_dsp_submit(&t_k_good, t_param, t_reply, 48, 0, 0) != FENYKL_DSP_EINVAL;
	f |= fenykl_dsp_submit(&t_k_good, t_param, t_reply, 72, 0, 0) != FENYKL_DSP_EINVAL;
	f |= fenykl_dsp_submit(&t_k_good, t_param, t_reply, 80, 0, 0) != FENYKL_DSP_EINVAL;
	f |= fenykl_dsp_submit(&t_k_good, t_param + 16, t_reply, 64, 0, 0) != FENYKL_DSP_EINVAL;
	f |= fenykl_dsp_submit(&t_k_good, t_big, t_big + 64, 128, 0, 0) != FENYKL_DSP_EINVAL;
	f |= fenykl_dsp_submit(&t_k_good, stack, t_reply, 64, 0, 0) != FENYKL_DSP_EINVAL;
	f |= fenykl_dsp_submit(&t_k_good, t_param, t_outside, 64, 0, 0) != FENYKL_DSP_EINVAL;
	t.nest = 1;
	f |= t_submit() != FENYKL_DSP_EINVAL;
	t.nest = 0;
	T_MVR_GATE = 1;
	f |= t_submit() != FENYKL_DSP_EGATE || fenykl_dsp_ready();
	T_MVR_GATE = 0;
	f |= t.posts != 0 || !fenykl_dsp_ready();
	return f;
}

static uint32_t t_job(void)
{
	uint32_t f = 0, tag;
	struct fenykl_dsp_stats s;

	t_fill();
	f |= t_submit() != FENYKL_DSP_OK || !t.queued;
	f |= t.cmd != 0xFu || t.flag != 0;
	tag = t.rec[1];
	f |= !tag || t.rec[2] != (uint32_t)FENYKL_UNCACHED(t_param);
	f |= t.rec[3] != (uint32_t)FENYKL_UNCACHED(t_reply) || t.rec[4] != T_LEN;
	f |= t_submit() != FENYKL_DSP_EBUSY || fenykl_dsp_ready();
	f |= fenykl_dsp_load(&t_k_empty) != FENYKL_DSP_EBUSY;
	t_task(0);
	f |= T_LOCAL[0] != t.rec[2] || T_LOCAL[1] != t.rec[3] || T_LOCAL[2] != T_LEN;
	f |= T_PROG_REG != T_IMAGE;
	f |= t_u32(t_reply)[0] != T_MARK || t_u32(t_reply)[1] != 0xA5A5A5A5u;
	f |= t.dones != 1 || t.done_status != FENYKL_DSP_OK || t.done_ctx != &t;
	f |= fenykl_dsp_wait() != FENYKL_DSP_OK || !fenykl_dsp_ready();
	/* the next job gets the next tag; run through the blocking helper's first half */
	f |= t_submit() != FENYKL_DSP_OK || t.rec[1] != tag + 1u;
	t_task(0);
	f |= T_PROG_REG != T_IMAGE || t.dones != 2;
	fenykl_dsp_get_stats(&s);
	f |= s.jobs != 2 || s.ok != 2 || s.own != 2 || s.foreign || s.stray || s.off;
	/* a load retires the tag: a late record of the last job never starts the image */
	f |= !fdsp_shp()->tag || fenykl_dsp_load(&t_k_good) != FENYKL_DSP_OK || fdsp_shp()->tag;
	return f;
}

static uint32_t t_foreign(void)
{
	uint32_t f = 0, cb = t.rec[0], tag = t.rec[1];
	struct fenykl_dsp_stats s;

	/* a stock cmd 0xF record (AVM's callback) and our callback with the previous tag */
	t.rec[0] = 0x60466EC8u;
	t.rec[1] = tag;
	t_fill();
	t_run(0, false);
	f |= T_PROG_REG != T_STOCK_PROG || t_u32(t_reply)[0] != t_u32(t_param)[0];
	t.rec[0] = cb;
	t.rec[1] = tag - 1u;
	t_task(0);
	f |= T_PROG_REG != T_STOCK_PROG;
	fenykl_dsp_get_stats(&s);
	f |= s.foreign != 2 || s.own != 2 || s.stray != 1 || t.dones != 2;
	return f;
}

static uint32_t t_errors(void)
{
	uint32_t f = 0, wrapper = T_SLOT;

	t_fill();
	f |= t_submit() != FENYKL_DSP_OK;
	T_SLOT = T_STOCK_SETUP;	/* as if the wrapper were gone */
	t_task(0);
	f |= t.done_status != FENYKL_DSP_ENOTRUN || t_u32(t_reply)[5] != t_u32(t_param)[5];
	f |= fenykl_dsp_wait() != FENYKL_DSP_ENOTRUN;
	T_SLOT = wrapper;
	/* the wrapper's bound check: any address but the image's uncached start keeps the stock
	   program */
	t_fill();
	f |= t_submit() != FENYKL_DSP_OK;
	fdsp_shp()->addr = 0xA0000040u;
	t_task(0);
	f |= T_PROG_REG != T_STOCK_PROG;
	f |= t.done_status != FENYKL_DSP_ENOTRUN || t_u32(t_reply)[2] != t_u32(t_param)[2];
	f |= t_submit() != FENYKL_DSP_OK;
	fdsp_shp()->addr = FENYKL_DSP_IMAGE_BASE;
	t_task(0);
	f |= T_PROG_REG != T_STOCK_PROG;
	f |= t_submit() != FENYKL_DSP_OK;
	t_callback(0xA102);
	f |= t.done_status != FENYKL_DSP_EQUEUE || fenykl_dsp_wait() != FENYKL_DSP_EQUEUE;
	t.post_fail = true;
	f |= t_submit() != FENYKL_DSP_EPOST || !fenykl_dsp_ready() || fdsp_shp()->tag;
	t.post_fail = false;
	return f;
}

/* Job A's second callback lands as the claim of job B unmasks: B's tag and callback are already
   in place, so it is stray. */
static uint32_t t_claim(void)
{
	uint32_t f = 0;
	struct fenykl_dsp_stats s;
	unsigned int dones, stray;

	t_fill();
	f |= t_submit() != FENYKL_DSP_OK;
	t_task(0);
	dones = t.dones;
	fenykl_dsp_get_stats(&s);
	stray = s.stray;
	t.late[0] = t.rec[0];
	t.late[1] = t.rec[1];
	t.irq_hook = t_late;
	t_fill();
	f |= t_submit() != FENYKL_DSP_OK || t.irq_hook;
	fenykl_dsp_get_stats(&s);
	f |= t.dones != dones || s.stray != stray + 1 || !t.queued || t.rec[1] != t.late[1] + 1u;
	t_task(0);
	f |= t.dones != dones + 1 || t.done_status != FENYKL_DSP_OK || T_PROG_REG != T_IMAGE;
	return f;
}

static uint32_t t_second(void)
{
	uint32_t f = 0;
	struct fenykl_dsp_stats s;
	unsigned int dones = t.dones, stray;
	uint32_t rec_a[17], rec_b[17];

	fenykl_dsp_get_stats(&s);
	stray = s.stray;
	f |= t_submit() != FENYKL_DSP_OK;
	t_task(0);
	f |= t.dones != dones + 1 || t.done_status != FENYKL_DSP_OK;
	/* job B posted before job A's second callback (0xA111) arrives: A's late status turns the
	   module off and retires the tag, so B's setup keeps the stock copy */
	for (unsigned int i = 0; i < 17; i++)
		rec_a[i] = t.rec[i];
	t_fill();
	f |= t_submit() != FENYKL_DSP_OK;
	for (unsigned int i = 0; i < 17; i++) {
		rec_b[i] = t.rec[i];
		t.rec[i] = rec_a[i];
	}
	t_callback(0xA111);
	f |= t.dones != dones + 1;
	fenykl_dsp_get_stats(&s);
	f |= s.off != FENYKL_DSP_ETIMEOUT || s.stray != stray + 1 || fenykl_dsp_ready();
	for (unsigned int i = 0; i < 17; i++)
		t.rec[i] = rec_b[i];
	t_task(0);
	f |= T_PROG_REG != T_STOCK_PROG || t_u32(t_reply)[3] != t_u32(t_param)[3];
	f |= t.dones != dones + 2 || t.done_status != FENYKL_DSP_ENOTRUN;
	f |= t_submit() != FENYKL_DSP_EOFF;
	return f;
}

static uint32_t t_wedge(void)
{
	uint32_t f = 0;
	struct fenykl_dsp_stats s;
	uint32_t t0;

	f |= t_submit() != FENYKL_DSP_OK;
	f |= t_submit() != FENYKL_DSP_EBUSY;
	f |= fenykl_dsp_check() != FENYKL_DSP_EBUSY;
	t0 = T_TIMER;
	T_TIMER = t0 - 60000u;					/* within the bound */
	f |= fenykl_dsp_check() != FENYKL_DSP_EBUSY;
	T_TIMER = t0;
	f |= fenykl_dsp_wait() != FENYKL_DSP_EWEDGE;
	f |= t0 - T_TIMER < 70000u || t0 - T_TIMER > 72000u;	/* 50 ms queue + 20 ms run bound */
	fenykl_dsp_get_stats(&s);
	f |= s.off != FENYKL_DSP_EWEDGE || fenykl_dsp_check() != FENYKL_DSP_EWEDGE;
	if (f)
		return 1;
	t_task(0);
	f |= t.dones != 0 || T_PROG_REG != T_STOCK_PROG;	/* the tag was retired */
	f |= t_submit() != FENYKL_DSP_EOFF || fenykl_dsp_wait() != FENYKL_DSP_EWEDGE;
	f |= fenykl_dsp_load(&t_k_good2) != FENYKL_DSP_EOFF;
	return f ? 2 : 0;
}

/* The non-blocking check declares the wedge itself, without a wait. */
static uint32_t t_check_wedge(void)
{
	uint32_t f = 0;
	struct fenykl_dsp_stats s;

	f |= t_submit() != FENYKL_DSP_OK;
	T_TIMER = T_TIMER - 71000u;				/* past 50 ms queue + 20 ms run */
	f |= fenykl_dsp_check() != FENYKL_DSP_EWEDGE;
	fenykl_dsp_get_stats(&s);
	f |= s.off != FENYKL_DSP_EWEDGE || fenykl_dsp_ready();
	f |= t_submit() != FENYKL_DSP_EOFF;
	return f;
}

static uint32_t t_timeout(void)
{
	uint32_t f = 0;
	struct fenykl_dsp_stats s;

	f |= t_submit() != FENYKL_DSP_OK;
	t_task(0xA111);
	f |= t.dones != 1 || t.done_status != FENYKL_DSP_ETIMEOUT;
	f |= fenykl_dsp_wait() != FENYKL_DSP_ETIMEOUT;
	fenykl_dsp_get_stats(&s);
	f |= s.off != FENYKL_DSP_ETIMEOUT || fenykl_dsp_ready();
	f |= t_submit() != FENYKL_DSP_EOFF || t.posts != 1;
	return f;
}

void plugin_main(uint32_t load_base, uint32_t image_size)
{
	uint32_t fail = 0;

	(void)load_base;
	(void)image_size;
	t_boot();
	if (t_mode == 2 || t_mode == 3) {
		fail |= fenykl_dsp_init(50) != FENYKL_DSP_EOFF || fenykl_dsp_ready();
		fail |= t_mode == 2 ? T_SLOT != 0x60001234u : t.cpucalls != 0;
		fail |= fenykl_dsp_load(&t_k_empty) != FENYKL_DSP_EOFF;
		sim_exit_code = fail;
		return;
	}
	if (t_init()) {
		sim_exit_code = 1;
		return;
	}
	fail |= t_load() ? 2 : 0;
	if (!t_mode)
		fail |= t_real() ? 128 : 0;
	if (t_mode == 1) {
		sim_exit_code = fail ? 4 : t_wedge();
		return;
	}
	if (t_mode == 4) {
		sim_exit_code = fail ? 4 : t_timeout();
		return;
	}
	if (t_mode == 5) {
		sim_exit_code = fail ? 4 : t_check_wedge();
		return;
	}
	if (t_mode == 6) {
		sim_exit_code = fail ? 4 : t_claim();
		return;
	}
	fail |= t_refusals() ? 4 : 0;
	fail |= t_job() ? 8 : 0;
	fail |= t_foreign() ? 16 : 0;
	fail |= t_errors() ? 32 : 0;
	fail |= t_second() ? 64 : 0;
	sim_exit_code = fail;
}

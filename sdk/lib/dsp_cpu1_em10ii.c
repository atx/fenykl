/* Own DSP programs, the code CPU1 runs: the arms (CPU1's CPUCALL task) and the cmd 0xF and cmd 0xE
   setup wrappers (the DSP task 0x1031). It touches only its stack, the uncached fdsp_sh and
   fdsp_esh, link-time addresses and the words below: the two setup-table words through their cached
   alias (CPU1's D-cache is the one the DSP task reads them through) and, only for a record of ours,
   the program address register 0x9D200010, the one 0x9D... access; the cmd 0xE wrapper also reads
   the MVR gate byte, MVR's last flipped block, the display driver's img1 shadow, the live-view
   pool records and the stage's armed word (uncached) and writes the parameter words of its
   program (uncached). No cached .data/.bss, which CPU0 wrote.
   Evidence: docs/dsp.md. */
#include "dsp_int.h"

FENYKL_SHARED struct fdsp_shared fdsp_sh;

/* Every cmd 0xF record: the stock setup first (it writes the request words to local memory 0..8 and
   the stock program to 0x9D200010); then, only for a record whose callback word (req8 - 8) is our
   done entry and whose argument (req8 - 4) the current tag, our image's address. Everything else
   (the firmware's own cmd 0xF posts, a stale tag) keeps the stock setup's result. */
static void fdsp_setup(const uint32_t *req8)
{
	volatile struct fdsp_shared *sh = fdsp_shp();
	const volatile uint32_t *req = req8;
	uint32_t tag = sh->tag, addr = sh->addr;

	fw_call_dsp_setup(FW_DSP_SETUP_F, req8);
	if (!tag || req[-2] != FDSP_DONE_ENTRY || req[-1] != tag) {
		sh->foreign = sh->foreign + 1u;
		return;
	}
	/* the one image, a link-time constant: no other address reaches the DSP */
	if (addr != FDSP_IMAGE)
		return;
	fenykl_wr32(FW_DSP_PROG_REG, addr);
	sh->ran_t = FENYKL_TIMER_NOW();
	sh->ran_tag = tag;
	sh->own = sh->own + 1u;
}
FENYKL_CALLBACK(dsp_setup, fdsp_setup);

/* Compare and swap of the setup word, read back; the answer last. Never undone: the wrapper acts
   only on our records. */
static void fdsp_arm(void *arg)
{
	volatile struct fdsp_shared *sh = fdsp_shp();
	volatile uint32_t *slot = (volatile uint32_t *)FDSP_SETUP_SLOT;
	uint32_t want = FENYKL_CB(dsp_setup, fdsp_setup);
	uint32_t v = *slot;

	(void)arg;
	sh->arm_seen = v;
	if (v != FW_DSP_SETUP_F) {
		sh->arm = FDSP_ARM_REFUSED;
		return;
	}
	*slot = want;
	sh->arm = *slot == want ? FDSP_ARM_DONE : FDSP_ARM_BACK;
}
FENYKL_CALLBACK(cpucall_fn, fdsp_arm);

uint32_t fdsp_arm_addr(void)
{
	return FENYKL_CB(cpucall_fn, fdsp_arm);
}

/* --- the live-view stage (lvc1.h, docs/dsp.md 7) --- */

FENYKL_SHARED struct fdsp_e_shared fdsp_esh;

/* blk is the block of a live record of the pool's flip rotation (id +4 != 0, +6 == 1, +0xE == 0;
   the first record with its address decides). */
static bool fdsp_e_rotating(uint32_t blk)
{
	if (!fenykl_rd16(FW_LV_POOL_COUNT))
		return false;
	for (uint32_t i = 0; i < FDSP_LV_POOL_N; i++) {
		uint32_t r = FW_LV_POOL + 16u * i;

		if (!fenykl_rd16(r + 4u) || (fenykl_rd32(r) & 0x1FFFFFFFu) != blk)
			continue;
		return fenykl_rd8(r + 6u) == 1u && !fenykl_rd16(r + 0xEu);
	}
	return false;
}

/* T is a rotating pool block, every fix target T + add is 16-byte aligned, and the request's area
   (u16 +0xC MemHw, +0xE OffsetX, +0x10 OffsetY, +0x12 AreaHw, +0x14 AreaVw) has the program's
   pitch, contains its rectangle and lies in the block. */
static bool fdsp_e_fits(volatile struct fdsp_e_shared *e, const volatile uint32_t *req)
{
	const volatile uint16_t *g = (const volatile uint16_t *)&req[1];
	uint32_t blk = req[0] & 0x1FFFFFFFu, x = g[1], y = g[2], w = g[3], h = g[4];

	if (!fdsp_e_rotating(blk))
		return false;
	for (uint32_t i = 0; i < e->n_fix && i < FENYKL_LVC1_FIXES; i++)
		if ((blk + e->fix_add[i]) % 16u)
			return false;
	return 2u * g[0] == e->pitch && e->x >= x && e->y >= y &&
	       e->x + e->w <= x + w && e->y + e->h <= y + h && x + w <= g[0] &&
	       (y + h) * e->pitch <= FDSP_LV_BLOCK_SIZE;
}

/* The witness of the deferral: MVR_DISP waits for the job's callback before it flips T, so T is
   neither MVR's last flipped block nor in the img1 shadow at its setup (nor, inferred, until
   the job ended) unless it was flipped before: the early flip, at the IPU's mid-pass interrupt
   of T's pass, while the flag is off. Checked before the lost run, which such a frame also is. */
static bool fdsp_e_flipped(uint32_t blk)
{
	blk &= 0x1FFFFFFFu;
	return (fenykl_rd32(FW_MVR_SHOWN) & 0x1FFFFFFFu) == blk ||
	       (fenykl_rd32(FW_DISP_IMG1_SHADOW) & 0x1FFFFFFFu) == blk;
}

/* MVR_DISP flips T after the job's callback and only then builds the next record; a job past the
   cmd 0xE bound ends 0xA111 and MVR drops its frame. So a run whose T is not MVR's last flipped
   block at the next setup of the same armed stretch was lost: counted with its T and time, and
   no program starts again until the next arm (lost_arm). A setup while disarmed only forgets the
   run (the frames are no longer deferred, a stock flip may come first); the arm forgets it too
   (no setup may have followed). */
static void fdsp_e_check_lost(volatile struct fdsp_e_shared *e, bool armed)
{
	uint32_t ran = e->ran_blk;

	e->ran_blk = 0;
	if (!armed || !ran || (fenykl_rd32(FW_MVR_SHOWN) & 0x1FFFFFFFu) == ran)
		return;
	e->lost_blk = ran;
	e->lost_t = FENYKL_TIMER_NOW();
	e->lost = e->lost + 1u;
}

/* Every cmd 0xE record. MVR_DISP's with the gate byte 0 (still live view, the stage turned on by
   the leaf): the stock cmd 0xF setup on the program's copy request; then, while armed, no run
   lost since the arm and for a T that fits and is not the setup before's, the parameter words
   from T and our image. Every other record (movie peaking, gate byte set; another poster; never armed) gets the
   stock setup. The job's callback stays MVR_DISP's. */
static void fdsp_setup_e(const uint32_t *req8)
{
	volatile struct fdsp_e_shared *e = fdsp_esp();
	const volatile uint32_t *req = req8;
	uint32_t t = FENYKL_TIMER_NOW(), blk = req[0], prev = e->blk, copy[3];
	bool armed;

	if (fenykl_rd8(FW_MVR_GATE) || req[-2] != FW_MVR_DISP_CB || !e->param) {
		fw_call_dsp_setup(FW_DSP_SETUP_E, req8);
		e->stock = e->stock + 1u;
		return;
	}
	copy[0] = e->param;
	copy[1] = e->reply;
	copy[2] = e->len;
	fw_call_dsp_setup(FW_DSP_SETUP_F, copy);
	e->last_t = t;
	e->blk = blk;
	e->setups = e->setups + 1u;
	armed = fenykl_rd32(FDSP_C1_ARMED);
	if (armed && ((blk ^ prev) & 0x1FFFFFFFu) && fdsp_e_flipped(blk))
		e->early = e->early + 1u;
	fdsp_e_check_lost(e, armed);
	if (!armed || e->lost != e->lost_arm) {
		e->copies = e->copies + 1u;
		return;
	}
	if (((blk ^ prev) & 0x1FFFFFFFu) == 0) {
		e->repeats = e->repeats + 1u;
		return;
	}
	if (!fdsp_e_fits(e, req)) {
		e->refused = e->refused + 1u;
		return;
	}
	for (uint32_t i = 0; i < e->n_fix && i < FENYKL_LVC1_FIXES; i++)
		fenykl_wr32(e->param + e->fix_off[i], (uint32_t)FENYKL_UNCACHED(blk) + e->fix_add[i]);
	/* the one image, a link-time constant */
	fenykl_wr32(FW_DSP_PROG_REG, FDSP_IMAGE);
	e->ran_t = FENYKL_TIMER_NOW();
	e->ran_blk = blk & 0x1FFFFFFFu;
	e->ran = e->ran + 1u;
}
FENYKL_CALLBACK(dsp_setup, fdsp_setup_e);

/* Compare and swap of the cmd 0xE word, read back; the answer last. Never undone: the wrapper
   keeps the stock setup for every record but the stage's. */
static void fdsp_e_arm(void *arg)
{
	volatile struct fdsp_e_shared *e = fdsp_esp();
	volatile uint32_t *slot = (volatile uint32_t *)FDSP_E_SLOT;
	uint32_t want = FENYKL_CB(dsp_setup, fdsp_setup_e);
	uint32_t v = *slot;

	(void)arg;
	e->arm_seen = v;
	if (v == want) {
		e->arm = FDSP_ARM_DONE;
		return;
	}
	if (v != FW_DSP_SETUP_E) {
		e->arm = FDSP_ARM_REFUSED;
		return;
	}
	*slot = want;
	e->arm = *slot == want ? FDSP_ARM_DONE : FDSP_ARM_BACK;
}
FENYKL_CALLBACK(cpucall_fn, fdsp_e_arm);

uint32_t fdsp_e_arm_addr(void)
{
	return FENYKL_CB(cpucall_fn, fdsp_e_arm);
}

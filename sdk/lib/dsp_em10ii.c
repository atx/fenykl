/*
 * Own DSP programs on the E-M10 II, the CPU0 part (docs/dsp.md): program images, the admission, the
 * post through dsp_cmd and the done callback. A job is a stock cmd 0xF request posted with dsp_cmd
 * 0x6045CDCD directly (not the cmd 0xF wrapper 0x6045CD5F, which copies dst's unaligned head and tail
 * on the CPU right after the post); the CPU1 setup wrapper (dsp_cpu1_em10ii.c) points the DSP at our
 * image for records carrying our callback and the current tag.
 *
 * Rules kept here: one job outstanding; the image is written only while no job is outstanding; the
 * request is always a safe copy inside the plugin's .bss; the image and the blocks are written and
 * read through the uncached alias only (the stock path does no cache maintenance); off for the
 * boot after the first 0xA111 (the firmware's abort poll before it has no bound) and after an
 * overdue callback (EWEDGE: the job may still be queued or running, so nothing of it is touched
 * again). The module never reads DSP registers.
 */
#include <log.h>

#include "dsp_int.h"

#define FDSP_ST_TIMEOUT 0xA111u
#define FDSP_FRAME_CRC 0x1C6B1E52u	/* CRC-32 of the stock cmd 0xF program's words 0..9 */
#define FDSP_HALT_WORD 5u		/* the frame's halt; words 6..9 are idle */
#define FDSP_IDLE_WORD 3u
#define FDSP_HALT_IDLES 4u
#define FDSP_ARM_WAIT_MS 200u
#define FDSP_RUN_US 20000u
#define FDSP_QUEUE_MS_MAX 5000u		/* keeps the bound far below the timer's 2^30 us wrap */

FENYKL_LOG_MODULE(fenykl_dsp_log, "dsp", FENYKL_LOG_INFO);

typedef volatile uint32_t (*fdsp_slots)[FENYKL_DSP_SLOT_U32];

extern char fenykl_bss_start[], fenykl_bss_end[];

static struct {
	bool started;
	volatile int32_t off;		/* enum fenykl_dsp_status, 0 = on */
	uint32_t queue_us;
	uint32_t frame[FENYKL_DSP_FRAME][FENYKL_DSP_WORD_U32];	/* checked copy of the firmware's */
	uint32_t tag;
	uint32_t n;			/* words of the loaded image, 0 = none */
	const struct fenykl_dsp_kernel *kernel;	/* the loaded one */
	volatile bool loading;		/* a load writes the image: no post */
	uint32_t loads;
	uint32_t reloads_forced;	/* verifies whose image failed the admission (rebuilt) */
	fenykl_dsp_done_fn fn;
	void *ctx;
	uint32_t t_post;
	volatile bool busy;
	volatile int32_t result;
	volatile uint32_t jobs, ok, errors, stray;
	/* the live-view stage's hold of the image (lvc1_em10ii.c): its kernel (set by the first
	   hold, never cleared), the time of the last hold or disarm */
	bool c1_held;
	const struct fenykl_dsp_kernel *c1_k;
	uint32_t c1_off_t;
} fdsp;

/* [a, a + len) inside the plugin's .bss, in either alias. */
static bool fdsp_in_bss(uint32_t a, uint32_t len)
{
	uint32_t lo = (uint32_t)FENYKL_UNCACHED(fenykl_bss_start);
	uint32_t hi = (uint32_t)FENYKL_UNCACHED(fenykl_bss_end);
	uint32_t u = (uint32_t)FENYKL_UNCACHED(a);

	return u >= lo && u <= hi && len <= hi - u;
}

/* zlib's CRC-32 (reflected 0xEDB88320), one byte per lookup */
static const uint32_t fdsp_crc_tab[256] = {
	0x00000000u, 0x77073096u, 0xEE0E612Cu, 0x990951BAu, 0x076DC419u, 0x706AF48Fu,
	0xE963A535u, 0x9E6495A3u, 0x0EDB8832u, 0x79DCB8A4u, 0xE0D5E91Eu, 0x97D2D988u,
	0x09B64C2Bu, 0x7EB17CBDu, 0xE7B82D07u, 0x90BF1D91u, 0x1DB71064u, 0x6AB020F2u,
	0xF3B97148u, 0x84BE41DEu, 0x1ADAD47Du, 0x6DDDE4EBu, 0xF4D4B551u, 0x83D385C7u,
	0x136C9856u, 0x646BA8C0u, 0xFD62F97Au, 0x8A65C9ECu, 0x14015C4Fu, 0x63066CD9u,
	0xFA0F3D63u, 0x8D080DF5u, 0x3B6E20C8u, 0x4C69105Eu, 0xD56041E4u, 0xA2677172u,
	0x3C03E4D1u, 0x4B04D447u, 0xD20D85FDu, 0xA50AB56Bu, 0x35B5A8FAu, 0x42B2986Cu,
	0xDBBBC9D6u, 0xACBCF940u, 0x32D86CE3u, 0x45DF5C75u, 0xDCD60DCFu, 0xABD13D59u,
	0x26D930ACu, 0x51DE003Au, 0xC8D75180u, 0xBFD06116u, 0x21B4F4B5u, 0x56B3C423u,
	0xCFBA9599u, 0xB8BDA50Fu, 0x2802B89Eu, 0x5F058808u, 0xC60CD9B2u, 0xB10BE924u,
	0x2F6F7C87u, 0x58684C11u, 0xC1611DABu, 0xB6662D3Du, 0x76DC4190u, 0x01DB7106u,
	0x98D220BCu, 0xEFD5102Au, 0x71B18589u, 0x06B6B51Fu, 0x9FBFE4A5u, 0xE8B8D433u,
	0x7807C9A2u, 0x0F00F934u, 0x9609A88Eu, 0xE10E9818u, 0x7F6A0DBBu, 0x086D3D2Du,
	0x91646C97u, 0xE6635C01u, 0x6B6B51F4u, 0x1C6C6162u, 0x856530D8u, 0xF262004Eu,
	0x6C0695EDu, 0x1B01A57Bu, 0x8208F4C1u, 0xF50FC457u, 0x65B0D9C6u, 0x12B7E950u,
	0x8BBEB8EAu, 0xFCB9887Cu, 0x62DD1DDFu, 0x15DA2D49u, 0x8CD37CF3u, 0xFBD44C65u,
	0x4DB26158u, 0x3AB551CEu, 0xA3BC0074u, 0xD4BB30E2u, 0x4ADFA541u, 0x3DD895D7u,
	0xA4D1C46Du, 0xD3D6F4FBu, 0x4369E96Au, 0x346ED9FCu, 0xAD678846u, 0xDA60B8D0u,
	0x44042D73u, 0x33031DE5u, 0xAA0A4C5Fu, 0xDD0D7CC9u, 0x5005713Cu, 0x270241AAu,
	0xBE0B1010u, 0xC90C2086u, 0x5768B525u, 0x206F85B3u, 0xB966D409u, 0xCE61E49Fu,
	0x5EDEF90Eu, 0x29D9C998u, 0xB0D09822u, 0xC7D7A8B4u, 0x59B33D17u, 0x2EB40D81u,
	0xB7BD5C3Bu, 0xC0BA6CADu, 0xEDB88320u, 0x9ABFB3B6u, 0x03B6E20Cu, 0x74B1D29Au,
	0xEAD54739u, 0x9DD277AFu, 0x04DB2615u, 0x73DC1683u, 0xE3630B12u, 0x94643B84u,
	0x0D6D6A3Eu, 0x7A6A5AA8u, 0xE40ECF0Bu, 0x9309FF9Du, 0x0A00AE27u, 0x7D079EB1u,
	0xF00F9344u, 0x8708A3D2u, 0x1E01F268u, 0x6906C2FEu, 0xF762575Du, 0x806567CBu,
	0x196C3671u, 0x6E6B06E7u, 0xFED41B76u, 0x89D32BE0u, 0x10DA7A5Au, 0x67DD4ACCu,
	0xF9B9DF6Fu, 0x8EBEEFF9u, 0x17B7BE43u, 0x60B08ED5u, 0xD6D6A3E8u, 0xA1D1937Eu,
	0x38D8C2C4u, 0x4FDFF252u, 0xD1BB67F1u, 0xA6BC5767u, 0x3FB506DDu, 0x48B2364Bu,
	0xD80D2BDAu, 0xAF0A1B4Cu, 0x36034AF6u, 0x41047A60u, 0xDF60EFC3u, 0xA867DF55u,
	0x316E8EEFu, 0x4669BE79u, 0xCB61B38Cu, 0xBC66831Au, 0x256FD2A0u, 0x5268E236u,
	0xCC0C7795u, 0xBB0B4703u, 0x220216B9u, 0x5505262Fu, 0xC5BA3BBEu, 0xB2BD0B28u,
	0x2BB45A92u, 0x5CB36A04u, 0xC2D7FFA7u, 0xB5D0CF31u, 0x2CD99E8Bu, 0x5BDEAE1Du,
	0x9B64C2B0u, 0xEC63F226u, 0x756AA39Cu, 0x026D930Au, 0x9C0906A9u, 0xEB0E363Fu,
	0x72076785u, 0x05005713u, 0x95BF4A82u, 0xE2B87A14u, 0x7BB12BAEu, 0x0CB61B38u,
	0x92D28E9Bu, 0xE5D5BE0Du, 0x7CDCEFB7u, 0x0BDBDF21u, 0x86D3D2D4u, 0xF1D4E242u,
	0x68DDB3F8u, 0x1FDA836Eu, 0x81BE16CDu, 0xF6B9265Bu, 0x6FB077E1u, 0x18B74777u,
	0x88085AE6u, 0xFF0F6A70u, 0x66063BCAu, 0x11010B5Cu, 0x8F659EFFu, 0xF862AE69u,
	0x616BFFD3u, 0x166CCF45u, 0xA00AE278u, 0xD70DD2EEu, 0x4E048354u, 0x3903B3C2u,
	0xA7672661u, 0xD06016F7u, 0x4969474Du, 0x3E6E77DBu, 0xAED16A4Au, 0xD9D65ADCu,
	0x40DF0B66u, 0x37D83BF0u, 0xA9BCAE53u, 0xDEBB9EC5u, 0x47B2CF7Fu, 0x30B5FFE9u,
	0xBDBDF21Cu, 0xCABAC28Au, 0x53B39330u, 0x24B4A3A6u, 0xBAD03605u, 0xCDD70693u,
	0x54DE5729u, 0x23D967BFu, 0xB3667A2Eu, 0xC4614AB8u, 0x5D681B02u, 0x2A6F2B94u,
	0xB40BBE37u, 0xC30C8EA1u, 0x5A05DF1Bu, 0x2D02EF8Du,
};

/* The word at p into w, each u32 read once, and into a running zlib CRC-32 h (start 0xFFFFFFFF,
   result ~h; the u32 little-endian). */
static uint32_t fdsp_crc_word(uint32_t h, const volatile uint32_t *p, uint32_t *w)
{
	for (uint32_t j = 0; j < FENYKL_DSP_WORD_U32; j++) {
		uint32_t v = p[j];

		w[j] = v;
		h ^= v;
		h = h >> 8 ^ fdsp_crc_tab[h & 0xFFu];
		h = h >> 8 ^ fdsp_crc_tab[h & 0xFFu];
		h = h >> 8 ^ fdsp_crc_tab[h & 0xFFu];
		h = h >> 8 ^ fdsp_crc_tab[h & 0xFFu];
	}
	return h;
}

static bool fdsp_is(const uint32_t *w, const uint32_t *ref)
{
	for (uint32_t j = 0; j < FENYKL_DSP_WORD_U32; j++)
		if (w[j] != ref[j])
			return false;
	return true;
}

/* A control form that names a target T: op (bits 313..319) 0..3, or bit 229 clear with an op other
   than the return 4. Which of the two the sequencer honours is open, so either counts. */
static bool fdsp_has_target(const uint32_t *w)
{
	uint32_t op = w[9] >> 25;

	return op < 4u || (!((w[7] >> 5) & 1u) && op != 4u);
}

/* T: bits 15..22 and 128..132. */
static uint32_t fdsp_target(const uint32_t *w)
{
	return ((w[0] >> 15) & 0xFFu) | (w[4] & 0x1Fu) << 8;
}

/* The image as the DSP fetches it, in one pass that reads each u32 once: size, zero slot tails,
   every target below n, a halt followed by four idle words (the admission) and, with k, the
   CRC-32 of the frame and k's body. */
static bool fdsp_check(fdsp_slots s, uint32_t n, const struct fenykl_dsp_kernel *k)
{
	const uint32_t *halt = fdsp.frame[FDSP_HALT_WORD], *idle = fdsp.frame[FDSP_IDLE_WORD];
	uint32_t end[2], crc[2], segs = 0, seg = 0, h = 0xFFFFFFFFu, idles = 0;
	bool cand = false, halted = false;

	if (n < FENYKL_DSP_FRAME + FENYKL_DSP_TAIL || n > FENYKL_DSP_WORDS_MAX)
		return false;
	if (k) {
		end[segs] = FENYKL_DSP_FRAME;
		crc[segs++] = FDSP_FRAME_CRC;
		end[segs] = FENYKL_DSP_FRAME + k->n;
		crc[segs++] = k->crc;
	}
	for (uint32_t i = 0; i < n; i++) {
		const volatile uint32_t *p = s[i];
		uint32_t w[FENYKL_DSP_WORD_U32], tail = 0;

		/* also an empty body, right behind the frame */
		for (; seg < segs && i == end[seg]; seg++) {
			if (~h != crc[seg])
				return false;
			h = 0xFFFFFFFFu;
		}
		if (seg < segs)
			h = fdsp_crc_word(h, p, w);
		else
			for (uint32_t j = 0; j < FENYKL_DSP_WORD_U32; j++)
				w[j] = p[j];
		for (uint32_t j = FENYKL_DSP_WORD_U32; j < FENYKL_DSP_SLOT_U32; j++)
			tail |= p[j];
		if (tail)
			return false;
		if (fdsp_has_target(w) && fdsp_target(w) >= n)
			return false;
		if (fdsp_is(w, halt)) {
			cand = true;
			idles = 0;
		} else if (cand && fdsp_is(w, idle)) {
			if (++idles == FDSP_HALT_IDLES) {
				halted = true;
				cand = false;
			}
		} else {
			cand = false;
		}
	}
	return halted && seg == segs;
}

/* Off for the boot: the stage disarmed too (no more of our cmd 0xE starts), once it ever held.
   force: why replaces an earlier reason. */
static int fdsp_turn_off(int why, bool force)
{
	if (!fdsp.off || force)
		fdsp.off = why;
	if (fdsp.c1_k)
		fenykl_wr32(FDSP_C1_ARMED, 0);
	return FENYKL_DSP_EOFF;
}

/* No record carries tag 0: a record posted earlier that reaches the setup from now on gets the stock
   copy of its own safe request, never our image. Interrupts masked (or in the done ISR). */
static void fdsp_retire_tag(void)
{
	fdsp_shp()->tag = 0;
}

/* The executing context may post: CPU0, not in an interrupt (the callback comes on the posting core,
   and dsp_cmd's allocation is not known to be interrupt-safe). */
bool fdsp_task_ctx(void)
{
	uint32_t k;

	if (FENYKL_CORE_ID() != 0)
		return false;
	k = fenykl_rd32(FW_KERNEL_CORE_CTX);
	return !fenykl_rd8(fenykl_rd32(k + 0x1Cu));
}

int fenykl_dsp_init(uint32_t queue_ms)
{
	volatile struct fdsp_shared *sh = fdsp_shp();
	const volatile uint32_t *item = (const volatile uint32_t *)FW_DSP_ITEM16;
	uint32_t ms, h = 0xFFFFFFFFu;
	int r;

	if (fdsp.started)
		return fdsp.off ? FENYKL_DSP_EOFF : FENYKL_DSP_OK;
	fdsp.started = true;
	queue_ms = queue_ms < 1u ? 1u : queue_ms > FDSP_QUEUE_MS_MAX ? FDSP_QUEUE_MS_MAX : queue_ms;
	fdsp.queue_us = queue_ms * 1000u;
	if (!fdsp_task_ctx())
		return fdsp_turn_off(FENYKL_DSP_EINVAL, false);
	/* .bss was cleared through the cache: no dirty line may later land on an uncached write */
	fenykl_dcache_flush();
	for (uint32_t i = 0; i < FENYKL_DSP_FRAME; i++)
		h = fdsp_crc_word(h, &item[FENYKL_DSP_SLOT_U32 * i], fdsp.frame[i]);
	if (~h != FDSP_FRAME_CRC) {
		fenykl_log_err(&fenykl_dsp_log, "stock cmd 0xF program differs: off");
		return fdsp_turn_off(FENYKL_DSP_EINVAL, false);
	}
	sh->tag = 0;
	sh->arm = FDSP_ARM_NONE;
	r = fw_cpucall_post((void *)fdsp_arm_addr(), 0, 1);
	for (ms = 0; !r && sh->arm == FDSP_ARM_NONE && ms < FDSP_ARM_WAIT_MS; ms++)
		fenykl_task_sleep(1);
	if (sh->arm != FDSP_ARM_DONE) {
		/* a late arm is harmless: the wrapper acts only on a record with our tag, and none is posted */
		fenykl_log_err(&fenykl_dsp_log, "arm: post %d answer %u slot %x: off", r, sh->arm,
			       sh->arm_seen);
		return fdsp_turn_off(FENYKL_DSP_EOFF, false);
	}
	fenykl_log_info(&fenykl_dsp_log, "armed after %u ms", ms);
	return FENYKL_DSP_OK;
}

/* One slot: the word, then zeros. */
static void fdsp_put(volatile uint32_t *slot, const uint32_t *w)
{
	for (uint32_t j = 0; j < FENYKL_DSP_SLOT_U32; j++)
		slot[j] = j < FENYKL_DSP_WORD_U32 ? w[j] : 0;
}

/* Frame, the decoded body and the tail into the image, then the checks on the bytes
   the DSP fetches. */
static int fdsp_build(const struct fenykl_dsp_kernel *k)
{
	fdsp_slots s = (fdsp_slots)FDSP_IMAGE;
	uint32_t body = FENYKL_DSP_FRAME + k->n, n = body + FENYKL_DSP_TAIL;

	fdsp.n = 0;
	fdsp.kernel = NULL;
	for (uint32_t i = 0; i < FENYKL_DSP_FRAME; i++)
		fdsp_put(s[i], fdsp.frame[i]);
	if (fdsp_lz_decode((volatile uint8_t *)s[FENYKL_DSP_FRAME], FDSP_SLOT_BYTES * k->n, k->lz,
			   k->len))
		return FENYKL_DSP_EINVAL;
	fdsp_put(s[body], fdsp.frame[FDSP_HALT_WORD]);
	for (uint32_t i = body + 1u; i < n; i++)
		fdsp_put(s[i], fdsp.frame[FDSP_IDLE_WORD]);
	if (!fdsp_check(s, n, k))
		return FENYKL_DSP_EINVAL;
	fdsp.n = n;
	fdsp.kernel = k;
	return FENYKL_DSP_OK;
}

bool fdsp_on(void)
{
	return fdsp.started && !fdsp.off;
}

/* The stage holds the image: armed, or a job it started may still run. The hold ends here once
   the last hold or disarm and the wrapper's last start lie FDSP_E_HOLD_US back (a setup that read the
   armed word before the disarm stores its start time within microseconds). A job's end, also
   the end of the driver's abort, is never seen, so the hold is timed from the start. */
bool fdsp_c1_held(void)
{
	volatile struct fdsp_e_shared *e = fdsp_esp();
	uint32_t now;

	if (!fdsp.c1_held)
		return false;
	if (fenykl_rd32(FDSP_C1_ARMED))
		return true;
	now = FENYKL_TIMER_NOW();
	if (FENYKL_TIMER_ELAPSED(fdsp.c1_off_t, now) < FDSP_E_HOLD_US ||
	    (e->ran && FENYKL_TIMER_ELAPSED(e->ran_t, now) < FDSP_E_HOLD_US))
		return true;
	fdsp.c1_held = false;
	return false;
}

void fdsp_c1_disarmed(void)
{
	fdsp.c1_off_t = FENYKL_TIMER_NOW();
}

/* Claims the image for a load or a verify: false (EBUSY) while a job is outstanding, another
   load runs or the stage holds it. From now on no record that reaches the setup starts the image. */
static bool fdsp_claim(void)
{
	uint32_t psw = fenykl_irq_save();
	bool busy = fdsp.busy || fdsp.loading || fdsp_c1_held();

	if (!busy) {
		fdsp.loading = true;
		fdsp_retire_tag();
	}
	fenykl_irq_restore(psw);
	return !busy;
}

static int fdsp_rebuild(const struct fenykl_dsp_kernel *k)
{
	int r = fdsp_build(k);

	fdsp.loads++;
	return r;
}

static bool fdsp_kernel_ok(const struct fenykl_dsp_kernel *k)
{
	return k->n <= FENYKL_DSP_BODY_MAX && (!k->len || k->lz);
}

int fenykl_dsp_load(const struct fenykl_dsp_kernel *k)
{
	int r;

	if (!fdsp_task_ctx())
		return FENYKL_DSP_EINVAL;
	if (!fdsp.started || fdsp.off)
		return FENYKL_DSP_EOFF;
	if (!fdsp_kernel_ok(k))
		return FENYKL_DSP_EINVAL;
	if (!fdsp_claim())
		return FENYKL_DSP_EBUSY;
	/* already loaded: nothing to do (fenykl_dsp_verify checks the image) */
	r = fdsp.n && fdsp.kernel == k ? FENYKL_DSP_OK : fdsp_rebuild(k);
	fdsp.loading = false;
	return r;
}

int fenykl_dsp_verify(void)
{
	int r = FENYKL_DSP_OK;

	if (!fdsp_task_ctx())
		return FENYKL_DSP_EINVAL;
	if (!fdsp.started || fdsp.off)
		return FENYKL_DSP_EOFF;
	if (!fdsp.n)
		return FENYKL_DSP_OK;
	if (!fdsp_claim())
		return FENYKL_DSP_EBUSY;
	if (!fdsp_check((fdsp_slots)FDSP_IMAGE, fdsp.n, NULL)) {
		fdsp.reloads_forced++;
		r = fdsp_rebuild(fdsp.kernel);
	}
	fdsp.loading = false;
	return r;
}

/* The stage takes the image with k: loaded (or, when it is, checked as fenykl_dsp_verify does),
   then held until fdsp_c1_held finds it drained. Holding k already: OK at once. Both restart the
   hold time, which covers the arm's steps up to its armed word. */
int fdsp_c1_hold(const struct fenykl_dsp_kernel *k)
{
	int r = FENYKL_DSP_OK;

	if (!fdsp_task_ctx())
		return FENYKL_DSP_EINVAL;
	if (!fdsp.started || fdsp.off)
		return FENYKL_DSP_EOFF;
	if (!fdsp_kernel_ok(k))
		return FENYKL_DSP_EINVAL;
	if (fdsp_c1_held()) {
		if (fdsp.c1_k != k || fdsp.kernel != k)
			return FENYKL_DSP_EBUSY;
		fdsp.c1_off_t = FENYKL_TIMER_NOW();
		return FENYKL_DSP_OK;
	}
	if (!fdsp_claim())
		return FENYKL_DSP_EBUSY;
	if (!fdsp.n || fdsp.kernel != k) {
		r = fdsp_rebuild(k);
	} else if (!fdsp_check((fdsp_slots)FDSP_IMAGE, fdsp.n, NULL)) {
		fdsp.reloads_forced++;
		r = fdsp_rebuild(k);
	}
	if (!r) {
		fdsp.c1_held = true;
		fdsp.c1_k = k;
		fdsp.c1_off_t = FENYKL_TIMER_NOW();
	}
	fdsp.loading = false;
	return r;
}

/* The outstanding job is overdue: past the queue bound without reaching the setup, or past the run
   bound after it. */
static bool fdsp_overdue(void)
{
	volatile struct fdsp_shared *sh = fdsp_shp();
	/* CPU1 writes ran_t before ran_tag: read them in the other order, the timer last */
	bool ran = sh->ran_tag == fdsp.tag;
	uint32_t t = sh->ran_t;
	uint32_t now = FENYKL_TIMER_NOW();

	if (ran)
		return FENYKL_TIMER_ELAPSED(t, now) > FDSP_RUN_US;
	return FENYKL_TIMER_ELAPSED(fdsp.t_post, now) > fdsp.queue_us + FDSP_RUN_US;
}

/* Declares the outstanding job wedged unless its callback came meanwhile: then its status. EWEDGE
   replaces an earlier reason, so that a late callback never reaches the plugin. */
static int fdsp_wedge(void)
{
	uint32_t psw = fenykl_irq_save();
	bool busy = fdsp.busy;

	if (busy) {
		fdsp_turn_off(FENYKL_DSP_EWEDGE, true);
		fdsp_retire_tag();
	}
	fenykl_irq_restore(psw);
	if (!busy)
		return fdsp.result;
	fenykl_log_err(&fenykl_dsp_log, "job %x: no callback in time, off for the boot", fdsp.tag);
	return FENYKL_DSP_EWEDGE;
}

static bool fdsp_overlap(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen)
{
	return a < b + blen && b < a + alen;
}

/* Whole 64-byte lines (no cached variable shares a line whose write-back could land on it), in .bss
   (so apart from the image). */
static bool fdsp_block_ok(uint32_t a, uint32_t len)
{
	return !(a & 0x3Fu) && fdsp_in_bss(a, len);
}

/* A safe copy request (uncached src and dst): len a multiple of 64 in the block bounds, both
   blocks whole lines in .bss, apart. */
bool fdsp_request_ok(uint32_t src, uint32_t dst, uint32_t len)
{
	return !(len % 64u) && len >= FENYKL_DSP_BLOCK_MIN && len <= FENYKL_DSP_BLOCK_MAX &&
	       fdsp_block_ok(src, len) && fdsp_block_ok(dst, len) && !fdsp_overlap(src, len, dst, len);
}

int fenykl_dsp_submit(const struct fenykl_dsp_kernel *k, const void *param, void *reply,
		      uint32_t len, fenykl_dsp_done_fn done, void *ctx)
{
	volatile struct fdsp_shared *sh = fdsp_shp();
	uint32_t src = (uint32_t)FENYKL_UNCACHED(param), dst = (uint32_t)FENYKL_UNCACHED(reply);
	uint32_t req[FDSP_REQ_WORDS] = { 0 };
	uint32_t r, psw;
	int32_t off;
	bool busy, loading, unloaded;

	if (!fdsp_task_ctx())
		return FENYKL_DSP_EINVAL;
	if (!fdsp.started || (fdsp.off && !fdsp.busy))
		return FENYKL_DSP_EOFF;
	if (fenykl_rd8(FW_MVR_GATE))
		return FENYKL_DSP_EGATE;
	if (!fdsp_request_ok(src, dst, len))
		return FENYKL_DSP_EINVAL;
	/* the check and the whole claim in one step: the done ISR clears busy and judges the tag, a
	   load sets loading, check and wait judge t_post */
	psw = fenykl_irq_save();
	busy = fdsp.busy;
	loading = fdsp.loading || fdsp_c1_held();
	unloaded = !fdsp.n || fdsp.kernel != k;
	off = fdsp.off;
	if (!busy && !loading && !unloaded && !off) {
		fdsp.tag = fdsp.tag + 1u ? fdsp.tag + 1u : 1u;
		sh->addr = FDSP_IMAGE;
		sh->tag = fdsp.tag;
		fdsp.fn = done;
		fdsp.ctx = ctx;
		fdsp.t_post = FENYKL_TIMER_NOW();
		fdsp.busy = true;
	}
	fenykl_irq_restore(psw);
	if (!busy && loading)
		return FENYKL_DSP_EBUSY;
	if (!busy && unloaded)
		return FENYKL_DSP_EINVAL;
	if (busy) {
		if (fdsp.off == FENYKL_DSP_EWEDGE)
			return FENYKL_DSP_EOFF;
		if (fdsp_overdue() && fdsp_wedge() == FENYKL_DSP_EWEDGE)
			return FENYKL_DSP_EOFF;
		return FENYKL_DSP_EBUSY;
	}
	if (off)
		return FENYKL_DSP_EOFF;
	req[0] = FDSP_DONE_ENTRY;
	req[1] = fdsp.tag;
	req[2] = src;
	req[3] = dst;
	req[4] = len;
	fdsp.jobs++;
	r = fw_dsp_cmd(req, FDSP_CMD, 0);
	if (r) {
		fdsp_retire_tag();
		fdsp.busy = false;
		fdsp.errors++;
		fdsp.result = FENYKL_DSP_EPOST;
		return FENYKL_DSP_EPOST;
	}
	return FENYKL_DSP_OK;
}

/* The done callback: CPU0, interrupt context. The first callback of the outstanding tag ends the job;
   every other one only counts, but any 0xA111 turns the module off. */
static void fdsp_done(uint32_t arg, uint32_t status)
{
	int r;

	if (status == FDSP_ST_TIMEOUT) {
		fdsp_turn_off(FENYKL_DSP_ETIMEOUT, false);
		fdsp_retire_tag();
	}
	if (!fdsp.busy || arg != fdsp.tag || fdsp.off == FENYKL_DSP_EWEDGE) {
		fdsp.stray++;
		return;
	}
	if (status == FDSP_ST_TIMEOUT)
		r = FENYKL_DSP_ETIMEOUT;
	else if (status)
		r = FENYKL_DSP_EQUEUE;
	else if (fdsp_shp()->ran_tag != arg)
		r = FENYKL_DSP_ENOTRUN;
	else
		r = FENYKL_DSP_OK;
	if (r)
		fdsp.errors++;
	else
		fdsp.ok++;
	fdsp.result = r;
	fdsp.busy = false;
	if (fdsp.fn)
		fdsp.fn(fdsp.ctx, r);
}
FENYKL_CALLBACK(dsp_done, fdsp_done);

int fenykl_dsp_check(void)
{
	if (!fdsp_task_ctx())
		return FENYKL_DSP_EINVAL;
	if (!fdsp.busy)
		return FENYKL_DSP_OK;
	if (fdsp.off == FENYKL_DSP_EWEDGE)
		return FENYKL_DSP_EWEDGE;
	if (fdsp_overdue())
		return fdsp_wedge();
	return FENYKL_DSP_EBUSY;
}

int fenykl_dsp_wait(void)
{
	if (!fdsp_task_ctx() || !fdsp.jobs)
		return FENYKL_DSP_EINVAL;
	while (fdsp.busy) {
		if (fdsp.off == FENYKL_DSP_EWEDGE)
			return FENYKL_DSP_EWEDGE;
		if (fdsp_overdue())
			return fdsp_wedge();
		fenykl_task_sleep(1);
	}
	if (fdsp.result == FENYKL_DSP_ETIMEOUT)
		fenykl_log_warn(&fenykl_dsp_log, "job %x: 0xA111, off for the boot", fdsp.tag);
	return fdsp.result;
}

int fenykl_dsp_run(const struct fenykl_dsp_kernel *k, const void *param, void *reply, uint32_t len)
{
	int r = fenykl_dsp_submit(k, param, reply, len, NULL, NULL);

	return r ? r : fenykl_dsp_wait();
}

bool fenykl_dsp_ready(void)
{
	return fdsp.started && !fdsp.off && !fdsp.busy && !fdsp.loading && !fdsp_c1_held() &&
	       !fenykl_rd8(FW_MVR_GATE);
}

void fenykl_dsp_get_stats(struct fenykl_dsp_stats *out)
{
	volatile struct fdsp_shared *sh = fdsp_shp();

	out->off = fdsp.off;
	out->jobs = fdsp.jobs;
	out->ok = fdsp.ok;
	out->errors = fdsp.errors;
	out->stray = fdsp.stray;
	out->own = sh->own;
	out->foreign = sh->foreign;
	out->loads = fdsp.loads;
	out->reloads_forced = fdsp.reloads_forced;
}

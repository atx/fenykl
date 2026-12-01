/* Own DSP programs, internals shared by the CPU0 part (dsp_em10ii.c) and the CPU1 part
   (dsp_cpu1_em10ii.c). Rules and evidence: docs/dsp.md. */
#ifndef FENYKL_DSP_INT_H
#define FENYKL_DSP_INT_H

#include <dsp.h>
#include <lvc1.h>

#define FDSP_CMD 0xFu			/* the stock memcpy command: 8-tick timeout */
#define FDSP_SETUP_SLOT (FW_DSP_SETUP_TABLE + 4u * FDSP_CMD)
#define FDSP_REQ_WORDS 17u		/* dsp_cmd copies 17 words */

/* fdsp_sh.arm: CPU1's answer to the arm */
#define FDSP_ARM_NONE 0u
#define FDSP_ARM_DONE 1u		/* the slot held the stock setup, now the wrapper (read back) */
#define FDSP_ARM_REFUSED 2u		/* the slot did not hold the stock setup: not touched */
#define FDSP_ARM_BACK 3u		/* the read-back differs from the written wrapper */

/* Both cores, through the uncached alias only (FENYKL_SHARED_PTR). One 64-byte line per writer. */
struct fdsp_shared {
	/* CPU0 writes before a post, the wrapper reads */
	uint32_t tag;		/* the outstanding job's request argument, 0 = none yet */
	uint32_t addr;		/* its image's uncached start */
	uint32_t pad0[14];
	/* CPU1 writes */
	uint32_t arm, arm_seen;
	uint32_t own;		/* records of ours: program address stored */
	uint32_t foreign;	/* other records: the stock setup alone */
	uint32_t ran_t;		/* FENYKL_TIMER_NOW at the last store */
	uint32_t ran_tag;	/* the tag of that store, written after ran_t */
	uint32_t pad1[10];
};
_Static_assert(sizeof(struct fdsp_shared) == 128, "two lines");

extern struct fdsp_shared fdsp_sh;

static inline volatile struct fdsp_shared *fdsp_shp(void)
{
	return FENYKL_SHARED_PTR(fdsp_sh);
}

/* The program image (target.toml [dsp]): FENYKL_DSP_WORDS_MAX slots inside the [tp] test program
   slots, used through the uncached alias only. */
#define FDSP_SLOT_BYTES (4u * FENYKL_DSP_SLOT_U32)
#define FDSP_IMAGE ((uint32_t)FENYKL_UNCACHED(FENYKL_DSP_IMAGE_BASE))
_Static_assert(FENYKL_DSP_IMAGE_BASE % 64u == 0, "DSP image not 64-byte aligned");
_Static_assert(FENYKL_DSP_IMAGE_SIZE == FDSP_SLOT_BYTES * FENYKL_DSP_WORDS_MAX,
	       "DSP image size is not FENYKL_DSP_WORDS_MAX slots");
_Static_assert(FENYKL_DSP_IMAGE_BASE >= FENYKL_TP_BASE &&
	       FENYKL_DSP_IMAGE_BASE + FENYKL_DSP_IMAGE_SIZE <=
		       FENYKL_TP_BASE + FENYKL_TP_SLOTS * FENYKL_TP_SLOT_SIZE,
	       "DSP image outside the [tp] test program slots");

/* dsp_lz.c: decodes the packed bytes src[0..len) into exactly cap bytes at dst (dsp_pack.py's
   format; dst 4-byte aligned, written in whole u32s but for a last partial one). 0, or -1 for
   malformed input or any other output length; never writes outside dst[0..cap) and never reads
   outside src[0..len). */
int fdsp_lz_decode(volatile uint8_t *dst, uint32_t cap, const uint8_t *src, uint32_t len);

/* dsp_em10ii.c: the done callback's entry stub, the request's callback word */
void fenykl_cb_dsp_done_fdsp_done(void);
#define FDSP_DONE_ENTRY ((uint32_t)fenykl_cb_dsp_done_fdsp_done)

/* dsp_cpu1_em10ii.c: the cpucall_post function that arms the wrapper on CPU1 */
uint32_t fdsp_arm_addr(void);

/* The live-view stage (lvc1_em10ii.c, lvc1.h, docs/dsp.md 7). The leaves' control block in the
   boot1 padding, through the uncached alias only: CPU0 writes armed, dev and flag, the leaves
   (CPU2) the counts; the cmd 0xE wrapper (CPU1) reads armed. The flag leaf's words are spelled out
   in its source (lvc1_em10ii.c). */
#define FDSP_C1_BLOCK 0xA005C100u
#define FDSP_C1_ARMED (FDSP_C1_BLOCK + 0u)
#define FDSP_C1_DEV (FDSP_C1_BLOCK + 4u)
#define FDSP_C1_ENTRIES (FDSP_C1_BLOCK + 8u)
#define FDSP_C1_TAKEN (FDSP_C1_BLOCK + 12u)
#define FDSP_C1_FLAG (FDSP_C1_BLOCK + 16u)	/* 1: the selector sees the gate byte 1 */
#define FDSP_C1_FLAG_N (FDSP_C1_BLOCK + 20u)	/* the flag leaf's armed entries */
#define FDSP_C1_STREAK (FDSP_C1_BLOCK + 24u)	/* armed entries in a row that saw a new flip */
#define FDSP_C1_FSHOWN (FDSP_C1_BLOCK + 28u)	/* mvr_shown at the last armed entry */
#define FDSP_C1_BLOCK_SIZE 0x20u
#define FDSP_E_SLOT (FW_DSP_SETUP_TABLE + 4u * 0xEu)
#define FDSP_E_HOLD_US FENYKL_LVC1_HOLD_US
#define FDSP_LV_BLOCK_SIZE 0x3F4800u	/* a live-view pool block, 1920 x 1080 x 2 */
#define FDSP_LV_POOL_N 5u

/* The cmd 0xE wrapper's block (dsp_cpu1_em10ii.c). CPU0 writes the first line only before an arm
   and never while the stage holds the image (param 0: never armed), and ran_blk, blk and lost_arm
   at an arm while disarmed; CPU1 writes the rest. */
struct fdsp_e_shared {
	uint32_t param, reply, len;	/* the safe copy request, uncached */
	uint32_t pitch;
	uint16_t x, y, w, h;
	uint32_t n_fix;
	uint32_t fix_off[FENYKL_LVC1_FIXES];
	uint32_t fix_add[FENYKL_LVC1_FIXES];
	uint32_t pad0;
	uint32_t arm, arm_seen;		/* FDSP_ARM_*, as fdsp_sh */
	uint32_t setups, ran, copies, refused, repeats, stock;
	uint32_t last_t, ran_t;
	uint32_t blk;
	uint32_t ran_blk;		/* T of the last setup if it started the program, else 0 */
	uint32_t lost, lost_blk;	/* runs MVR did not flip (0xA111), the last one's T */
	uint32_t lost_t;		/* timer at the last lost run */
	uint32_t lost_arm;		/* CPU0, at an arm: lost then; no program starts while it differs */
	uint32_t early;			/* starts whose T MVR had already flipped */
	uint32_t pad1[15];
};
_Static_assert(sizeof(struct fdsp_e_shared) == 192, "three lines");

extern struct fdsp_e_shared fdsp_esh;

static inline volatile struct fdsp_e_shared *fdsp_esp(void)
{
	return FENYKL_SHARED_PTR(fdsp_esh);
}

/* dsp_cpu1_em10ii.c: the cpucall_post function that installs the cmd 0xE wrapper on CPU1 */
uint32_t fdsp_e_arm_addr(void);

/* dsp_em10ii.c, for lvc1_em10ii.c (CPU0 task context): the module is started and on; the stage's
   hold of the image: take it with k loaded (EBUSY while a job or load is outstanding or another
   kernel is held), note the disarm; the hold ends by itself once drained (FDSP_E_HOLD_US after
   the last hold, the disarm and the wrapper's last start). */
bool fdsp_on(void);
bool fdsp_task_ctx(void);
bool fdsp_request_ok(uint32_t src, uint32_t dst, uint32_t len);
int fdsp_c1_hold(const struct fenykl_dsp_kernel *k);
void fdsp_c1_disarmed(void);
bool fdsp_c1_held(void);

#endif

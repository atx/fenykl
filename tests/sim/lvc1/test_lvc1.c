/*
 * The live-view stage (sdk/lib/lvc1_em10ii.c, the cmd 0xE wrapper in dsp_cpu1_em10ii.c, the hold in
 * dsp_em10ii.c) in the GDB simulator: gate_chk at its real address with its stock bytes, the frame
 * selector's head with its stock bytes (fw.S), the getter and the stock cmd 0xE / cmd 0xF setups
 * as mocks, cpucall_post running the function at once
 * (CPU1's arm, CPU2's I-cache clear). The DSP task is played by t_setup: a cmd 0xE record as
 * MVR_DISP's 0x6051C26B builds it, through the real slot word 0x615DFB78. plugin_main sets
 * sim_exit_code to the failure mask:
 * mode 0:
 *   1   before the install gate_chk and the selector are stock: gate 0 -> 0, gate 1 with peaking
 *       -> 1, without -> 0; the selector sees the gate byte
 *   2   arm (the device word set before it): the cmd 0xE slot not the wrapper (posted to core 1),
 *       the leaf not in place, the block not zeroed but the device word, the call words not the
 *       leaves' (gate_chk's, the selector's of the payload's flag leaf), no CPU2 call; a refused
 *       program (unaligned block, a fix past len, a fix outside the rectangle or past the block,
 *       a 640-wide kernel with w 600 or h 478) not EINVAL, the flag not armed by it; the first
 *       good arm arms the flag only (WAIT): the selector then sees 1, A2 / A3 / sentinels kept;
 *       WAIT after 5 flips, after 6 with the pool at 3 records, with a record in flight selected
 *       for the early flip (both in the stats), after an entry without a flip; armed after 6
 *       flips in a row; a
 *       side-output fix below the rectangle (row 960) arms
 *   4   the leaf, through a caller with sentinels (D2/D3/A1/A2/A3/SP kept): after the first arm
 *       with gate 0, display 0: 1; device 0, gate 1 (movie, with and without peaking) and
 *       MovTeleStat 2 as stock; armed with gate 0, device 1, display 0: 1 without peaking,
 *       entries and taken counted; display 1: 0, an entry but not taken
 *   8   the wrapper: an armed record on a pool block with the still-LV area starts the image with
 *       the copy request in local memory and the fixes (the side output too) in the parameter
 *       block; ran_blk its T, 0 after a setup that did not start; the same T again,
 *       a T outside the pool, a too small area, a foreign pitch, a record not in the flip
 *       rotation (+6 != 1, +0xE != 0) and a T with unaligned fix targets run the copy (counted);
 *       the gate byte set and a foreign callback run the stock cmd 0xE setup; disarmed: the copy;
 *       an armed setup (no repeat) on a T in the img1 shadow or MVR's last flipped block counts
 *       early, whether it starts or not
 *   16  the hold: armed, the module's load, submit and ready refuse; another program's arm is
 *       EBUSY while it drains (19 ms after the disarm), the same program's arm is OK at once; 39 ms
 *       after the disarm and the last start a load is still EBUSY, 41 ms after it OK, another
 *       program's arm still EBUSY; a setup 41 ms after the disarm keeps it EBUSY 60 ms later,
 *       101 ms after that setup it is OK; route: pool 0, the gate, +0x130, +0x21D, a bad record
 *       index
 *   32  no lost run when the shown block moves after a disarm: a run, the disarm, a copy setup; a
 *       run, the disarm with no setup, 100 ms, a re-arm and a start
 *   64  a lost run: a start whose T MVR's last flipped block is not at the next setup counts lost
 *       with its T, that setup and every later one of the armed stretch run the copy; the arm
 *       2 s later is OK and starts again; a second one 12 s after the first too; a third 2 s
 *       after that: arm returns ELOST, also later, and nothing starts
 *   128 the flag's order: the disarm unarms the stage at once, also an armed word stored after a
 *       disarm (an arm preempted between its stores), the image held until 40 ms after it; the
 *       flag stays (the selector sees
 *       1) for 100 ms after it and is unarmed by the first disarm after that (the getter's gate
 *       byte again, no entries counted); the arm arms the flag first (WAIT, the stage not armed)
 *       and the stage after 6 flips, and starts on the T of the last setup before the disarm (not
 *       a repeat); an arm call within the hold keeps the flag and re-arms at once; after the
 *       flag's unarm live view restarting (the pool at 3, an entry without a flip) holds the stage
 *       off until 6 flips in a row with the pool complete; live view restarting during the
 *       kernel load (a hook at fdsp_claim's interrupt mask) is WAIT, not armed
 * mode 1 (a foreign call word): 1 arm not EWORD, the word or the padding touched, a second arm
 *   not EWORD
 * mode 2 (a non-0xFF byte in the control block): 1 arm not EPAD, the call words or the leaf written
 * mode 3 (a foreign selector call word): 1 arm not EFWORD, a call word or the padding touched
 */
#include <lvc1.h>

#define T_E_SLOT (*(volatile uint32_t *)0x615DFB78u)
#define T_F_SLOT (*(volatile uint32_t *)0x615DFB7Cu)
#define T_STOCK_E 0x6045D8F8u
#define T_STOCK_F 0x6045D64Eu
#define T_STOCK_PROG 0xA3260C00u
#define T_MVR_CB 0x6051C30Fu
#define T_PROG_REG (*(volatile uint32_t *)0x9D200010u)
#define T_LOCAL ((volatile uint32_t *)0x9D000000u)
#define T_ITEM ((volatile uint32_t *)0xA3260C00u)
#define T_GATE (*(volatile uint8_t *)0xA1C2EEB0u)
#define T_SECTIONS (*(volatile uint8_t *)0xA1C18044u)
#define T_TIMER (*(volatile uint32_t *)0x98900074u)
#define T_KCB_TABLE (*(volatile uint32_t *)0x8FF00004u)
#define T_CALL (*(volatile uint32_t *)0xA053CD80u)
#define T_CALL_STOCK 0xFF2C04DDu
#define T_CALL_LEAF 0xB1F280DDu
#define T_SEL (*(volatile uint32_t *)0xA051E55Cu)
#define T_SEL_STOCK 0x011428DDu
#define T_SHADOW (*(volatile uint32_t *)0xA1C1A050u)
#define T_FLAG (T_BLOCK[4])
#define T_PAD ((volatile uint8_t *)0xA005C000u)
#define T_BLOCK ((volatile uint32_t *)0xA005C100u)
#define T_POOL ((volatile uint32_t *)0xA1C2BCE8u)
#define T_POOL_COUNT (*(volatile uint16_t *)0xA1C2BDBAu)
#define T_SHOWN (*(volatile uint32_t *)0xA1C2BE00u)
#define T_REC_IDX ((volatile uint16_t *)0xA1C2BE8Au)
#define T_REC ((volatile uint8_t *)0xA1C2BEE0u)
#define T_QPKT ((volatile uint8_t *)0x6EB0F000u)
#define T_IMAGE ((uint32_t)FENYKL_UNCACHED(FENYKL_DSP_IMAGE_BASE))
#define T_BLK0 0xBE871BC0u
#define T_BLK1 0xBE47D3C0u
#define T_BLK2 0xBE0738C8u		/* a pool block, 8 past a 16-byte boundary */
#define T_ROT (1u << 16)		/* pool record +6 == 1: in the flip rotation */
#define T_LEN 128u

uint32_t sim_exit_code = 99;
uint32_t mreg[4];
uint32_t t_stock_e;
uint32_t t_stock_e_a0;
uint32_t t_sel_a2, t_sel_a3;
int call_gate(void);
int call_selector(void);
extern const uint8_t flvc1_leaf[], flvc1_flag_leaf[];
extern const uint32_t flvc1_leaf_size;

/* image.c */
extern const unsigned int t_mode;
#define T_ITEM_WORDS 66u
extern const uint32_t t_item16[T_ITEM_WORDS][FENYKL_DSP_WORD_U32];
extern const struct fenykl_dsp_kernel t_k_empty, t_k_good;

static struct {
	uint32_t kcb[16];
	uint8_t nest;
	unsigned int cpucalls[3];
	uint32_t flip;
	void (*irq_hook)(void);
	unsigned int hooked;
} t;

static uint8_t t_param[T_LEN] __attribute__((aligned(64)));
static uint8_t t_reply[T_LEN] __attribute__((aligned(64)));
static uint8_t t_param2[T_LEN] __attribute__((aligned(64)));

uint32_t c_psw_get(void) { return 0; }

/* fdsp_claim's interrupt mask, before the kernel load: a one-shot hook plays a higher task there */
uint32_t c_irq_disable_all(void)
{
	void (*hook)(void) = t.irq_hook;

	t.irq_hook = NULL;
	if (hook)
		hook();
	return 0;
}

uint32_t c_irq_mask_restore(void) { return 0; }
uint32_t c_irq_lock(void) { return 0; }
uint32_t c_irq_unlock(void) { return 0; }
uint32_t c_dcache_flush_all(void) { return 0; }
uint32_t c_dsp_cmd(void) { return 0xA100; }

uint32_t c_OlyTaskSleep(void)
{
	T_TIMER = T_TIMER - 1000u * mreg[2];
	return 0;
}

uint32_t c_cpucall_post(void)
{
	if (mreg[2] < 3)
		t.cpucalls[mreg[2]]++;
	fw_call_cpucall_fn(mreg[0], (void *)mreg[1]);
	return 0;
}

static const struct fenykl_lvc1_prog t_prog = {
	.kernel = &t_k_empty,
	.param = t_param,
	.reply = t_reply,
	.len = T_LEN,
	.pitch = 3840,
	.x = 40, .y = 0, .w = 640, .h = 480, .w640 = true,
	.n_fix = 3,
	.off = { 0x10, 0x14, 0x18 },
	.add = { 80, 80u + 464u * 3840u, 960u * 3840u },
};

static const struct fenykl_lvc1_prog t_prog2 = {
	.kernel = &t_k_good,
	.param = t_param2,
	.reply = t_reply,
	.len = T_LEN,
	.pitch = 3840,
	.x = 40, .y = 0, .w = 640, .h = 480,
};

static void t_boot(void)
{
	t.kcb[0x1C / 4] = (uint32_t)&t.nest;
	T_KCB_TABLE = (uint32_t)t.kcb;
	T_TIMER = 0x3FFF0000u;
	T_GATE = 0;
	T_SECTIONS = 0x07;
	T_E_SLOT = T_STOCK_E;
	T_F_SLOT = T_STOCK_F;
	T_CALL = t_mode == 1 ? 0x12345678u : T_CALL_STOCK;
	T_SEL = t_mode == 3 ? 0x12345678u : T_SEL_STOCK;
	T_SHADOW = 0;
	for (unsigned int i = 0; i < 0x200; i++)
		T_PAD[i] = 0xFF;
	if (t_mode == 2)
		T_PAD[0x11F] = 0x7F;
	for (unsigned int i = 0; i < T_ITEM_WORDS; i++)
		for (unsigned int j = 0; j < FENYKL_DSP_SLOT_U32; j++)
			T_ITEM[16 * i + j] = j < FENYKL_DSP_WORD_U32 ? t_item16[i][j] : 0;
	for (unsigned int i = 0; i < 20; i++)
		T_POOL[i] = 0;
	T_POOL[0] = T_BLK0;
	T_POOL[1] = 1 | T_ROT;		/* +4 id */
	T_POOL[4] = T_BLK1;
	T_POOL[5] = 2 | T_ROT;
	T_POOL[8] = T_BLK2;
	T_POOL[9] = 3 | T_ROT;
	T_POOL_COUNT = 5;
	T_REC_IDX[1] = 2;
}

/* The Qpkt fields gate_chk reads. */
static int t_gate(uint8_t gate, uint8_t peak, uint8_t tele, uint32_t disp)
{
	T_GATE = gate;
	T_QPKT[0x4C] = peak;
	T_QPKT[0x0E] = tele;
	T_QPKT[0x38] = 0;
	*(volatile uint32_t *)&T_QPKT[0x28] = disp;
	*(volatile uint32_t *)&T_QPKT[0x2C] = 2;
	return call_gate();
}

static uint32_t t_stock_gate(void)
{
	return t_gate(0, 1, 0, 0) != 0 || t_gate(1, 1, 0, 0) != 1 || t_gate(1, 0, 0, 0) != 0 ||
	       t_gate(1, 1, 2, 0) != 0;
}

/* The selector once; A2 / A3 as its head set them, kept by the leaf. */
static int t_select(void)
{
	int r = call_selector();

	return t_sel_a2 == 0x6EB0F000u && t_sel_a3 == T_REC_IDX[1] ? r : 0xbad;
}

/* n frames that each flipped a new block (not a pool block) before the selector ran, armed: 1. */
static uint32_t t_flips(unsigned int n)
{
	uint32_t f = 0;

	for (unsigned int i = 0; i < n; i++) {
		T_SHOWN = 0xBF100000u + 0x10u * ++t.flip;
		f |= t_select() != 1;
	}
	return f;
}

static bool t_leaf_in_place(void)
{
	for (unsigned int i = 0; i < flvc1_leaf_size; i++)
		if (T_PAD[i] != flvc1_leaf[i])
			return false;
	return T_PAD[flvc1_leaf_size] == 0xFF;
}

static uint32_t t_arm(void)
{
	struct fenykl_lvc1_stats s;
	struct fenykl_lvc1_prog bad = t_prog;
	uint32_t f = 0;

	fenykl_lvc1_device(true);		/* before the install: kept */
	bad.param = t_param + 16;
	f |= fenykl_lvc1_arm(&bad) != FENYKL_DSP_EINVAL;
	bad = t_prog;
	bad.off[1] = T_LEN;
	f |= fenykl_lvc1_arm(&bad) != FENYKL_DSP_EINVAL;
	bad = t_prog;
	bad.add[2] = 0x3F4800u;			/* past the block */
	f |= fenykl_lvc1_arm(&bad) != FENYKL_DSP_EINVAL;
	bad = t_prog;
	bad.add[1] = 479u * 3840u + 1360u;	/* row 479, right of the rectangle */
	f |= fenykl_lvc1_arm(&bad) != FENYKL_DSP_EINVAL;
	bad = t_prog;
	bad.add[0] = 76;			/* left of it */
	f |= fenykl_lvc1_arm(&bad) != FENYKL_DSP_EINVAL;
	bad = t_prog;
	bad.w = 600;
	f |= fenykl_lvc1_arm(&bad) != FENYKL_DSP_EINVAL;
	bad = t_prog;
	bad.h = 478;
	f |= fenykl_lvc1_arm(&bad) != FENYKL_DSP_EINVAL;
	f |= t.cpucalls[1] != 2 || t.cpucalls[2] != 1;	/* the module's arm, the wrapper's; the clear */
	f |= T_E_SLOT == T_STOCK_E || !T_E_SLOT || T_F_SLOT == T_STOCK_F;
	f |= T_CALL != T_CALL_LEAF || !t_leaf_in_place();
	f |= T_SEL != (0xDDu | ((uint32_t)flvc1_flag_leaf - 0x6051E55Cu) << 8);
	for (unsigned int i = 0; i < 8; i++)
		f |= T_BLOCK[i] != (i == 1);		/* zeroed, then the device word */
	/* the flag first */
	f |= fenykl_lvc1_arm(&t_prog) != FENYKL_LVC1_WAIT || fenykl_lvc1_armed() || T_FLAG != 1;
	T_GATE = 0;
	f |= t_flips(5);
	f |= fenykl_lvc1_arm(&t_prog) != FENYKL_LVC1_WAIT;
	f |= t_flips(1);
	T_POOL_COUNT = 3;
	f |= fenykl_lvc1_arm(&t_prog) != FENYKL_LVC1_WAIT;
	fenykl_lvc1_get_stats(&s);
	f |= s.pool != 3 || s.early_recs;
	T_POOL_COUNT = 5;
	T_REC_IDX[3] = 4;
	T_REC[0x260 * 4 + 0x25B] = 1;			/* the IMG2 handler's record */
	f |= fenykl_lvc1_arm(&t_prog) != FENYKL_LVC1_WAIT;
	fenykl_lvc1_get_stats(&s);
	f |= s.pool != 5 || s.early_recs != 4u;
	T_REC[0x260 * 4 + 0x25B] = 0;
	f |= t_select() != 1;				/* no flip: the streak starts again */
	f |= fenykl_lvc1_arm(&t_prog) != FENYKL_LVC1_WAIT;
	f |= t_flips(6);
	f |= fenykl_lvc1_arm(&t_prog) != 0 || !fenykl_lvc1_armed() || T_BLOCK[0] != 1;
	return f;
}

static uint32_t t_leaf(void)
{
	struct fenykl_lvc1_stats s;
	uint32_t f = 0;

	f |= t_gate(0, 0, 0, 0) != 1;		/* the device word set before the first arm */
	fenykl_lvc1_device(false);
	f |= t_stock_gate();			/* device 0: stock */
	fenykl_lvc1_device(true);
	f |= t_gate(0, 0, 0, 0) != 1 || t_gate(0, 1, 0, 0) != 1;
	f |= t_gate(0, 0, 2, 0) != 0;		/* MovTeleStat 2: the stock test left */
	f |= t_gate(1, 0, 0, 0) != 0 || t_gate(1, 1, 0, 0) != 1;	/* movie: stock */
	f |= t_gate(0, 0, 0, 1) != 0;		/* display 1 */
	fenykl_lvc1_get_stats(&s);
	f |= s.entries != 5 || s.taken != 4;
	return f;
}

/* One cmd 0xE record as 0x6051C26B builds it: cb, 0, T, MemHw | OffsetX << 16, OffsetY | AreaHw
   << 16, AreaVw | Sv << 16, colour..; through the slot word as the DSP task calls it. */
static uint32_t t_setup(uint32_t cb, uint32_t blk, uint32_t mem_w, uint32_t oy, uint32_t ah)
{
	uint32_t rec[8] = { cb, 0, blk, mem_w, oy | 720u << 16, ah | 1559u << 16, 0xA1010201u, 0 };

	T_PROG_REG = 0;
	fw_call_dsp_setup(T_E_SLOT, &rec[2]);
	return T_PROG_REG;
}

static uint32_t t_wrapper(void)
{
	volatile uint32_t *param = FENYKL_UNCACHED(t_param);
	struct fenykl_lvc1_stats s;
	uint32_t f = 0;

	f |= t_setup(T_MVR_CB, T_BLK0, 1920, 0, 480) != T_IMAGE;
	f |= T_LOCAL[0] != (uint32_t)param || T_LOCAL[1] != (uint32_t)FENYKL_UNCACHED(t_reply);
	f |= T_LOCAL[2] != T_LEN;
	f |= param[4] != T_BLK0 + 80u || param[5] != T_BLK0 + 80u + 464u * 3840u;
	f |= param[6] != T_BLK0 + 960u * 3840u;
	fenykl_lvc1_get_stats(&s);
	f |= s.ran_blk != (T_BLK0 & 0x1FFFFFFFu);
	T_SHOWN = T_BLK0;			/* MVR flips T after the callback */
	f |= t_setup(T_MVR_CB, T_BLK0, 1920, 0, 480) != T_STOCK_PROG;		/* repeat */
	fenykl_lvc1_get_stats(&s);
	f |= s.ran_blk != 0;
	f |= t_setup(T_MVR_CB, 0xBF000000u, 1920, 0, 480) != T_STOCK_PROG;	/* no pool block */
	f |= t_setup(T_MVR_CB, T_BLK1, 1920, 38, 404) != T_STOCK_PROG;		/* movie area */
	f |= t_setup(T_MVR_CB, T_BLK0, 1440, 0, 480) != T_STOCK_PROG;		/* pitch */
	f |= t_setup(T_MVR_CB, T_BLK2, 1920, 0, 480) != T_STOCK_PROG;		/* T + add unaligned */
	T_POOL[5] = 2;
	f |= t_setup(T_MVR_CB, T_BLK1, 1920, 0, 480) != T_STOCK_PROG;		/* +6 0 */
	T_POOL[5] = 2 | T_ROT;
	T_POOL[3] = 1u << 16;
	f |= t_setup(T_MVR_CB, T_BLK0, 1920, 0, 480) != T_STOCK_PROG;		/* +0xE 1 */
	T_POOL[3] = 0;
	f |= t_setup(T_MVR_CB, T_BLK1, 1920, 0, 480) != T_IMAGE;
	f |= param[4] != T_BLK1 + 80u;
	T_SHOWN = T_BLK1;
	T_GATE = 2;
	f |= t_setup(T_MVR_CB, T_BLK0, 1920, 0, 480) != 0 || t_stock_e != 1;
	T_GATE = 0;
	f |= t_setup(0x60001234u, T_BLK0, 1920, 0, 480) != 0 || t_stock_e != 2;
	fenykl_lvc1_get_stats(&s);
	f |= s.setups != 9 || s.ran != 2 || s.repeats != 1 || s.refused != 6 || s.stock != 2;
	f |= s.copies != 0 || s.blk != T_BLK1;
	f |= s.lost != 0 || s.early != 2;	/* the pitch and the +0xE setups on the shown T */
	/* T already flipped at its setup: in the img1 shadow, MVR's last flipped block (after a
	   setup that did not start: no lost run) */
	T_SHADOW = T_BLK0;
	f |= t_setup(T_MVR_CB, T_BLK0, 1920, 0, 480) != T_IMAGE;
	T_SHADOW = 0;
	T_SHOWN = T_BLK0;
	f |= t_setup(T_MVR_CB, T_BLK2, 1920, 0, 480) != T_STOCK_PROG;
	T_SHOWN = T_BLK1;
	f |= t_setup(T_MVR_CB, T_BLK1, 1920, 0, 480) != T_IMAGE;
	fenykl_lvc1_get_stats(&s);
	f |= s.early != 4 || s.lost != 0 || s.ran != 4;
	return f;
}

static uint32_t t_hold(void)
{
	uint32_t f = 0;

	f |= fenykl_dsp_load(&t_k_good) != FENYKL_DSP_EBUSY || fenykl_dsp_ready();
	f |= fenykl_dsp_submit(&t_k_empty, t_param2, t_reply, T_LEN, 0, 0) != FENYKL_DSP_EBUSY;
	fenykl_lvc1_disarm();
	f |= fenykl_lvc1_armed() || T_BLOCK[0] != 0;
	f |= t_setup(T_MVR_CB, T_BLK0, 1920, 0, 480) != T_STOCK_PROG;		/* the copy */
	T_TIMER = T_TIMER - 19000u;
	f |= fenykl_lvc1_arm(&t_prog2) != FENYKL_DSP_EBUSY;
	f |= fenykl_dsp_load(&t_k_good) != FENYKL_DSP_EBUSY;
	f |= fenykl_lvc1_arm(&t_prog) != 0 || !fenykl_lvc1_armed();		/* the held one */
	f |= t_setup(T_MVR_CB, T_BLK1, 1920, 0, 480) != T_IMAGE;
	T_SHOWN = T_BLK1;
	fenykl_lvc1_disarm();
	T_TIMER = T_TIMER - 39000u;
	f |= fenykl_dsp_load(&t_k_good) != FENYKL_DSP_EBUSY || fenykl_dsp_ready();
	T_TIMER = T_TIMER - 2000u;
	f |= fenykl_dsp_load(&t_k_good) != FENYKL_DSP_OK || !fenykl_dsp_ready();
	/* another request: only 100 ms after the disarm and after the last setup */
	f |= fenykl_lvc1_arm(&t_prog2) != FENYKL_DSP_EBUSY;
	f |= t_setup(T_MVR_CB, T_BLK0, 1920, 0, 480) != T_STOCK_PROG;		/* a late copy */
	T_TIMER = T_TIMER - 60000u;
	f |= fenykl_lvc1_arm(&t_prog2) != FENYKL_DSP_EBUSY;
	T_TIMER = T_TIMER - 41000u;
	f |= fenykl_lvc1_arm(&t_prog2) != 0 || T_BLOCK[0] != 1;
	f |= t_setup(T_MVR_CB, T_BLK1, 1920, 0, 480) != T_IMAGE;
	f |= T_LOCAL[0] != (uint32_t)FENYKL_UNCACHED(t_param2);
	T_SHOWN = T_BLK1;
	fenykl_lvc1_disarm();

	f |= fenykl_lvc1_route() != FENYKL_LVC1_OK;
	T_REC[0x260 * 2 + 0x130] = 1;
	f |= fenykl_lvc1_route() != FENYKL_LVC1_PEAK;
	T_REC[0x260 * 2 + 0x130] = 0;
	T_REC[0x260 * 2 + 0x21D] = 1;
	f |= fenykl_lvc1_route() != FENYKL_LVC1_POST;
	T_REC_IDX[1] = 5;
	f |= fenykl_lvc1_route() != FENYKL_LVC1_REC;
	T_GATE = 1;
	f |= fenykl_lvc1_route() != FENYKL_LVC1_GATE;
	T_POOL_COUNT = 0;
	f |= fenykl_lvc1_route() != FENYKL_LVC1_NOPOOL;
	return f;
}

static uint32_t t_not_lost(void)
{
	struct fenykl_lvc1_stats s;
	uint32_t f = 0;

	T_POOL_COUNT = 5;
	T_REC_IDX[1] = 2;
	T_GATE = 0;
	f |= fenykl_lvc1_arm(&t_prog2) != 0;
	f |= t_setup(T_MVR_CB, T_BLK0, 1920, 0, 480) != T_IMAGE;
	fenykl_lvc1_disarm();
	T_SHOWN = T_BLK1;				/* a stock flip before the setup */
	f |= t_setup(T_MVR_CB, T_BLK1, 1920, 0, 480) != T_STOCK_PROG;
	f |= fenykl_lvc1_arm(&t_prog2) != 0;
	f |= t_setup(T_MVR_CB, T_BLK0, 1920, 0, 480) != T_IMAGE;
	fenykl_lvc1_disarm();				/* no setup after it */
	T_TIMER = T_TIMER - 100000u;
	T_SHOWN = T_BLK1;
	f |= fenykl_lvc1_arm(&t_prog2) != 0;
	f |= t_setup(T_MVR_CB, T_BLK1, 1920, 0, 480) != T_IMAGE;
	T_SHOWN = T_BLK1;
	fenykl_lvc1_get_stats(&s);
	f |= s.lost != 0;
	return f;
}

static void t_restart(void)
{
	T_POOL_COUNT = 3;
	t.hooked++;
}

static uint32_t t_flag(void)
{
	struct fenykl_lvc1_stats s;
	uint32_t f = 0, n, early;

	f |= !fenykl_lvc1_armed() || T_FLAG != 1;
	fenykl_lvc1_get_stats(&s);
	n = s.disarms;
	/* a disarm from a higher task between the arm's two stores: the armed word lands after it */
	fenykl_lvc1_disarm();
	T_BLOCK[0] = 1;
	fenykl_lvc1_disarm();
	fenykl_lvc1_get_stats(&s);
	f |= fenykl_lvc1_armed() || s.disarms != n + 2u || !s.held;
	f |= T_FLAG != 1 || t_select() != 1;
	T_TIMER = T_TIMER - 99000u;
	fenykl_lvc1_disarm();
	fenykl_lvc1_get_stats(&s);
	f |= T_FLAG != 1 || s.held;
	T_TIMER = T_TIMER - 2000u;
	fenykl_lvc1_disarm();
	fenykl_lvc1_get_stats(&s);
	n = s.flag_entries;
	f |= T_FLAG != 0 || s.flag || s.flag_offs != 1;
	f |= t_select() != 0;
	T_GATE = 2;
	f |= t_select() != 2;				/* unarmed: the getter's gate byte */
	T_GATE = 0;
	fenykl_lvc1_get_stats(&s);
	f |= s.flag_entries != n;
	early = s.early;
	/* the flag first, the stage after it settled; the last T before the disarm is no repeat */
	f |= fenykl_lvc1_arm(&t_prog2) != FENYKL_LVC1_WAIT || T_FLAG != 1 || fenykl_lvc1_armed();
	f |= t_flips(6);
	f |= fenykl_lvc1_arm(&t_prog2) != 0 || !fenykl_lvc1_armed();
	f |= t_setup(T_MVR_CB, T_BLK1, 1920, 0, 480) != T_IMAGE;
	T_SHOWN = T_BLK1;
	fenykl_lvc1_get_stats(&s);
	f |= s.flag_entries != n + 6u || s.streak != 6u || s.repeats != 1 || s.early != early;
	/* an arm call within the hold keeps the flag */
	fenykl_lvc1_disarm();
	T_TIMER = T_TIMER - 60000u;
	f |= fenykl_lvc1_arm(&t_prog2) != 0 || T_FLAG != 1;
	fenykl_lvc1_disarm();
	T_TIMER = T_TIMER - 60000u;
	fenykl_lvc1_disarm();
	f |= T_FLAG != 1;
	T_TIMER = T_TIMER - 41000u;
	fenykl_lvc1_disarm();
	f |= T_FLAG != 0;
	/* live view restarting: the pool refills, a frame without a flip */
	T_POOL_COUNT = 3;
	f |= fenykl_lvc1_arm(&t_prog2) != FENYKL_LVC1_WAIT;
	f |= t_flips(6);
	f |= fenykl_lvc1_arm(&t_prog2) != FENYKL_LVC1_WAIT;
	T_POOL_COUNT = 5;
	f |= t_select() != 1;
	f |= fenykl_lvc1_arm(&t_prog2) != FENYKL_LVC1_WAIT;
	f |= t_flips(5);
	f |= fenykl_lvc1_arm(&t_prog2) != FENYKL_LVC1_WAIT;
	f |= t_flips(1);
	/* live view restarting during the load: WAIT, then armed once it settled */
	t.irq_hook = t_restart;
	f |= fenykl_lvc1_arm(&t_prog2) != FENYKL_LVC1_WAIT || fenykl_lvc1_armed() || t.hooked != 1;
	/* held from the hold on, though the last disarm and start lie far back */
	fenykl_lvc1_get_stats(&s);
	f |= !s.held || fenykl_dsp_load(&t_k_good) != FENYKL_DSP_EBUSY;
	T_POOL_COUNT = 5;
	f |= fenykl_lvc1_arm(&t_prog2) != 0 || !fenykl_lvc1_armed();
	fenykl_lvc1_get_stats(&s);
	f |= s.flag_arms != 3 || s.flag_offs != 2;
	return f;
}

/* Armed, the last run flipped and the last setup not on a: a start on a (flipped), one on b
   never flipped, the setups after it run the copy; then the disarm. */
static uint32_t t_lose(uint32_t lost, uint32_t a, uint32_t b)
{
	struct fenykl_lvc1_stats s;
	uint32_t f = 0, ran;

	fenykl_lvc1_get_stats(&s);
	ran = s.ran;
	f |= t_setup(T_MVR_CB, a, 1920, 0, 480) != T_IMAGE;
	T_SHOWN = a;
	f |= t_setup(T_MVR_CB, b, 1920, 0, 480) != T_IMAGE;
	f |= t_setup(T_MVR_CB, a, 1920, 0, 480) != T_STOCK_PROG;
	f |= t_setup(T_MVR_CB, b, 1920, 0, 480) != T_STOCK_PROG;
	fenykl_lvc1_get_stats(&s);
	f |= s.lost != lost || s.lost_blk != (b & 0x1FFFFFFFu) || s.ran != ran + 2u;
	fenykl_lvc1_disarm();
	return f;
}

static uint32_t t_lost(void)
{
	struct fenykl_lvc1_stats s;
	uint32_t f = 0, ran;

	f |= !fenykl_lvc1_armed();
	f |= t_lose(1, T_BLK0, T_BLK1);
	T_TIMER = T_TIMER - 2000000u;
	f |= fenykl_lvc1_arm(&t_prog2) != 0;
	T_TIMER = T_TIMER - 10000000u;
	f |= t_lose(2, T_BLK0, T_BLK1);
	T_TIMER = T_TIMER - 2000000u;
	f |= fenykl_lvc1_arm(&t_prog2) != 0;
	f |= t_lose(3, T_BLK0, T_BLK1);
	T_TIMER = T_TIMER - 2000000u;
	fenykl_lvc1_get_stats(&s);
	ran = s.ran;
	f |= fenykl_lvc1_arm(&t_prog2) != FENYKL_LVC1_ELOST || fenykl_lvc1_armed();
	f |= fenykl_lvc1_arm(&t_prog2) != FENYKL_LVC1_ELOST;
	f |= t_setup(T_MVR_CB, T_BLK0, 1920, 0, 480) != T_STOCK_PROG;
	fenykl_lvc1_get_stats(&s);
	f |= s.lost != 3 || s.ran != ran;
	return f;
}

void plugin_main(uint32_t load_base, uint32_t image_size)
{
	uint32_t fail = 0;

	(void)load_base;
	(void)image_size;
	t_boot();
	if (fenykl_dsp_init(50) != FENYKL_DSP_OK) {
		sim_exit_code = 0x80;
		return;
	}
	if (t_mode == 1) {
		fail |= fenykl_lvc1_arm(&t_prog) != FENYKL_LVC1_EWORD || T_CALL != 0x12345678u;
		fail |= T_PAD[0] != 0xFF || fenykl_lvc1_arm(&t_prog) != FENYKL_LVC1_EWORD;
		sim_exit_code = fail;
		return;
	}
	if (t_mode == 2) {
		fail |= fenykl_lvc1_arm(&t_prog) != FENYKL_LVC1_EPAD || T_CALL != T_CALL_STOCK;
		fail |= T_SEL != T_SEL_STOCK || T_PAD[0] != 0xFF || T_BLOCK[0] != 0xFFFFFFFFu;
		sim_exit_code = fail;
		return;
	}
	if (t_mode == 3) {
		fail |= fenykl_lvc1_arm(&t_prog) != FENYKL_LVC1_EFWORD || T_CALL != T_CALL_STOCK;
		fail |= T_SEL != 0x12345678u || T_PAD[0] != 0xFF || T_BLOCK[0] != 0xFFFFFFFFu;
		sim_exit_code = fail;
		return;
	}
	fail |= t_stock_gate();
	T_GATE = 1;
	fail |= t_select() != 1;
	T_GATE = 0;
	fail |= t_select() != 0;
	fail |= t_arm() << 1;
	fail |= t_leaf() << 2;
	fail |= t_wrapper() << 3;
	fail |= t_hold() << 4;
	fail |= t_not_lost() << 5;
	fail |= t_flag() << 7;
	fail |= t_lost() << 6;
	sim_exit_code = fail;
}

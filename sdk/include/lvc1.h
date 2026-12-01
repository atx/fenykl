/*
 * Own DSP programs in the live-view stage (E-M10 II, docs/dsp.md 7). The firmware's movie
 * focus-peaking stage keeps each frame T unflipped, has MVR_DISP (CPU2) run one DSP job (cmd 0xE)
 * in place on T at the next frame and flips T only after that job's callback. In still live view
 * the stage is off: its test gate_chk needs the movie gate. And still live view in Natural flips
 * each frame early, at the IPU's mid-pass interrupt (MVR record +0x25B = 1), so a frame is shown
 * while it is written. This module turns the stage on there and runs a plugin program in that job:
 *   - the early-flip flag: a leaf in the payload, called by the MVR frame selector 0x6051E549
 *     (CPU2, once per frame) instead of the gate getter (one patched code word at 0x6051E55C):
 *     while the flag is armed the selector sees the gate byte 1 and stores +0x25B = 0, so frames
 *     flip only after the IPU pass, as with stock still-LV focus peaking. Only with the flag
 *     armed does the stage's T stay unshown until its job's callback;
 *   - a leaf in the boot1 padding, called by gate_chk instead of the gate getter (one patched code
 *     word): while armed, with the gate byte 0 and the device word set, gate_chk skips its gate and
 *     peaking tests, so the stage stores and posts every frame of display 0;
 *   - a wrapper on CPU1 on the cmd 0xE setup word: a record of MVR_DISP with the gate byte 0 runs
 *     the stock cmd 0xF setup on the program's safe copy request (param -> reply, as
 *     fenykl_dsp_submit sends), writes T into the parameter block and, while armed, starts the DSP
 *     module's image instead of the copy program. Movie peaking (gate byte != 0) keeps the stock
 *     setup.
 * The order is the module's: the arm arms the flag first and the stage only once the flag settled
 * (FENYKL_LVC1_WAIT until then); the disarm disarms the stage at once and the flag only
 * FENYKL_LVC1_FLAG_HOLD_US later.
 * The program is a kernel of the DSP module (dsp.h) with the same ABI as a cmd 0xF job. While
 * the stage holds the module's image (from the arm's load on: armed, and 40 ms after the disarm
 * and after its last job start: the cmd 0xE bound and the driver's abort) the module refuses its
 * own loads and jobs
 * (FENYKL_DSP_EBUSY): one job of ours at a time in the driver's queue, and the image never
 * rewritten under a running cmd 0xE job. A run whose T MVR did not flip by the next setup (the
 * job ended 0xA111: MVR drops the frame and its pool record stays handed out) stops the stage
 * until the next arm; a second one within 10 s of the one before stops it for the boot: no
 * program starts again, arm returns FENYKL_LVC1_ELOST.
 * CPU0 task context for every call but fenykl_lvc1_armed, route, why_name and shown.
 */
#ifndef FENYKL_LVC1_H
#define FENYKL_LVC1_H

#include <stdbool.h>
#include <dsp.h>

#define FENYKL_LVC1_FIXES 4u		/* parameter words the wrapper sets from T per job */
/* The hold after the disarm and the last start: the cmd 0xE bound of 15 ticks from the start,
   plus the driver's abort of a job past it, whose end the plugin never sees (docs/dsp.md 7). */
#define FENYKL_LVC1_HOLD_US 40000u
/* The flag's hold after the stage's disarm and the last arm call: a request stored before the
   disarm posts up to a frame interval (33 ms at 30 frames/s) late, and its frame must not flip
   early. */
#define FENYKL_LVC1_FLAG_HOLD_US 100000u

/* fenykl_lvc1_arm: the flag is armed, the stage is not yet (call again, e.g. every tick). */
#define FENYKL_LVC1_WAIT 1

/* Install errors (fenykl_lvc1_init; arm returns them too while the install failed). */
#define FENYKL_LVC1_ESEC3 (-20)		/* MVR code (section 3) not loaded: nothing written */
#define FENYKL_LVC1_EWORD (-21)		/* the gate_chk call word is neither stock nor ours */
/* the padding holds neither 0xFF nor the leaf: nothing written */
#define FENYKL_LVC1_EPAD (-22)
/* the leaf did not read back, or the call is ours but the leaf differs */
#define FENYKL_LVC1_ELEAF (-23)
#define FENYKL_LVC1_EWRAP (-24)		/* the cmd 0xE setup word did not take the wrapper on CPU1 */
/* fenykl_code_patch_word failed: that word stays stock; gate_chk's may already be ours, its leaf
   unarmed (the stock path), and the stage never arms */
#define FENYKL_LVC1_EPATCH (-25)
#define FENYKL_LVC1_ELOST (-26)		/* two runs lost within 10 s (stats lost): off for the boot */
#define FENYKL_LVC1_EFWORD (-27)	/* the selector's call word is neither stock nor ours */
#define FENYKL_LVC1_EFLEAF (-28)	/* the flag leaf's DRAM bytes differ from CPU0's view */

/*
 * What a job of the stage runs. The wrapper sets parameter word off[i] (a byte offset, 4-aligned,
 * below len) to T + add[i] (T the frame's pool block, uncached alias; add[i] a byte of the
 * rectangle: row add / pitch in y..y+h-1, byte add % pitch in 2x..2(x+w)-1; or a side output in
 * the block's rows from y + h on, add below the block's size, whose extent is the caller's) before
 * each start: e.g. src = dst = T + 80 for the 640 x 480 image in the 720 x 480 window, a stats
 * side output at T + 960 * 3840. w640: a kernel for
 * 640-pixel rows, which needs w == 640 and h a multiple of 4. The arm checks these. The wrapper
 * starts the program only when T is a block of the pool's flip rotation, every T + add[i] is
 * 16-byte aligned, the request's area (OffsetX, OffsetY, AreaHw, AreaVw, pixels) contains the
 * rectangle (x, y, w, h) and its row pitch (MemHw * 2) is `pitch` (else `refused`), and T is not
 * the setup before's (`repeats`); else the copy runs. param and reply follow fenykl_dsp_submit's
 * rules (64-byte aligned, in .bss, apart, len a multiple of 64 in 64..4096) and stay valid for
 * the boot: a late job may still use them.
 */
struct fenykl_lvc1_prog {
	const struct fenykl_dsp_kernel *kernel;
	void *param, *reply;
	uint32_t len;
	uint32_t pitch;
	uint16_t x, y, w, h;
	bool w640;
	uint32_t n_fix;
	uint16_t off[FENYKL_LVC1_FIXES];
	uint32_t add[FENYKL_LVC1_FIXES];
};

/* Once per boot, after fenykl_dsp_init succeeded (live view may run): the cmd 0xE wrapper on CPU1
   (compare-and-swap, read back, never undone), then, after the checks of both call words, the
   section and the flag leaf's DRAM bytes, the gate leaf into the 0xFF padding, its control block
   zeroed, the two call words stored (fenykl_code_patch_word: gate_chk's, then the selector's) and
   CPU2's I-cache cleared (fenykl_cpu2_call; a failure there only delays the leaves). The leaves
   and the wrapper stay for the boot, unarmed when not used. 0, FENYKL_DSP_EOFF / EINVAL (context:
   nothing done, a later call tries again) or FENYKL_LVC1_E* (kept: later calls return it). */
int fenykl_lvc1_init(void) FENYKL_CPU0_ONLY("fenykl_lvc1_init");

/* Arms the stage with p (init first, if not done). First the flag: unarmed, it is armed and the
   call returns FENYKL_LVC1_WAIT; then WAIT until it settled: 6 armed selector entries in a row
   that each saw a new flip (live view restarting after MENU or playback flips no block for some
   frames: the count starts again), the pool's 5 records and no record in flight still selected
   for the early flip. WAIT has no bound here: the caller bounds it (disarm and pause; the stats
   give the settle's inputs). Then it loads p->kernel into the module's image (or checks the image
   when it is loaded), tests the settle again (a higher task may run during the load), sets the
   wrapper's request, then the armed word. Arming a program with the request the stage holds is
   cheap (also while it drains). Another request only once no setup can read the old one: the stage
   disarmed and no setup for 100 ms (a request stored before the disarm posts up to a frame
   interval late). 0, FENYKL_LVC1_WAIT, FENYKL_DSP_EBUSY (a job or load of the module
   outstanding, the stage holds another kernel, or another request before that), FENYKL_DSP_EOFF,
   FENYKL_DSP_EINVAL (p), FENYKL_LVC1_ELOST or an init error; the flag is armed only past the
   init, ELOST and EINVAL. An arm while disarmed lets programs start again after a lost run. The
   device word is not changed. Arm only while still live view runs on the LCD (lvfx gate, route),
   without a shot and the shutter button released: the flag is not checked beyond that. */
int fenykl_lvc1_arm(const struct fenykl_lvc1_prog *p) FENYKL_CPU0_ONLY("fenykl_lvc1_arm");

/* Call it every tick while the stage is not wanted. The stage's armed word 0 at once (the next
   gate_chk takes the stock path, the next setup runs the copy), also after the module turned it
   off; the image stays held until 40 ms after this and after the last job start. The flag is
   unarmed by the first call FENYKL_LVC1_FLAG_HOLD_US after the stage's disarm and the last arm
   call. Task context, CPU0 (also another task than the arm's, e.g. a shot's). */
void fenykl_lvc1_disarm(void);

/* The device word the leaf tests (the caller's LCD gate). Kept by the module, so any time: before
   the install too, which writes it into the control block. */
void fenykl_lvc1_device(bool ok);

/* The stage's armed word is set. False before the install, after a failed one and once disarmed.
   Any context. */
bool fenykl_lvc1_armed(void);

/* The MVR state the stage needs besides the live-view gate (lvfx.h). */
enum fenykl_lvc1_why {
	FENYKL_LVC1_OK,
	FENYKL_LVC1_NOPOOL,		/* no live-view pool (MENU, playback, a shot) */
	FENYKL_LVC1_GATE,		/* the movie gate byte is set */
	FENYKL_LVC1_PEAK,		/* stock focus peaking on (record +0x130): IPU outline */
	FENYKL_LVC1_POST,		/* the frame takes the IMG_POST route (record +0x21D) */
	FENYKL_LVC1_REC,		/* the current record index is out of range */
	FENYKL_LVC1_WHYS,
};
/* The first reason in the order NOPOOL, GATE, REC, PEAK, POST, else OK. Reads only, any context. */
enum fenykl_lvc1_why fenykl_lvc1_route(void);
/* A short name of why for logs, "?" out of range. */
const char *fenykl_lvc1_why_name(enum fenykl_lvc1_why why);

/* MVR's last flipped live-view block (physical address). Any context. */
uint32_t fenykl_lvc1_shown(void);

struct fenykl_lvc1_stats {
	int32_t init;		/* the install's result, 1 = not run yet */
	bool held;
	uint32_t disarms;
	/* the flag: armed, its arms and unarms, the leaf's armed entries and flip streak (CPU2); the
	   settle's other inputs: the pool's record count and the records in flight still selected
	   for the early flip (bit i - 1: mvr_rec_idx i) */
	bool flag;
	uint32_t flag_arms, flag_offs, flag_entries, streak;
	uint32_t pool, early_recs;
	/* the leaf (CPU2): armed entries (gate byte 0, device set), taken (display 0 too) */
	uint32_t entries, taken;
	/* the cmd 0xE wrapper (CPU1) */
	uint32_t setups;	/* MVR_DISP records with the gate byte 0 */
	uint32_t ran;		/* of them: the program started */
	uint32_t copies;	/* not armed: the copy */
	uint32_t refused;	/* T or the area failed the check: the copy */
	uint32_t repeats;	/* T equal to the setup before's: the copy */
	uint32_t stock;		/* gate byte set or another callback: the stock cmd 0xE setup */
	uint32_t blk;		/* the last setup's T */
	uint32_t ran_blk;	/* the last setup's T if it started the program, else 0 */
	uint32_t lost;		/* runs whose T MVR did not flip by the next setup */
	uint32_t lost_blk;	/* the last one's T */
	/* armed setups (not repeats) whose T was already MVR's last flipped block or in the img1
	   shadow: shown before its job (an early flip; MVR_DISP flips T only after the callback).
	   Read at the setup: 0 is necessary for complete frames, not proof of them */
	uint32_t early;
};
/* CPU0 task context: held is the module's check, which ends a drained hold. */
void fenykl_lvc1_get_stats(struct fenykl_lvc1_stats *out);

#endif

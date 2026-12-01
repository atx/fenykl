/*
 * main: the pixel-art Picture Modes (docs/pixelart.md). Three Picture Mode entries, "Pixel Crisp",
 * "Arcade-32" and "Handheld-4" (sdk pmode library, Natural's development); while one is current,
 * each JPEG still is pixelized on its developed YC by DSP kernels before the encode (sdk still
 * and dsp libraries):
 *   main_pixel.c          plugin task: the entries, the DSP start, the kernels, the still hook and
 *                         its arm, the status log
 *   main_pixel_still.c    the still pass (REC_IMAGE task): decimate, look (stats, CPU parameters,
 *                         look), expand
 *   main_pixel_cpu.c      the CPU parameters from the look kernel's stats (plain C)
 *   main_pixel_kernels.c  the packed kernel bodies (generated headers, pixelart/gen.py)
 *   main_pixel_abi.h      looks, geometry, the parameter block, the job plans
 *
 *   main_pixel_lv.c       the live-view preview (main_pixel_lv.h): the live-view DSP stage's
 *                         controller (plugin task), the palette task
 *   main_pixel_track.c    the live-view stats feedback (plain C)
 *   main_pixel_recview.c  the look on the Rec View (main_pixel_recview.h, REC_VIEW task)
 *
 * Live view runs the same look kernels on the live-view frame, in the live-view DSP stage
 * (lvc1.h): it uses mpx_kernels[], mpx_pack_look and the CPU parameter functions with a work area
 * and parameter blocks of its own. The DSP module has one image: while the stage holds it (armed,
 * and 40 ms after its disarm and last start) the module refuses every load and job. So the still
 * pass and the Rec View are parts of the shot (mpxlv_shot_begin): each disarms the stage and
 * waits up to MPX_READY_MS for the module; the controller does not arm during the shot. The still
 * verifies the image at the start of its pass, the stage at its arm.
 */
#ifndef _MAIN_PIXEL_H
#define _MAIN_PIXEL_H

#include <stdbool.h>
#include <dsp.h>
#include <log.h>
#include <still.h>
#include "main_pixel_abi.h"
#include "main_pixel_cpu.h"

/* Kernels, in mpx_kernels[] order; the look kernel of look l is MPX_K_LOOK + l - 1. */
enum mpx_kernel_id {
	MPX_K_DECIMATE,
	MPX_K_EXPAND,
	MPX_K_LOOK,			/* Crisp, Arcade-32, Handheld-4 */
	MPX_K_N = MPX_K_LOOK + MPX_LOOKS,
};

/* main_pixel_kernels.c: the packed kernel bodies */
extern const struct fenykl_dsp_kernel *const mpx_kernels[MPX_K_N];
extern const char *const mpx_kernel_names[MPX_K_N];
/* The still kernels' constant tables, copied into scratch (DRAM, uncached) for each pass. */
enum { MPX_T_DECIMATE, MPX_T_EXPAND, MPX_TABLES };
#define MPX_TABLE_MAX 0x4000u
struct mpx_table {
	const uint8_t *data;
	uint32_t len;
};
extern const struct mpx_table mpx_tables[MPX_TABLES];
/* CPU0 task, once after fenykl_dsp_init: a trial load of each kernel (decode and admission), each
   logged. 0, else the first refusal (a FENYKL_DSP_* status). */
int mpx_kernels_init(unsigned int *failed);

/* Still pass results besides the FENYKL_DSP_* statuses (-1 .. -9). */
#define MPX_E_SIZE (-30)	/* not an LN 4:3 YC, or too little scratch */
#define MPX_E_CAP (-31)		/* MPX_STILL_CAP_US passed */
#define MPX_E_READY (-32)	/* the DSP did not get ready within MPX_READY_MS */
#define MPX_E_PARAMS (-33)	/* the CPU parameters refused the grid */

#define MPX_STILL_CAP_US 1000000u	/* the whole pass; past it the still is left stock */
/* The wait for the DSP: an arm the shot preempted finishes its kernel load (100-170 ms on the
   camera), sees the shot and disarms, then the stage's 40 ms hold; plus margin. */
#define MPX_READY_MS 250u

/* Stages of the still pass. */
enum mpx_stage {
	MPX_S_READY,		/* the checks and the wait for the DSP */
	MPX_S_DECIMATE,
	MPX_S_STATS,		/* the look pass for the stats (not for Crisp) */
	MPX_S_PARAMS,		/* CPU */
	MPX_S_LOOK,
	MPX_S_EXPAND,
	MPX_S_N,
};

/* Counters of the still pass, for the status line. */
struct mpx_still_stats {
	uint32_t runs;			/* passes started */
	uint32_t done;			/* returned 0: the YC holds the look */
	uint32_t failed;		/* returned < 0: the stock still */
	int32_t last_err;		/* the last failure: MPX_E_* or FENYKL_DSP_* */
	uint32_t last_stage;		/* ... in this stage (enum mpx_stage) */
};

extern struct mpx_still_stats mpx_still_stats;

/* main_pixel_lv.c, the shot: the still pass (REC_IMAGE) and the Rec View (REC_VIEW) each begin
   their part, which disarms the live-view stage (the module is ready once its hold drained,
   fenykl_dsp_ready), and end it; a part's state is written by its own task only. The controller
   arms again once no part runs and MPXLV_SHOT_US passed after the last end: within a shot the
   Rec View replies ~190 ms before the still pass starts [camera], and the next shot's Rec View
   can come during or after the pass. */
enum mpx_shot_part { MPX_SHOT_STILL, MPX_SHOT_VIEW, MPX_SHOT_PARTS };
void mpxlv_shot_begin(enum mpx_shot_part part);
void mpxlv_shot_end(enum mpx_shot_part part);
/* A still pass runs. */
bool mpxlv_still_runs(void);
extern struct fenykl_log_module mpx_log;	/* module "pixel" */

/* main_pixel_still.c, REC_IMAGE task: the pass for look on yc. 0 = the YC holds the look,
   < 0 = MPX_E_* or a FENYKL_DSP_* status: leave the still stock. */
int mpx_still_run(enum mpx_look look, const struct fenykl_still_yc *yc);

#endif

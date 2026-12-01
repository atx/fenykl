/*
 * main: the pixel-art live-view preview (docs/pixelart.md 6). While a pixel-art entry is current
 * and the preview is On, the live-view DSP stage (lvc1.h) runs the current look's kernel in place
 * on each LCD live-view frame T before T is flipped to the panel:
 *   - one job over the whole grid: src = dst = T + 80 (the 640 x 480 image at x 40), pitch 3840,
 *     grid height 120; Handheld-4 and Arcade-32 write their stats side output into rows
 *     960..1079 of T's own block (pitch 3840);
 *   - the plugin task arms and disarms the stage every main tick (mpxlv_tick), the still pass and
 *     the Rec View disarm it themselves (mpxlv_shot_begin);
 *   - Handheld-4's lo / gain and Arcade-32's palette from the stats of earlier frames, the palette
 *     fitted in a lower-priority task.
 */
#ifndef _MAIN_PIXEL_LV_H
#define _MAIN_PIXEL_LV_H

#include <stdbool.h>
#include <stdint.h>
#include <log.h>
#include "main_pixel_abi.h"
#include "main_pixel_cpu.h"

#define MPXLV_PITCH 3840u		/* bytes per row of a live-view block */
#define MPXLV_IMAGE_X 80u		/* bytes: the 640-pixel image at x 40 */
#define MPXLV_STATS_OFF (960u * MPXLV_PITCH)	/* row 960: the stats side output, pitch 3840 */
/* No setup this long while armed: disarm. Live view itself stops for up to ~140 ms when AF ends. */
#define MPXLV_WATCHDOG_US 250000u
#define MPXLV_PAUSE_US 2000000u		/* ... and stay off this long; also after a lost run, a long WAIT */
#define MPXLV_SHOT_US 500000u		/* no arm this long after a part of the shot ended */
/* The arm's WAIT this long (the flag did not settle): disarm and pause. Live view returning from
   playback flips few frames for about 2 s [camera]. */
#define MPXLV_SETTLE_US 4000000u
#define MPXLV_PAL_TICKS 4u		/* Arcade-32 samples to the palette task at most this often */

/* Why the stage is not armed. */
enum mpxlv_why {
	MPXLV_W_ARMED,
	MPXLV_W_OFF,			/* preview Off, or no pixel-art entry current */
	MPXLV_W_DSP,			/* the DSP module not started or off */
	MPXLV_W_SHOT,			/* a still pass or a Rec View holds the DSP */
	MPXLV_W_LV,			/* the live-view gate (lvfx) */
	MPXLV_W_ROUTE,			/* the stage's MVR state (fenykl_lvc1_route) */
	MPXLV_W_PAUSE,			/* the watchdog's pause; flag: the flag did not settle (the
					   first line of that pause) */
	MPXLV_W_BUSY,			/* the arm answered EBUSY: the stage drains another program; flag:
					   WAIT, the early-flip flag settles */
	MPXLV_W_DEAD,			/* the arm's ELOST or another error: off for the boot */
	MPXLV_WHYS,
};

/* Totals, for the status line. */
struct mpxlv_stats {
	uint32_t arms, disarms;		/* the controller's */
	uint32_t busy;			/* arms answered EBUSY */
	uint32_t trips;			/* watchdog */
	uint32_t reads;			/* stats side outputs read */
	uint32_t fits, skips;		/* Arcade-32 palette fits, deadband skips */
};

extern struct mpxlv_stats mpxlv_stats;
extern struct fenykl_log_module mpxlv_log;	/* module "pxlv" */
extern int32_t main_pixel_preview;		/* "Pixel preview" On / Off */

/* Plugin task: the palette task, once. */
void mpxlv_start(void);
/* Plugin task, every main tick: the gates, the arm, the watchdog and the stats feedback. */
void mpxlv_tick(void);
/* Palette task: fits a handed-over sample set, if any. */
void mpxlv_pal_step(void);
void mpxlv_status(void);
/* Why the stage is not armed now (for the tests). */
enum mpxlv_why mpxlv_why(void);

/* main_pixel.c: the DSP module is on and the kernels admitted (the stage may be armed). */
bool mpx_dsp_up(void);
/* main_pixel.c, any task: the look of the current Picture Mode entry, 0 if none is. */
enum mpx_look mpx_look_current(void);

/* --- main_pixel_track.c: the stats feedback, plain C --- */

/* Handheld-4: lo and the span hi - lo, EMA 1/4 with a 2-code deadband, kept in 1/4 codes. */
struct mpx_hh_track {
	bool valid;
	int32_t lo4, span4;
};

/* Folds a frame's lo / gain (mpx_cpu_handheld4) in; p->lo / p->gain become the smoothed values. */
void mpx_hh_track(struct mpx_hh_track *t, uint16_t lo, uint16_t gain, struct mpx_look_params *p);

/* Arcade-32: the 8 x 4 scene descriptor of the 40 x 30 samples (sums of 7 x 5 means each, Y, Cb,
   Cr) decides: within the deadband keep the palette, past the cut snap to the new fit, between
   blend the new fit, matched entry by entry, into the current palette. */
#define MPX_DESC_W 8u
#define MPX_DESC_H 4u
#define MPX_DESC_N (MPX_DESC_W * MPX_DESC_H * 3u)

enum mpx_pal_kind {
	MPX_PAL_KEEP,		/* deadband: no fit needed */
	MPX_PAL_SNAP,		/* first fit or a scene cut */
	MPX_PAL_BLEND,
};

struct mpx_pal_track {
	bool valid;
	uint16_t desc[MPX_DESC_N];
	int16_t cur[MPX_PAL32][3];	/* the palette in 1/16 codes */
};

void mpx_pal_track_reset(struct mpx_pal_track *t);
/* The descriptor of wk's n samples against the saved one; it is saved unless KEEP. */
enum mpx_pal_kind mpx_pal_track_diff(struct mpx_pal_track *t, const struct mpx_cpu_work *wk,
				     unsigned int n);
/* After a fit (cand) for kind SNAP or BLEND: the new current palette into out (planar). */
void mpx_pal_track_apply(struct mpx_pal_track *t, enum mpx_pal_kind kind,
			 const uint8_t cand[3][MPX_PAL32], uint8_t out[3][MPX_PAL32]);

#endif

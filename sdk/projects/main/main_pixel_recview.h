/*
 * main: the pixel-art look on the Rec View (docs/pixelart.md 6.4). The still library's Rec View
 * callback runs on REC_VIEW (CPU0, priority 25) after the stock develop of the view and before it
 * is shown: for a 640 x 480 LCD view of a shot with a pixel entry current, one job of the current
 * look's kernel pixelizes it in place, with the live-view preview's current parameters.
 */
#ifndef _MAIN_PIXEL_RECVIEW_H
#define _MAIN_PIXEL_RECVIEW_H

#include <stdbool.h>
#include <stdint.h>
#include <still.h>
#include "main_pixel_abi.h"
#include "main_pixel_cpu.h"
#include "main_pixel.h"

#define MPXRV_WAIT_MS MPX_READY_MS	/* the live-view stage's hold, or an arm running */
/* The wait and the kernel load; past it the view is left stock. A long wait means an arm was
   inside its load and left the look kernel loaded; the reload after a still pass (100-170 ms on
   the camera) follows a short wait, as the stage stays disarmed for MPXLV_SHOT_US after it. */
#define MPXRV_CAP_US ((MPXRV_WAIT_MS + 50u) * 1000u)

/* Why a view was left stock, also the index of its counter. */
enum mpxrv_skip {
	MPXRV_SK_OFF,			/* option off */
	MPXRV_SK_ENTRY,			/* no pixel entry current */
	MPXRV_SK_DEVICE,		/* not the LCD */
	MPXRV_SK_SIZE,			/* not 640 x 480, or the alignment */
	MPXRV_SK_STILL,			/* a still pass holds the DSP */
	MPXRV_SK_DSP,			/* the DSP not ready within MPXRV_WAIT_MS, or off */
	MPXRV_SK_CAP,			/* MPXRV_CAP_US passed before the post */
	MPXRV_SKIPS,
};

/* Counters, for the status line. */
struct mpxrv_stats {
	uint32_t views;			/* callbacks */
	uint32_t done;			/* the look on the view */
	uint32_t failed;		/* a DSP error after the post (ETIMEOUT: developed again) */
	uint32_t skips[MPXRV_SKIPS];
	int32_t last_err;		/* the last refused load or submit, or job error */
};

extern struct mpxrv_stats mpxrv_stats;
extern int32_t main_pixel_recview;	/* "Pixel Rec View" On / Off */

/* main_pixel_lv.c: the preview's parameters for look (the defaults when it shows another look). */
void mpxlv_view_params(enum mpx_look look, struct mpx_look_params *p);

/* REC_VIEW task: the still library's Rec View callback. */
int mpxrv_view(const struct fenykl_still_yc *v);
/* Pure part of the gate: the skip reason for the settings and the view, or MPXRV_SKIPS to go on. */
enum mpxrv_skip mpxrv_gate(bool on, enum mpx_look look, bool lcd, const struct fenykl_still_yc *v);
void mpxrv_status(void);

#endif

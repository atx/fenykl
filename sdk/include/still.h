/*
 * Still pixel hook (sdk/docs/still.md): a plugin callback on the developed YC of a JPEG still,
 * between develop and JPEG encode. While armed, each eligible JPEG job takes the stock two-stage
 * develop path; the callback edits its YC, which the stock encoder then turns into the main
 * JPEG, the thumbnail and (LF) the preview. Any refusal or error leaves the still stock.
 * Targets with the still capability.
 */
#ifndef _FENYKL_STILL_H
#define _FENYKL_STILL_H

#include <stdbool.h>
#include <fenykl.h>
#include "log.h"

/* The developed YC: YCbCr 4:2:2, one interleaved plane Y0 Cb Y1 Cr (YUYV), 2 bytes per pixel. */
struct fenykl_still_yc {
	uint32_t base;		/* pixel (0, 0), uncached alias, 4-byte aligned */
	uint32_t pitch;		/* bytes per row, a multiple of 4 */
	uint32_t w, h;		/* pixels; w even, 2 * w <= pitch */
	uint32_t job;		/* the REC job, for the log */
	/* Free work memory, uncached alias, 64-byte aligned: the upper part of the two-stage block,
	   where the stock beauty (skipped on our job) has its work area. Lost after the callback. */
	uint32_t scratch;
	uint32_t scratch_size;
};

/* Runs on the REC_IMAGE task (CPU0, priority 55, interrupts on) once per eligible job. The D-cache
   is written back and invalidated before and after the call, so the callback may work through the
   cached alias (base & 0x1FFFFFFF | 0x60000000) without cache upkeep of its own. 0 = encode the
   YC as left; < 0 = the job is developed again stock from the raw data (whatever the callback
   wrote is discarded). No blocking firmware call. */
typedef int (*fenykl_still_fn)(const struct fenykl_still_yc *yc);

#define FENYKL_STILL_EAGAIN (-20)	/* REC code not loaded or a still in flight: retry later */
#define FENYKL_STILL_EINVAL (-21)	/* fn is NULL */

/* Module "still": one line per armed job at INFO, skips and callback errors at WARN. */
extern struct fenykl_log_module fenykl_still_log;

/* Installs the four REC hooks with fn as the callback; idempotent (a later call changes only fn).
   0, FENYKL_STILL_EAGAIN, FENYKL_STILL_EINVAL or a FENYKL_HOOK_E* error (every hook rolled back).
   Plugin task; call again on EAGAIN. */
int fenykl_still_install(fenykl_still_fn fn) FENYKL_CPU0_ONLY("fenykl_still_install");
/* While on, eligible jobs are routed and get the callback. Each job reads it once, at its start:
   a change affects the next job. Arming also keeps the imgwork heap planned (the REC set-up's
   low-sv mode-0 choice becomes mode 2, its reserve mask of PRIM blocks 9..11 set; prop 0xE2D1's
   mode 0 stays and the gate leaves those jobs stock) and runs the set-up again; disarming gives
   the choice back to stock and runs it again. The plan changes only while REC is idle (no PRIM
   block in use, the reserve's not counted while claimed; no imgwork allocation live): otherwise
   FENYKL_STILL_EAGAIN, with a disarm's latch already off. 0, FENYKL_STILL_EAGAIN or a
   FENYKL_HOOK_E* error of the patch (the byte unchanged): a failed arm leaves the library
   disarmed; a failed disarm leaves the latch off (jobs stock) but the plan on. Plugin task; call
   again on EAGAIN. */
int fenykl_still_arm(bool on) FENYKL_CPU0_ONLY("fenykl_still_arm");

/* The mode dial is on P, A, S or M. SCN and ART shots may report Natural's Picture Mode too, so a
   plugin arms only on these. Plugin task. */
bool fenykl_still_dial_pasm(void) FENYKL_CPU0_ONLY("fenykl_still_dial_pasm");

struct fenykl_still_stats {
	uint32_t jobs;		/* JPEG jobs (kind 0x1001) seen */
	uint32_t routed;	/* armed jobs sent down the two-stage path */
	uint32_t calls;		/* callbacks that returned 0 */
	uint32_t fails;		/* callbacks that returned < 0 */
	uint32_t skipped;	/* armed jobs left stock: settings, face detection or YC guards */
};

void fenykl_still_get_stats(struct fenykl_still_stats *s);
/* Logs the counters. */
void fenykl_still_status(void);

/*
 * Rec View (sdk/docs/still.md 7): a callback on the Rec View image of an armed shot that passes the
 * settings gate, after REC_VIEW developed it and before it is shown. The image (struct
 * fenykl_still_yc, scratch 0) is the view area inside the display buffer: YUYV, base its pixel
 * (0, 0), uncached alias, pitch the buffer's row. Runs on the REC_VIEW task (CPU0, priority 25,
 * interrupts on, above REC_IMAGE and most plugin tasks): every millisecond in it delays the view.
 * 0 = show the image as left; < 0 = the view is developed again stock from the raw data. No cache
 * work is done for the callback: use the uncached alias. No blocking firmware call.
 */
typedef int (*fenykl_still_view_fn)(const struct fenykl_still_yc *v);

/* Installs the Rec View hook with fn as the callback; idempotent (a later call changes only fn).
   0, FENYKL_STILL_EAGAIN (REC code not loaded or a still in flight), FENYKL_STILL_EINVAL or a
   FENYKL_HOOK_E* error. Plugin task. The arm of fenykl_still_arm applies to it. */
int fenykl_still_view_install(fenykl_still_view_fn fn) FENYKL_CPU0_ONLY("fenykl_still_view_install");

#endif

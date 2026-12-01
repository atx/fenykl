/*
 * Live-view frame effects on the LCD (E-M10 II): the gate on the camera state and the image area.
 * CPU0.
 */
#ifndef _FENYKL_LVFX_H
#define _FENYKL_LVFX_H

#include <stdbool.h>
#include <stdint.h>

/* Why a frame is not used. */
enum fenykl_lvfx_why {
	FENYKL_LVFX_OK,
	FENYKL_LVFX_NOT_LV,		/* GUI not on the plain still live-view screen */
	FENYKL_LVFX_PANEL,		/* another panel than the live-view info panel (magnified view) */
	FENYKL_LVFX_ZOOM,		/* magnify: the zoom frame or the magnified view */
	FENYKL_LVFX_DIAL,		/* mode dial not P, A, S or M */
	FENYKL_LVFX_MOVIE,		/* movie mode */
	FENYKL_LVFX_DISP,		/* display registers not live */
	FENYKL_LVFX_DEVICE,		/* not the LCD (EVF, HDMI) */
	FENYKL_LVFX_GEOM,		/* not the 4:3 image area on the 720 x 480 window, or no pool */
	FENYKL_LVFX_WHYS,
};

/* The camera state and the image area at timer now (the mode dial is read at most every 100 ms):
   FENYKL_LVFX_OK or the reason. */
enum fenykl_lvfx_why fenykl_lvfx_gate(uint32_t now);
const char *fenykl_lvfx_why_name(enum fenykl_lvfx_why why);

#endif

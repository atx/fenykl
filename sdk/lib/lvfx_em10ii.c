/*
 * Live-view frame effects on the E-M10 II (lvfx.h).
 *
 * The image area: only the case read on the camera is used: the 720 x 480 LCD window with the
 * 640 x 480 4:3 image centred in it (geometry words 0 and 2).
 */
#include <fenykl.h>
#include <body.h>
#include <lvfx.h>

#define FLVFX_DEV_LCD 1u
#define FLVFX_PANEL_INFO 10		/* gui_cur_panel: live-view info panel (13: magnified view) */
#define FLVFX_GEOM_WIN 0x01E002D0u		/* 480 << 16 | 720 */
#define FLVFX_GEOM_43 0x01E00280u		/* 480 << 16 | 640 */
#define FLVFX_DIAL_KEY 0x02021901u		/* ui_key_get_state: the mode dial's value */
#define FLVFX_DIAL_M 4u			/* 1 P, 2 A, 3 S, 4 M */
#define FLVFX_DIAL_US 100000u
#define FLVFX_DISP_LIVE 2u		/* disp_state while display 0's registers are live */

static struct {
	uint32_t dial, dial_t;
	bool dial_read;
} flvfx;

static const char *const flvfx_why_names[FENYKL_LVFX_WHYS] = {
	"ok", "gui", "panel", "zoom", "dial", "movie", "disp", "device", "geom",
};

const char *fenykl_lvfx_why_name(enum fenykl_lvfx_why why)
{
	return why < FENYKL_LVFX_WHYS ? flvfx_why_names[why] : "?";
}

static bool flvfx_disp_live(void)
{
	return fenykl_rd8(FW_DISP_STATE) == FLVFX_DISP_LIVE;
}

static bool flvfx_dial_ok(uint32_t now)
{
	if (!flvfx.dial_read || FENYKL_TIMER_ELAPSED(flvfx.dial_t, now) >= FLVFX_DIAL_US) {
		flvfx.dial = fw_ui_key_get_state(FLVFX_DIAL_KEY);
		flvfx.dial_t = now;
		flvfx.dial_read = true;
	}
	return flvfx.dial >= 1u && flvfx.dial <= FLVFX_DIAL_M;
}

enum fenykl_lvfx_why fenykl_lvfx_gate(uint32_t now)
{
	if (!fenykl_gui_live_view())
		return FENYKL_LVFX_NOT_LV;
	if ((int16_t)fenykl_rd16(FW_GUI_CUR_PANEL) != FLVFX_PANEL_INFO)
		return FENYKL_LVFX_PANEL;
	if (fenykl_rd32(FW_CA_ZOOM_MODE))
		return FENYKL_LVFX_ZOOM;
	if (!flvfx_dial_ok(now))
		return FENYKL_LVFX_DIAL;
#if FENYKL_HAS_AFC
	if (fenykl_cnt_movie())
		return FENYKL_LVFX_MOVIE;
#endif
	if (!flvfx_disp_live())
		return FENYKL_LVFX_DISP;
	if (fenykl_rd32(FW_DISP_DEVICE) != FLVFX_DEV_LCD)
		return FENYKL_LVFX_DEVICE;
	if (fenykl_rd32(FW_MVR_GEOM) != FLVFX_GEOM_WIN || fenykl_rd32(FW_MVR_GEOM + 8u) != FLVFX_GEOM_43 ||
	    !fenykl_rd16(FW_LV_POOL_COUNT))
		return FENYKL_LVFX_GEOM;
	return FENYKL_LVFX_OK;
}

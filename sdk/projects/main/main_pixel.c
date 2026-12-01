/*
 * main: the pixel-art Picture Modes, plugin task side (main_pixel.h). Declares the three Picture
 * Mode entries (the pmode library installs them). The first time one of them is current with live
 * view up, it starts the
 * DSP module, admits the kernels and installs the still hook; from then on stills are armed while
 * an entry is current on P/A/S/M and the DSP is on. After the DSP module turned itself off
 * (ETIMEOUT, EWEDGE) stills stay stock for the boot.
 */
#include "main.h"
#include "main_pixel.h"
#include "main_pixel_lv.h"
#include "main_pixel_recview.h"
#include <body.h>
#include <pmode.h>

#define MPX_QUEUE_MS 200u	/* a job may wait this long behind other DSP jobs before EWEDGE */

/* Natural's icon and tone curve. */
static FENYKL_PMODE(mpx_pm_crisp, "pixel.crisp", "Pixel Crisp", 0x16);
static FENYKL_PMODE(mpx_pm_arcade32, "pixel.arcade32", "Arcade-32", 0x17);
static FENYKL_PMODE(mpx_pm_handheld4, "pixel.handheld4", "Handheld-4", 0x18);

struct mpx_glue {
	uint32_t not_current;		/* stills with no entry current at the callback */
	bool dsp_started, dsp_failed;	/* the module and the kernels */
	bool still_installed, still_failed;
	bool view_installed, view_failed;
	bool armed, arm_pending, arm_failed, off_logged;
};

static struct mpx_glue mpx;

enum mpx_look mpx_look_current(void)
{
	const struct fenykl_pmode *e = fenykl_pmode_current();

	if (e == &mpx_pm_crisp)
		return MPX_CRISP;
	if (e == &mpx_pm_arcade32)
		return MPX_ARCADE32;
	if (e == &mpx_pm_handheld4)
		return MPX_HANDHELD4;
	return MPX_LOOK_NONE;
}

/* REC_IMAGE task. An entry left within the last tick: the YC encodes as developed (Natural). */
static int mpx_still_cb(const struct fenykl_still_yc *yc)
{
	enum mpx_look look = mpx_look_current();

	if (!look) {
		mpx.not_current++;
		fenykl_log_info(&mpx_log, "still: no pixel entry current, left as developed");
		return 0;
	}
	return mpx_still_run(look, yc);
}

/* Once, with live view up: the DSP module, then a trial load of every kernel. */
static void mpx_start_dsp(void)
{
	unsigned int k = 0;
	int r;

	if (mpx.dsp_started || mpx.dsp_failed || !fenykl_gui_live_view())
		return;
	r = fenykl_dsp_init(MPX_QUEUE_MS);
	fenykl_log_info(&mpx_log, "dsp init %d", r);
	if (!r) {
		r = mpx_kernels_init(&k);
		if (r)
			fenykl_log_err(&mpx_log, "kernel %s refused: %d", mpx_kernel_names[k], r);
	}
	if (r) {
		mpx.dsp_failed = true;
		fenykl_log_err(&mpx_log, "no DSP: stills stock");
		return;
	}
	mpx.dsp_started = true;
}

static void mpx_install_still(void)
{
	int r;

	/* the Rec View hook after the still's: the same REC-idle condition */
	if (mpx.still_installed && !mpx.view_installed && !mpx.view_failed) {
		r = fenykl_still_view_install(mpxrv_view);
		if (r == FENYKL_STILL_EAGAIN)
			return;
		if (r)
			fenykl_log_err(&mpx_log, "view hook %d: Rec View stock", r);
		mpx.view_installed = !r;
		mpx.view_failed = !!r;
		return;
	}
	if (mpx.still_installed || mpx.still_failed || !mpx.dsp_started)
		return;
	r = fenykl_still_install(mpx_still_cb);
	if (r == FENYKL_STILL_EAGAIN)
		return;
	fenykl_log_info(&mpx_log, "still hook %d", r);
	if (r) {
		mpx.still_failed = true;
		fenykl_log_err(&mpx_log, "stills stock");
		return;
	}
	mpx.still_installed = true;
}

static void mpx_arm(void)
{
	struct fenykl_dsp_stats d;
	bool arm;
	int r;

	fenykl_dsp_get_stats(&d);
	if (d.off && !mpx.off_logged) {
		mpx.off_logged = true;
		fenykl_log_err(&mpx_log, "DSP off (%d): stills stock for the boot", d.off);
	}
	/* the dial: SCN and ART shots may report Natural's Picture Mode too */
	arm = mpx.still_installed && !mpx.arm_failed && !d.off && mpx_look_current() &&
	      fenykl_still_dial_pasm();
	if (arm == mpx.armed && !mpx.arm_pending)
		return;
	/* REC busy: the library takes the request again on every tick until it is idle */
	r = fenykl_still_arm(arm);
	mpx.arm_pending = r == FENYKL_STILL_EAGAIN;
	if (r && !mpx.arm_pending) {
		mpx.arm_failed = true;
		mpx.armed = false;
		/* a failed disarm leaves the latch off but the imgwork plan on */
		fenykl_log_err(&mpx_log, "stills %s: %d, stock for the boot%s", arm ? "arm" : "disarm", r,
			       arm ? "" : ", imgwork plan left on");
		return;
	}
	if (arm == mpx.armed)
		return;
	mpx.armed = arm;
	fenykl_log_info(&mpx_log, "stills %s (look %d)%s", arm ? "armed" : "disarmed",
			mpx_look_current(), mpx.arm_pending ? ", waiting for REC idle" : "");
}

bool mpx_dsp_up(void)
{
	return mpx.dsp_started;
}

void main_pixel_start(void)
{
	fenykl_log_info(&mpx_log, "picture mode start %d", fenykl_pmode_start());
}

void main_pixel_tick(void)
{
	struct fenykl_pmode_stats ps;

	fenykl_pmode_get_stats(&ps);
	if (!ps.n)
		return;
	/* nothing of the DSP or the REC code is touched before an entry is first chosen */
	if (!mpx_look_current() && !mpx.armed && !mpx.arm_pending)
		return;
	mpxlv_start();
	mpx_start_dsp();
	mpx_install_still();
	mpx_arm();
}

void main_pixel_lv_tick(void)
{
	mpxlv_tick();
}

void main_pixel_status(void)
{
	const struct mpx_still_stats *s = &mpx_still_stats;
	struct fenykl_dsp_stats d;

	fenykl_pmode_status();
	fenykl_dsp_get_stats(&d);
	fenykl_log_info(&mpx_log, "status: look %d, dsp %d off %d, armed %d", mpx_look_current(),
			mpx.dsp_started, d.off, mpx.armed);
	fenykl_log_info(&mpx_log, "  stills %u done %u failed %u, not current %u", s->runs,
			s->done, s->failed, mpx.not_current);
	fenykl_log_info(&mpx_log, "  last error %d in stage %u", s->last_err, s->last_stage);
	fenykl_log_info(&mpx_log, "  dsp jobs %u ok %u errors %u", d.jobs, d.ok, d.errors);
	if (mpx.still_installed)
		fenykl_still_status();
	mpxrv_status();
	mpxlv_status();
}

void main_pixel_set_level(unsigned int level)
{
	fenykl_log_set_level(&mpx_log, level);
	fenykl_log_set_level(&mpxlv_log, level);
	fenykl_log_set_level(&fenykl_pmode_log, level);
	fenykl_log_set_level(&fenykl_still_log, level);
}

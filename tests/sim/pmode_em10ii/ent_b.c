/* Two declared entries of the Picture Mode test (test_pmode.c), the higher value first. */
#include <pmode.h>

extern uint16_t sim_curve[3][FENYKL_PMODE_TONE_N];
void sim_changed(const struct fenykl_pmode *old, const struct fenykl_pmode *new);

FENYKL_PMODE(sim_pm_c, "sim.handheld", "Handheld-4", 0x18, .icon = FENYKL_PMODE_ICON_MONOTONE,
	     .tone = sim_curve[2], .on_change = sim_changed);
FENYKL_PMODE(sim_pm_b, "sim.arcade", "Arcade-32", 0x17, .icon = FENYKL_PMODE_ICON_VIVID,
	     .on_change = sim_changed);

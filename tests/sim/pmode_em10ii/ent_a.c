/* One declared entry of the Picture Mode test (test_pmode.c), in a source file of its own. */
#include <pmode.h>

extern uint16_t sim_curve[3][FENYKL_PMODE_TONE_N];
void sim_changed_a(const struct fenykl_pmode *old, const struct fenykl_pmode *new);

FENYKL_PMODE(sim_pm_a, "sim.lomo", "Lomo", 0x16, .tone = sim_curve[0], .on_change = sim_changed_a);

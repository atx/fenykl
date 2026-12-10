/* One declared entry of the Picture Mode test (test_pmode.c), in a source file of its own. */
#include <pmode.h>

void sim_changed_a(const struct fenykl_pmode *old, const struct fenykl_pmode *new);

FENYKL_PMODE(sim_pm_a, "sim.lomo", "Lomo", 0x16, .on_change = sim_changed_a);

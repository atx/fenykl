/*
 * main: the E-M10 II R/B swap, plugin task side (body.h wb_base). No hook: the option is passed to
 * the colour-matrix bases' owner (main_cmx.c), which points each base's registry word at a copy
 * with rows 0 and 2 exchanged while it is on. Logs the WB setting and the live-view matrix after
 * each toggle and every 10 s while on.
 */
#include "main.h"
#include "main_cmx.h"
#include "main_rbswap.h"

#define MAIN_RBSWAP_WB_CMX_FIRST (1000u / MAIN_TICK_MS)
#define MAIN_RBSWAP_WB_CMX_EVERY (10000u / MAIN_TICK_MS)
#define MAIN_RBSWAP_WB_MODE_NONE (-2)	/* below fenykl_wb_mode's range: log the first read */

struct main_rbswap_wb_state {
	bool started;
	bool on;		/* the option as last applied */
	int mode;		/* WB setting last logged */
	uint32_t ticks;
	uint32_t cmx_at;	/* tick of the next live-view matrix log, 0 = none */
};

static struct main_rbswap_wb_state main_rbswap_wb_st = { .mode = MAIN_RBSWAP_WB_MODE_NONE };

static void main_rbswap_wb_log_mode(void)
{
	int mode = fenykl_wb_mode();

	if (mode == main_rbswap_wb_st.mode)
		return;
	main_rbswap_wb_st.mode = mode;
	fenykl_log_info(&main_rbswap_log, "WB mode %d", mode);
}

static void main_rbswap_wb_log_cmx(void)
{
	struct main_rbswap_wb_state *st = &main_rbswap_wb_st;
	int16_t m[FENYKL_WB_MAT_N];

	fenykl_wb_lv_matrix(m);
	fenykl_log_info(&main_rbswap_log, "live-view matrix (R/B swap %s)", st->on ? "on" : "off");
	main_cmx_log_mat(m);
	st->cmx_at = st->on ? st->ticks + MAIN_RBSWAP_WB_CMX_EVERY : 0;
}

void main_rbswap_start(void)
{
	main_rbswap_wb_st.started = true;
	fenykl_log_info(&main_rbswap_log, "R/B swap %s", main_rbswap_on ? "on" : "off");
	main_rbswap_wb_log_mode();
}

void main_rbswap_tick(void)
{
	struct main_rbswap_wb_state *st = &main_rbswap_wb_st;
	bool want = *(volatile int32_t *)&main_rbswap_on != 0;	/* set by other tasks */

	if (!st->started)
		return;
	st->ticks++;
	main_rbswap_wb_log_mode();
	if (want != st->on) {
		st->on = want;
		st->cmx_at = st->ticks + MAIN_RBSWAP_WB_CMX_FIRST;
		main_cmx_set_swap(want);
	}
	if (st->cmx_at && st->ticks >= st->cmx_at)
		main_rbswap_wb_log_cmx();
}

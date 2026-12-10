/*
 * main: option "R/B swap": red and blue exchanged in live view and JPEG stills in every WB setting
 * while it is on. Rows 0 and 2 of the colour-matrix bases every matrix is computed from are
 * exchanged (main_rbswap_wb.c, main_cmx.c).
 */
#ifndef _MAIN_RBSWAP_H
#define _MAIN_RBSWAP_H

#include <stdbool.h>
#include <body.h>

/* Built for targets with wb_base (plugin.toml); elsewhere the task side does nothing. */
#define MAIN_RBSWAP FENYKL_HAS_WB_BASE

/* P x M: rows 0 and 2 of m exchanged, R' = M row 2, B' = M row 0; row sums are kept. */
static inline void main_rbswap_pxm(int16_t *out, const int16_t *m)
{
	for (unsigned int i = 0; i < 3; i++) {
		out[i] = m[6 + i];
		out[3 + i] = m[3 + i];
		out[6 + i] = m[i];
	}
}

#if MAIN_RBSWAP
extern int32_t main_rbswap_on;
extern struct fenykl_log_module main_rbswap_log;

/* main_rbswap_wb.c, plugin task */
void main_rbswap_start(void);
void main_rbswap_tick(void);
/* main_rbswap.c */
void main_rbswap_set_level(unsigned int level);
#else
static inline void main_rbswap_start(void)
{
}

static inline void main_rbswap_tick(void)
{
}

static inline void main_rbswap_set_level(unsigned int level)
{
	(void)level;
}
#endif

#endif

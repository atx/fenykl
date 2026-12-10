/*
 * main: the one writer of the colour-matrix bases' registry words (body.h wb_base). While a
 * transform T is wanted (the R/B swap S, a look's matrix L: T = S x L), each base's word points at
 * a copy T(stock); otherwise at the stock object. Two copy sets per base: a changed transform or
 * stock is built into the set the word does not point at, then the word is swapped, with no stock
 * word in between.
 */
#ifndef _MAIN_CMX_H
#define _MAIN_CMX_H

#include <stdbool.h>
#include <stdint.h>
#include <body.h>

#if FENYKL_HAS_WB_BASE
#define MAIN_CMX_SIDES 2u

/* The copy of a stock base under the wanted transform: out = T(stock), FENYKL_WB_MAT_N each. */
typedef void (*main_cmx_xf)(int16_t *out, const int16_t *stock);

/* One base's registry state: the word a copy was stored in, the object it held before and the
   copy set it points at. */
struct main_cmx_base {
	uint32_t slot;		/* 0 = no copy stored */
	uint32_t stock;		/* kept after a restore: recovers an unrecorded copy */
	uint32_t side;		/* the set the slot points at, while slot != 0 */
};

/* main_cmx_base.c results of main_cmx_base_assert */
#define MAIN_CMX_KEPT		0	/* the slot holds the copy of an unchanged stock */
#define MAIN_CMX_STORED		1	/* a copy built and stored over the stock object or the old copy */
#define MAIN_CMX_FOREIGN	2	/* as STORED, but the slot held neither stock nor copy */
#define MAIN_CMX_MOVED		3	/* the lookup moved to another slot: the old one restored, the
					   new one stored, or adopted if it already held the copy */
#define MAIN_CMX_INVALID	(-1)	/* the slot's object is no valid base: nothing stored */
#define MAIN_CMX_ENTRY		(-2)	/* the slot's entry is not the base's: nothing stored */
#define MAIN_CMX_CHANGED	(-3)	/* the slot changed before the store: nothing stored */

/*
 * main_cmx_base.c, plugin task. Makes the registry word the firmware reads base i from now point
 * at a copy xf(stock), after putting back the previous stock object (a moved slot).
 */
int main_cmx_base_assert(unsigned int i, main_cmx_xf xf);
/* Puts the stock object back into the recorded slot and into the slot the lookup gives now, where
   either holds a copy; false if one holds neither a copy nor the stock. */
bool main_cmx_base_restore(unsigned int i);
const struct main_cmx_base *main_cmx_base_get(unsigned int i);
/* The stock object the lookup gives base i now: the recorded one while the slot holds a copy. */
uint32_t main_cmx_base_stock(unsigned int i);
/* Base i's copy in set side, uncached. */
const volatile int16_t *main_cmx_base_copy(unsigned int i, unsigned int side);

/* main_cmx.c, plugin task */
void main_cmx_set_swap(bool on);
struct fenykl_look_colour;
/* With looks: the current look's colour (its mix gives L), NULL = none. */
void main_cmx_set_look(const struct fenykl_look_colour *c);
/* After the R/B swap's tick. */
void main_cmx_tick(void);
void main_cmx_status(void);
/* Logs a matrix as three rows (module rbswap). */
void main_cmx_log_mat(const volatile int16_t *m);
#else
static inline void main_cmx_tick(void)
{
}

static inline void main_cmx_status(void)
{
}
#endif

#endif

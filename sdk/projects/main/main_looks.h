/*
 * main: custom looks (sdk/docs/looks.md). main_looks.c: the rows; main_looks_apply.c: a look's
 * effects while its row is current (body.h look_tables); main_looks_wb.c: its WB fine-tune.
 */
#ifndef _MAIN_LOOKS_H
#define _MAIN_LOOKS_H

#include "main.h"
#include <body.h>
#include <looks.h>

#define MAIN_LOOKS_APPLY (MAIN_LOOKS && FENYKL_HAS_LOOK_TABLES && FENYKL_HAS_STILL)

extern struct fenykl_log_module main_looks_log;

#if MAIN_LOOKS_APPLY
/* Plugin task, once: the looks (kept until power-off) and the heap block. */
void main_looks_apply_start(const struct fenykl_look *looks);
/* on_change, any of its contexts: look (-1 none) is the one the current entry names. */
void main_looks_want(int32_t look);
/* Plugin task, every tick. */
void main_looks_apply_tick(void);
void main_looks_apply_status(void);
/* main_looks_wb.c, plugin task: the stored values' objects once the registry is up; each tick the
   colour of the look in with warmth or tint (NULL none), true when the fine-tune words changed. */
void main_looks_wb_ready(void);
bool main_looks_wb_tick(const struct fenykl_look_colour *c);
void main_looks_wb_status(void);
#else
static inline void main_looks_apply_start(const struct fenykl_look *looks)
{
	(void)looks;
}

static inline void main_looks_want(int32_t look)
{
	(void)look;
}

static inline void main_looks_apply_tick(void)
{
}

static inline void main_looks_apply_status(void)
{
}
#endif

#endif

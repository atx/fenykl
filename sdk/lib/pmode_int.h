/* Picture Mode entries, shared by pmode_em10ii.c (rows, setter, tone, task) and
   pmode_rule_em10ii.c (mode rule, value check, SCP cells, Live Control and live-view icons). */
#ifndef _FENYKL_PMODE_INT_H
#define _FENYKL_PMODE_INT_H

#include <pmode.h>

#define FPM_ID 0x6Fu		/* setting 0x6F, Picture Mode */
#define FPM_STOCK 23u		/* stock values */
#define FPM_LV_CASES 0x1Cu	/* words of the Live Control icon jump table */
#define FPM_KIND_INLINE 5u	/* title {u16 kind 5, u16 lang 0, u32 ASCII text} */
#define FPM_FNV_BASIS 0x811C9DC5u
#define FPM_FNV_PRIME 0x01000193u

#define FPM_N(a) (sizeof(a) / sizeof((a)[0]))

#define FPM_EAGAIN (-10)	/* not ready (sections, live view, settings, lookups): try again */
#define FPM_ESTOCK (-11)	/* a stock word differs from v1.4: nothing (left) written */

/* The declared entries, in link order. */
extern const struct fenykl_pmode fenykl_pmodes_start[], fenykl_pmodes_end[];

struct fpm_expect {
	uint32_t addr, value;
};

/* Stores to in the word at a if it holds from (a slot swap): true if it reads back as to. */
bool fpm_cas(uint32_t a, uint32_t from, uint32_t to);
/* All words hold their values; each mismatch logged under what. */
bool fpm_expect_words(const char *what, const struct fpm_expect *e, unsigned int n);
/* The object the firmware lookup finds for 0x6F in a bucket of {u32 object, u32 next} nodes: the
   first whose u16 +0 is 0x6F (an object not in DRAM is skipped). 0 if the bucket is empty (not
   built yet), 1 if it has none or a node is not in DRAM. */
uint32_t fpm_bucket_find(uint32_t bucket);
/* FNV-1a of the n bytes at a. */
uint32_t fpm_fnv(uint32_t a, uint32_t n);

/* The mode rule of 0x6F and its value check (pmode_rule_em10ii.c): record, data and per-id check
   words are stock. 0, FPM_EAGAIN (hash not built) or FPM_ESTOCK (logged). */
int fpm_rule_check(void);
/* Copies the rule with {e[i]->value, Natural's target} for each of the n entries (value order) in
   each remap, repoints it and chains the value check of 0x6F. 0 or FPM_ESTOCK (rolled back). */
int fpm_rule_install(const struct fenykl_pmode *const *e, unsigned int n);
/* Back to the stock words; a word that does not hold ours is left (logged). */
void fpm_rule_remove(void);

/* The SCP Picture Mode item's cells (the icon's stock icons, the entry's title), the Live Control
   icon's jump-table words of the n entries and the live-view indicator's icon callback. */
int fpm_scp_check(void);
int fpm_scp_install(const struct fenykl_pmode *const *e, unsigned int n);
void fpm_scp_remove(void);

/* The library task's steps, called directly by the simulator test. */
/* Checks the declared entries: 0 or FENYKL_PMODE_EARG (logged, nothing will be installed). */
int fpm_open(void);
/* One install attempt of the declared entries: 0, FPM_EAGAIN, FPM_ESTOCK (nothing left
   written; retry), FENYKL_PMODE_EARG (refused for the boot), FENYKL_PMODE_EBUSY (installed). */
int fpm_install(void);
/* Every 100 ms once installed: state, drift, tone curve, the hidden option, on_change. */
void fpm_tick(void);
/* One task period: install attempts with the ESTOCK retries, then fpm_tick. */
void fpm_step(void);

#endif

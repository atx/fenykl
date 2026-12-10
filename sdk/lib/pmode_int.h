/* Picture Mode entries, shared by pmode_em10ii.c (rows, setter, task) and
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

#define FPM_LOG_LINE 96u	/* characters of an fpm_log_id line */

/*
 * One log line, formatted now and copied (fenykl_log_text): an added entry's id may live outside
 * the plugin image, where the log's %s prints only its address (docs/logging.md 3). fmt: one %s
 * for id (NULL "?", at most FENYKL_PMODE_ID_MAX characters) and %u %d %x (a width zero-pads) for
 * the args in order; a fourth number prints 0. No %%; a trailing % ends the line.
 */
void fpm_log_id(unsigned int level, const char *fmt, const char *id, uint32_t a0, uint32_t a1,
		uint32_t a2);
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
/* The Live Control icon switch's code (pointer, bound), only if one of the n entries is past its
   stock bound: 0 or FPM_ESTOCK (logged). */
int fpm_lc_check(const struct fenykl_pmode *const *e, unsigned int n);
int fpm_scp_install(const struct fenykl_pmode *const *e, unsigned int n);
void fpm_scp_remove(void);

/* Sub-settings of `.subs` entries (pmode_subs_em10ii.c). */
/* At the install's end, the setter word in and no delivery possible: the rows from cfg, a slot per
   `.subs` entry of the n entries (value order, id hashes hash), the points, then the boot rule
   with cur, the entry delivered so far (NULL before the start delivery). With n = 0 the boot rule
   only. Nothing if cfg is not loaded. */
void fpm_subs_install(const struct fenykl_pmode *const *l, const uint32_t *hash, unsigned int n,
		      const struct fenykl_pmode *cur);
/* Right after a delivery's on_change calls, e the delivered entry (NULL: a stock mode): Natural's
   stores to e's row; sync (library task): the per-mode sync as Natural if 0x6F reads Natural or
   a `.subs` entry. Writes skipped inside a stock mode change or not holding leave the stores
   stale; a call with the same e (the tick's retry) writes the row again. With the points out
   the row is always Natural's. */
void fpm_subs_swap(const struct fenykl_pmode *e, bool sync);
/* A write did not hold (a swap's or the boot rule's): the tick's retry is due. */
bool fpm_subs_stale(void);
/* Every tick: edits into the holder's row, rows and holder into cfg. */
void fpm_subs_tick(void);
void fpm_subs_stats(struct fenykl_pmode_stats *st);

/* The library task's steps, called directly by the simulator test. */
/* Closes the adds and checks the declared entries: 0 or FENYKL_PMODE_EARG (logged, nothing will
   be installed). */
int fpm_open(void);
/* One install attempt of the declared and added entries: 0, FPM_EAGAIN, FPM_ESTOCK (nothing left
   written; retry), FENYKL_PMODE_EARG (refused for the boot), FENYKL_PMODE_EBUSY (installed). */
int fpm_install(void);
/* Every 100 ms once installed: state, drift, the hidden option, on_change (with entries); the
   sub-settings' retry and tick (also with none). */
void fpm_tick(void);
/* One task period: install attempts with the ESTOCK retries, then fpm_tick. */
void fpm_step(void);

#endif

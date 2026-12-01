/*
 * Picture Mode entries (sdk/docs/pmode.md): plugin Picture Modes at the end of the camera's stock
 * Picture Mode list, each with its own API value, title, borrowed stock icon and optional tone
 * curve. Modules declare entries at file scope (FENYKL_PMODE); the plugin calls fenykl_pmode_start
 * once and the library's task installs and tracks them. Stock props are stored (those of Natural),
 * so a camera without the plugin boots into Natural. Built for bodies with the pmode capability, linked only into plugins whose
 * plugin.toml has a [capabilities.pmode] table.
 */
#ifndef _FENYKL_PMODE_H
#define _FENYKL_PMODE_H

#include <stdbool.h>
#include <stdint.h>
#include <fenykl.h>
#include "log.h"

/* API values of entries: the holes of the stock enum. */
#define FENYKL_PMODE_HOLE_MIN 0x16u
#define FENYKL_PMODE_HOLE_MAX 0x18u
#define FENYKL_PMODE_MAX 3u		/* entries: one per hole */

#define FENYKL_PMODE_ID_MAX 23u		/* characters of an id */
#define FENYKL_PMODE_TITLE_MAX 15u	/* characters of a title */
#define FENYKL_PMODE_TONE_N 256u	/* entries of a tone curve */
#define FENYKL_PMODE_TONE_MAX 0x3FFu	/* the largest tone value */

/* Stock Picture Modes whose icons an entry borrows (SCP cell and strip, live-view indicator). */
enum fenykl_pmode_icon {
	FENYKL_PMODE_ICON_NATURAL,	/* the default */
	FENYKL_PMODE_ICON_VIVID,
	FENYKL_PMODE_ICON_MUTED,
	FENYKL_PMODE_ICON_PORTRAIT,
	FENYKL_PMODE_ICON_MONOTONE,
	FENYKL_PMODE_ICON_CUSTOM,
	FENYKL_PMODE_ICON_IENHANCE,
	FENYKL_PMODE_ICONS,
};

struct fenykl_pmode;

/*
 * The current entry changed from old to new (NULL: a stock mode). Called once per change: old's
 * on_change, then new's if it is another function. old is always the previous call's new (NULL
 * before the first). On a Picture Mode set on CPU0 it runs in the firmware task that sets (the GUI
 * task for the menu and the SCP, from the static analysis), before the stock member write: no
 * sleeping, no file I/O, short; current() still returns old during the call. Every other change
 * (the start entry at the install's end, a set on another core, props written past the setting
 * layer) runs in the library task "FYKPM". on_change must not set Picture Mode (setting 0x6F).
 */
typedef void (*fenykl_pmode_change_fn)(const struct fenykl_pmode *old,
				       const struct fenykl_pmode *new);

struct fenykl_pmode {
	const char *id;		/* stable identity, persisted (as a hash); ASCII, 1..ID_MAX */
	const char *title;	/* menu row and SCP strip; ASCII, 1..TITLE_MAX */
	/* Y tone curve while the entry is current: FENYKL_PMODE_TONE_N output values 0..0x3FF for
	   the inputs 0..255 (input i stands for i / 255 of full scale), the format of the stock
	   tables; NULL: Natural's curve */
	const uint16_t *tone;
	fenykl_pmode_change_fn on_change;	/* optional */
	uint8_t value;		/* API value, FENYKL_PMODE_HOLE_MIN..MAX */
	uint8_t icon;		/* enum fenykl_pmode_icon */
};
/* the linker script's entry count check (sdk/arch/em10ii/link.ld) */
_Static_assert(sizeof(struct fenykl_pmode) == 20, "struct fenykl_pmode is 20 bytes");

#define __FENYKL_PMODE_SECTION \
	__attribute__((section(".fenykl_pmode"), used, aligned(4), no_reorder))

/*
 * Declaration at file scope: `const struct fenykl_pmode sym` in .fenykl_pmode (prefix `static` for
 * a file-local entry). Trailing arguments are extra designated initializers, e.g.
 * `.icon = FENYKL_PMODE_ICON_VIVID, .tone = curve, .on_change = fn`.
 */
#define FENYKL_PMODE(sym, nm, ttl, val, ...)						\
	const struct fenykl_pmode sym __FENYKL_PMODE_SECTION = {			\
		.id = (nm), .title = (ttl), .value = (val) __VA_OPT__(, ) __VA_ARGS__ };	\
	_Static_assert(sizeof(nm) >= 2u && sizeof(nm) <= FENYKL_PMODE_ID_MAX + 1u,	\
		       "pmode id empty or too long: " nm);				\
	_Static_assert(sizeof(ttl) >= 2u && sizeof(ttl) <= FENYKL_PMODE_TITLE_MAX + 1u,	\
		       "pmode title empty or too long: " nm);				\
	_Static_assert((val) >= FENYKL_PMODE_HOLE_MIN && (val) <= FENYKL_PMODE_HOLE_MAX,	\
		       "pmode value outside the holes: " nm)

#define FENYKL_PMODE_EARG (-1)		/* a bad entry: id, title, value, icon, tone value, a
					   duplicate value or id */
#define FENYKL_PMODE_EBUSY (-3)		/* a second start */
#define FENYKL_PMODE_ETASK (-4)		/* the library task could not be created */

/* Module "pmode": install, errors, every Picture Mode set, tone patch on/off. */
extern struct fenykl_log_module fenykl_pmode_log;

/*
 * Checks the declared entries and creates the library task "FYKPM" (priority FENYKL_LIB_TASK_PRIO,
 * 4 KiB stack), which installs the entries once live view is up and the boot has built what the
 * install checks, then tracks them every 100 ms. Plugin task, once, after fenykl_cfg_init. 0,
 * FENYKL_PMODE_EARG (a bad declared entry: nothing will be installed), _EBUSY or _ETASK. A failed
 * install is logged once; current() then stays NULL and the camera stock.
 */
int fenykl_pmode_start(void) FENYKL_CPU0_ONLY("fenykl_pmode_start");
/*
 * The entry that is the current Picture Mode, NULL if a stock mode is (or nothing is installed).
 * Any task or core, any time: three uncached word reads (on another core, compare the pointer
 * only). A set shows at once; props written past the setting layer show at the next tick.
 */
const struct fenykl_pmode *fenykl_pmode_current(void);

struct fenykl_pmode_stats {
	uint32_t calls;		/* setter calls (Picture Mode sets) */
	uint32_t other_core;	/* ... of them not on CPU0 */
	uint32_t foreign;	/* ... with a row outside the lists (not expected) */
	uint32_t drift;		/* times the props left Natural's with no setter call while ours */
	uint32_t changes;	/* on_change deliveries */
	unsigned int n;		/* entries installed, 0 before */
	const struct fenykl_pmode *current;	/* fenykl_pmode_current() */
	bool tone_on;		/* an entry's tone curve is in the table */
	bool failed;		/* the install was refused for the boot */
};

void fenykl_pmode_get_stats(struct fenykl_pmode_stats *st);
/* Logs the stats (info). */
void fenykl_pmode_status(void);

#endif

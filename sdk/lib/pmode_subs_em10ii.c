/*
 * Sub-settings of Picture Mode entries on the E-M10 II (sdk/docs/pmode.md 3, 4): an entry with
 * `.subs` borrows Natural's stored Contrast, Sharpness, Saturation and Gradation (settings 0x78,
 * 0x79, 0x7A, 0x139) and keeps its own values. Natural's stores are the edit buffer of whichever
 * row holds them (`holder`: 0 Natural's own values, 1 + k the cfg slot k of an entry); a delivery
 * of another entry saves the stores into the holder's row and writes the new row into them,
 * through the setting layer (sel 2), with the stores' own after-set hooks muted. In the setter
 * the swap only writes the stores: the after-set hook of 0x6F runs after the member write and
 * syncs. In the library task it syncs itself (once) when 0x6F reads Natural or a `.subs` entry.
 * A stock mode change (the mode dial) drops every setting write until its end: a swap inside it
 * writes nothing while the change's lock byte is set (a write the change still drops does not read
 * back), leaves the stores stale (no row reads them) and the library task writes the holder's row
 * again each tick until it holds.
 *
 * Patch points (each checked as stock first, rolled back on any refusal): config 3's RIGHT list
 * (pointer, count) -> a copy with one record per `.subs` entry opening Natural's page, live only
 * for the holder's row; the after-set hooks of Natural's five stores (count an edit; with a
 * `.subs` entry current, the per-mode sync as Natural); the detail SCP actuator's factory (its
 * cells' ids and the per-object re-latch wrap); the full SCP's Sharpness and Contrast cells; the
 * after-set hook of 0x6F last (a `.subs` entry current: the sync as Natural instead of the sync of
 * its value, whose default case zeroes the currents). The wrappers decide "current" on the
 * setting layer's read of 0x6F, not on fenykl_pmode_current(), which follows props written past
 * the setter only at the next tick.
 *
 * Persistence: hidden cfg options, slot k = {id hash, four packed values}, Natural's own values
 * while an entry holds the stores and the holder's id hash. The library task writes them; the boot
 * rule trusts them whenever the holder says an entry held the stores (a relay cut leaves the
 * stores at the last soft power-off).
 */
#include <body.h>
#include <cfg.h>
#include "pmode_int.h"

#define FPSUB_SLOTS FENYKL_PMODE_MAX
#define FPSUB_ROWS (1u + FPSUB_SLOTS)	/* 0 Natural's own, 1 + slot k */
#define FPSUB_N 4u			/* contrast, sharpness, saturation, gradation */
#define FPSUB_BANK 0u
#define FPSUB_SEL 2u			/* the setting layer */
#define FPSUB_NATURAL 1u		/* API value of Natural */
#define FPSUB_BIAS 5			/* packed digit = value + 5 */
#define FPSUB_PACK_MIN (-5)
#define FPSUB_PACK_MAX 4
#define FPSUB_DEFAULTS 5556		/* 0 / 0 / 0 / Normal */
#define FPSUB_HASH_MAX 0x7FFFFFFF
#define FPSUB_TRIES_LOUD 50u		/* retries (ticks, 5 s) before a stale row is logged E */
#define FPSUB_STORE_OFF (-2)		/* stats.subs: cfg not loaded at the install */

#define FPSUB_RIGHT_N 0x15u		/* stock RIGHT records of config 3 */
#define FPSUB_RIGHT_WORDS 6u
#define FPSUB_RIGHT_NATURAL 2u		/* the record of value 1 */
#define FPSUB_RIGHT_GROUP 0xEu
#define FPSUB_RIGHT_TARGET 4u		/* group 0xE id 4: Natural's page */
#define FPSUB_RIGHT_NONE 0xFFFFu	/* a value no list row has */

#define FPSUB_ACT_VTABLE 0x60D37F84u	/* the detail SCP actuator */
#define FPSUB_ACT_KIND 0x38u		/* u32 init mode, 0 detail */
#define FPSUB_ACT_IDS 0x68u		/* u16 ids of the cells Sharpness, Contrast, Saturation, Gradation */
#define FPSUB_ACT_COUNT 0x90u		/* u8 cursor cells, 0x22 */
#define FPSUB_ACT_CELLS 0x22u
#define FPSUB_ACT_ADJ 0x94u		/* member pointer {adj, fn}: the re-latch */
#define FPSUB_ACT_FN 0x98u
#define FPSUB_ACT_RELATCH 0x609F61EDu
#define FPSUB_ACT_NONE 0x7D0u		/* the re-latch's id for a value it does not know */
#define FPSUB_ADJ 0xFFFFFFFFu
#define FPSUB_CURSOR_KIND 0x5B8u	/* u16 viewer: the cursor cell kind */
#define FPSUB_CELL_VALUES 5u
#define FPSUB_CELL_TABLES_BYTES 0xA0u
#define FPSUB_CELL_TABLES_FNV 0xB9B88AA5u

/* Natural's stores and the detail SCP's cells, in FPSUB_N order */
static const uint16_t fpsub_store[FPSUB_N] = { 0x78, 0x79, 0x7A, 0x139 };
static const uint16_t fpsub_act_id[FPSUB_N] = { 0x79, 0x78, 0x7A, 0x139 };	/* +0x68 order */
static const int8_t fpsub_min[FPSUB_N] = { -2, -2, -2, 0 };
static const int8_t fpsub_max[FPSUB_N] = { 2, 2, 2, 3 };
static const int8_t fpsub_defaults[FPSUB_N] = { 0, 0, 0, 1 };

/* The full SCP's Sharpness and Contrast cells: viewer offset, current setting, image, cursor kind,
   u8 and u16 table. */
static const struct {
	uint32_t cell, setting, image, kind, tab8, tab16;
} fpsub_cell_def[2] = {
	{ 0x6E0u, 7u, 0x8EDu, 0xEu, FW_SCP_SUB_CELL_TABLES + 0x28u, FW_SCP_SUB_CELL_TABLES },
	{ 0x6F0u, 8u, 0x8EEu, 0xFu, FW_SCP_SUB_CELL_TABLES + 0x78u, FW_SCP_SUB_CELL_TABLES + 0x50u },
};

struct fpsub_shared {
	uint32_t right[FPSUB_RIGHT_N + FENYKL_PMODE_MAX][FPSUB_RIGHT_WORDS];
};

struct fpsub_state {
	uint32_t id[FPSUB_SLOTS];		/* cfg slot -> entry id hash, 0 free */
	int8_t row[FPSUB_ROWS][FPSUB_N];
	uint8_t value[FENYKL_PMODE_MAX];	/* library slot (value order) -> API value */
	uint8_t row_of[FENYKL_PMODE_MAX];	/* ... -> row, 0: no `.subs` (Natural's) */
	const struct fenykl_pmode *ent[FENYKL_PMODE_MAX];
	unsigned int n;
	uint8_t right_row[FENYKL_PMODE_MAX];	/* RIGHT record past the stock ones -> row, */
	uint8_t right_value[FENYKL_PMODE_MAX];	/* ... -> the entry's API value */
	unsigned int nright;
	unsigned int holder;			/* the row the stores hold */
	bool stale;				/* a write did not hold: the stores hold no row */
	uint32_t stale_id;			/* ... the id of an entry whose values they may hold */
	unsigned int tries;			/* writes again since */
	volatile uint32_t seq;			/* odd while a swap writes the stores */
	volatile uint32_t edits;		/* unmuted hook calls, +1 per held row write */
	uint32_t tracked;			/* edits when the holder's row was last read */
	bool in;				/* the points are in */
	bool active;				/* the boot rule ran: rows are tracked and persisted */
	volatile bool muted;
	int8_t status;				/* stats.subs */
	unsigned int points;			/* points installed, in install order */
	uint32_t swaps, max_us, wrap_refused;
};

static FENYKL_SHARED struct fpsub_shared fpsub_sh;
static struct fpsub_state fpsub;

/* Hidden options (no settings row). */
FENYKL_CFG_INT(fpsub_holder_v, "pmode.sub.holder", NULL, NULL, 0, 0, FPSUB_HASH_MAX, 1);
FENYKL_CFG_INT(fpsub_nat_v, "pmode.sub.nat", NULL, NULL, FPSUB_DEFAULTS, 0, 9999, 1);

#define FPSUB_SLOT_OPTS(k)									\
	FENYKL_CFG_INT(fpsub_id##k, "pmode.sub" #k ".id", NULL, NULL, 0, 0, FPSUB_HASH_MAX, 1);	\
	FENYKL_CFG_INT(fpsub_v##k, "pmode.sub" #k ".v", NULL, NULL, FPSUB_DEFAULTS, 0, 9999, 1)

FPSUB_SLOT_OPTS(0);
FPSUB_SLOT_OPTS(1);
FPSUB_SLOT_OPTS(2);
FPSUB_SLOT_OPTS(3);
FPSUB_SLOT_OPTS(4);
FPSUB_SLOT_OPTS(5);
FPSUB_SLOT_OPTS(6);
FPSUB_SLOT_OPTS(7);
FPSUB_SLOT_OPTS(8);
FPSUB_SLOT_OPTS(9);
FPSUB_SLOT_OPTS(10);
FPSUB_SLOT_OPTS(11);
FPSUB_SLOT_OPTS(12);

static const struct fenykl_cfg_opt *const fpsub_id_opt[FPSUB_SLOTS] = {
	&fenykl_cfg_fpsub_id0, &fenykl_cfg_fpsub_id1, &fenykl_cfg_fpsub_id2,
	&fenykl_cfg_fpsub_id3, &fenykl_cfg_fpsub_id4, &fenykl_cfg_fpsub_id5,
	&fenykl_cfg_fpsub_id6, &fenykl_cfg_fpsub_id7, &fenykl_cfg_fpsub_id8,
	&fenykl_cfg_fpsub_id9, &fenykl_cfg_fpsub_id10, &fenykl_cfg_fpsub_id11,
	&fenykl_cfg_fpsub_id12,
};

/* Row r's option: Natural's for 0, slot r - 1's else. */
static const struct fenykl_cfg_opt *const fpsub_v_opt[FPSUB_ROWS] = {
	&fenykl_cfg_fpsub_nat_v,
	&fenykl_cfg_fpsub_v0, &fenykl_cfg_fpsub_v1, &fenykl_cfg_fpsub_v2,
	&fenykl_cfg_fpsub_v3, &fenykl_cfg_fpsub_v4, &fenykl_cfg_fpsub_v5,
	&fenykl_cfg_fpsub_v6, &fenykl_cfg_fpsub_v7, &fenykl_cfg_fpsub_v8,
	&fenykl_cfg_fpsub_v9, &fenykl_cfg_fpsub_v10, &fenykl_cfg_fpsub_v11,
	&fenykl_cfg_fpsub_v12,
};

static volatile struct fpsub_shared *fpsub_shared(void)
{
	return FENYKL_SHARED_PTR(fpsub_sh);
}

/* --- rows --- */

static int32_t fpsub_pack(const int8_t *r)
{
	int32_t v = 0;

	for (unsigned int i = 0; i < FPSUB_N; i++)
		v = 10 * v + r[i] + FPSUB_BIAS;
	return v;
}

/* Four digits, each a stock value + 5: false (r untouched) if one is not. */
static bool fpsub_unpack(int32_t v, int8_t *r)
{
	int8_t t[FPSUB_N];

	for (unsigned int i = FPSUB_N; i-- > 0; v /= 10) {
		t[i] = (int8_t)(v % 10 - FPSUB_BIAS);
		if (t[i] < fpsub_min[i] || t[i] > fpsub_max[i])
			return false;
	}
	for (unsigned int i = 0; i < FPSUB_N; i++)
		r[i] = t[i];
	return true;
}

static void fpsub_set_defaults(int8_t *r)
{
	for (unsigned int i = 0; i < FPSUB_N; i++)
		r[i] = fpsub_defaults[i];
}

static int32_t fpsub_get(unsigned int i)
{
	return (int32_t)fw_setting_get_sel(fpsub_store[i], FPSUB_BANK, FPSUB_SEL);
}

/* The stores into r; a value the packing cannot hold leaves its field (logged). */
static void fpsub_read(int8_t *r)
{
	for (unsigned int i = 0; i < FPSUB_N; i++) {
		int32_t v = fpsub_get(i);

		if (v >= FPSUB_PACK_MIN && v <= FPSUB_PACK_MAX) {
			r[i] = (int8_t)v;
			continue;
		}
		fenykl_log_err(&fenykl_pmode_log, "sub-settings: store %x reads %d", fpsub_store[i], v);
	}
}

/* Only the values that differ, each read back: false if one does not hold (logged if log). While a
   stock mode change runs none is written (false): it would be dropped. */
static bool fpsub_write(const int8_t *r, bool log)
{
	bool held = true;

	for (unsigned int i = 0; i < FPSUB_N; i++) {
		int32_t now = fpsub_get(i);

		if (now == r[i])
			continue;
		if (fbody_usrset_locked()) {
			if (log)
				fenykl_log_info(&fenykl_pmode_log,
						"sub-settings: mode change, store %x not written",
						fpsub_store[i]);
			return false;
		}
		fw_setting_set_sel(fpsub_store[i], (uint32_t)(int32_t)r[i], FPSUB_BANK, FPSUB_SEL);
		now = fpsub_get(i);
		if (now == r[i])
			continue;
		held = false;
		if (log)
			fenykl_log_err(&fenykl_pmode_log, "sub-settings: store %x holds %d after %d",
				       fpsub_store[i], now, r[i]);
	}
	return held;
}

/* The row of entry e (0: NULL, or an entry without `.subs` or slot). */
static unsigned int fpsub_row_of(const struct fenykl_pmode *e)
{
	for (unsigned int k = 0; e && k < fpsub.n; k++)
		if (fpsub.ent[k] == e)
			return fpsub.row_of[k];
	return 0;
}

/* The row of the entry with API value v while the points are in, 0 else. */
static unsigned int fpsub_row_of_value(uint32_t v)
{
	for (unsigned int k = 0; fpsub.in && k < fpsub.n; k++)
		if (fpsub.value[k] == v)
			return fpsub.row_of[k];
	return 0;
}

static uint32_t fpsub_pmode(void)
{
	return fw_setting_get_sel(FPM_ID, FPSUB_BANK, FPSUB_SEL);
}

/* A `.subs` entry is current as the setting layer reads 0x6F (and the points are in). */
static bool fpsub_current(void)
{
	return fpsub_row_of_value(fpsub_pmode()) != 0;
}

/* RIGHT opens Natural's page only on the holder's row. */
static void fpsub_right(unsigned int holder)
{
	volatile struct fpsub_shared *s = fpsub_shared();

	s->right[FPSUB_RIGHT_NATURAL][1] = holder ? FPSUB_RIGHT_NONE : FPSUB_NATURAL;
	for (unsigned int j = 0; j < fpsub.nright; j++)
		s->right[FPSUB_RIGHT_N + j][1] = fpsub.right_row[j] == holder ?
						 fpsub.right_value[j] : FPSUB_RIGHT_NONE;
}

/* --- the swap --- */

void fpm_subs_swap(const struct fenykl_pmode *e, bool sync)
{
	unsigned int to = fpsub.in ? fpsub_row_of(e) : 0, from = fpsub.holder;
	bool again = to == from, held;
	uint32_t t0, us;

	if (again && !fpsub.stale)
		return;
	t0 = FENYKL_TIMER_NOW();
	fpsub.seq++;
	if (!fpsub.stale)
		fpsub_read(fpsub.row[from]);
	fpsub.muted = true;
	held = fpsub_write(fpsub.row[to], !again);
	fpsub.muted = false;
	if (held)
		fpsub.edits++;	/* the tick reads the new holder's row */
	fpsub.holder = to;
	fpsub.stale = !held;
	if (!held && from)
		fpsub.stale_id = fpsub.id[from - 1u];
	fpsub.seq++;
	if (fpsub.in)
		fpsub_right(to);
	if (sync && held) {
		uint32_t v = fpsub_pmode();

		if (v == FPSUB_NATURAL || fpsub_row_of_value(v))
			fw_pmode_sync(FPSUB_BANK, FPSUB_NATURAL);
	}
	us = FENYKL_TIMER_ELAPSED(t0, FENYKL_TIMER_NOW());
	if (again) {
		fpsub.tries++;
		if (held)
			fenykl_log_info(&fenykl_pmode_log, "sub-settings: row %u held after %u tries",
					to, fpsub.tries);
		else if (fpsub.tries == FPSUB_TRIES_LOUD)
			fenykl_log_err(&fenykl_pmode_log, "sub-settings: row %u not held after %u tries",
				       to, fpsub.tries);
		return;
	}
	fpsub.tries = 0;
	fpsub.swaps++;
	if (us > fpsub.max_us)
		fpsub.max_us = us;
	fenykl_log_info(&fenykl_pmode_log, "sub-settings: row %u -> %u, %u us%s", from, to, us,
			held ? "" : ", not held");
}

bool fpm_subs_stale(void)
{
	return fpsub.stale;
}

/* --- wrappers (firmware tasks) --- */

/* 0x6F +0x18, after the member write of every set of 0x6F. */
static int fpsub_sync_hook(void *self)
{
	if (FENYKL_CORE_ID() != 0 || !fpsub_current())
		return fw_orig_pmode_sync_hook(self);
	fw_pmode_sync(FPSUB_BANK, FPSUB_NATURAL);
	fw_rec_mode_notify();
	return 0;
}
FENYKL_CALLBACK(setting_after_set, fpsub_sync_hook);

/* +0x18 of Natural's five stores (one stock hook). */
static int fpsub_store_hook(void *self)
{
	if (FENYKL_CORE_ID() != 0)
		return fw_orig_pmode_store_contrast(self);
	if (fpsub.muted)
		return 0;
	fpsub.edits++;
	if (!fpsub_current())
		return fw_orig_pmode_store_contrast(self);
	fw_pmode_sync(FPSUB_BANK, FPSUB_NATURAL);
	return 0;
}
FENYKL_CALLBACK(setting_after_set, fpsub_store_hook);

/* The sub-setting cells' ids that read 2000 become Natural's. */
static void fpsub_act_fix(uint32_t a)
{
	for (unsigned int i = 0; i < FPSUB_N; i++)
		if (fenykl_rd16(a + FPSUB_ACT_IDS + 2u * i) == FPSUB_ACT_NONE)
			fenykl_wr16(a + FPSUB_ACT_IDS + 2u * i, fpsub_act_id[i]);
}

/* The detail SCP actuator's re-latch: the stock one, then the rewrite for a `.subs` entry. */
static void fpsub_relatch(void *obj)
{
	fw_call_gui_obj_method(FPSUB_ACT_RELATCH, obj);
	if (FENYKL_CORE_ID() == 0 && fpsub_current())
		fpsub_act_fix((uint32_t)obj);
}
FENYKL_CALLBACK(gui_obj_method, fpsub_relatch);

/* Wraps only an object with the five stock words of the detail SCP's init: true if it did. */
static bool fpsub_act_wrap(uint32_t a)
{
	const uint32_t w[5] = {
		fenykl_rd32(a), fenykl_rd32(a + FPSUB_ACT_KIND), fenykl_rd8(a + FPSUB_ACT_COUNT),
		fenykl_rd32(a + FPSUB_ACT_ADJ), fenykl_rd32(a + FPSUB_ACT_FN),
	};

	if (w[0] == FPSUB_ACT_VTABLE && !w[1] && w[2] == FPSUB_ACT_CELLS && w[3] == FPSUB_ADJ &&
	    w[4] == FPSUB_ACT_RELATCH) {
		fenykl_wr32(a + FPSUB_ACT_FN, FENYKL_CB(gui_obj_method, fpsub_relatch));
		return true;
	}
	if (!fpsub.wrap_refused++)
		fenykl_log_warn(&fenykl_pmode_log, "sub-settings: actuator %08x not wrapped: %08x "
				"%08x %x", a, w[0], w[1], w[2]);
	return false;
}

static void *fpsub_factory(void *param)
{
	void *obj = fw_orig_scp_actuator_factory(param);
	uint32_t a = (uint32_t)obj;

	if (!obj || FENYKL_CORE_ID() != 0)
		return obj;
	if (fpsub_act_wrap(a) && fpsub_current())
		fpsub_act_fix(a);
	return obj;
}
FENYKL_CALLBACK(actuator_factory, fpsub_factory);

/* The first {s32 value, u32 x} of the table whose value is v. */
static bool fpsub_lookup(uint32_t tab, int32_t v, uint32_t *out)
{
	for (unsigned int i = 0; i < FPSUB_CELL_VALUES; i++) {
		if ((int32_t)fenykl_rd32(tab + 8u * i) != v)
			continue;
		*out = fenykl_rd32(tab + 8u * i + 4u);
		return true;
	}
	return false;
}

/* A blank cell filled for a `.subs` entry as the stock body fills it for Natural. */
static void fpsub_cell(void *viewer, unsigned int k)
{
	uint32_t v = (uint32_t)viewer, cell = v + fpsub_cell_def[k].cell, out;
	int32_t value;

	if (FENYKL_CORE_ID() != 0 || fenykl_rd8(cell + 3u) || !fpsub_current())
		return;
	value = (int32_t)fw_setting_get_sel(fpsub_cell_def[k].setting, FPSUB_BANK, FPSUB_SEL);
	fenykl_wr16(cell, fpsub_cell_def[k].image);
	if (fpsub_lookup(fpsub_cell_def[k].tab8, value, &out))
		fenykl_wr8(cell + 4u, out);
	if (fpsub_lookup(fpsub_cell_def[k].tab16, value, &out))
		fenykl_wr16(cell + 6u, out);
	fenykl_wr8(cell + 3u, fenykl_rd16(v + FPSUB_CURSOR_KIND) == fpsub_cell_def[k].kind ? 2u : 1u);
}

static void fpsub_cell_sharpness(void *viewer)
{
	fw_orig_pmode_scp_sharpness(viewer);
	fpsub_cell(viewer, 0);
}
FENYKL_CALLBACK(gui_obj_method, fpsub_cell_sharpness);

static void fpsub_cell_contrast(void *viewer)
{
	fw_orig_pmode_scp_contrast(viewer);
	fpsub_cell(viewer, 1);
}
FENYKL_CALLBACK(gui_obj_method, fpsub_cell_contrast);

/* --- points --- */

struct fpsub_slot {
	struct fenykl_slot *slot;
	uint32_t fn;
};

enum { FPSUB_P_RIGHT, FPSUB_P_COUNT, FPSUB_P_SLOTS };
#define FPSUB_NSLOTS 9u
#define FPSUB_NPOINTS (FPSUB_P_SLOTS + FPSUB_NSLOTS)

#define FPSUB_STORE_CB FENYKL_CB(setting_after_set, fpsub_store_hook)

/* The slots in install order: factory, cells, stores, 0x6F's hook last. */
static const struct fpsub_slot fpsub_slot[FPSUB_NSLOTS] = {
	{ &fenykl_slot_scp_actuator_factory, FENYKL_CB(actuator_factory, fpsub_factory) },
	{ &fenykl_slot_pmode_scp_sharpness, FENYKL_CB(gui_obj_method, fpsub_cell_sharpness) },
	{ &fenykl_slot_pmode_scp_contrast, FENYKL_CB(gui_obj_method, fpsub_cell_contrast) },
	{ &fenykl_slot_pmode_store_contrast, FPSUB_STORE_CB },
	{ &fenykl_slot_pmode_store_sharpness, FPSUB_STORE_CB },
	{ &fenykl_slot_pmode_store_saturation, FPSUB_STORE_CB },
	{ &fenykl_slot_pmode_store_gradation, FPSUB_STORE_CB },
	{ &fenykl_slot_pmode_store_hidden, FPSUB_STORE_CB },
	{ &fenykl_slot_pmode_sync_hook, FENYKL_CB(setting_after_set, fpsub_sync_hook) },
};

/* Point i's address, stock value and ours. */
static void fpsub_point(unsigned int i, uint32_t *addr, uint32_t *stock, uint32_t *ours)
{
	const struct fpsub_slot *sl;

	if (i == FPSUB_P_RIGHT) {
		*addr = FW_PMODE_CONFIG + 20u;
		*stock = FW_PMODE_RIGHT_RECORDS;
		*ours = (uint32_t)fpsub_shared()->right;
		return;
	}
	if (i == FPSUB_P_COUNT) {
		*addr = FW_PMODE_CONFIG + 24u;
		*stock = FPSUB_RIGHT_N;
		*ours = FPSUB_RIGHT_N + fpsub.nright;
		return;
	}
	sl = &fpsub_slot[i - FPSUB_P_SLOTS];
	*addr = sl->slot->address;
	*stock = sl->slot->expected;
	*ours = sl->fn;
}

/* Every point stock, the cells' adj words, the cell tables: each failure logged. */
static bool fpsub_check(void)
{
	const struct fpm_expect adj[] = {
		{ fenykl_slot_pmode_scp_sharpness.address - 4u, FPSUB_ADJ },
		{ fenykl_slot_pmode_scp_contrast.address - 4u, FPSUB_ADJ },
	};
	bool ok = fpm_expect_words("sub-settings cells", adj, FPM_N(adj));
	uint32_t h = fpm_fnv(FW_SCP_SUB_CELL_TABLES, FPSUB_CELL_TABLES_BYTES);

	for (unsigned int i = 0; i < FPSUB_NPOINTS; i++) {
		uint32_t a, stock, ours;

		fpsub_point(i, &a, &stock, &ours);
		if (fenykl_rd32(a) == stock)
			continue;
		fenykl_log_err(&fenykl_pmode_log, "sub-settings: %08x holds %08x, want %08x", a,
			       fenykl_rd32(a), stock);
		ok = false;
	}
	if (h == FPSUB_CELL_TABLES_FNV)
		return ok;
	fenykl_log_err(&fenykl_pmode_log, "sub-settings cell tables: FNV %08x, image %08x", h,
		       FPSUB_CELL_TABLES_FNV);
	return false;
}

/* Back to the stock words, last installed first; a word that does not hold ours is left. */
static void fpsub_unwind(void)
{
	while (fpsub.points) {
		unsigned int i = --fpsub.points;
		uint32_t a, stock, ours;
		bool ok;

		fpsub_point(i, &a, &stock, &ours);
		ok = i >= FPSUB_P_SLOTS ? !fenykl_slot_restore(fpsub_slot[i - FPSUB_P_SLOTS].slot) :
					  fpm_cas(a, ours, stock);
		if (!ok)
			fenykl_log_err(&fenykl_pmode_log, "sub-settings rollback: %08x holds %08x, "
				       "not ours: left", a, fenykl_rd32(a));
	}
}

/* The RIGHT copy: the stock records, then one per `.subs` entry; the holder's row live. */
static void fpsub_right_build(void)
{
	volatile struct fpsub_shared *s = fpsub_shared();

	for (unsigned int r = 0; r < FPSUB_RIGHT_N; r++)
		for (unsigned int w = 0; w < FPSUB_RIGHT_WORDS; w++)
			s->right[r][w] = fenykl_rd32(FW_PMODE_RIGHT_RECORDS +
						     4u * (FPSUB_RIGHT_WORDS * r + w));
	for (unsigned int j = 0; j < fpsub.nright; j++) {
		volatile uint32_t *rec = s->right[FPSUB_RIGHT_N + j];

		rec[0] = 1;
		rec[2] = 0;
		rec[3] = FPSUB_RIGHT_GROUP;
		rec[4] = FPSUB_RIGHT_TARGET;
		rec[5] = 0;
	}
	fpsub_right(fpsub.holder);
}

/* 0 or FPM_ESTOCK (nothing left written, logged). */
static int fpsub_points_install(void)
{
	if (!fpsub_check())
		return FPM_ESTOCK;
	fpsub_right_build();
	for (; fpsub.points < FPSUB_NPOINTS; fpsub.points++) {
		unsigned int i = fpsub.points;
		uint32_t a, stock, ours;
		bool ok;

		fpsub_point(i, &a, &stock, &ours);
		ok = i >= FPSUB_P_SLOTS ?
		     !fenykl_slot_replace(fpsub_slot[i - FPSUB_P_SLOTS].slot, ours) :
		     fpm_cas(a, stock, ours);
		if (ok)
			continue;
		fenykl_log_err(&fenykl_pmode_log, "sub-settings: %08x holds %08x: rolled back", a,
			       fenykl_rd32(a));
		fpsub_unwind();
		return FPM_ESTOCK;
	}
	return 0;
}

/* --- slots, persistence, boot --- */

static void fpsub_load(void)
{
	for (unsigned int r = 0; r < FPSUB_ROWS; r++) {
		if (r)
			fpsub.id[r - 1u] = (uint32_t)*fpsub_id_opt[r - 1u]->value;
		if (fpsub_unpack(*fpsub_v_opt[r]->value, fpsub.row[r]))
			continue;
		fenykl_log_warn(&fenykl_pmode_log, "sub-settings: %s=%d: defaults",
				fpsub_v_opt[r]->name, *fpsub_v_opt[r]->value);
		fpsub_set_defaults(fpsub.row[r]);
	}
}

static bool fpsub_installed(uint32_t h, const uint32_t *hash, unsigned int n)
{
	for (unsigned int k = 0; k < n; k++)
		if (fpsub.ent[k]->subs && hash[k] == h)
			return true;
	return false;
}

/* A slot for a new entry: a free one, else one of an id no entry has and not the holder's. */
static int fpsub_new_slot(const uint32_t *hash, unsigned int n)
{
	uint32_t holder = (uint32_t)fpsub_holder_v;

	for (unsigned int c = 0; c < FPSUB_SLOTS; c++)
		if (!fpsub.id[c])
			return (int)c;
	for (unsigned int c = 0; c < FPSUB_SLOTS; c++)
		if (fpsub.id[c] != holder && !fpsub_installed(fpsub.id[c], hash, n))
			return (int)c;
	return -1;
}

/* Each `.subs` entry's row: its slot by id hash, else a new one at the defaults (persisted). */
static void fpsub_assign(const uint32_t *hash, unsigned int n)
{
	fpsub.nright = 0;
	for (unsigned int k = 0; k < n; k++)
		fpsub.row_of[k] = 0;
	for (unsigned int k = 0; k < n; k++)
		for (unsigned int c = 0; fpsub.ent[k]->subs && c < FPSUB_SLOTS; c++)
			if (fpsub.id[c] == hash[k])
				fpsub.row_of[k] = (uint8_t)(1u + c);
	for (unsigned int k = 0; k < n; k++) {
		int c;

		if (!fpsub.ent[k]->subs || fpsub.row_of[k])
			continue;
		c = fpsub_new_slot(hash, n);
		if (c < 0) {
			fpm_log_id(FENYKL_LOG_ERROR, "sub-settings: no slot for %s: Natural's",
				   fpsub.ent[k]->id, 0, 0, 0);
			continue;
		}
		fpsub.id[c] = hash[k];
		fpsub_set_defaults(fpsub.row[1 + c]);
		fpsub.row_of[k] = (uint8_t)(1 + c);
		fenykl_cfg_set(fpsub_id_opt[c], (int32_t)hash[k]);
		fenykl_cfg_set(fpsub_v_opt[1 + c], FPSUB_DEFAULTS);
		fpm_log_id(FENYKL_LOG_INFO, "sub-settings: slot %d for %s", fpsub.ent[k]->id,
			   (uint32_t)c, 0, 0);
	}
	for (unsigned int k = 0; k < n; k++) {
		if (!fpsub.row_of[k])
			continue;
		fpsub.right_row[fpsub.nright] = fpsub.row_of[k];
		fpsub.right_value[fpsub.nright++] = fpsub.value[k];
	}
}

/* The rows and the holder into their options (a snapshot: a setter swap may preempt); Natural's
   row only with a `.subs` entry, the only case its option is read back. Stale stores held by
   Natural's row name the entry whose values they may hold, so the boot rule never reads them as
   Natural's own. */
static void fpsub_persist(void)
{
	int8_t row[FPSUB_ROWS][FPSUB_N];
	uint32_t holder, psw = fenykl_irq_save();

	for (unsigned int r = 0; r < FPSUB_ROWS; r++)
		for (unsigned int i = 0; i < FPSUB_N; i++)
			row[r][i] = fpsub.row[r][i];
	holder = fpsub.holder ? fpsub.id[fpsub.holder - 1u] : fpsub.stale ? fpsub.stale_id : 0;
	fenykl_irq_restore(psw);
	for (unsigned int r = !fpsub.nright; r < FPSUB_ROWS; r++) {
		int32_t v = fpsub_pack(row[r]);

		if (*fpsub_v_opt[r]->value != v)
			fenykl_cfg_set(fpsub_v_opt[r], v);
	}
	if ((uint32_t)fpsub_holder_v != holder)
		fenykl_cfg_set(&fenykl_cfg_fpsub_holder_v, (int32_t)holder);
}

/* An edit of the stores while an entry holds them reaches its row, unless a swap ran meanwhile
   or the stores are stale. */
static void fpsub_track(void)
{
	uint32_t seq = fpsub.seq, edits = fpsub.edits, psw;
	int8_t r[FPSUB_N];

	if (edits == fpsub.tracked || (seq & 1u) || fpsub.stale)
		return;
	if (!fpsub.holder) {
		fpsub.tracked = edits;
		return;
	}
	for (unsigned int i = 0; i < FPSUB_N; i++)
		r[i] = fpsub.row[fpsub.holder][i];
	fpsub_read(r);
	psw = fenykl_irq_save();
	if (fpsub.seq == seq) {
		for (unsigned int i = 0; i < FPSUB_N; i++)
			fpsub.row[fpsub.holder][i] = r[i];
		fpsub.tracked = edits;
	}
	fenykl_irq_restore(psw);
}

/*
 * The holder persisted at the last boot, H, decides: H = 0, the stores are Natural's own (read);
 * else Natural's row is its option. Then the row T of the entry delivered so far (Natural's if
 * none, it has no `.subs` or the points are out) goes into the stores unless H = 0 and T = 0.
 * A write that does not hold syncs nothing; the library task writes T again, points out or in.
 */
static void fpsub_boot(const struct fenykl_pmode *cur)
{
	uint32_t h = (uint32_t)fpsub_holder_v;
	unsigned int t = fpsub.in ? fpsub_row_of(cur) : 0;
	uint32_t v;

	if (!h)
		fpsub_read(fpsub.row[0]);
	fpsub.holder = t;
	if (!h && !t)
		return;
	fpsub.muted = true;
	fpsub.stale = !fpsub_write(fpsub.row[t], true);
	fpsub.stale_id = h;
	fpsub.muted = false;
	if (!fpsub.stale)
		fpsub.edits++;
	if (fpsub.in)
		fpsub_right(t);
	fpsub_persist();
	v = fpsub_pmode();
	if (!fpsub.stale && (v == FPSUB_NATURAL || fpsub_row_of_value(v)))
		fw_pmode_sync(FPSUB_BANK, FPSUB_NATURAL);
	fenykl_log_info(&fenykl_pmode_log, "sub-settings: boot, holder %08x, row %u%s", h, t,
			h && !t ? ": Natural's own back" : "");
}

void fpm_subs_install(const struct fenykl_pmode *const *l, const uint32_t *hash, unsigned int n,
		      const struct fenykl_pmode *cur)
{
	struct fenykl_cfg_stats cs;

	fenykl_cfg_get_stats(&cs);
	if (!cs.loaded) {
		fpsub.status = FPSUB_STORE_OFF;
		fenykl_log_warn(&fenykl_pmode_log, "sub-settings: cfg not loaded: off");
		return;
	}
	fpsub.n = n;
	for (unsigned int k = 0; k < n; k++) {
		fpsub.ent[k] = l[k];
		fpsub.value[k] = l[k]->value;
	}
	fpsub_load();
	fpsub_assign(hash, n);
	if (fpsub.nright && !fpsub_points_install()) {
		fpsub.in = true;
		fpsub.status = 1;
		fenykl_log_info(&fenykl_pmode_log, "sub-settings: %u entries, %u words in",
				fpsub.nright, FPSUB_NPOINTS);
	} else if (fpsub.nright) {
		fpsub.status = -1;
		fenykl_log_err(&fenykl_pmode_log, "sub-settings: refused: off for the boot");
	}
	fpsub_boot(cur);
	fpsub.active = true;
}

void fpm_subs_tick(void)
{
	if (!fpsub.active)
		return;
	fpsub_track();
	fpsub_persist();
}

void fpm_subs_stats(struct fenykl_pmode_stats *st)
{
	st->subs = fpsub.status;
	st->subs_swaps = fpsub.swaps;
	st->subs_edits = fpsub.edits;
	st->subs_max_us = fpsub.max_us;
}

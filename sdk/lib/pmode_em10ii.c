/*
 * Picture Mode entries on the E-M10 II (sdk/docs/pmode.md): up to FENYKL_PMODE_MAX rows after the
 * 23 stock rows of the Picture Mode list without a code patch, the "tag rows".
 *
 * Picture Mode is setting 0x6F, a composite of props 0x9481 (the mode code) and 0x84B1. Its record
 * maps API values (xlat) to member rows of 16 words; a set writes the chosen row's two members, a
 * get composes the props into a zeroed row and returns the first row of 0..n-2 equal to it in all
 * 16 words, or the last row when none is. The entries, sorted by API value, take slots: slot k is
 * row 23 + k with the entry's value and the members of Natural {2, 0}, so selecting it stores
 * exactly Natural's props. Natural's row and each slot's row have their own tag value for word 2
 * (Natural 1, slot k 2 + k). Exactly one of them is untagged, the current one; every other
 * carries its tag. {2, 0} then matches only the untagged row (or falls back to it as the last
 * row), so a get reads back Natural or the current entry. The tags are distinct so that the
 * menu's per-row get (a tagged row composed and searched) finds each tagged row itself, not an
 * earlier copy: the list shows 23 + n distinct values. The setting's custom-setter word
 * (slots.pmode_setter) moves the untagged slot. A move clears the new row's tag first and then
 * tags the old row, so in between both are untagged and {2, 0} reads back the earlier of the two
 * rows, the old or the new value, never a third. The persisted props are always a stock row:
 * without the plugin the camera boots into Natural.
 *
 * Swapped words (each checked before it is replaced): the mode rule and value check
 * (pmode_rule_em10ii.c), the record's vals and xlat pointers and its size (0x5C0 -> 0x5C0 + 0x40 n
 * bytes), the Picture Mode page's title rows pointer and count (0x17 -> 0x17 + n), the SCP item's
 * tables, the Live Control icon words and the live-view icon callback, then the setter word. The
 * lists are extensions of the stock ones, so a reader between a pointer and a count sees the stock
 * 23 entries. They are built with Natural untagged; an untagged entry row (with a tag on
 * Natural's) goes in only after the counts and goes out before them (with 23 rows, a tagged
 * Natural row would read back as the last stock row). The lists live in .shared lines and the
 * firmware gets their uncached alias: the setter's tag writes reach every core at once.
 *
 * A set of an entry runs the per-mode sync's default case (the entries' values are unknown to
 * it): the current contrast, sharpness, saturation, effect and mono filter become 0.
 *
 * Tone: while an entry with a curve is current, gradation is Normal and no picture-mode bracketing
 * runs, its curve replaces the Y tone table Natural uses at contrast 0 (shared with Vivid at 0 and
 * Muted at +1). The setter puts the stock table back itself when another row is chosen.
 *
 * on_change: the setter (CPU0) delivers its own change before the member write; fpm_sync (the
 * install's end and the tick) delivers every other change of fenykl_pmode_current(), deciding it
 * in the masked region that also stores `natural`. `delivered` is the entry last delivered, moved
 * under masked interrupts; fpm_sync does not deliver while a set runs (in_set) and a set does not
 * while fpm_sync delivers (delivering), so each change goes out once.
 */
#include <body.h>
#include <cfg.h>
#include "pmode_int.h"

#define FPM_ROWS (FPM_STOCK + FENYKL_PMODE_MAX)
#define FPM_NATURAL 2u		/* row index of Natural {2, 0} */
#define FPM_WIDTH 16u		/* words per member row */
#define FPM_VWORDS 9u		/* words per title row */
#define FPM_TAG_WORD 2u
#define FPM_TAG_NATURAL 1u	/* Natural's tag; slot k's is 2 + k */
#define FPM_HASH_MAX 64u	/* nodes walked per bucket */
#define FPM_SECTIONS 0x0Eu	/* section_loaded bits of sec2, sec3, sec4 */
#define FPM_NONE 0xFFFFu	/* fpm_prop: no object */

#define FPM_PROP_MODE 0x9481u
#define FPM_PROP_MEMBER2 0x84B1u
#define FPM_PROP_GRADATION 0x8EB9u	/* 0 Normal, 1 high key, -1 low key, 2 auto */
#define FPM_PROP_GRAD_AUTO 0x9961u	/* != 0 forces gradation auto */
#define FPM_PROP_BRACKET 0xD191u	/* picture-mode / ART bracketing */
#define FPM_NATURAL_PROPS 0x0200u	/* 0x9481 = 2, 0x84B1 = 0 */

#define FPM_REC_SIZE_STOCK 0x004005C0u	/* u16 bytes 0x5C0, u16 width 0x40 */
#define FPM_ROW_BYTES 0x40u
#define FPM_COUNT_SLOT_ID(i) (FW_SETTING_COUNT_SLOTS + 0x4Cu * (i) + 0x44u)

#define FPM_TONE_FNV 0x29555169u	/* FNV-1a of the stock table's 512 bytes */
#define FPM_ID_HASH_MASK 0x7FFFFFFFu	/* the option holds 31 bits of an id's FNV-1a */

#define FPM_PERIOD_MS 100u
#define FPM_TASK_STACK 0x1000u	/* on_change runs in this task too */
#define FPM_STOCK_TRIES 5u	/* installs refused with FPM_ESTOCK (the boot may still build) */
#define FPM_STOCK_WAIT 10u	/* periods between two of them */
#define FPM_DELIVER_MAX 4u	/* deliveries per tick */

struct fpm_shared {
	uint32_t rows[FPM_ROWS][FPM_WIDTH];
	uint32_t xlat[FPM_ROWS];
	uint32_t vrows[FPM_ROWS][FPM_VWORDS];
	const struct fenykl_pmode *ent[FENYKL_PMODE_MAX];	/* slot -> entry, value order */
	uint32_t n;		/* entries in the lists */
	uint32_t entry;		/* 1 + the slot whose row is untagged, 0: Natural's; written by the
				   setter (and install, drift) */
	uint32_t natural;	/* the props are {2, 0}; written by the tick, the setter and install */
	uint32_t calls, other_core, foreign;
};

struct fpm_state {
	bool started, open_bad;	/* fenykl_pmode_start ran; a declared entry was refused */
	bool done, failed;	/* installed (or nothing to install); refused for the boot */
	unsigned int stock_tries, wait;
	unsigned int n;		/* entries installed, 0 before */
	uint32_t hash[FENYKL_PMODE_MAX];	/* each slot's id hash */
	bool tone_saved;	/* tone_stock holds the stock table, equal to the image */
	const uint16_t *tone_in;	/* the curve in the table: tone_stock or an entry's */
	unsigned int words;	/* words of fpm_words swapped, in install order */
	uint32_t synced;	/* setter calls when the option was last brought in line */
	bool drift_seen;	/* last tick: tag on, props not Natural's */
	uint32_t drift_calls;	/* ... at this many setter calls */
	uint32_t drift;
	const struct fenykl_pmode *delivered;	/* the entry on_change last reported */
	bool in_set, delivering;
	uint32_t changes;
	uint16_t tone_stock[FENYKL_PMODE_TONE_N];
};

enum { FPM_W_ROWS, FPM_W_XLAT, FPM_W_VROWS, FPM_W_SIZE, FPM_W_VCOUNT, FPM_NWORDS };

struct fpm_word {
	uint32_t addr, stock;
	const char *name;
};

FENYKL_LOG_MODULE(fenykl_pmode_log, "pmode", FENYKL_LOG_INFO);

/* 31 bits of the FNV-1a of the id current at the last set, 0 none: decides the state at the next
   boot (no UI row). */
FENYKL_CFG_INT(fpm_saved, "pmode.id", "Picture mode", NULL, 0, 0, (int32_t)FPM_ID_HASH_MASK, 1);

static FENYKL_SHARED struct fpm_shared fpm_sh;
static struct fpm_state fpm;

/* Install order; rollback runs it backwards (counts before pointers). */
static const struct fpm_word fpm_words[FPM_NWORDS] = {
	[FPM_W_ROWS] = { FW_SETTING_REC_PMODE + 4u, FW_PMODE_ROWS, "record vals" },
	[FPM_W_XLAT] = { FW_SETTING_REC_PMODE + 8u, FW_PMODE_XLAT, "record xlat" },
	[FPM_W_VROWS] = { FW_PMODE_VIEW_DESC + 4u, FW_PMODE_VIEW_ROWS, "view rows" },
	[FPM_W_SIZE] = { FW_SETTING_REC_PMODE + 12u, FPM_REC_SIZE_STOCK, "record size" },
	[FPM_W_VCOUNT] = { FW_PMODE_VIEW_DESC + 8u, FPM_STOCK, "view count" },
};

static const uint8_t fpm_xlat_stock[FPM_STOCK] = {
	7, 0, 1, 2, 5, 3, 6, 0x14, 0x15, 8, 9, 0xA, 0xB, 0xC, 0xD, 0xE, 0xF, 0x10, 0x11, 0x12,
	0x13, 0x1A, 0x1B,
};

/* (0x9481, 0x84B1) of each stock row */
static const uint8_t fpm_members_stock[FPM_STOCK][2] = {
	{ 7, 0 }, { 1, 0 }, { 2, 0 }, { 3, 0 }, { 4, 0 }, { 5, 1 }, { 6, 0 }, { 8, 0 },
	{ 9, 0 }, { 0x64, 0 }, { 0x65, 0 }, { 0x66, 0 }, { 0x67, 0 }, { 0x68, 0 }, { 0x69, 0 },
	{ 0x6A, 0 }, { 0x6B, 0 }, { 0x6C, 0 }, { 0x6D, 0 }, { 0x77, 0 }, { 0x78, 0 }, { 0x79, 0 },
	{ 0x7A, 0 },
};

static const struct fpm_expect fpm_record[] = {
	{ FW_SETTING_REC_PMODE, 0x0080006Fu },
	{ FW_SETTING_REC_PMODE + 4u, FW_PMODE_ROWS },
	{ FW_SETTING_REC_PMODE + 8u, FW_PMODE_XLAT },
	{ FW_SETTING_REC_PMODE + 12u, FPM_REC_SIZE_STOCK },
	{ FW_SETTING_REC_PMODE + 16u, 0x00000600u },	/* u8 0, u8 kind 6 */
};

/* Hook entry: +0x14 no selector, +0x18 per-mode sync, +0x30, +0x34 the setter word (empty). */
static const struct fpm_expect fpm_hook[] = {
	{ FW_PMODE_HOOK_ENTRY, FPM_ID }, { FW_PMODE_HOOK_ENTRY + 0x04u, 0 },
	{ FW_PMODE_HOOK_ENTRY + 0x08u, 0 }, { FW_PMODE_HOOK_ENTRY + 0x0Cu, 0 },
	{ FW_PMODE_HOOK_ENTRY + 0x10u, 0 }, { FW_PMODE_HOOK_ENTRY + 0x14u, 0 },
	{ FW_PMODE_HOOK_ENTRY + 0x18u, 0x602A0CD6u }, { FW_PMODE_HOOK_ENTRY + 0x1Cu, 0 },
	{ FW_PMODE_HOOK_ENTRY + 0x20u, 0 }, { FW_PMODE_HOOK_ENTRY + 0x24u, 0 },
	{ FW_PMODE_HOOK_ENTRY + 0x28u, 0 }, { FW_PMODE_HOOK_ENTRY + 0x2Cu, 0 },
	{ FW_PMODE_HOOK_ENTRY + 0x30u, 0x602A29A6u }, { FW_PMODE_HOOK_ENTRY + 0x34u, 0 },
	{ FW_PMODE_HOOK_ENTRY + 0x38u, 0 },
};

/* Members {0x6F, 0x6F, 0x381, end 0x7D0}, then zeroes up to 0x22 bytes. */
static const struct fpm_expect fpm_members[] = {
	{ FW_PMODE_MEMBERS, 0x006F006Fu }, { FW_PMODE_MEMBERS + 4u, 0x07D00381u },
	{ FW_PMODE_MEMBERS + 8u, 0 }, { FW_PMODE_MEMBERS + 12u, 0 },
	{ FW_PMODE_MEMBERS + 16u, 0 }, { FW_PMODE_MEMBERS + 20u, 0 },
	{ FW_PMODE_MEMBERS + 24u, 0 }, { FW_PMODE_MEMBERS + 28u, 0 },
};

static const struct fpm_expect fpm_view[] = {
	{ FW_PMODE_VIEW_DESC, 1 },
	{ FW_PMODE_VIEW_DESC + 4u, FW_PMODE_VIEW_ROWS },
	{ FW_PMODE_VIEW_DESC + 8u, FPM_STOCK },
	{ FW_PMODE_VIEW_DESC + 12u, 0x60D73220u },
	{ FW_PMODE_VIEW_DESC + 16u, 0x60D733B0u },
	/* config 3: list kind 0 on setting 0x6F, RIGHT table 0x60D2D10C of 0x15 records */
	{ FW_PMODE_CONFIG, 3 }, { FW_PMODE_CONFIG + 4u, 0 }, { FW_PMODE_CONFIG + 8u, FPM_ID },
	{ FW_PMODE_CONFIG + 12u, 0 }, { FW_PMODE_CONFIG + 16u, 0 },
	{ FW_PMODE_CONFIG + 20u, 0x60D2D10Cu }, { FW_PMODE_CONFIG + 24u, 0x15 },
	{ FW_PMODE_CONFIG + 28u, 0 }, { FW_PMODE_CONFIG + 32u, 0 },
};

/* Words 3..8 of the last title row, which the new row copies: no value cell, text2 kind 0. */
static const uint32_t fpm_vrow_tail[FPM_VWORDS - 3u] = { 0, 0, 0, 0x60D6D86Cu, 0, 0 };

static volatile struct fpm_shared *fpm_shared(void)
{
	return FENYKL_SHARED_PTR(fpm_sh);
}

/* Element 0 of a u8/s8 prop (sign by id & 8); FPM_NONE without an object. */
static uint32_t fpm_prop(unsigned int id)
{
	uint32_t obj = fbody_prop_obj(id);
	bool sign = id & 8u;

	if (!fenykl_dram_ptr(obj, 1))
		return FPM_NONE;
	return sign ? (uint32_t)(int8_t)fenykl_rd8(obj) : fenykl_rd8(obj);
}

/* Props 0x9481 << 8 | 0x84B1, FPM_NONE if one has no object. */
static uint32_t fpm_props(void)
{
	uint32_t mode = fpm_prop(FPM_PROP_MODE), m2 = fpm_prop(FPM_PROP_MEMBER2);

	if (mode == FPM_NONE || m2 == FPM_NONE)
		return FPM_NONE;
	return mode << 8 | m2;
}

static bool fpm_stock_pair(uint32_t pair)
{
	for (unsigned int i = 0; i < FPM_STOCK; i++)
		if (pair == ((uint32_t)fpm_members_stock[i][0] << 8 | fpm_members_stock[i][1]))
			return true;
	return false;
}

/* --- checks --- */

bool fpm_expect_words(const char *what, const struct fpm_expect *e, unsigned int n)
{
	bool ok = true;

	for (unsigned int i = 0; i < n; i++) {
		uint32_t v = fenykl_rd32(e[i].addr);

		if (v == e[i].value)
			continue;
		fenykl_log_err(&fenykl_pmode_log, "%s: %08x holds %08x, want %08x", what, e[i].addr,
			       v, e[i].value);
		ok = false;
	}
	return ok;
}

uint32_t fpm_bucket_find(uint32_t bucket)
{
	uint32_t n = fenykl_rd32(bucket);

	if (!n)
		return 0;
	for (unsigned int i = 0; n && i < FPM_HASH_MAX; i++) {
		uint32_t obj;

		if (!fenykl_dram_ptr(n, 4))
			return 1;
		obj = fenykl_rd32(n);
		if (fenykl_dram_ptr(obj, 2) && fenykl_rd16(obj) == FPM_ID)
			return obj;
		n = fenykl_rd32(n + 4u);
	}
	return 1;
}

uint32_t fpm_fnv(uint32_t a, uint32_t n)
{
	uint32_t h = FPM_FNV_BASIS;

	for (uint32_t i = 0; i < n; i++)
		h = (h ^ fenykl_rd8(a + i)) * FPM_FNV_PRIME;
	return h;
}

static int fpm_check_lookups(void)
{
	uint32_t rec = fpm_bucket_find(FW_SETTING_REC_HASH + 4u * (FPM_ID & 0x7Fu));
	uint32_t hook = fpm_bucket_find(FW_SETTING_HOOK_HASH + 4u * (FPM_ID & 0x3Fu));
	bool ok = rec == FW_SETTING_REC_PMODE && hook == FW_PMODE_HOOK_ENTRY;

	if (!rec || !hook)
		return FPM_EAGAIN;
	if (!ok)
		fenykl_log_err(&fenykl_pmode_log, "lookup: record %08x (want %08x), hook entry %08x "
			       "(want %08x)", rec, FW_SETTING_REC_PMODE, hook, FW_PMODE_HOOK_ENTRY);
	for (unsigned int i = 0; i < 2; i++) {
		if (fenykl_rd16(FPM_COUNT_SLOT_ID(i)) != FPM_ID)
			continue;
		fenykl_log_err(&fenykl_pmode_log, "count override %u holds setting %x", i, FPM_ID);
		ok = false;
	}
	return ok ? 0 : FPM_ESTOCK;
}

static bool fpm_check_lists(void)
{
	bool ok = true;

	for (unsigned int i = 0; i < FPM_STOCK; i++) {
		uint32_t row = FW_PMODE_ROWS + 4u * FPM_WIDTH * i;
		uint32_t vrow = FW_PMODE_VIEW_ROWS + 4u * FPM_VWORDS * i;
		uint32_t x = fenykl_rd32(FW_PMODE_XLAT + 4u * i), v = fenykl_rd32(vrow);
		uint32_t w0 = fenykl_rd32(row), w1 = fenykl_rd32(row + 4u), rest = 0;

		for (unsigned int w = 2; w < FPM_WIDTH; w++)
			rest |= fenykl_rd32(row + 4u * w);
		if (x != fpm_xlat_stock[i] || v != x) {
			fenykl_log_err(&fenykl_pmode_log, "list %u: xlat %x, title row %x, want %x",
				       i, x, v, fpm_xlat_stock[i]);
			ok = false;
		}
		if (w0 != fpm_members_stock[i][0] || w1 != fpm_members_stock[i][1] || rest) {
			fenykl_log_err(&fenykl_pmode_log, "row %u: %x %x, words 2..15 or %x", i, w0,
				       w1, rest);
			ok = false;
		}
	}
	for (unsigned int w = 3; w < FPM_VWORDS; w++) {
		uint32_t a = FW_PMODE_VIEW_ROWS + 4u * (FPM_VWORDS * (FPM_STOCK - 1u) + w);
		uint32_t v = fenykl_rd32(a);

		if (v == fpm_vrow_tail[w - 3u])
			continue;
		fenykl_log_err(&fenykl_pmode_log, "last title row: %08x holds %08x, want %08x", a,
			       v, fpm_vrow_tail[w - 3u]);
		ok = false;
	}
	return ok;
}

static uint32_t fpm_tone_addr(unsigned int i)
{
	return (uint32_t)FENYKL_UNCACHED(FW_TONE_Y_STD) + 2u * i;
}

/* Saves the table read through the uncached alias; true if it is the stock image's. */
static bool fpm_tone_save(void)
{
	uint32_t h;

	for (unsigned int i = 0; i < FENYKL_PMODE_TONE_N; i++)
		fpm.tone_stock[i] = (uint16_t)fenykl_rd16(fpm_tone_addr(i));
	h = fpm_fnv((uint32_t)fpm.tone_stock, sizeof(fpm.tone_stock));
	if (h == FPM_TONE_FNV)
		return true;
	fenykl_log_err(&fenykl_pmode_log, "tone table: FNV %08x, image %08x: no tone curve", h,
		       FPM_TONE_FNV);
	return false;
}

/* Every stock word, list and table the install relies on: 0, FPM_EAGAIN (a lookup the
   boot builds is empty) or FPM_ESTOCK (every failure logged). */
static int fpm_check(void)
{
	int lookups = fpm_check_lookups(), rule = fpm_rule_check();
	bool ok = !lookups && !rule;

	if (lookups == FPM_EAGAIN || rule == FPM_EAGAIN)
		return FPM_EAGAIN;
	ok = fpm_expect_words("record", fpm_record, FPM_N(fpm_record)) && ok;
	ok = fpm_expect_words("hook entry", fpm_hook, FPM_N(fpm_hook)) && ok;
	ok = fpm_expect_words("members", fpm_members, FPM_N(fpm_members)) && ok;
	if (fenykl_rd16(FW_PMODE_MEMBERS + 32u) != 0) {
		fenykl_log_err(&fenykl_pmode_log, "members: u16 at +32 not 0");
		ok = false;
	}
	ok = fpm_expect_words("view", fpm_view, FPM_N(fpm_view)) && ok;
	ok = fpm_check_lists() && ok;
	ok = !fpm_scp_check() && ok;
	return ok ? 0 : FPM_ESTOCK;
}

/* --- entries --- */

static unsigned int fpm_len(const char *s, unsigned int max)
{
	unsigned int n = 0;

	while (s[n] && n <= max)
		n++;
	return n;
}

/* 31 bits of the FNV-1a of an id; 0 is refused as an id's hash (it means none). */
static uint32_t fpm_hash(const char *id)
{
	uint32_t h = FPM_FNV_BASIS;

	while (*id)
		h = (h ^ (uint8_t)*id++) * FPM_FNV_PRIME;
	return h & FPM_ID_HASH_MASK;
}

static bool fpm_entry_ok(const struct fenykl_pmode *e)
{
	unsigned int len;

	if (!e->id || !e->title || e->icon >= FENYKL_PMODE_ICONS)
		return false;
	len = fpm_len(e->id, FENYKL_PMODE_ID_MAX);
	if (!len || len > FENYKL_PMODE_ID_MAX || !fpm_hash(e->id))
		return false;
	len = fpm_len(e->title, FENYKL_PMODE_TITLE_MAX);
	if (!len || len > FENYKL_PMODE_TITLE_MAX)
		return false;
	for (unsigned int i = 0; e->tone && i < FENYKL_PMODE_TONE_N; i++)
		if (e->tone[i] > FENYKL_PMODE_TONE_MAX)
			return false;
	return e->value >= FENYKL_PMODE_HOLE_MIN && e->value <= FENYKL_PMODE_HOLE_MAX;
}

static bool fpm_same(const struct fenykl_pmode *a, const struct fenykl_pmode *b)
{
	return a->value == b->value || fpm_hash(a->id) == fpm_hash(b->id);
}

/* e's value or id hash is another declared entry's. */
static bool fpm_clash(const struct fenykl_pmode *e)
{
	for (const struct fenykl_pmode *d = fenykl_pmodes_start; d < fenykl_pmodes_end; d++)
		if (d != e && fpm_same(d, e))
			return true;
	return false;
}

/* The linker script refuses more than FENYKL_PMODE_MAX declarations. */
int fpm_open(void)
{
	for (const struct fenykl_pmode *d = fenykl_pmodes_start; d < fenykl_pmodes_end; d++) {
		bool ok = fpm_entry_ok(d);

		if (ok && !fpm_clash(d))
			continue;
		fenykl_log_err(&fenykl_pmode_log, "declared entry %u (%s): %s",
			       (unsigned int)(d - fenykl_pmodes_start), d->id ? d->id : "?",
			       ok ? "value or id taken" : "bad id, title, value, icon or tone");
		fpm.open_bad = true;
	}
	if (!fpm.open_bad)
		return 0;
	fpm.failed = true;
	fenykl_log_err(&fenykl_pmode_log, "no Picture Mode entries for the boot");
	return FENYKL_PMODE_EARG;
}

/* The declared entries by value: their count. */
static unsigned int fpm_list(const struct fenykl_pmode **l)
{
	unsigned int n = 0;

	for (const struct fenykl_pmode *d = fenykl_pmodes_start; d < fenykl_pmodes_end; d++)
		l[n++] = d;
	for (unsigned int i = 1; i < n; i++)
		for (unsigned int k = i; k && l[k - 1]->value > l[k]->value; k--) {
			const struct fenykl_pmode *t = l[k];

			l[k] = l[k - 1];
			l[k - 1] = t;
		}
	return n;
}

/* --- install, setter, rollback --- */

/* D-cache written back around the store, under masked interrupts. */
bool fpm_cas(uint32_t a, uint32_t from, uint32_t to)
{
	uint32_t psw;
	bool ok;

	fenykl_dcache_flush();
	psw = fenykl_irq_save();
	ok = fenykl_rd32(a) == from;
	if (ok) {
		fenykl_wr32(a, to);
		ok = fenykl_rd32(a) == to;
	}
	fenykl_irq_restore(psw);
	fenykl_dcache_flush();
	return ok;
}

static uint32_t fpm_word_ours(unsigned int i)
{
	volatile struct fpm_shared *s = fpm_shared();

	switch (i) {
	case FPM_W_ROWS:
		return (uint32_t)s->rows;
	case FPM_W_XLAT:
		return (uint32_t)s->xlat;
	case FPM_W_VROWS:
		return (uint32_t)s->vrows;
	case FPM_W_SIZE:
		return FPM_REC_SIZE_STOCK + FPM_ROW_BYTES * s->n;
	default:
		return FPM_STOCK + s->n;
	}
}

/* The row of state e: 1 + a slot, 0 Natural. */
static unsigned int fpm_row(uint32_t e)
{
	return e ? FPM_STOCK + e - 1u : FPM_NATURAL;
}

/* State e's row untagged, the previous one's tagged again; the new tag off first, so in between
   both rows are untagged and {2, 0} reads back the earlier of the two. Under masked interrupts, so
   the tick's drift path cannot run between the stores. */
static void fpm_untag(uint32_t e)
{
	volatile struct fpm_shared *s = fpm_shared();
	uint32_t old, psw;

	psw = fenykl_irq_save();
	old = s->entry;
	s->rows[fpm_row(e)][FPM_TAG_WORD] = 0;
	if (old != e)
		s->rows[fpm_row(old)][FPM_TAG_WORD] = FPM_TAG_NATURAL + old;
	s->entry = e;
	fenykl_irq_restore(psw);
}

static const struct fenykl_pmode *fpm_entry_of(uint32_t e)
{
	return e ? fpm_shared()->ent[e - 1u] : NULL;
}

/* The curve state e develops with: the entry's, else the stock table. */
static const uint16_t *fpm_tone_of(uint32_t e)
{
	const struct fenykl_pmode *p = fpm_entry_of(e);

	return p && p->tone ? p->tone : fpm.tone_stock;
}

/* old's on_change, then new's if it is another function. */
static void fpm_notify(const struct fenykl_pmode *old, const struct fenykl_pmode *new)
{
	fenykl_pmode_change_fn a = old ? old->on_change : NULL, b = new ? new->on_change : NULL;

	if (a)
		a(old, new);
	if (b && b != a)
		b(old, new);
}

/* A set begins: the setter's delivery of new (if deliver), before its member write; none while
   fpm_sync delivers (it then delivers this set's change after its own). */
static void fpm_set_begin(const struct fenykl_pmode *new, bool deliver)
{
	const struct fenykl_pmode *old;
	uint32_t psw = fenykl_irq_save();
	bool go;

	fpm.in_set = true;
	old = fpm.delivered;
	go = deliver && !fpm.delivering && old != new;
	if (go) {
		fpm.delivered = new;
		fpm.changes++;
	}
	fenykl_irq_restore(psw);
	if (go)
		fpm_notify(old, new);
}

/* Stores natural from the props and delivers what current() then says, both in one masked region,
   unless a set runs (it stores natural and delivers itself). */
static void fpm_sync(void)
{
	volatile struct fpm_shared *s = fpm_shared();

	for (unsigned int i = 0; i < FPM_DELIVER_MAX; i++) {
		const struct fenykl_pmode *old, *cur;
		uint32_t psw = fenykl_irq_save();

		if (!fpm.in_set)
			s->natural = fpm_props() == FPM_NATURAL_PROPS;
		cur = fenykl_pmode_current();
		old = fpm.delivered;
		if (fpm.in_set || cur == old) {
			fenykl_irq_restore(psw);
			return;
		}
		fpm.delivered = cur;
		fpm.delivering = true;
		fpm.changes++;
		fenykl_irq_restore(psw);
		fpm_notify(old, cur);
		fpm.delivering = false;
	}
}

static int fpm_tone_put(const uint16_t *to);

/* The index of row in our member list, -1 if it is not one of its rows. */
static int fpm_row_index(const void *row)
{
	volatile struct fpm_shared *s = fpm_shared();
	uint32_t off = (uint32_t)FENYKL_UNCACHED(row) - (uint32_t)s->rows;

	if (off >= sizeof(s->rows[0]) * (FPM_STOCK + s->n) || off % sizeof(s->rows[0]))
		return -1;
	return (int)(off / sizeof(s->rows[0]));
}

/* The setting layer's custom setter of 0x6F, instead of its member write: A0 = the chosen row. The
   stock member write always runs; only a row of our list moves the tag. */
static void fpm_set(const void *row)
{
	volatile struct fpm_shared *s = fpm_shared();
	int idx = fpm_row_index(row);
	uint32_t e = idx >= (int)FPM_STOCK ? (uint32_t)idx - FPM_STOCK + 1u : 0;

	if (FENYKL_CORE_ID() != 0) {
		if (idx >= 0)
			fpm_untag(e);
		fw_setting_member_write(row, FPM_ID);
		s->calls++;
		s->other_core++;
		return;
	}
	/* a row outside our lists moves no tag: fpm_sync delivers whatever current() then says */
	fpm_set_begin(fpm_entry_of(e), idx >= 0);
	if (idx >= 0)
		fpm_untag(e);
	else
		s->foreign++;
	if (fpm.tone_in != fpm_tone_of(e))
		fpm_tone_put(fpm.tone_stock);
	fw_setting_member_write(row, FPM_ID);
	/* an entry's row stores Natural's props */
	if (e)
		s->natural = 1;
	s->calls++;
	fpm.in_set = false;
	fenykl_log_info(&fenykl_pmode_log, "set: row %d", idx);
	if (idx < 0)
		fenykl_log_warn(&fenykl_pmode_log, "set: row %08x is not in our list", (uint32_t)row);
}
FENYKL_CALLBACK(setting_setter, fpm_set);

/* The lists: stock rows, then the slots' (Natural's members with the slot's tag, the title on a
   copy of the last title row), all through the uncached alias. Natural's row is untagged. */
static void fpm_build(const struct fenykl_pmode *const *l, unsigned int n)
{
	volatile struct fpm_shared *s = fpm_shared();

	for (unsigned int i = 0; i < FPM_STOCK; i++) {
		for (unsigned int w = 0; w < FPM_WIDTH; w++)
			s->rows[i][w] = fenykl_rd32(FW_PMODE_ROWS + 4u * (FPM_WIDTH * i + w));
		for (unsigned int w = 0; w < FPM_VWORDS; w++)
			s->vrows[i][w] = fenykl_rd32(FW_PMODE_VIEW_ROWS + 4u * (FPM_VWORDS * i + w));
		s->xlat[i] = fenykl_rd32(FW_PMODE_XLAT + 4u * i);
	}
	for (unsigned int k = 0; k < n; k++) {
		unsigned int r = FPM_STOCK + k;

		for (unsigned int w = 0; w < FPM_WIDTH; w++)
			s->rows[r][w] = s->rows[FPM_NATURAL][w];
		s->rows[r][FPM_TAG_WORD] = FPM_TAG_NATURAL + 1u + k;
		for (unsigned int w = 0; w < FPM_VWORDS; w++)
			s->vrows[r][w] = s->vrows[FPM_STOCK - 1u][w];
		s->vrows[r][0] = l[k]->value;
		s->vrows[r][1] = FPM_KIND_INLINE;
		s->vrows[r][2] = (uint32_t)l[k]->title;
		s->xlat[r] = l[k]->value;
		s->ent[k] = l[k];
		fpm.hash[k] = fpm_hash(l[k]->id);
	}
	s->n = n;
	s->entry = 0;
	s->natural = 0;
}

/* Puts the stock words back, last swapped first; a word that does not hold ours is left. */
static void fpm_unwind(void)
{
	while (fpm.words) {
		const struct fpm_word *w = &fpm_words[--fpm.words];

		if (fpm_cas(w->addr, fpm_word_ours(fpm.words), w->stock))
			continue;
		fenykl_log_err(&fenykl_pmode_log, "rollback: %s %08x holds %08x, not ours: left",
			       w->name, w->addr, fenykl_rd32(w->addr));
	}
}

/* Undoes whatever part of the install was done, in reverse order. */
static void fpm_rollback(void)
{
	fpm_untag(0);
	fpm_scp_remove();
	fpm_unwind();
	fpm_rule_remove();
}

/* The slot whose id hash the option holds, if the props are Natural's: 1 + slot, else 0. */
static uint32_t fpm_start_state(unsigned int n, uint32_t props)
{
	for (unsigned int k = 0; fpm_saved && props == FPM_NATURAL_PROPS && k < n; k++)
		if (fpm.hash[k] == (uint32_t)fpm_saved)
			return k + 1u;
	return 0;
}

int fpm_install(void)
{
	const struct fenykl_pmode *l[FENYKL_PMODE_MAX];
	uint32_t props, start;
	unsigned int n;
	bool tones = false;
	int r;

	if (fpm.n)
		return FENYKL_PMODE_EBUSY;
	if (fpm.open_bad)
		return FENYKL_PMODE_EARG;
	if ((fenykl_rd8(FW_SECTION_LOADED) & FPM_SECTIONS) != FPM_SECTIONS || !fenykl_gui_live_view())
		return FPM_EAGAIN;
	/* also no object yet, or a set between its two member writes */
	props = fpm_props();
	if (!fpm_stock_pair(props))
		return FPM_EAGAIN;
	r = fpm_check();
	if (r == FPM_EAGAIN)
		return r;
	if (r) {
		fenykl_log_err(&fenykl_pmode_log, "install: stock check failed, nothing written");
		return r;
	}
	n = fpm_list(l);
	if (!n) {
		fenykl_log_info(&fenykl_pmode_log, "no entries");
		return 0;
	}
	for (unsigned int k = 0; k < n; k++)
		tones = tones || l[k]->tone;
	fpm.tone_saved = tones && fpm_tone_save();
	fpm.tone_in = fpm.tone_stock;
	/* the rule first: it only matters once the values are listed */
	r = fpm_rule_install(l, n);
	if (r)
		return r;
	fpm_build(l, n);
	start = fpm_start_state(n, props);
	for (; fpm.words < FPM_NWORDS; fpm.words++) {
		const struct fpm_word *w = &fpm_words[fpm.words];

		if (fpm_cas(w->addr, w->stock, fpm_word_ours(fpm.words)))
			continue;
		fenykl_log_err(&fenykl_pmode_log, "install: %s %08x holds %08x: rolled back",
			       w->name, w->addr, fenykl_rd32(w->addr));
		fpm_rollback();
		return FPM_ESTOCK;
	}
	/* the counts are 23 + n now; before the setter, which owns the tags from here on */
	fpm_untag(start);
	r = fpm_scp_install(l, n);
	if (!r)
		r = FENYKL_SLOT_REPLACE(pmode_setter, fpm_set) ? FPM_ESTOCK : 0;
	if (r) {
		fenykl_log_err(&fenykl_pmode_log, "install: scp item or setter word %08x: rolled back",
			       fenykl_slot_pmode_setter.address);
		fpm_rollback();
		return r;
	}
	if (fpm_saved && !start)
		fenykl_cfg_set(&fenykl_cfg_fpm_saved, 0);
	/* fpm.synced stays 0: the tick persists a set made since the setter went in (calls was 0) */
	fpm.n = n;
	/* current() names an entry only from here on; the start entry goes out with it */
	fpm_sync();
	for (unsigned int k = 0; k < n; k++)
		fenykl_log_info(&fenykl_pmode_log, "entry %x %s: icon %u, tone %s", l[k]->value,
				l[k]->id, l[k]->icon,
				!l[k]->tone ? "none" : fpm.tone_saved ? "ready" : "off");
	fenykl_log_info(&fenykl_pmode_log, "installed %u entries, start as %s (props %04x)", n,
			start ? l[start - 1u]->id : "none", props);
	return 0;
}

const struct fenykl_pmode *fenykl_pmode_current(void)
{
	volatile struct fpm_shared *s = fpm_shared();
	uint32_t e = s->entry;

	return e && s->natural ? s->ent[e - 1u] : NULL;
}

/* --- tick --- */

/* The curve the state wants: the current entry's while gradation is Normal and no picture-mode
   bracketing runs, else the stock table; the one in while a set runs (the setter switches). */
static const uint16_t *fpm_tone_want(void)
{
	bool gate = fpm_prop(FPM_PROP_GRADATION) == 0 && fpm_prop(FPM_PROP_GRAD_AUTO) == 0 &&
		    fpm_prop(FPM_PROP_BRACKET) == 0;

	if (fpm.in_set)
		return fpm.tone_in;
	return fenykl_pmode_current() && gate ? fpm_tone_of(fpm_shared()->entry) : fpm.tone_stock;
}

/* Puts the curve `to` (NULL: fpm_tone_want, decided under the mask) in the table (an entry's, also
   over another entry's curve, or the stock table) through the uncached alias, if the table holds
   what it should. Under masked interrupts, as the task and the setter (another CPU0 task, stock
   only) both call it; then the D-cache written back so CPU0 drops its stale lines of the table. A
   curve that does not read back is followed by the stock table, written unconditionally. Any
   failure ends the tone patch for the boot. */
static int fpm_tone_put(const uint16_t *to)
{
	const uint16_t *from;
	uint32_t psw;
	bool held = true, read_back = true;

	if (!fpm.tone_saved || fpm.tone_in == to)
		return 0;
	psw = fenykl_irq_save();
	if (!to)
		to = fpm_tone_want();
	from = fpm.tone_in;
	if (from == to) {
		fenykl_irq_restore(psw);
		return 0;
	}
	for (unsigned int i = 0; held && i < FENYKL_PMODE_TONE_N; i++)
		held = fenykl_rd16(fpm_tone_addr(i)) == from[i];
	for (unsigned int i = 0; held && i < FENYKL_PMODE_TONE_N; i++)
		fenykl_wr16(fpm_tone_addr(i), to[i]);
	for (unsigned int i = 0; held && i < FENYKL_PMODE_TONE_N; i++)
		read_back = read_back && fenykl_rd16(fpm_tone_addr(i)) == to[i];
	if (held && !read_back && to != fpm.tone_stock)
		for (unsigned int i = 0; i < FENYKL_PMODE_TONE_N; i++)
			fenykl_wr16(fpm_tone_addr(i), fpm.tone_stock[i]);
	fpm.tone_in = held && read_back ? to : fpm.tone_stock;
	if (!held || !read_back)
		fpm.tone_saved = false;
	fenykl_irq_restore(psw);
	fenykl_dcache_flush();
	if (!held || !read_back) {
		fenykl_log_err(&fenykl_pmode_log, "tone %s: %s, no tone curve for the boot",
			       to == fpm.tone_stock ? "off" : "on",
			       held ? "no read-back" : "the table changed");
		return FPM_ESTOCK;
	}
	fenykl_log_info(&fenykl_pmode_log, "tone %s", to == fpm.tone_stock ? "off" : "on");
	return 0;
}

/* An entry's row untagged, props not Natural's on two ticks with no setter call between: the props
   were written past the setting layer (e.g. a recall). Natural's row is untagged again, so {2, 0}
   reads Natural; under masked interrupts, as the setter (another CPU0 task) moves the tags, too. */
static bool fpm_follow_drift(uint32_t props)
{
	volatile struct fpm_shared *s = fpm_shared();
	uint32_t psw;
	bool cleared = false;

	if (!s->entry || props == FPM_NATURAL_PROPS || props == FPM_NONE) {
		fpm.drift_seen = false;
		return false;
	}
	if (!fpm.drift_seen || fpm.drift_calls != s->calls) {
		fpm.drift_seen = true;
		fpm.drift_calls = s->calls;
		return false;
	}
	psw = fenykl_irq_save();
	/* not while a set runs: its row is untagged before its member write */
	if (s->entry && !fpm.in_set && fpm.drift_calls == s->calls) {
		fpm_untag(0);
		cleared = true;
	}
	fenykl_irq_restore(psw);
	fpm.drift_seen = false;
	if (cleared) {
		fpm.drift++;
		fenykl_log_warn(&fenykl_pmode_log, "props %04x without a set: no entry current",
				props);
	}
	return cleared;
}

void fpm_tick(void)
{
	volatile struct fpm_shared *s = fpm_shared();
	uint32_t props, want;
	bool cleared;

	if (!fpm.n)
		return;
	props = fpm_props();
	cleared = fpm_follow_drift(props);
	/* only after a set (or a cleared tag): a value the cfg loads late is not overwritten */
	if (cleared || fpm.synced != s->calls) {
		fpm.synced = s->calls;
		want = s->entry ? fpm.hash[s->entry - 1u] : 0;
		if ((uint32_t)fpm_saved != want)
			fenykl_cfg_set(&fenykl_cfg_fpm_saved, (int32_t)want);
	}
	fpm_sync();
	fpm_tone_put(NULL);
}

void fpm_step(void)
{
	int r;

	if (fpm.done) {
		fpm_tick();
		return;
	}
	if (fpm.failed)
		return;
	if (fpm.wait) {
		fpm.wait--;
		return;
	}
	r = fpm_install();
	if (r == FPM_EAGAIN)
		return;
	if (r == FPM_ESTOCK && ++fpm.stock_tries < FPM_STOCK_TRIES) {
		fenykl_log_warn(&fenykl_pmode_log, "install refused, try %u of %u", fpm.stock_tries,
				FPM_STOCK_TRIES);
		fpm.wait = FPM_STOCK_WAIT;
		return;
	}
	if (r) {
		fpm.failed = true;
		fenykl_log_err(&fenykl_pmode_log, "install %d: no Picture Mode entries for the boot", r);
		return;
	}
	fpm.done = true;
}

FENYKL_TASK(fpm_main);
void fpm_main(void)
{
	for (;;) {
		fenykl_task_sleep(FPM_PERIOD_MS);
		fpm_step();
	}
}

int fenykl_pmode_start(void)
{
	int r;

	if (fpm.started)
		return FENYKL_PMODE_EBUSY;
	fpm.started = true;
	r = fpm_open();
	if (r)
		return r;
	if (fenykl_task_create("FYKPM", fpm_main_task, FENYKL_LIB_TASK_PRIO, FPM_TASK_STACK) >= 0)
		return 0;
	fpm.failed = true;
	fenykl_log_err(&fenykl_pmode_log, "task not created: no Picture Mode entries for the boot");
	return FENYKL_PMODE_ETASK;
}

void fenykl_pmode_get_stats(struct fenykl_pmode_stats *st)
{
	volatile struct fpm_shared *s = fpm_shared();

	st->calls = s->calls;
	st->other_core = s->other_core;
	st->foreign = s->foreign;
	st->drift = fpm.drift;
	st->changes = fpm.changes;
	st->n = fpm.n;
	st->current = fenykl_pmode_current();
	st->tone_on = fpm.tone_saved && fpm.tone_in != fpm.tone_stock;
	st->failed = fpm.failed;
}

void fenykl_pmode_status(void)
{
	struct fenykl_pmode_stats st;

	fenykl_pmode_get_stats(&st);
	fenykl_log_info(&fenykl_pmode_log, "status: entries %u, current %s, tone %u, failed %u", st.n,
			st.current ? st.current->id : "none", st.tone_on, st.failed);
	fenykl_log_info(&fenykl_pmode_log, "status: sets %u (other core %u, foreign %u), drift %u",
			st.calls, st.other_core, st.foreign, st.drift);
	fenykl_log_info(&fenykl_pmode_log, "status: on_change deliveries %u", st.changes);
}

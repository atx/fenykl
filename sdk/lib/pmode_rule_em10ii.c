/*
 * Picture Mode entries on the E-M10 II (sdk/docs/pmode.md): the mode rule of setting 0x6F, its
 * value check, the SCP Picture Mode cells, the Live Control icon and the live-view indicator for
 * the new API values.
 *
 * A picker grays a value v of 0x6F unless allowed(0x6F, v), two checks in a row:
 * - The rule (data.pmode_rule): the first of its 32 conditions whose settings list all matches
 *   decides; v is allowed iff some `to` of the condition's remap is v (none matching: allowed).
 *   The re-apply after a mode change maps the current value from -> to. The conditions share 11
 *   remaps of the 23 stock values.
 * - Then the per-id check of 0x6F (callbacks.setting_value_check): it maps v to its Picture Mode
 *   Settings show flag through a table of the 23 stock values and refuses an unknown v always.
 *
 * The install copies the conditions and the remaps into shared lines, each remap with one more
 * pair {value, t} per entry, t = Natural's target (the entry itself where Natural maps to itself),
 * so each entry is allowed and forced exactly as Natural. In a remap whose targets are all equal
 * (a locked state, e.g. bracketing) t is that target: an entry does not unlock it. One word
 * repoints the rule, and the check word of 0x6F gets fpm_value_check, which allows the installed
 * values and hands every other value to the stock check with the same D0, D1 (the stock check is
 * a plain `calls` target, entered by the same reader). The stock word stays readable twice: the
 * reader loads it twice (a test for 0, then `calls`).
 *
 * The SCP strip's three tables get one cell per entry (its icon mode's two icons, a kind-5 inline
 * title); the Live Control icon's jump-table word of each hole entry's value gets its icon mode's
 * case label. The switch is bounded at 0x1B in code, so with a value past it the switch gets a
 * longer copy of the table (every entry's word its icon mode's case label, the free values the
 * `ret` case) through its pointer immediate, then the bound 0x25: two code patches, checked and
 * applied only then, after the data words (the pointer, then the bound) and removed first (the
 * bound, then the pointer; a bound that stays keeps the pointer on the copy). Wrappers of the
 * live-view indicator's icon callback, the full SCP viewer's cell and header callbacks and the
 * SCP panel's two methods add what the stock code finds nothing for with an entry current
 * (sdk/docs/pmode.md section 3). Pointers go in before counts; the slot words go in last and come
 * out first.
 */
#include "pmode_int.h"

#define FPM_BASE 1u		/* API value of Natural, whose members and rules the entries take */

#define FPR_REC_HEAD 0x07D0006Fu	/* u16 id 0x6F, u16 0x7D0 */
#define FPR_NCONDS 32u
#define FPR_NREMAPS 11u
#define FPR_FNV_CONDS 0xB0FF742Eu	/* FNV-1a of the stock image's bytes */
#define FPR_FNV_REMAPS 0xA83B0712u
#define FPR_CHECK_WORD (FW_SETTING_VALUE_CHECKS + 8u)	/* 0x6F's check fn */
#define FPR_CHECK_STOCK 0x6029E24Cu

#define FPS_NTAB 3u

#define FPI_RET 0x6097F925u	/* `ret [d2],16`: the holes' case, no image written */
#define FPI_COPY (FENYKL_PMODE_LOOK_MAX + 1u)	/* words of the jump table copy */
#define FPI_CMP 0xA0u		/* `cmp imm8,d0`, then the bound */
#define FPI_BOUND_STOCK 0x1Bu
#define FPI_ADJ 0xFFFFFFFFu	/* the slot's partner word: a non-virtual call */
#define FPI_TABLES_BYTES 0x170u	/* data.pmode_lv_images and _indexes */
#define FPI_TABLES_FNV 0x5073CE00u
#define FPI_V_IMAGE 0x1Eu	/* u16 viewer +0x1E, GUI slot 0x2C +0x1A: the image, 0 hidden */
#define FPI_V_INDEX 0x220u	/* u8, GUI slot 0x2D +4 */
#define FPI_V_DONE 0x221u	/* u8, 2 once the stock table path ran */
#define FPI_DONE 2u

#define FPC_TABLE_BYTES 0xB8u	/* data.scp_pmode_cell_strings */
#define FPC_TABLE_FNV 0x295CD9A4u
#define FPC_LABELS_BYTES 0x118u	/* data.scp_pmode_labels: kinds 0xD, 0x10, 0x11 */
#define FPC_LABELS_FNV 0xB10F588Bu
#define FPC_LABEL_KEY 1u	/* Natural: in all three label tables, neither art nor Monotone */
/* Viewer and panel alike (the panel holds GUI slot 0x33 at the same offset +0x5C0). */
#define FPC_V_LANG 0x6C0u	/* u16, slot 0x33 +0x100: the cell's string id, 0 hidden */
#define FPC_V_STATE 0x6C3u	/* u8, 0 empty, 1 drawn, 2 drawn under the cursor */
#define FPC_V_KIND 0x5B8u	/* u16, the kind of the cell under the cursor */
#define FPC_V_LABEL 0x5C0u	/* u16, slot 0x33 +0: the header's string id */
#define FPC_V_FLAGS 0x5C3u	/* u8, bit 1: an art value, the panel shows the art cell */
#define FPC_FLAG_ART 0x2u
#define FPC_KIND_PMODE 0xDu
#define FPC_P_WIDGETS 0x318u	/* panel: widget pointers by id, 0xA6 of them */
#define FPC_W_CELL 0x41u	/* the Picture Mode cell's text widget */
#define FPC_ESC 6u		/* "@XXXX@", an icon glyph */
#define FPC_TEXT 40u
#define FPC_NSLOTS 5u

struct fpr_shared {
	uint32_t conds[FPR_NCONDS][4];
	uint32_t remaps[FPR_NREMAPS][FPM_STOCK + FENYKL_PMODE_MAX];	/* u16 from | u16 to << 16 */
	uint32_t nvals;			/* values the check allows */
	uint32_t vals[FENYKL_PMODE_MAX];
};

struct fps_shared {
	uint32_t tab[FPS_NTAB][FPM_STOCK + FENYKL_PMODE_MAX][3];
	uint32_t lc[FPI_COPY];	/* the Live Control icon's jump table, read by the switch */
};

struct fpr_state {
	unsigned int n;			/* entries in the copies */
	unsigned int rule_words;	/* of the two rule words swapped */
	unsigned int scp_words;
	unsigned int lv_words;		/* of the hole entries' jump-table words swapped */
	unsigned int lv_n;		/* hole entries */
	uint32_t lv_value[FENYKL_PMODE_MAX], lv_label[FENYKL_PMODE_MAX];
	bool lc_code;			/* an entry past the stock bound: the code patches */
	unsigned int lc_words;		/* of the pointer and the bound patched */
	uint16_t lv_image[FENYKL_PMODE_ICONS];	/* by icon, from the stock tables */
	uint8_t lv_index[FENYKL_PMODE_ICONS];
	uint16_t scp_lang[FENYKL_PMODE_ICONS];	/* by icon, from the stock table */
	uint16_t scp_label[3];		/* by cursor kind 0xD, 0x10, 0x11 */
	uint16_t scp_text[FPC_TEXT];	/* the cell's inline text */
};

static FENYKL_SHARED struct fpr_shared fpr_sh;
static FENYKL_SHARED struct fps_shared fps_sh;
static struct fpr_state fpr;

/* The stock API value of each enum fenykl_pmode_icon. */
static const uint8_t fpi_value[FENYKL_PMODE_ICONS] = {
	[FENYKL_PMODE_ICON_NATURAL] = 1, [FENYKL_PMODE_ICON_VIVID] = 0,
	[FENYKL_PMODE_ICON_MUTED] = 2, [FENYKL_PMODE_ICON_PORTRAIT] = 5,
	[FENYKL_PMODE_ICON_MONOTONE] = 3, [FENYKL_PMODE_ICON_CUSTOM] = 6,
	[FENYKL_PMODE_ICON_IENHANCE] = 7,
};

/* The v1.4 jump table of the Live Control icon switch 0x6097F881, by API value. */
static const uint32_t fpi_stock[FPM_LV_CASES] = {
	0x6097F8ADu, 0x6097F8B2u, 0x6097F8B7u, 0x6097F8C1u, FPI_RET, 0x6097F8BCu, 0x6097F8C6u,
	0x6097F8A8u, 0x6097F8D5u, 0x6097F8DAu, 0x6097F8DFu, 0x6097F8E4u, 0x6097F8E9u, 0x6097F8EEu,
	0x6097F8F3u, 0x6097F8F8u, 0x6097F8FEu, 0x6097F904u, 0x6097F90Au, 0x6097F910u, 0x6097F8D0u,
	0x6097F8CBu, FPI_RET, FPI_RET, FPI_RET, FPI_RET, 0x6097F916u, 0x6097F91Cu,
};

static volatile struct fpr_shared *fpr_shared(void);

/* The stock API value whose icons icon borrows. */
static unsigned int fpm_icon_value(unsigned int icon)
{
	return fpi_value[icon];
}

/* The value check of 0x6F while installed: our values allowed (0), the others as stock. Entered
   with `calls` like the stock check, D0 = value, D1 = a flag. */
static unsigned int fpm_value_check(unsigned int value, unsigned int flag)
{
	volatile struct fpr_shared *s = fpr_shared();

	for (unsigned int i = 0; i < s->nvals; i++)
		if (s->vals[i] == (value & 0xFFFFu))
			return 0;
	return fw_call_setting_value_check(FPR_CHECK_STOCK, value, flag);
}
FENYKL_CALLBACK(setting_value_check, fpm_value_check);

/* Words of the SCP item: the stock values, in install order (3 pointers, 2 counts). */
static const struct fpm_expect fps_words[] = {
	{ FW_SCP_ITEM_PMODE + 0x04u, FW_SCP_PMODE_ICONS },
	{ FW_SCP_ITEM_PMODE + 0x08u, FW_SCP_PMODE_ICONS2 },
	{ FW_SCP_ITEM_PMODE + 0x24u, FW_SCP_PMODE_TEXT },
	{ FW_SCP_ITEM_PMODE + 0x0Cu, FPM_STOCK },
	{ FW_SCP_ITEM_PMODE + 0x28u, FPM_STOCK },
};

/* The rest of the item, unchanged. */
static const struct fpm_expect fps_record[] = {
	{ FW_SCP_ITEM_PMODE, 0x19 }, { FW_SCP_ITEM_PMODE + 0x10u, 0 },
	{ FW_SCP_ITEM_PMODE + 0x14u, 0 }, { FW_SCP_ITEM_PMODE + 0x18u, 0 },
	{ FW_SCP_ITEM_PMODE + 0x1Cu, 0x60D425A4u }, { FW_SCP_ITEM_PMODE + 0x20u, 1 },
	{ FW_SCP_ITEM_PMODE + 0x2Cu, 0 }, { FW_SCP_ITEM_PMODE + 0x30u, 0 },
};

static volatile struct fpr_shared *fpr_shared(void)
{
	return FENYKL_SHARED_PTR(fpr_sh);
}

static volatile struct fps_shared *fps_shared(void)
{
	return FENYKL_SHARED_PTR(fps_sh);
}

/* --- the mode rule --- */

static uint32_t fpr_cond(unsigned int i, unsigned int w)
{
	return fenykl_rd32(FW_PMODE_RULE_CONDS + 16u * i + 4u * w);
}

int fpm_rule_check(void)
{
	static const struct fpm_expect words[] = {
		{ FW_PMODE_RULE, FPR_REC_HEAD }, { FW_PMODE_RULE + 4u, FW_PMODE_RULE_CONDS },
		{ FW_PMODE_RULE + 8u, FPR_NCONDS }, { FW_PMODE_RULE + 12u, 0 },
		{ FW_PMODE_RULE + 16u, 0 },
		{ FW_SETTING_VALUE_CHECKS, FPM_ID }, { FW_SETTING_VALUE_CHECKS + 4u, 0 },
		{ FPR_CHECK_WORD, FPR_CHECK_STOCK }, { FW_SETTING_VALUE_CHECKS + 12u, 0x1F9 },
		{ FW_SETTING_VALUE_CHECKS + 16u, 0 }, { FW_SETTING_VALUE_CHECKS + 20u, FPR_CHECK_STOCK },
		{ FW_SETTING_VALUE_CHECKS + 24u, 0x1FA }, { FW_SETTING_VALUE_CHECKS + 28u, 0 },
		{ FW_SETTING_VALUE_CHECKS + 32u, FPR_CHECK_STOCK },
		{ FW_SETTING_VALUE_CHECKS + 36u, 3 },
	};
	uint32_t found = fpm_bucket_find(FW_MODE_RULE_HASH + 4u * (FPM_ID & 0x1Fu)), hc, hr;
	bool ok;

	if (!found)
		return FPM_EAGAIN;
	ok = fpm_expect_words("rule", words, FPM_N(words));
	if (found != FW_PMODE_RULE) {
		fenykl_log_err(&fenykl_pmode_log, "rule lookup: %08x, want %08x", found,
			       FW_PMODE_RULE);
		ok = false;
	}
	hc = fpm_fnv(FW_PMODE_RULE_CONDS, 16u * FPR_NCONDS);
	hr = fpm_fnv(FW_PMODE_RULE_REMAPS, FW_PMODE_RULE_CONDS - FW_PMODE_RULE_REMAPS);
	if (hc != FPR_FNV_CONDS || hr != FPR_FNV_REMAPS) {
		fenykl_log_err(&fenykl_pmode_log, "rule data: FNV %08x %08x, image %08x %08x", hc,
			       hr, FPR_FNV_CONDS, FPR_FNV_REMAPS);
		ok = false;
	}
	return ok ? 0 : FPM_ESTOCK;
}

/* The pair of remap r (stock) for value v: its target, or -1. */
static int fpr_target(uint32_t r, unsigned int v)
{
	for (unsigned int k = 0; k < FPM_STOCK; k++)
		if (fenykl_rd16(r + 4u * k) == v)
			return fenykl_rd16(r + 4u * k + 2u);
	return -1;
}

static bool fpr_constant(uint32_t r)
{
	for (unsigned int k = 1; k < FPM_STOCK; k++)
		if (fenykl_rd16(r + 4u * k + 2u) != fenykl_rd16(r + 2u))
			return false;
	return true;
}

/* The copies: conditions verbatim but for their remap pointer and count, n pairs added to each
   remap. false: a remap that is not one of the 11 stock ones of 23 pairs, or has no pair for
   Natural. */
static bool fpr_build(const struct fenykl_pmode *const *l, unsigned int n)
{
	volatile struct fpr_shared *s = fpr_shared();
	uint32_t stock[FPR_NREMAPS];
	unsigned int nr = 0;

	for (unsigned int i = 0; i < FPR_NCONDS; i++) {
		uint32_t r = fpr_cond(i, 2), cnt = fpr_cond(i, 3);
		unsigned int k;
		bool self;
		int t;

		for (k = 0; k < nr && stock[k] != r; k++)
			;
		if (k == nr) {
			t = fpr_target(r, FPM_BASE);
			if (nr == FPR_NREMAPS || (cnt & 0xFFFFu) != FPM_STOCK ||
			    r < FW_PMODE_RULE_REMAPS || r >= FW_PMODE_RULE_CONDS || t < 0) {
				fenykl_log_err(&fenykl_pmode_log, "rule cond %u: remap %08x n %u, "
					       "Natural -> %d", i, r, cnt & 0xFFFFu, t);
				return false;
			}
			stock[nr++] = r;
			for (unsigned int p = 0; p < FPM_STOCK; p++)
				s->remaps[k][p] = fenykl_rd32(r + 4u * p);
			self = !fpr_constant(r) && (uint32_t)t == FPM_BASE;
			for (unsigned int e = 0; e < n; e++) {
				uint32_t v = l[e]->value;

				s->remaps[k][FPM_STOCK + e] = v | (self ? v : (uint32_t)t) << 16;
			}
		}
		s->conds[i][0] = fpr_cond(i, 0);
		s->conds[i][1] = fpr_cond(i, 1);
		s->conds[i][2] = (uint32_t)s->remaps[k];
		s->conds[i][3] = (cnt & 0xFFFF0000u) | (FPM_STOCK + n);
	}
	for (unsigned int e = 0; e < n; e++)
		s->vals[e] = l[e]->value;
	s->nvals = n;
	return true;
}

static uint32_t fpr_word_addr(unsigned int i)
{
	return i ? FPR_CHECK_WORD : FW_PMODE_RULE + 4u;
}

static uint32_t fpr_word_stock(unsigned int i)
{
	return i ? FPR_CHECK_STOCK : FW_PMODE_RULE_CONDS;
}

static uint32_t fpr_word_ours(unsigned int i)
{
	return i ? FENYKL_CB(setting_value_check, fpm_value_check) : (uint32_t)fpr_shared()->conds;
}

void fpm_rule_remove(void)
{
	while (fpr.rule_words) {
		unsigned int i = --fpr.rule_words;

		if (fpm_cas(fpr_word_addr(i), fpr_word_ours(i), fpr_word_stock(i)))
			continue;
		fenykl_log_err(&fenykl_pmode_log, "rule remove: %08x holds %08x, not ours: left",
			       fpr_word_addr(i), fenykl_rd32(fpr_word_addr(i)));
	}
}

int fpm_rule_install(const struct fenykl_pmode *const *l, unsigned int n)
{
	if (fpm_rule_check() || !fpr_build(l, n))
		return FPM_ESTOCK;
	for (; fpr.rule_words < 2; fpr.rule_words++) {
		unsigned int i = fpr.rule_words;

		if (fpm_cas(fpr_word_addr(i), fpr_word_stock(i), fpr_word_ours(i)))
			continue;
		fenykl_log_err(&fenykl_pmode_log, "rule install: %08x holds %08x: rolled back",
			       fpr_word_addr(i), fenykl_rd32(fpr_word_addr(i)));
		fpm_rule_remove();
		return FPM_ESTOCK;
	}
	return 0;
}

/* --- the SCP cell, the Live Control icon and the live-view icon --- */

/* Each stock table holds the 23 stock values in list order. */
static bool fps_check_tables(void)
{
	for (unsigned int t = 0; t < FPS_NTAB; t++) {
		for (unsigned int i = 0; i < FPM_STOCK; i++) {
			uint32_t v = fenykl_rd32(fps_words[t].value + 12u * i);
			uint32_t x = fenykl_rd32(FW_PMODE_XLAT + 4u * i);

			if (v == x)
				continue;
			fenykl_log_err(&fenykl_pmode_log, "scp table %08x entry %u: value %x, want %x",
				       fps_words[t].value, i, v, x);
			return false;
		}
	}
	return true;
}

/* The switch's pointer immediate and bound, read as the CPU fetches them. */
static uint32_t fpi_table_ptr(void)
{
	return fenykl_rd32((uint32_t)FENYKL_UNCACHED(FW_PMODE_LC_ICON_TABLE));
}

static uint32_t fpi_bound(void)
{
	uint32_t a = (uint32_t)FENYKL_UNCACHED(FW_PMODE_LC_ICON_BOUND);

	return fenykl_rd8(a) | fenykl_rd8(a + 1u) << 8;
}

/* An entry past the stock bound: the switch's code gets patched. */
static bool fpi_lc_code(const struct fenykl_pmode *const *l, unsigned int n)
{
	for (unsigned int e = 0; e < n; e++)
		if (l[e]->value >= FPM_LV_CASES)
			return true;
	return false;
}

int fpm_lc_check(const struct fenykl_pmode *const *l, unsigned int n)
{
	uint32_t table, bound;

	if (!fpi_lc_code(l, n))
		return 0;
	table = fpi_table_ptr();
	bound = fpi_bound();
	if (table == FW_PMODE_LV_ICON_CASES && bound == (FPI_CMP | FPI_BOUND_STOCK << 8))
		return 0;
	fenykl_log_err(&fenykl_pmode_log, "LC icon switch: table %08x, cmp %04x", table, bound);
	return FPM_ESTOCK;
}

/* The stock table's 28 words. */
static bool fpi_check(void)
{
	bool ok = true;

	for (unsigned int v = 0; v < FPM_LV_CASES; v++) {
		uint32_t a = FW_PMODE_LV_ICON_CASES + 4u * v, w = fenykl_rd32(a);

		if (w == fpi_stock[v])
			continue;
		fenykl_log_err(&fenykl_pmode_log, "LC icon case %x: %08x holds %08x, want %08x", v,
			       a, w, fpi_stock[v]);
		ok = false;
	}
	return ok;
}

/* The viewer callback's pair and the two stock tables it searches. */
static bool fpi_lv_check(void)
{
	const struct fpm_expect words[] = {
		{ fenykl_slot_pmode_lv_icon.address - 4u, FPI_ADJ },
		{ fenykl_slot_pmode_lv_icon.address, fenykl_slot_pmode_lv_icon.expected },
	};
	bool ok = fpm_expect_words("lv icon callback", words, FPM_N(words));
	uint32_t h = fpm_fnv(FW_PMODE_LV_IMAGES, FPI_TABLES_BYTES);

	if (h == FPI_TABLES_FNV)
		return ok;
	fenykl_log_err(&fenykl_pmode_log, "lv icon tables: FNV %08x, image %08x", h,
		       FPI_TABLES_FNV);
	return false;
}

static bool fpc_check_fnv(const char *what, uint32_t a, uint32_t n, uint32_t want)
{
	uint32_t h = fpm_fnv(a, n);

	if (h == want)
		return true;
	fenykl_log_err(&fenykl_pmode_log, "%s: FNV %08x, image %08x", what, h, want);
	return false;
}

/* The SCP viewer callbacks' pairs, the panel's two vtable words and the stock tables they search. */
static bool fpc_check(void)
{
	const struct fpm_expect words[] = {
		{ fenykl_slot_pmode_scp_cell.address - 4u, FPI_ADJ },
		{ fenykl_slot_pmode_scp_cell.address, fenykl_slot_pmode_scp_cell.expected },
		{ fenykl_slot_pmode_scp_label.address - 4u, FPI_ADJ },
		{ fenykl_slot_pmode_scp_label.address, fenykl_slot_pmode_scp_label.expected },
		{ fenykl_slot_pmode_scp_panel_fill.address,
		  fenykl_slot_pmode_scp_panel_fill.expected },
		{ fenykl_slot_pmode_scp_panel_data.address,
		  fenykl_slot_pmode_scp_panel_data.expected },
	};
	bool ok = fpm_expect_words("scp cell callback", words, FPM_N(words));

	ok = fpc_check_fnv("scp cell table", FW_SCP_PMODE_CELL_STRINGS, FPC_TABLE_BYTES,
			   FPC_TABLE_FNV) && ok;
	return fpc_check_fnv("scp label tables", FW_SCP_PMODE_LABELS, FPC_LABELS_BYTES,
			     FPC_LABELS_FNV) && ok;
}

int fpm_scp_check(void)
{
	bool ok = fpm_expect_words("scp item", fps_words, FPM_N(fps_words));

	ok = fpm_expect_words("scp item", fps_record, FPM_N(fps_record)) && ok;
	ok = fps_check_tables() && ok;
	ok = fpi_lv_check() && ok;
	ok = fpc_check() && ok;
	return fpi_check() && ok ? 0 : FPM_ESTOCK;
}

static uint32_t fps_word_ours(unsigned int i)
{
	return i < FPS_NTAB ? (uint32_t)fps_shared()->tab[i] : FPM_STOCK + fpr.n;
}

static bool fps_build(const struct fenykl_pmode *const *l, unsigned int n)
{
	volatile struct fps_shared *s = fps_shared();

	for (unsigned int t = 0; t < FPS_NTAB; t++) {
		uint32_t src = fps_words[t].value;

		for (unsigned int i = 0; i < FPM_STOCK; i++)
			for (unsigned int w = 0; w < 3; w++)
				s->tab[t][i][w] = fenykl_rd32(src + 12u * i + 4u * w);
		for (unsigned int e = 0; e < n; e++) {
			uint32_t want = t < FPS_NTAB - 1u ? fpm_icon_value(l[e]->icon) : FPM_BASE;
			unsigned int b;

			for (b = 0; b < FPM_STOCK && s->tab[t][b][0] != want; b++)
				;
			if (b == FPM_STOCK) {
				fenykl_log_err(&fenykl_pmode_log, "scp table %08x: no entry for %x", src,
					       want);
				return false;
			}
			s->tab[t][FPM_STOCK + e][0] = l[e]->value;
			s->tab[t][FPM_STOCK + e][1] = s->tab[t][b][1];
			s->tab[t][FPM_STOCK + e][2] = s->tab[t][b][2];
		}
	}
	for (unsigned int e = 0; e < n; e++) {
		s->tab[FPS_NTAB - 1u][FPM_STOCK + e][1] = FPM_KIND_INLINE;
		s->tab[FPS_NTAB - 1u][FPM_STOCK + e][2] = (uint32_t)l[e]->title;
	}
	return true;
}

/* The second word of value v's pair in the stock table {u32 value, u32 x} [n] at t, 0 if none. */
static uint32_t fpi_lookup(uint32_t t, unsigned int n, unsigned int v)
{
	for (unsigned int i = 0; i < n; i++)
		if (fenykl_rd32(t + 8u * i) == v)
			return fenykl_rd32(t + 8u * i + 4u);
	return 0;
}

/* The jump-table words of the hole entries: the value's word gets its icon mode's case label; with
   an entry past the stock bound, the table copy (the stock words, the free values' `ret`, each
   entry's label). Then each icon's image and index for the viewer callback, from the tables
   fpi_lv_check pinned, its SCP cell string id and the SCP header labels from the tables fpc_check
   pinned. */
static void fpi_build(const struct fenykl_pmode *const *l, unsigned int n)
{
	volatile struct fps_shared *s = fps_shared();

	fpr.lv_n = 0;
	fpr.lc_code = fpi_lc_code(l, n);
	for (unsigned int v = 0; v < FPI_COPY; v++)
		s->lc[v] = v < FPM_LV_CASES ? fpi_stock[v] : FPI_RET;
	for (unsigned int e = 0; e < n; e++) {
		uint32_t label = fpi_stock[fpm_icon_value(l[e]->icon)];

		s->lc[l[e]->value] = label;
		if (l[e]->value >= FPM_LV_CASES)
			continue;
		fpr.lv_value[fpr.lv_n] = l[e]->value;
		fpr.lv_label[fpr.lv_n++] = label;
	}
	for (unsigned int i = 0; i < FENYKL_PMODE_ICONS; i++) {
		unsigned int v = fpm_icon_value(i);

		fpr.lv_image[i] = (uint16_t)fpi_lookup(FW_PMODE_LV_IMAGES, FPM_STOCK, v);
		fpr.lv_index[i] = (uint8_t)fpi_lookup(FW_PMODE_LV_INDEXES, FPM_STOCK, v);
		fpr.scp_lang[i] = (uint16_t)fpi_lookup(FW_SCP_PMODE_CELL_STRINGS, FPM_STOCK, v);
	}
	fpr.scp_label[0] = (uint16_t)fpi_lookup(FW_SCP_PMODE_LABELS, FPM_STOCK, FPC_LABEL_KEY);
	fpr.scp_label[1] = (uint16_t)fpi_lookup(FW_SCP_PMODE_LABELS + 8u * FPM_STOCK, 6u,
						FPC_LABEL_KEY);
	fpr.scp_label[2] = (uint16_t)fpi_lookup(FW_SCP_PMODE_LABELS + 8u * (FPM_STOCK + 6u), 6u,
						FPC_LABEL_KEY);
}

/* The LV info viewer's Picture Mode icon callback (A0 = viewer): the stock one, then, on CPU0, if
   its table path ran and found no image while an entry is current, the entry's icon mode's. The
   done byte is cleared first so a gate return never reads a previous call's 2. */
static void fpi_lv_icon(void *viewer)
{
	const struct fenykl_pmode *p;
	uint32_t v = (uint32_t)viewer;

	fenykl_wr8(v + FPI_V_DONE, 0);
	fw_orig_pmode_lv_icon(viewer);
	if (FENYKL_CORE_ID() != 0)
		return;
	if (fenykl_rd8(v + FPI_V_DONE) != FPI_DONE || fenykl_rd16(v + FPI_V_IMAGE))
		return;
	p = fenykl_pmode_current();
	if (!p)
		return;
	fenykl_wr16(v + FPI_V_IMAGE, fpr.lv_image[p->icon]);
	fenykl_wr8(v + FPI_V_INDEX, fpr.lv_index[p->icon]);
}
FENYKL_CALLBACK(gui_obj_method, fpi_lv_icon);

/* The full SCP viewer's Picture Mode cell callback (A0 = viewer): the stock one, then, on CPU0, if
   it returned at its gate (state still 0) while an entry is current, the entry's icon mode's
   string id and the state the stock path stores. */
static void fpc_scp_cell(void *viewer)
{
	const struct fenykl_pmode *p;
	uint32_t v = (uint32_t)viewer;

	fw_orig_pmode_scp_cell(viewer);
	if (FENYKL_CORE_ID() != 0 || fenykl_rd8(v + FPC_V_STATE))
		return;
	p = fenykl_pmode_current();
	if (!p)
		return;
	fenykl_wr16(v + FPC_V_LANG, fpr.scp_lang[p->icon]);
	fenykl_wr8(v + FPC_V_STATE, fenykl_rd16(v + FPC_V_KIND) == FPC_KIND_PMODE ? 2 : 1);
}
FENYKL_CALLBACK(gui_obj_method, fpc_scp_cell);

/* The full SCP viewer's header callback (A0 = viewer): the stock one, then, on CPU0 with an entry
   current, the label of the cursor's cell kind, which the stock tables have no entry for. */
static void fpc_scp_label(void *viewer)
{
	uint32_t v = (uint32_t)viewer;
	unsigned int kind;

	fw_orig_pmode_scp_label(viewer);
	if (FENYKL_CORE_ID() != 0 || !fenykl_pmode_current())
		return;
	kind = fenykl_rd16(v + FPC_V_KIND);
	if (kind == FPC_KIND_PMODE)
		fenykl_wr16(v + FPC_V_LABEL, fpr.scp_label[0]);
	else if (kind == 0x10u || kind == 0x11u)
		fenykl_wr16(v + FPC_V_LABEL, fpr.scp_label[kind - 0xFu]);
}
FENYKL_CALLBACK(gui_obj_method, fpc_scp_label);

/* The length of the icon glyph escape "@XXXX@" s starts with, 0 if none. */
static unsigned int fpc_esc(const uint16_t *s)
{
	if (s[0] != '@')
		return 0;
	for (unsigned int i = 1; i < FPC_ESC - 1u; i++)
		if (!s[i] || s[i] == '@')
			return 0;
	return s[FPC_ESC - 1u] == '@' ? FPC_ESC : 0;
}

/* After the SCP panel showed the cell's string id: on CPU0 with an entry current and the non-art
   cell drawn, its widget gets the string's leading icon glyph escape (and the spaces after it, as
   the stock strings have them) followed by the entry's title. Set again on every call: the stock
   setter returns early on an equal text. */
static void fpc_title(uint32_t panel)
{
	const struct fenykl_pmode *p = fenykl_pmode_current();
	uint16_t *t = fpr.scp_text;
	const uint16_t *s;
	const char *c;
	unsigned int n = 0;
	uint32_t w, lang;

	if (FENYKL_CORE_ID() != 0 || !p)
		return;
	lang = fenykl_rd16(panel + FPC_V_LANG);
	if ((fenykl_rd8(panel + FPC_V_FLAGS) & FPC_FLAG_ART) || !fenykl_rd8(panel + FPC_V_STATE) ||
	    !lang)
		return;
	w = fenykl_rd32(panel + FPC_P_WIDGETS + 4u * FPC_W_CELL);
	if (!w)
		return;
	s = fw_gui_res_string(lang);
	if (fpc_esc(s)) {
		for (; n < FPC_ESC; n++)
			t[n] = s[n];
		for (; s[n] == ' ' && n < FPC_ESC + 2u; n++)
			t[n] = ' ';
	}
	for (c = p->title; *c && n < FPC_TEXT - 1u; c++)
		t[n++] = (uint8_t)*c;
	t[n] = 0;
	fw_gui_widget_set_text((void *)w, t);
}

/* The full SCP panel's first fill (A0 = panel): the stock one, then the cell's title. */
static void fpc_panel_fill(void *panel, void *app, uint32_t arg)
{
	fw_orig_pmode_scp_panel_fill(panel, app, arg);
	fpc_title((uint32_t)panel);
}
FENYKL_CALLBACK(gui_panel_fill, fpc_panel_fill);

/* The full SCP panel's data change (A0 = panel, A1 = the changed slots): the stock one, then the
   cell's title. */
static void fpc_panel_data(void *panel, void *changed)
{
	fw_orig_pmode_scp_panel_data(panel, changed);
	fpc_title((uint32_t)panel);
}
FENYKL_CALLBACK(gui_data_changed, fpc_panel_data);

struct fpc_slot {
	struct fenykl_slot *slot;
	uint32_t fn;
	const char *name;
};

/* The callback slots in install order. */
static void fpc_slots(struct fpc_slot *s)
{
	s[0] = (struct fpc_slot){ &fenykl_slot_pmode_lv_icon, FENYKL_CB(gui_obj_method, fpi_lv_icon),
				  "lv icon" };
	s[1] = (struct fpc_slot){ &fenykl_slot_pmode_scp_cell,
				  FENYKL_CB(gui_obj_method, fpc_scp_cell), "scp cell" };
	s[2] = (struct fpc_slot){ &fenykl_slot_pmode_scp_label,
				  FENYKL_CB(gui_obj_method, fpc_scp_label), "scp label" };
	s[3] = (struct fpc_slot){ &fenykl_slot_pmode_scp_panel_fill,
				  FENYKL_CB(gui_panel_fill, fpc_panel_fill), "scp panel fill" };
	s[4] = (struct fpc_slot){ &fenykl_slot_pmode_scp_panel_data,
				  FENYKL_CB(gui_data_changed, fpc_panel_data), "scp panel data" };
}

static uint32_t fpi_addr(unsigned int e)
{
	return FW_PMODE_LV_ICON_CASES + 4u * fpr.lv_value[e];
}

/* The switch's code: step 0 the table pointer, 1 the bound; on (stock -> ours) or off. 0 or a
   FENYKL_HOOK_E* (that step holds what it held). */
static int fpi_code(unsigned int step, bool on)
{
	const uint8_t stock[2] = { FPI_CMP, FPI_BOUND_STOCK };
	const uint8_t ours[2] = { FPI_CMP, FENYKL_PMODE_LOOK_MAX };
	uint32_t copy = (uint32_t)fps_shared()->lc, stock_table = FW_PMODE_LV_ICON_CASES;

	if (!step)
		return fenykl_code_patch_word(FW_PMODE_LC_ICON_TABLE, on ? stock_table : copy,
					      on ? copy : stock_table);
	return fenykl_code_patch(FW_PMODE_LC_ICON_BOUND, on ? stock : ours, on ? ours : stock, 2);
}

void fpm_scp_remove(void)
{
	struct fpc_slot sl[FPC_NSLOTS];

	fpc_slots(sl);
	for (unsigned int i = FPC_NSLOTS; i-- > 0;) {
		if (!fenykl_slot_restore(sl[i].slot))
			continue;
		fenykl_log_err(&fenykl_pmode_log, "%s remove: %08x holds %08x, not ours: left",
			       sl[i].name, sl[i].slot->address, fenykl_rd32(sl[i].slot->address));
	}
	/* the bound first: a value past 0x1B then returns before it reads the pointer. A bound
	   that stays keeps the pointer on the copy (valid for the boot), not the 28 stock words. */
	while (fpr.lc_words) {
		int r = fpi_code(--fpr.lc_words, false);

		if (!r)
			continue;
		fenykl_log_err(&fenykl_pmode_log, "LC icon code %u remove: %d: left%s",
			       fpr.lc_words, r, fpr.lc_words ? ", the pointer too" : "");
		fpr.lc_words = 0;
	}
	while (fpr.lv_words) {
		unsigned int e = --fpr.lv_words;

		if (fpm_cas(fpi_addr(e), fpr.lv_label[e], FPI_RET))
			continue;
		fenykl_log_err(&fenykl_pmode_log, "LC icon remove: %08x holds %08x, not ours: left",
			       fpi_addr(e), fenykl_rd32(fpi_addr(e)));
	}
	while (fpr.scp_words) {
		const struct fpm_expect *w = &fps_words[--fpr.scp_words];

		if (fpm_cas(w->addr, fps_word_ours(fpr.scp_words), w->value))
			continue;
		fenykl_log_err(&fenykl_pmode_log, "scp remove: %08x holds %08x, not ours: left",
			       w->addr, fenykl_rd32(w->addr));
	}
}

int fpm_scp_install(const struct fenykl_pmode *const *l, unsigned int n)
{
	struct fpc_slot sl[FPC_NSLOTS];

	if (fpm_scp_check() || !fps_build(l, n))
		return FPM_ESTOCK;
	fpi_build(l, n);
	fpr.n = n;
	for (; fpr.scp_words < FPM_N(fps_words); fpr.scp_words++) {
		const struct fpm_expect *w = &fps_words[fpr.scp_words];

		if (fpm_cas(w->addr, w->value, fps_word_ours(fpr.scp_words)))
			continue;
		fenykl_log_err(&fenykl_pmode_log, "scp install: %08x holds %08x: rolled back",
			       w->addr, fenykl_rd32(w->addr));
		fpm_scp_remove();
		return FPM_ESTOCK;
	}
	for (; fpr.lv_words < fpr.lv_n; fpr.lv_words++) {
		unsigned int e = fpr.lv_words;

		if (fpm_cas(fpi_addr(e), FPI_RET, fpr.lv_label[e]))
			continue;
		fenykl_log_err(&fenykl_pmode_log, "LC icon install: %08x holds %08x: rolled back",
			       fpi_addr(e), fenykl_rd32(fpi_addr(e)));
		fpm_scp_remove();
		return FPM_ESTOCK;
	}
	/* the copy before the pointer, the pointer before the bound */
	for (; fpr.lc_code && fpr.lc_words < 2u; fpr.lc_words++) {
		int r = fpi_code(fpr.lc_words, true);

		if (!r)
			continue;
		fenykl_log_err(&fenykl_pmode_log, "LC icon code %u install: %d: rolled back",
			       fpr.lc_words, r);
		fpm_scp_remove();
		return FPM_ESTOCK;
	}
	fpc_slots(sl);
	for (unsigned int i = 0; i < FPC_NSLOTS; i++) {
		if (!fenykl_slot_replace(sl[i].slot, sl[i].fn))
			continue;
		fenykl_log_err(&fenykl_pmode_log, "%s install: %08x holds %08x: rolled back",
			       sl[i].name, sl[i].slot->address, fenykl_rd32(sl[i].slot->address));
		fpm_scp_remove();
		return FPM_ESTOCK;
	}
	return 0;
}

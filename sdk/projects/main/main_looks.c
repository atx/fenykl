/*
 * main: custom looks (sdk/docs/looks.md). At plugin start, before the Picture Mode library starts,
 * reads C:\FENYKL.LKS, parses it and adds one Picture Mode entry per kept look, in file order, at
 * the values 0x1C.. (the pmode library installs them). While a look's row is current its effects
 * are in (main_looks_apply.c, where the body has look_tables); otherwise a look row develops as
 * Natural.
 */
#include "main_looks.h"
#include <pmode.h>

#define MLK_CHUNK 512u	/* bytes per read */
#define MLK_ID_PREFIX "look."
#define MLK_ID_LEN (sizeof(MLK_ID_PREFIX) - 1u + FENYKL_LOOKS_ID_MAX)
#define MLK_DIAG_LOG 40u	/* diagnostics logged in full; the rest only counted */
#define MLK_TEXT_MAX 40u	/* characters of a diagnostic's line logged */

_Static_assert(FENYKL_LOOKS_MAX == FENYKL_PMODE_LOOK_MAX - FENYKL_PMODE_LOOK_MIN + 1u,
	       "one Picture Mode value per look");
_Static_assert(MLK_ID_LEN <= FENYKL_PMODE_ID_MAX, "a look's entry id fits");
_Static_assert(FENYKL_LOOKS_NAME_MAX <= FENYKL_PMODE_TITLE_MAX, "a look's name fits a title");

/* The pmode icon of each look icon (enum fenykl_look_icon). */
static const uint8_t mlk_icons[] = {
	[FENYKL_LOOK_ICON_NATURAL] = FENYKL_PMODE_ICON_NATURAL,
	[FENYKL_LOOK_ICON_VIVID] = FENYKL_PMODE_ICON_VIVID,
	[FENYKL_LOOK_ICON_MUTED] = FENYKL_PMODE_ICON_MUTED,
	[FENYKL_LOOK_ICON_PORTRAIT] = FENYKL_PMODE_ICON_PORTRAIT,
	[FENYKL_LOOK_ICON_MONOTONE] = FENYKL_PMODE_ICON_MONOTONE,
	[FENYKL_LOOK_ICON_CUSTOM] = FENYKL_PMODE_ICON_CUSTOM,
};
_Static_assert(sizeof(mlk_icons) == FENYKL_LOOK_ICON_COUNT, "a pmode icon per look icon");

/* Per kept look, in one heap block taken once the file is parsed: the entry (caller-owned for the
   pmode library), the look and the entry's id, kept until power-off. */
#define MLK_ENTRY (sizeof(struct fenykl_pmode) + sizeof(struct fenykl_look) + MLK_ID_LEN + 1u)

struct mlk_state {
	struct fenykl_pmode *pm;	/* pm[n], then looks[n], then pm_id[n] */
	struct fenykl_look *looks;
	char (*pm_id)[MLK_ID_LEN + 1];
	uint32_t n;		/* looks kept */
	uint32_t rows;		/* entries added */
	uint32_t diags;		/* diagnostics of the parse */
	int32_t current;	/* look whose entry is current, -1 none (mlk_on_change) */
};

static struct mlk_state mlk;

FENYKL_LOG_MODULE(main_looks_log, "looks", FENYKL_LOG_INFO);

static FENYKL_CFG_GROUP(mlk_grp, "Looks", 5);
/* Read at plugin start only: a change takes effect at the next boot. */
FENYKL_CFG_BOOL(main_looks_on, "main.looks.on", "Custom looks", &mlk_grp, 1);

/* The look whose entry e is, -1 for none of ours. */
static int32_t mlk_index(const struct fenykl_pmode *e)
{
	if (e < mlk.pm || e >= mlk.pm + mlk.n)
		return -1;
	return (int32_t)(e - mlk.pm);
}

/* "look <id><what>" as copied text: the id lives in the heap block, where the log's %s does not
   reach (sdk/docs/logging.md 3). */
static void mlk_log_look(unsigned int level, int32_t look, const char *what)
{
	char msg[sizeof("look ") + FENYKL_LOOKS_ID_MAX + 16u];
	unsigned int n = 0;

	if (level > main_looks_log.level)
		return;
	for (const char *s = "look "; *s; s++)
		msg[n++] = *s;
	for (const char *s = mlk.looks[look].id; *s; s++)
		msg[n++] = *s;
	for (; *what && n < sizeof(msg); what++)
		msg[n++] = *what;
	fenykl_log_text(&main_looks_log, level, msg, n);
}

/* Setter side (GUI task) or the pmode library task: no I/O, no sleep. */
static void mlk_on_change(const struct fenykl_pmode *old, const struct fenykl_pmode *new)
{
	int32_t o = mlk_index(old), n = mlk_index(new);

	if (o >= 0)
		mlk_log_look(FENYKL_LOG_INFO, o, " off");
	main_looks_want(n);
	if (n >= 0)
		mlk_log_look(FENYKL_LOG_INFO, n, " on");
	mlk.current = n;
}

static void mlk_diag(void *ctx, const struct fenykl_looks_diag *d)
{
	static const uint8_t level[] = {
		[FENYKL_LOOKS_SCOPE_FILE] = FENYKL_LOG_ERROR,
		[FENYKL_LOOKS_SCOPE_LOOK] = FENYKL_LOG_WARN,
		[FENYKL_LOOKS_SCOPE_LINE] = FENYKL_LOG_INFO,
	};
	unsigned int lvl = level[fenykl_looks_code_scope[d->code]];

	(void)ctx;
	if (mlk.diags++ >= MLK_DIAG_LOG)
		return;
	fenykl_log(&main_looks_log, lvl, "line %u look %d: %s", d->line, d->look,
		   fenykl_looks_code_names[d->code]);
	/* the text is in the parser, valid only during this call: copied */
	if (d->len && lvl <= main_looks_log.level)
		fenykl_log_text(&main_looks_log, lvl, d->text,
				d->len < MLK_TEXT_MAX ? d->len : MLK_TEXT_MAX);
}

/*
 * Feeds the file to ps once, in chunks read into chunk (uncached), up to the first byte past
 * file_max: the bytes fed, or -1 when it does not open. rpc_fread returns 0 on error, as at the
 * end of the file: a read error ends the pass early (sdk/docs/looks.md 10).
 */
static int mlk_feed(struct fenykl_looks_parser *ps, char *chunk)
{
	void *fp = fenykl_fopen(FENYKL_LOOKS_PATH, "r");
	uint32_t total = 0;
	int n;

	if (!fp)
		return -1;
	/* no dirty line of the chunk may be written back over what the file server stores */
	fenykl_dcache_flush();
	while (total <= FENYKL_LOOKS_FILE_MAX) {
		n = fenykl_fread(chunk, 1, MLK_CHUNK, fp);
		if (n <= 0)
			break;
		fenykl_looks_feed(ps, chunk, (uint32_t)n);
		total += (uint32_t)n;
	}
	fenykl_fclose(fp);
	return (int)total;
}

static void mlk_add(uint32_t i)
{
	const struct fenykl_look *l = &mlk.looks[i];
	struct fenykl_pmode *e = &mlk.pm[i];
	char *id = mlk.pm_id[i];
	unsigned int k = 0;
	int r;

	for (const char *s = MLK_ID_PREFIX; *s; s++)
		id[k++] = *s;
	for (const char *s = l->id; *s; s++)
		id[k++] = *s;
	id[k] = 0;
	e->id = id;
	e->title = l->name;
	e->on_change = mlk_on_change;
	e->value = FENYKL_PMODE_LOOK_MIN + i;
	e->icon = mlk_icons[l->p.look.icon];
	/* Natural's sub-settings, kept per look by the pmode library */
	e->subs = true;
	r = fenykl_pmode_add(e);
	if (r) {
		/* the library's own line carries the code */
		mlk_log_look(FENYKL_LOG_ERROR, (int32_t)i, ": row refused");
		return;
	}
	mlk.rows++;
}

/* The block of n looks: entries, then looks (copied from parsed), then ids. */
static bool mlk_keep(const struct fenykl_look *parsed, uint32_t n)
{
	uint8_t *b = fenykl_malloc(n * MLK_ENTRY);

	if (!b) {
		fenykl_log_err(&main_looks_log, "%u looks: heap %u B refused: no rows", n,
			       n * MLK_ENTRY);
		return false;
	}
	mlk.pm = (struct fenykl_pmode *)b;
	mlk.looks = (struct fenykl_look *)(mlk.pm + n);
	mlk.pm_id = (char (*)[MLK_ID_LEN + 1])(mlk.looks + n);
	memcpy(mlk.looks, parsed, n * sizeof(*parsed));
	mlk.n = n;
	return true;
}

/*
 * Reads the file in two passes (sdk/docs/looks.md 5) and adds the kept looks' entries. The read
 * chunk (whole 64-byte lines, written by the file server and read only through the uncached
 * alias) and the parsed looks live on this frame for the load only.
 */
static void mlk_load(void)
{
	struct fenykl_looks_parser ps;
	struct fenykl_look parsed[FENYKL_LOOKS_MAX];
	char buf[MLK_CHUNK + 63u];
	char *chunk = FENYKL_UNCACHED(((uint32_t)buf + 63u) & ~63u);
	int n, r = 0;

	fenykl_looks_init(&ps, parsed, FENYKL_LOOKS_MAX, mlk_diag, NULL);
	do {
		n = mlk_feed(&ps, chunk);
		if (n < 0 && r == FENYKL_LOOKS_AGAIN) {
			fenykl_log_err(&main_looks_log, "%s gone at pass 2: no looks",
				       FENYKL_LOOKS_PATH);
			return;
		}
		if (n < 0) {
			fenykl_log_info(&main_looks_log, "no %s: no looks", FENYKL_LOOKS_PATH);
			return;
		}
	} while ((r = fenykl_looks_finish(&ps)) == FENYKL_LOOKS_AGAIN);
	if (mlk.diags > MLK_DIAG_LOG)
		fenykl_log_warn(&main_looks_log, "%u diagnostics, %u not logged", mlk.diags,
				mlk.diags - MLK_DIAG_LOG);
	if (r < 0) {
		fenykl_log_err(&main_looks_log, "%s rejected (%s): no looks", FENYKL_LOOKS_PATH,
			       fenykl_looks_code_names[-r]);
		return;
	}
	if (r && !mlk_keep(parsed, r))
		return;
	for (uint32_t i = 0; i < mlk.n; i++)
		mlk_add(i);
	fenykl_log_info(&main_looks_log, "%u bytes, %u looks, %u rows", n, mlk.n, mlk.rows);
	if (mlk.rows)
		main_looks_apply_start(mlk.looks);
}

void main_looks_start(void)
{
	mlk.current = -1;
	if (!main_looks_on) {
		fenykl_log_info(&main_looks_log, "custom looks off: no rows");
		return;
	}
	if (!fenykl_card_io_allowed()) {
		fenykl_log_warn(&main_looks_log, "card gate closed: no looks");
		return;
	}
	mlk_load();
}

void main_looks_status(void)
{
	fenykl_log_info(&main_looks_log, "status: looks %u rows %u, current %d", mlk.n, mlk.rows,
			mlk.current);
	if (mlk.rows)
		main_looks_apply_status();
}

void main_looks_set_level(unsigned int level)
{
	fenykl_log_set_level(&main_looks_log, level);
}

/*
 * The looks file parser and writer (sdk/lib/looks_parse.c) in the GDB simulator. For every vector
 * in t_vectors (the .lks files in tests/data/looks, assembled by tests/test_looks.py) it prints one
 * JSON line: the parse result (status, looks with their non-default parameters, diagnostics with
 * their text), the chunk sizes whose incremental parse differs from the parse of the whole buffer,
 * the canonical text written from the kept looks, and whether parsing that text again gives the
 * same looks without diagnostics. The test compares the lines with the expected results. Then the
 * limits that vectors cannot express: a max below and above FENYKL_LOOKS_MAX and the writer's
 * errors. Exit 0, or the number of the first failed check.
 */
#include <fenykl.h>
#include <looks.h>

uint32_t sim_exit_code = 99;
static uint32_t first_fail;

#define CHECK(n, cond)                          \
	do {                                    \
		if (!(cond) && !first_fail)     \
			first_fail = (n);       \
	} while (0)

void sim_write(const char *buf, unsigned int len);

struct t_vector {
	const char *name;
	const char *data;
	uint32_t len;
};

extern const struct t_vector t_vectors[];	/* ends with a NULL name */

#define T_DIAGS 64u

/* A diagnostic with a copy of its text, which is valid only during the callback. */
struct t_diag {
	struct fenykl_looks_diag d;
	char text[FENYKL_LOOKS_LINE_MAX];
};

struct t_result {
	int n;
	uint32_t ndiags;
	struct fenykl_look looks[FENYKL_LOOKS_MAX];
	struct t_diag diags[T_DIAGS];
};

/* Chunk sizes fed to the incremental parser, compared with one feed of the whole file. */
static const uint32_t t_chunks[] = { 1, 7, 512 };

/* again[] is larger than FENYKL_LOOKS_MAX to catch a max that is not clamped. */
static struct fenykl_look looks[FENYKL_LOOKS_MAX], again[FENYKL_LOOKS_MAX + 4];
static struct t_diag diags[T_DIAGS];
static uint32_t ndiags, diag_overflow;
static struct t_result whole;
static char canon[8192];
static char out[24576];
static uint32_t nout;

static void t_put(const char *s, uint32_t n)
{
	uint32_t i;

	for (i = 0; i < n && nout < sizeof(out); i++)
		out[nout++] = s[i];
}

static void t_puts(const char *s)
{
	uint32_t n = 0;

	while (s[n])
		n++;
	t_put(s, n);
}

static void t_int(int32_t v)
{
	char d[12];
	uint32_t i = sizeof(d);
	uint32_t u = v < 0 ? (uint32_t)-v : (uint32_t)v;

	do {
		d[--i] = (char)('0' + u % 10);
		u /= 10;
	} while (u);
	if (v < 0)
		d[--i] = '-';
	t_put(d + i, sizeof(d) - i);
}

static void t_str(const char *s, uint32_t n)
{
	static const char hex[] = "0123456789abcdef";
	uint32_t i;

	t_puts("\"");
	for (i = 0; i < n; i++) {
		uint8_t c = (uint8_t)s[i];
		char e[6] = { '\\', 'u', '0', '0', hex[c >> 4], hex[c & 15] };

		if (c == '"' || c == '\\') {
			t_put(e, 1);
			t_put(&s[i], 1);
		} else if (c < 0x20 || c > 0x7e) {
			t_put(e, 6);
		} else {
			t_put(&s[i], 1);
		}
	}
	t_puts("\"");
}

static void t_cstr(const char *s)
{
	uint32_t n = 0;

	while (s[n])
		n++;
	t_str(s, n);
}

static void t_diag(void *ctx, const struct fenykl_looks_diag *d)
{
	struct t_diag *td;
	uint32_t i;

	(void)ctx;
	if (ndiags == T_DIAGS || d->len > FENYKL_LOOKS_LINE_MAX) {
		diag_overflow++;
		return;
	}
	td = &diags[ndiags++];
	td->d = *d;
	for (i = 0; i < d->len; i++)
		td->text[i] = d->text[i];
}

static void t_look(const struct fenykl_look *l)
{
	bool first = true;
	uint32_t i;

	t_puts("{\"id\":");
	t_cstr(l->id);
	t_puts(",\"name\":");
	t_cstr(l->name);
	t_puts(",\"params\":{");
	for (i = 0; i < FENYKL_LOOKS_KEYS; i++) {
		const struct fenykl_looks_key *k = &fenykl_looks_keys[i];
		int32_t v = ((const int8_t *)&l->p)[k->offset];

		if (v == k->def)
			continue;
		if (!first)
			t_puts(",");
		first = false;
		t_cstr(k->key);
		t_puts(":");
		if (k->type == FENYKL_LOOKS_BOOL)
			t_puts(v ? "true" : "false");
		else if (k->type == FENYKL_LOOKS_ENUM)
			t_cstr(k->names[v]);
		else
			t_int(v);
	}
	t_puts("}}");
}

static bool t_streq(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

static bool t_same(const struct fenykl_look *a, const struct fenykl_look *b)
{
	return t_streq(a->id, b->id) && t_streq(a->name, b->name) &&
	       memcmp(&a->p, &b->p, sizeof(a->p)) == 0;
}

/* The file fed in chunks of the given size, once per pass. */
static int t_parse_chunked(const struct t_vector *v, uint32_t chunk)
{
	struct fenykl_looks_parser ps;
	uint32_t pos;
	int r;

	ndiags = 0;
	fenykl_looks_init(&ps, looks, FENYKL_LOOKS_MAX, t_diag, NULL);
	do {
		for (pos = 0; pos < v->len; pos += chunk)
			fenykl_looks_feed(&ps, v->data + pos, v->len - pos < chunk ? v->len - pos : chunk);
	} while ((r = fenykl_looks_finish(&ps)) == FENYKL_LOOKS_AGAIN);
	return r;
}

static bool t_same_diag(const struct t_diag *a, const struct t_diag *b)
{
	return a->d.line == b->d.line && a->d.look == b->d.look && a->d.code == b->d.code &&
	       a->d.len == b->d.len && memcmp(a->text, b->text, a->d.len) == 0;
}

/* The result in looks[] and diags[] equals the saved one of the whole buffer. */
static bool t_same_result(int n)
{
	uint32_t i;

	if (n != whole.n || ndiags != whole.ndiags)
		return false;
	for (i = 0; n > 0 && i < (uint32_t)n; i++)
		if (!t_same(&looks[i], &whole.looks[i]))
			return false;
	for (i = 0; i < ndiags; i++)
		if (!t_same_diag(&diags[i], &whole.diags[i]))
			return false;
	return true;
}

static void t_save(int n)
{
	uint32_t i;

	whole.n = n;
	whole.ndiags = ndiags;
	for (i = 0; i < FENYKL_LOOKS_MAX; i++)
		whole.looks[i] = looks[i];
	for (i = 0; i < ndiags; i++)
		whole.diags[i] = diags[i];
}

/* "chunks": the chunk sizes whose result differs from the whole buffer's. */
static void t_chunked(const struct t_vector *v)
{
	bool first = true;
	uint32_t i;

	t_puts(",\"chunks\":[");
	for (i = 0; i < sizeof(t_chunks) / sizeof(t_chunks[0]); i++) {
		if (t_same_result(t_parse_chunked(v, t_chunks[i])))
			continue;
		if (!first)
			t_puts(",");
		first = false;
		t_int((int32_t)t_chunks[i]);
	}
	t_puts("]");
}

static void t_vector(const struct t_vector *v)
{
	int n, len, m;
	uint32_t i;

	nout = 0;
	ndiags = 0;
	n = fenykl_looks_parse(v->data, v->len, looks, FENYKL_LOOKS_MAX, t_diag, NULL);
	t_save(n);
	t_puts("{\"vector\":");
	t_cstr(v->name);
	t_puts(",\"status\":");
	t_cstr(n < 0 ? fenykl_looks_code_names[-n] : "ok");
	t_puts(",\"looks\":[");
	for (i = 0; n > 0 && i < (uint32_t)n; i++) {
		if (i)
			t_puts(",");
		t_look(&looks[i]);
	}
	t_puts("],\"diags\":[");
	for (i = 0; i < ndiags; i++) {
		if (i)
			t_puts(",");
		t_puts("{\"line\":");
		t_int((int32_t)diags[i].d.line);
		t_puts(",\"look\":");
		t_int(diags[i].d.look);
		t_puts(",\"code\":");
		t_cstr(fenykl_looks_code_names[diags[i].d.code]);
		t_puts(",\"text\":");
		t_str(diags[i].text, diags[i].d.len);
		t_puts("}");
	}
	t_puts("]");
	t_chunked(v);
	if (n >= 0) {
		for (i = 0; i < (uint32_t)n; i++)
			looks[i] = whole.looks[i];
		len = fenykl_looks_write(looks, (uint32_t)n, canon, sizeof(canon));
		t_puts(",\"canon\":");
		t_str(canon, len < 0 ? 0 : (uint32_t)len);
		ndiags = 0;
		m = len < 0 ? -1 : fenykl_looks_parse(canon, (uint32_t)len, again, FENYKL_LOOKS_MAX,
						     t_diag, NULL);
		for (i = 0; m == n && i < (uint32_t)n; i++)
			if (!t_same(&looks[i], &again[i]))
				m = -1;
		t_puts(",\"reparse\":");
		t_puts(m == n && ndiags == 0 ? "true" : "false");
	}
	t_puts("}\n");
	sim_write(out, nout);
}

static const struct t_vector *t_find(const char *name)
{
	const struct t_vector *v;

	for (v = t_vectors; v->name; v++)
		if (t_streq(v->name, name))
			return v;
	return NULL;
}

static int t_parse(const struct t_vector *v, struct fenykl_look *out, uint32_t max)
{
	ndiags = 0;
	return fenykl_looks_parse(v->data, v->len, out, max, t_diag, NULL);
}

/* A file that changes between the passes: the second pass makes its own file-level checks. */
static void t_changed(void)
{
	const struct t_vector *good = t_find("canonical"), *cut = t_find("truncated");
	struct fenykl_looks_parser ps;

	CHECK(15, good && cut);
	if (!good || !cut)
		return;
	ndiags = 0;
	fenykl_looks_init(&ps, looks, FENYKL_LOOKS_MAX, t_diag, NULL);
	fenykl_looks_feed(&ps, good->data, good->len);
	CHECK(16, fenykl_looks_finish(&ps) == FENYKL_LOOKS_AGAIN && ndiags == 0);
	fenykl_looks_feed(&ps, cut->data, cut->len);
	CHECK(17, fenykl_looks_finish(&ps) == -FENYKL_LOOKS_NO_END && ndiags == 2 &&
			  diags[0].d.code == FENYKL_LOOKS_BAD_VALUE &&
			  diags[1].d.code == FENYKL_LOOKS_NO_END);
}

static void t_limits(void)
{
	const struct t_vector *canonical = t_find("canonical"), *many = t_find("too_many");
	struct fenykl_look bad[2];
	int n, len;

	CHECK(2, canonical && many);
	if (!canonical || !many)
		return;
	/* max below FENYKL_LOOKS_MAX: the 2nd and 3rd look are too many */
	n = t_parse(canonical, looks, 1);
	CHECK(3, n == 1 && ndiags == 2 && diags[0].d.code == FENYKL_LOOKS_TOO_MANY &&
		 diags[0].d.look == 1 && diags[1].d.look == 2);
	/* max above FENYKL_LOOKS_MAX: clamped, 11 good looks give 10 */
	n = t_parse(many, again, FENYKL_LOOKS_MAX + 4);
	CHECK(4, n == (int)FENYKL_LOOKS_MAX);
	/* the writer's space check at the exact length */
	n = t_parse(canonical, looks, FENYKL_LOOKS_MAX);
	len = fenykl_looks_write(looks, (uint32_t)n, canon, sizeof(canon));
	CHECK(5, n == 3 && len > 0);
	CHECK(6, fenykl_looks_write(looks, (uint32_t)n, canon, (uint32_t)len) == len);
	CHECK(7, fenykl_looks_write(looks, (uint32_t)n, canon, (uint32_t)len - 1) ==
			 FENYKL_LOOKS_ENOSPC);
	CHECK(8, fenykl_looks_write(looks, (uint32_t)n, canon, 0) == FENYKL_LOOKS_ENOSPC);
	/* the writer refuses what the parser would not keep */
	bad[0] = looks[0];
	bad[1] = looks[1];
	CHECK(9, fenykl_looks_write(bad, 2, canon, sizeof(canon)) > 0);
	bad[1].name[0] = ' ';
	CHECK(10, fenykl_looks_write(bad, 2, canon, sizeof(canon)) == FENYKL_LOOKS_EINVAL);
	bad[1].name[0] = '@';
	CHECK(14, fenykl_looks_write(bad, 2, canon, sizeof(canon)) == FENYKL_LOOKS_EINVAL);
	bad[1] = looks[1];
	bad[1].id[0] = 'T';
	CHECK(11, fenykl_looks_write(bad, 2, canon, sizeof(canon)) == FENYKL_LOOKS_EINVAL);
	bad[1] = looks[0];
	CHECK(12, fenykl_looks_write(bad, 2, canon, sizeof(canon)) == FENYKL_LOOKS_EINVAL);
	bad[1] = looks[1];
	bad[1].p.tone.shadows = 8;
	CHECK(13, fenykl_looks_write(bad, 2, canon, sizeof(canon)) == FENYKL_LOOKS_EINVAL);
	t_changed();
}

void plugin_main(uint32_t load_base, uint32_t image_size)
{
	const struct t_vector *v;

	(void)load_base;
	(void)image_size;
	for (v = t_vectors; v->name; v++)
		t_vector(v);
	CHECK(1, diag_overflow == 0);
	t_limits();
	sim_exit_code = first_fail;
}

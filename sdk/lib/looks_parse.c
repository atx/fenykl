/*
 * Looks file parser and writer (sdk/docs/looks.md, sdk/include/looks.h). The parser reads the file
 * in chunks, line by line, in two passes: the first checks the size, the header and the end line
 * and reports nothing until it ends, so that a rejected file has only its file-level diagnostic;
 * the second reads the looks. It buffers at most FENYKL_LOOKS_LINE_MAX bytes of a line.
 */
#include <stdbool.h>
#include <stddef.h>
#include <looks.h>

enum flks_section {
	FLKS_NONE,	/* before the first section */
	FLKS_LOOK,	/* a [look] being filled into out[n] */
	FLKS_EXTRA,	/* a [look] beyond max: skipped */
	FLKS_SKIP,	/* an unknown section: skipped */
};

enum flks_stage {
	FLKS_HEADER,	/* before the header line */
	FLKS_BODY,	/* before the end line */
	FLKS_AFTER,	/* after the end line, nothing reported yet (second pass) */
	FLKS_DONE,	/* nothing more to read in this pass */
};

/* seen[] slots after the schema keys. */
#define FLKS_SEEN_ID FENYKL_LOOKS_KEYS
#define FLKS_SEEN_NAME (FENYKL_LOOKS_KEYS + 1)

static const char flks_bom[3] = { '\xef', '\xbb', '\xbf' };

struct flks_line {
	const char *s;	/* trimmed; the first FENYKL_LOOKS_LINE_MAX bytes of an over-long line */
	uint32_t n;
	uint32_t no;	/* 1-based */
	bool over;	/* longer than FENYKL_LOOKS_LINE_MAX */
	bool eq;	/* has a '=', also past s[n] */
	char last;	/* last non-blank byte, also past s[n] */
};

static bool flks_blank(char c)
{
	return c == ' ' || c == '\t';
}

static bool flks_eq(const char *s, uint32_t n, const char *c)
{
	uint32_t i;

	for (i = 0; i < n; i++)
		if (c[i] == '\0' || c[i] != s[i])
			return false;
	return c[n] == '\0';
}

static uint32_t flks_strlen(const char *s)
{
	uint32_t n = 0;

	while (s[n])
		n++;
	return n;
}

static void flks_trim(const char **s, uint32_t *n)
{
	while (*n && flks_blank(**s)) {
		(*s)++;
		(*n)--;
	}
	while (*n && flks_blank((*s)[*n - 1]))
		(*n)--;
}

static void flks_diag(struct fenykl_looks_parser *ps, const struct flks_line *l, uint8_t code)
{
	struct fenykl_looks_diag d = {
		.line = l ? l->no : 0,
		.look = ps->section == FLKS_LOOK || ps->section == FLKS_EXTRA ? ps->look : -1,
		.code = code,
		.text = l ? l->s : NULL,
		.len = l ? l->n : 0,
	};

	if (fenykl_looks_code_scope[code] == FENYKL_LOOKS_SCOPE_LOOK)
		ps->bad = true;
	if (ps->fn)
		ps->fn(ps->ctx, &d);
}

/* [+-]digits, at most 4 digits. */
static bool flks_parse_int(const char *s, uint32_t n, int32_t *out)
{
	bool neg = false;
	int32_t v = 0;
	uint32_t i = 0;

	if (n && (s[0] == '+' || s[0] == '-')) {
		neg = s[0] == '-';
		i = 1;
	}
	if (i == n || n - i > 4)
		return false;
	for (; i < n; i++) {
		if (s[i] < '0' || s[i] > '9')
			return false;
		v = v * 10 + (s[i] - '0');
	}
	*out = neg ? -v : v;
	return true;
}

static bool flks_parse_value(const struct fenykl_looks_key *k, const char *s, uint32_t n,
			     int32_t *out)
{
	int32_t i;

	switch (k->type) {
	case FENYKL_LOOKS_BOOL:
		if (flks_eq(s, n, "on") || flks_eq(s, n, "off")) {
			*out = s[1] == 'n';
			return true;
		}
		return false;
	case FENYKL_LOOKS_ENUM:
		for (i = 0; i <= k->max; i++) {
			if (flks_eq(s, n, k->names[i])) {
				*out = i;
				return true;
			}
		}
		return false;
	default:
		return flks_parse_int(s, n, out) && *out >= k->min && *out <= k->max;
	}
}

static bool flks_id_ok(const char *s, uint32_t n)
{
	uint32_t i;

	if (n == 0 || n > FENYKL_LOOKS_ID_MAX)
		return false;
	for (i = 0; i < n; i++)
		if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '-'))
			return false;
	return true;
}

/* No space at either end: the parser trims values, so such a name would not round-trip. No '@':
   the camera's title strings use "@XXXX@" as a glyph escape. */
static bool flks_name_ok(const char *s, uint32_t n)
{
	uint32_t i;

	if (n == 0 || n > FENYKL_LOOKS_NAME_MAX || s[0] == ' ' || s[n - 1] == ' ')
		return false;
	for (i = 0; i < n; i++)
		if (s[i] < 0x20 || s[i] > 0x7e || s[i] == '@')
			return false;
	return true;
}

static void flks_copy(char *dst, const char *s, uint32_t n)
{
	uint32_t i;

	for (i = 0; i < n; i++)
		dst[i] = s[i];
	dst[n] = '\0';
}

void fenykl_looks_defaults(struct fenykl_look *look)
{
	uint32_t i;

	look->id[0] = '\0';
	look->name[0] = '\0';
	for (i = 0; i < FENYKL_LOOKS_KEYS; i++)
		((int8_t *)&look->p)[fenykl_looks_keys[i].offset] = fenykl_looks_keys[i].def;
}

/* Closes the current section: a [look] with an id and a name and no error is kept. */
static void flks_close(struct fenykl_looks_parser *ps)
{
	struct flks_line head = { .s = ps->head, .n = ps->head_len, .no = ps->head_no };

	if (ps->section != FLKS_LOOK)
		return;
	if (!ps->seen[FLKS_SEEN_ID])
		flks_diag(ps, &head, FENYKL_LOOKS_NO_ID);
	if (!ps->seen[FLKS_SEEN_NAME])
		flks_diag(ps, &head, FENYKL_LOOKS_NO_NAME);
	if (!ps->bad)
		ps->n++;
}

static void flks_section(struct fenykl_looks_parser *ps, const struct flks_line *l)
{
	const char *s = l->s + 1;
	uint32_t n = l->n - 2;
	uint32_t i;

	flks_close(ps);
	flks_trim(&s, &n);
	if (l->over || !flks_eq(s, n, "look")) {
		ps->section = FLKS_SKIP;
		flks_diag(ps, l, FENYKL_LOOKS_UNKNOWN_SECTION);
		return;
	}
	ps->look++;
	if (ps->n == ps->max) {
		ps->section = FLKS_EXTRA;
		flks_diag(ps, l, FENYKL_LOOKS_TOO_MANY);
		return;
	}
	ps->section = FLKS_LOOK;
	ps->bad = false;
	ps->head_no = l->no;
	ps->head_len = l->n;
	for (i = 0; i < l->n; i++)
		ps->head[i] = l->s[i];
	for (i = 0; i < sizeof(ps->seen); i++)
		ps->seen[i] = 0;
	fenykl_looks_defaults(&ps->out[ps->n]);
}

/* A key that is neither id, name nor in the schema. */
static void flks_unknown(struct fenykl_looks_parser *ps, const struct flks_line *l, const char *k,
			 uint32_t kn)
{
	uint32_t dot, i;

	for (dot = 0; dot < kn && k[dot] != '.'; dot++)
		;
	if (dot == kn) {
		flks_diag(ps, l, FENYKL_LOOKS_UNKNOWN_KEY);
		return;
	}
	for (i = 0; i < FENYKL_LOOKS_EFFECTS; i++) {
		if (dot && flks_eq(k, dot, fenykl_looks_effects[i].prefix)) {
			flks_diag(ps, l, FENYKL_LOOKS_UNKNOWN_KEY);
			return;
		}
	}
	flks_diag(ps, l, FENYKL_LOOKS_UNKNOWN_EFFECT);
}

static bool flks_first(struct fenykl_looks_parser *ps, const struct flks_line *l, uint32_t slot)
{
	if (ps->seen[slot]) {
		flks_diag(ps, l, FENYKL_LOOKS_DUP_KEY);
		return false;
	}
	ps->seen[slot] = 1;
	return true;
}

/* The value of an over-long line is past the bound, so it is bad whatever its kept part holds. */
static void flks_id(struct fenykl_looks_parser *ps, const struct flks_line *l, const char *v,
		    uint32_t vn)
{
	struct fenykl_look *look = &ps->out[ps->n];
	uint32_t i;

	if (!flks_first(ps, l, FLKS_SEEN_ID))
		return;
	if (l->over || !flks_id_ok(v, vn)) {
		flks_diag(ps, l, FENYKL_LOOKS_BAD_ID);
		return;
	}
	flks_copy(look->id, v, vn);
	for (i = 0; i < ps->n; i++) {
		if (flks_eq(v, vn, ps->out[i].id)) {
			flks_diag(ps, l, FENYKL_LOOKS_DUP_ID);
			return;
		}
	}
}

static void flks_name(struct fenykl_looks_parser *ps, const struct flks_line *l, const char *v,
		      uint32_t vn)
{
	if (!flks_first(ps, l, FLKS_SEEN_NAME))
		return;
	if (l->over || !flks_name_ok(v, vn)) {
		flks_diag(ps, l, FENYKL_LOOKS_BAD_NAME);
		return;
	}
	flks_copy(ps->out[ps->n].name, v, vn);
}

static void flks_pair(struct fenykl_looks_parser *ps, const struct flks_line *l, uint32_t eq)
{
	const char *k = l->s, *v = l->s + eq + 1;
	uint32_t kn = eq, vn = l->n - eq - 1;
	const struct fenykl_looks_key *key;
	int32_t val;
	uint32_t i;

	flks_trim(&k, &kn);
	flks_trim(&v, &vn);
	if (flks_eq(k, kn, "id")) {
		flks_id(ps, l, v, vn);
		return;
	}
	if (flks_eq(k, kn, "name")) {
		flks_name(ps, l, v, vn);
		return;
	}
	for (i = 0; i < FENYKL_LOOKS_KEYS; i++)
		if (flks_eq(k, kn, fenykl_looks_keys[i].key))
			break;
	if (i == FENYKL_LOOKS_KEYS) {
		flks_unknown(ps, l, k, kn);
		return;
	}
	if (!flks_first(ps, l, i))
		return;
	key = &fenykl_looks_keys[i];
	if (l->over || !flks_parse_value(key, v, vn, &val)) {
		/* an enum name from a newer schema keeps the default: the look is kept unless the
		   key's unknown code rejects it (mode) */
		flks_diag(ps, l, key->type == FENYKL_LOOKS_ENUM ? key->unknown : FENYKL_LOOKS_BAD_VALUE);
		return;
	}
	((int8_t *)&ps->out[ps->n].p)[key->offset] = (int8_t)val;
}

static void flks_body_line(struct fenykl_looks_parser *ps, const struct flks_line *l)
{
	uint32_t eq;

	if (!l->eq && l->s[0] == '[' && l->last == ']') {
		flks_section(ps, l);
		return;
	}
	if (ps->section == FLKS_SKIP || ps->section == FLKS_EXTRA)
		return;
	if (ps->section == FLKS_NONE) {
		flks_diag(ps, l, FENYKL_LOOKS_OUTSIDE_LOOK);
		return;
	}
	/* a key that does not end inside the bound is a bad line too */
	for (eq = 0; eq < l->n && l->s[eq] != '='; eq++)
		;
	if (eq == l->n || eq == 0) {
		flks_diag(ps, l, FENYKL_LOOKS_BAD_LINE);
		return;
	}
	flks_pair(ps, l, eq);
}

/* "fenykl-looks 1" (trimmed): 0, FENYKL_LOOKS_NO_HEADER or FENYKL_LOOKS_BAD_VERSION. The version
   is plain decimal: no sign, no leading zero. */
static uint8_t flks_header(const struct flks_line *l)
{
	uint32_t m = flks_strlen(FENYKL_LOOKS_MAGIC);
	const char *v;
	uint32_t vn;
	int32_t ver;

	if (l->n < m || !flks_eq(l->s, m, FENYKL_LOOKS_MAGIC) || (l->n > m && !flks_blank(l->s[m])))
		return FENYKL_LOOKS_NO_HEADER;
	v = l->s + m;
	vn = l->n - m;
	flks_trim(&v, &vn);
	if (l->over || vn == 0 || v[0] < '1' || v[0] > '9' || !flks_parse_int(v, vn, &ver) ||
	    ver != FENYKL_LOOKS_VERSION)
		return FENYKL_LOOKS_BAD_VERSION;
	return 0;
}

/* A line that is not blank or a comment. The first pass only checks the header and finds the
   end. */
static void flks_line(struct fenykl_looks_parser *ps, const struct flks_line *l)
{
	bool second = ps->pass == 2;

	switch (ps->stage) {
	case FLKS_HEADER:
		ps->code = flks_header(l);
		if (!ps->code) {
			ps->stage = FLKS_BODY;
			return;
		}
		/* text[] keeps the line: nothing more is read */
		ps->code_no = l->no;
		ps->code_len = l->n;
		ps->stage = FLKS_DONE;
		return;
	case FLKS_BODY:
		if (!l->over && flks_eq(l->s, l->n, FENYKL_LOOKS_END)) {
			if (second)
				flks_close(ps);
			ps->section = FLKS_NONE;
			ps->stage = second ? FLKS_AFTER : FLKS_DONE;
			return;
		}
		if (second)
			flks_body_line(ps, l);
		return;
	case FLKS_AFTER:
		flks_diag(ps, l, FENYKL_LOOKS_AFTER_END);
		ps->stage = FLKS_DONE;
		return;
	}
}

/* The end of a line: "\n", or the end of the file after some bytes. */
static void flks_eol(struct fenykl_looks_parser *ps)
{
	struct flks_line l = {
		.s = ps->text, .n = ps->len, .no = ++ps->line,
		.over = ps->over, .eq = ps->eq, .last = ps->last,
	};
	bool skip = ps->comment || ps->len == 0;

	ps->any = ps->comment = ps->eq = ps->over = false;
	ps->last = '\0';
	ps->fill = ps->len = 0;
	if (!skip)
		flks_line(ps, &l);
}

/*
 * A byte of a line other than its end. Leading blanks and comment lines are not kept; blanks are
 * kept only while they fit, so a line is over-long only when a non-blank byte does not fit.
 */
static void flks_char(struct fenykl_looks_parser *ps, char c)
{
	ps->any = true;
	if (ps->comment)
		return;
	if (flks_blank(c)) {
		if (ps->fill && ps->fill < FENYKL_LOOKS_LINE_MAX)
			ps->text[ps->fill++] = c;
		return;
	}
	if (!ps->fill && (c == '#' || c == ';')) {
		ps->comment = true;
		return;
	}
	if (c == '=')
		ps->eq = true;
	ps->last = c;
	if (ps->fill == FENYKL_LOOKS_LINE_MAX) {
		ps->over = true;
		ps->len = ps->fill;
		return;
	}
	ps->text[ps->fill++] = c;
	ps->len = ps->fill;
}

/* "\r" ends a line only before "\n" or at the end of the file. */
static void flks_byte(struct fenykl_looks_parser *ps, char c)
{
	if (ps->cr) {
		ps->cr = false;
		if (c == '\n') {
			flks_eol(ps);
			return;
		}
		flks_char(ps, '\r');
	}
	if (c == '\n') {
		flks_eol(ps);
		return;
	}
	if (c == '\r') {
		ps->cr = true;
		ps->any = true;
		return;
	}
	flks_char(ps, c);
}

/* Bytes of a BOM prefix that turned out not to be one are text. */
static void flks_bom_text(struct fenykl_looks_parser *ps)
{
	uint32_t i, n = ps->bom;

	if (n == sizeof(flks_bom))
		return;
	ps->bom = sizeof(flks_bom);
	for (i = 0; i < n; i++)
		flks_byte(ps, flks_bom[i]);
}

static void flks_start(struct fenykl_looks_parser *ps, uint8_t pass)
{
	*ps = (struct fenykl_looks_parser){
		.out = ps->out, .max = ps->max, .fn = ps->fn, .ctx = ps->ctx,
		.look = -1, .pass = pass,
	};
}

void fenykl_looks_init(struct fenykl_looks_parser *ps, struct fenykl_look *out, uint32_t max,
		       fenykl_looks_diag_fn fn, void *ctx)
{
	ps->out = out;
	ps->max = max < FENYKL_LOOKS_MAX ? max : FENYKL_LOOKS_MAX;
	ps->fn = fn;
	ps->ctx = ctx;
	flks_start(ps, 1);
}

void fenykl_looks_feed(struct fenykl_looks_parser *ps, const char *buf, uint32_t len)
{
	uint32_t i;

	if (ps->total > FENYKL_LOOKS_FILE_MAX)
		return;
	if (len > FENYKL_LOOKS_FILE_MAX - ps->total) {
		ps->total = FENYKL_LOOKS_FILE_MAX + 1;
		return;
	}
	ps->total += len;
	for (i = 0; i < len && ps->stage != FLKS_DONE; i++) {
		if (ps->bom < sizeof(flks_bom)) {
			if (buf[i] == flks_bom[ps->bom]) {
				ps->bom++;
				continue;
			}
			flks_bom_text(ps);
		}
		flks_byte(ps, buf[i]);
	}
}

/* The file-level code of the pass, reported: 0 if the file is accepted so far. */
static uint8_t flks_verdict(struct fenykl_looks_parser *ps)
{
	struct flks_line l = { .s = ps->text };

	ps->section = FLKS_NONE;
	if (ps->total > FENYKL_LOOKS_FILE_MAX) {
		flks_diag(ps, NULL, FENYKL_LOOKS_TOO_BIG);
		return FENYKL_LOOKS_TOO_BIG;
	}
	if (ps->stage == FLKS_HEADER) {
		l.no = ps->line + 1;
		flks_diag(ps, &l, FENYKL_LOOKS_NO_HEADER);
		return FENYKL_LOOKS_NO_HEADER;
	}
	if (ps->code) {
		l.n = ps->code_len;
		l.no = ps->code_no;
		flks_diag(ps, &l, ps->code);
		return ps->code;
	}
	if (ps->stage == FLKS_BODY) {
		flks_diag(ps, NULL, FENYKL_LOOKS_NO_END);
		return FENYKL_LOOKS_NO_END;
	}
	return 0;
}

int fenykl_looks_finish(struct fenykl_looks_parser *ps)
{
	uint8_t code;

	if (ps->stage != FLKS_DONE && ps->total <= FENYKL_LOOKS_FILE_MAX) {
		flks_bom_text(ps);
		if (ps->any)
			flks_eol(ps);
	}
	code = flks_verdict(ps);
	if (code)
		return -code;
	if (ps->pass == 1) {
		flks_start(ps, 2);
		return FENYKL_LOOKS_AGAIN;
	}
	return (int)ps->n;
}

int fenykl_looks_parse(const char *buf, uint32_t len, struct fenykl_look *out, uint32_t max,
		       fenykl_looks_diag_fn fn, void *ctx)
{
	struct fenykl_looks_parser ps;
	int r;

	fenykl_looks_init(&ps, out, max, fn, ctx);
	do
		fenykl_looks_feed(&ps, buf, len);
	while ((r = fenykl_looks_finish(&ps)) == FENYKL_LOOKS_AGAIN);
	return r;
}

/* The writer. */

struct flks_out {
	char *buf;
	uint32_t size, n;
};

static void flks_put(struct flks_out *o, const char *s, uint32_t n)
{
	uint32_t i;

	for (i = 0; i < n; i++, o->n++)
		if (o->n < o->size)
			o->buf[o->n] = s[i];
}

static void flks_puts(struct flks_out *o, const char *s)
{
	flks_put(o, s, flks_strlen(s));
}

/* Decimal; sign: a '+' before positive values. */
static void flks_put_int(struct flks_out *o, int32_t v, bool sign)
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
	else if (v > 0 && sign)
		d[--i] = '+';
	flks_put(o, d + i, sizeof(d) - i);
}

static void flks_put_value(struct flks_out *o, const struct fenykl_looks_key *k, int32_t v)
{
	if (k->type == FENYKL_LOOKS_BOOL)
		flks_puts(o, v ? "on" : "off");
	else if (k->type == FENYKL_LOOKS_ENUM && v >= 0 && v <= k->max)
		flks_puts(o, k->names[v]);
	else
		flks_put_int(o, v, true);
}

/* What the parser would keep: a valid id and name, values in range. */
static bool flks_look_ok(const struct fenykl_look *look)
{
	uint32_t i;

	if (!flks_id_ok(look->id, flks_strlen(look->id)) ||
	    !flks_name_ok(look->name, flks_strlen(look->name)))
		return false;
	for (i = 0; i < FENYKL_LOOKS_KEYS; i++) {
		const struct fenykl_looks_key *k = &fenykl_looks_keys[i];
		int8_t v = ((const int8_t *)&look->p)[k->offset];

		if (v < k->min || v > k->max)
			return false;
	}
	return true;
}

int fenykl_looks_write(const struct fenykl_look *looks, uint32_t n, char *buf, uint32_t size)
{
	struct flks_out o = { .buf = buf, .size = size };
	uint32_t i, j;

	for (i = 0; i < n; i++) {
		if (!flks_look_ok(&looks[i]))
			return FENYKL_LOOKS_EINVAL;
		for (j = 0; j < i; j++)
			if (flks_eq(looks[i].id, flks_strlen(looks[i].id), looks[j].id))
				return FENYKL_LOOKS_EINVAL;
	}
	flks_puts(&o, FENYKL_LOOKS_MAGIC " ");
	flks_put_int(&o, FENYKL_LOOKS_VERSION, false);
	flks_puts(&o, "\n");
	for (i = 0; i < n; i++) {
		flks_puts(&o, "\n[look]\nid=");
		flks_puts(&o, looks[i].id);
		flks_puts(&o, "\nname=");
		flks_puts(&o, looks[i].name);
		flks_puts(&o, "\n");
		for (j = 0; j < FENYKL_LOOKS_KEYS; j++) {
			const struct fenykl_looks_key *k = &fenykl_looks_keys[j];
			int32_t v = ((const int8_t *)&looks[i].p)[k->offset];

			if (v == k->def)
				continue;
			flks_puts(&o, k->key);
			flks_puts(&o, "=");
			flks_put_value(&o, k, v);
			flks_puts(&o, "\n");
		}
	}
	flks_puts(&o, "\n" FENYKL_LOOKS_END "\n");
	return o.n <= size ? (int)o.n : FENYKL_LOOKS_ENOSPC;
}

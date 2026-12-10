/*
 * Looks file parser and writer (sdk/docs/looks.md). Parses the text of C:\FENYKL.LKS, which the
 * caller feeds in chunks of any size, into an array of looks, and writes looks back in canonical
 * form. No allocation, no global state: any context, re-entrant. The keys, ranges and structs come
 * from the schema files in sdk/looks through the generated looks_schema.h.
 */
#ifndef _FENYKL_LOOKS_H
#define _FENYKL_LOOKS_H

#include <stdbool.h>
#include <stdint.h>
#include <looks_schema.h>

struct fenykl_look {
	char id[FENYKL_LOOKS_ID_MAX + 1];	/* NUL-terminated */
	char name[FENYKL_LOOKS_NAME_MAX + 1];	/* NUL-terminated */
	struct fenykl_look_params p;
};

struct fenykl_looks_diag {
	uint32_t line;		/* 1-based; 0 for the whole file (too-big, no-end) */
	int32_t look;		/* [look] sections before this one in the file, -1 outside a look */
	uint8_t code;		/* enum fenykl_looks_code; fenykl_looks_code_scope[code] says what it did */
	const char *text;	/* the line, trimmed, at most FENYKL_LOOKS_LINE_MAX bytes; valid only */
	uint32_t len;		/* during the call */
};

typedef void (*fenykl_looks_diag_fn)(void *ctx, const struct fenykl_looks_diag *d);

/* The incremental parser (fenykl_looks_init): caller-owned, on the stack or static; fields
   private. */
struct fenykl_looks_parser {
	struct fenykl_look *out;
	fenykl_looks_diag_fn fn;
	void *ctx;
	uint32_t max, n;		/* out[] size, looks kept */
	uint32_t total;			/* bytes fed in this pass */
	uint32_t line;			/* lines read */
	uint32_t head_no;		/* line of the current [look] */
	uint32_t code_no;		/* line of a rejected header */
	int32_t look;			/* [look] sections started, minus one */
	uint8_t pass, stage, section, code, bom;
	bool bad;			/* the current look is rejected */
	/* the line being read */
	bool cr, any, comment, eq, over;
	char last;			/* last non-blank byte */
	uint16_t fill, len, head_len, code_len;
	char text[FENYKL_LOOKS_LINE_MAX];
	char head[FENYKL_LOOKS_LINE_MAX];	/* the current [look] line */
	uint8_t seen[FENYKL_LOOKS_KEYS + 2];
};

#define FENYKL_LOOKS_AGAIN 0x7fffffff	/* fenykl_looks_finish: feed the file again */

/*
 * Starts a parse into out[0..max-1], in file order; max is clamped to FENYKL_LOOKS_MAX. Every
 * diagnostic goes to fn (may be NULL). The file is fed twice: feed it from its start in chunks of
 * any size, call fenykl_looks_finish, and while that returns FENYKL_LOOKS_AGAIN feed it again. The
 * first pass checks the size, the header and the end line, the second reads the looks.
 */
void fenykl_looks_init(struct fenykl_looks_parser *ps, struct fenykl_look *out, uint32_t max,
		       fenykl_looks_diag_fn fn, void *ctx);
void fenykl_looks_feed(struct fenykl_looks_parser *ps, const char *buf, uint32_t len);

/*
 * Ends a pass: FENYKL_LOOKS_AGAIN after the first, then the number of looks kept, or -code (enum
 * fenykl_looks_code, scope file) when the whole file is rejected; out may then hold partial data.
 */
int fenykl_looks_finish(struct fenykl_looks_parser *ps);

/* The same for a file in one buffer. */
int fenykl_looks_parse(const char *buf, uint32_t len, struct fenykl_look *out, uint32_t max,
		       fenykl_looks_diag_fn fn, void *ctx);

/* Sets every parameter to its default; id and name become empty. */
void fenykl_looks_defaults(struct fenykl_look *look);

#define FENYKL_LOOKS_ENOSPC (-1)	/* the text does not fit: buf holds a prefix */
#define FENYKL_LOOKS_EINVAL (-2)	/* a look the parser would reject: nothing written */

/*
 * Writes the canonical text of looks[0..n-1] to buf. Returns its length, FENYKL_LOOKS_ENOSPC if it
 * does not fit size bytes, or FENYKL_LOOKS_EINVAL if a look has a bad or repeated id, a bad name
 * (also one with a space at either end, which would not round-trip) or a value out of range.
 */
int fenykl_looks_write(const struct fenykl_look *looks, uint32_t n, char *buf, uint32_t size);

#endif /* _FENYKL_LOOKS_H */

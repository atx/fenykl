/*
 * The main plugin's look rows (sdk/projects/main/main_looks.c) in the GDB simulator, with the pmode
 * and looks libraries, looks_fw.S and ../hooks_em10ii/sim_start.S. tests/test_main_looks.py
 * assembles one scenario per run: t_file/t_len, the text C:\FENYKL.LKS holds, and t_flags. The
 * card read and the card gate are mocks; fenykl_pmode_add and the log are wrapped. Prints one
 * JSON line: the adds (entry fields and result), every log record, the file calls. Records are
 * formatted at the end, as the log flusher formats them later: a %s argument must still be valid
 * then (the read chunk is junk-filled at each close, the stack below plugin_main after the start)
 * and, as the flusher requires, inside the plugin image or the firmware's code (else it prints
 * <address>); the heap mock's blocks lie outside both, as on the camera. Text is copied at once, as
 * fenykl_log_text does. Exit 0, or 1 when the file is left open, the records overflow, a %s
 * argument is outside those ranges or a read buffer is not whole uncached 64-byte lines.
 */
#include <fenykl.h>
#include <log.h>
#include <pmode.h>

#define T_NO_FILE 1u		/* no C:\FENYKL.LKS */
#define T_OFF 2u		/* main.looks.on off */
#define T_UNMOUNTED 4u		/* card gate closed */
#define T_CHANGES 8u		/* Picture Mode changes through the added entries */
#define T_GONE 16u		/* the file is gone at the second open */
#define T_REFUSE 32u		/* the pmode library refuses the second add */
#define T_READ_ERR 64u		/* the second read of the second open fails */
#define T_APPLY 128u		/* the effects' checks (test_main_looks_apply.c) after the start */
#define T_NO_HEAP 256u		/* the heap refuses every block after the first (the effects') */
#define T_NO_BLOCK 512u		/* the heap refuses every block */

#define T_FP 0x5Au
#define T_ADDS 16u
#define T_LOGS 2048u
#define T_TEXT 4096u

extern const char t_file[];
extern const uint32_t t_len, t_flags;
extern int32_t main_looks_on;
void main_looks_start(void);
void main_looks_status(void);
void sim_write(const char *buf, unsigned int len);
/* test_main_looks_apply.c */
void t_apply(void);
extern uint32_t t_apply_fail, t_apply_n;
extern char t_apply_out[];

#define T_DIAL_KEY 0x02021901u	/* ui_key_get_state: the mode dial */

uint32_t t_dial = 1, t_installed;	/* the dial on P; entries installed */
void (*t_preempt)(void);		/* called at every interrupt mask restore */
/* The heap mock's blocks: firmware RAM, outside the image and the firmware's code. */
#define T_HEAP 0x614D0000u
#define T_HEAP_SIZE 8192u
static uint32_t t_heap_used, t_blocks;

uint32_t sim_exit_code = 99;
uint32_t mreg[4];

struct t_add {
	const struct fenykl_pmode *e;
	int r;
};

/* A log record: fmt and its raw arguments, or (fmt NULL) len bytes of copied text at a[0]. */
struct t_rec {
	const struct fenykl_log_module *mod;
	unsigned int level;
	const char *fmt;
	uint32_t a[4];
	uint32_t len;
};

static struct {
	struct t_add adds[T_ADDS];
	uint32_t nadds;
	struct t_rec recs[T_LOGS];
	uint32_t nrecs, lost;
	char text[T_TEXT];
	uint32_t ntext;
	uint32_t opens, closes, reads;
	uint32_t bad_chunks;	/* reads into a buffer that is not whole uncached lines */
	uint32_t bad_strs;	/* %s arguments the flusher would not print */
	uint32_t open_reads;	/* reads since the last open */
	uint32_t pos;		/* read position in t_file */
	char *chunk;		/* the last read's buffer */
	uint32_t chunk_len;
} t;

static char out[65536];
static uint32_t nout;

/* --- output --- */

static void t_put(const char *s, uint32_t n)
{
	for (uint32_t i = 0; i < n && nout < sizeof(out); i++)
		out[nout++] = s[i];
}

static void t_puts(const char *s)
{
	uint32_t n = 0;

	while (s[n])
		n++;
	t_put(s, n);
}

static void t_uint(uint32_t u, unsigned int base)
{
	char d[12];
	uint32_t i = sizeof(d);

	do {
		d[--i] = "0123456789abcdef"[u % base];
		u /= base;
	} while (u);
	t_put(d + i, sizeof(d) - i);
}

/* Hex, zero-padded to w digits. */
static void t_hex(uint32_t u, uint32_t w)
{
	uint32_t digits = 1;

	for (uint32_t v = u >> 4; v; v >>= 4)
		digits++;
	for (; w > digits; w--)
		t_puts("0");
	t_uint(u, 16);
}

static void t_int(int32_t v)
{
	if (v < 0)
		t_puts("-");
	t_uint(v < 0 ? (uint32_t)-v : (uint32_t)v, 10);
}

/* A JSON string body: quote, backslash and control characters escaped. */
static void t_esc(const char *s, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		char c = s[i];

		if (c == '"' || c == '\\') {
			t_put("\\", 1);
			t_put(&c, 1);
		} else if ((uint8_t)c < 0x20 || (uint8_t)c > 0x7e) {
			t_puts("\\u00");
			t_put(&"0123456789abcdef"[(uint8_t)c >> 4], 1);
			t_put(&"0123456789abcdef"[c & 15], 1);
		} else {
			t_put(&c, 1);
		}
	}
}

static void t_str(const char *s)
{
	uint32_t n = 0;

	while (s[n])
		n++;
	t_puts("\"");
	t_esc(s, n);
	t_puts("\"");
}

/* --- log: every record as a JSON string "<level> <module>: <text>" --- */

static void t_log_head(const struct fenykl_log_module *mod, unsigned int level, uint32_t i)
{
	static const char *const names[] = { "off", "E", "W", "I", "D", "T" };

	t_puts(i ? ",\"" : "\"");
	t_puts(names[level]);
	t_puts(" ");
	t_puts(mod->name);
	t_puts(": ");
}

extern char fenykl_bss_end[];

/* The ranges the log flusher reads a %s argument from (sdk/docs/logging.md 3). */
static bool t_str_ok(uint32_t p)
{
	return (p >= FENYKL_LOAD_BASE && p < (uint32_t)fenykl_bss_end) ||
	       (p >= FW_MAIN_CODE_START && p < FW_MAIN_CODE_END);
}

/* fmt with %s %u %d %x %0<w>x, as fw_sprintf formats them. */
static void t_format(const char *fmt, const uint32_t *a)
{
	uint32_t k = 0;

	for (const char *p = fmt; *p; p++) {
		const char *spec = p;
		uint32_t w = 0;

		if (*p != '%') {
			t_esc(p, 1);
			continue;
		}
		for (p++; *p >= '0' && *p <= '9'; p++)
			w = w * 10 + (uint32_t)(*p - '0');
		if (*p == 's' && !t_str_ok(a[k])) {
			t.bad_strs++;
			t_puts("<");
			t_hex(a[k++], 8);
			t_puts(">");
		} else if (*p == 's') {
			const char *s = (const char *)a[k++];
			uint32_t len = 0;

			while (s[len])
				len++;
			t_esc(s, len);
		} else if (*p == 'u') {
			t_uint(a[k++], 10);
		} else if (*p == 'd') {
			t_int((int32_t)a[k++]);
		} else if (*p == 'x') {
			t_hex(a[k++], w);
		} else {
			t_put(spec, (uint32_t)(p - spec) + 1);
		}
	}
}

static struct t_rec *t_rec(const struct fenykl_log_module *mod, unsigned int level)
{
	struct t_rec *r;

	if (t.nrecs == T_LOGS) {
		t.lost++;
		return NULL;
	}
	r = &t.recs[t.nrecs++];
	r->mod = mod;
	r->level = level;
	return r;
}

void __wrap_fenykl_log_rec(const struct fenykl_log_module *mod, unsigned int level,
			   const char *fmt, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
	struct t_rec *r = t_rec(mod, level);

	if (!r)
		return;
	r->fmt = fmt;
	r->a[0] = a0;
	r->a[1] = a1;
	r->a[2] = a2;
	r->a[3] = a3;
}

void __wrap_fenykl_log_text(const struct fenykl_log_module *mod, unsigned int level,
			    const char *text, unsigned int len)
{
	struct t_rec *r;

	if (t.ntext + len > T_TEXT) {
		t.lost++;
		return;
	}
	r = t_rec(mod, level);
	if (!r)
		return;
	r->fmt = NULL;
	r->a[0] = t.ntext;
	r->len = len;
	for (uint32_t i = 0; i < len; i++)
		t.text[t.ntext++] = text[i];
}

static void t_log(void)
{
	t_puts("\"log\":[");
	for (uint32_t i = 0; i < t.nrecs; i++) {
		const struct t_rec *r = &t.recs[i];

		t_log_head(r->mod, r->level, i);
		if (r->fmt)
			t_format(r->fmt, r->a);
		else
			t_esc(t.text + r->a[0], r->len);
		t_puts("\"");
	}
	t_puts("],");
}

int __real_fenykl_pmode_add(const struct fenykl_pmode *e);
int __wrap_fenykl_pmode_add(const struct fenykl_pmode *e)
{
	int r = (t_flags & T_REFUSE) && t.nadds == 1 ? FENYKL_PMODE_EARG
						     : __real_fenykl_pmode_add(e);

	if (t.nadds < T_ADDS)
		t.adds[t.nadds++] = (struct t_add){ e, r };
	return r;
}

void __wrap_fenykl_pmode_get_stats(struct fenykl_pmode_stats *st)
{
	*st = (struct fenykl_pmode_stats){ .n = t_installed };
}

const struct fenykl_pmode *t_entry(unsigned int i)
{
	return t.adds[i].e;
}

/* --- firmware mocks (looks_fw.S) --- */

uint32_t c_irq_lock(void) { return 0; }
uint32_t c_irq_unlock(void) { return 0; }
uint32_t c_dcache_flush_all(void) { return 0; }
uint32_t c_psw_get(void) { return 0x700; }
uint32_t c_irq_disable_all(void) { return 0; }

uint32_t c_irq_mask_restore(void)
{
	if (t_preempt)
		t_preempt();
	return 0;
}

/* The mode dial's value, 1 (no USB cable) for every other key. */
uint32_t c_ui_key_get_state(void)
{
	return mreg[2] == T_DIAL_KEY ? t_dial : 1;
}

/* Distinct 8-byte aligned blocks of junk, never freed (the plugin frees none). */
uint32_t c_malloc(void)
{
	uint32_t size = (mreg[2] + 7u) & ~7u, at = T_HEAP + t_heap_used;

	if (t_flags & T_NO_BLOCK || (t_flags & T_NO_HEAP && t_blocks) ||
	    size > T_HEAP_SIZE - t_heap_used)
		return 0;
	t_blocks++;
	t_heap_used += size;
	memset((void *)at, 0xA5, size);
	return at;
}
uint32_t c_fileif_get_media_status(void) { return t_flags & T_UNMOUNTED ? 0 : 0x100; }

uint32_t c_rpc_fopen(void)
{
	const char *path = (const char *)mreg[0], *want = "C:\\FENYKL.LKS";
	uint32_t i = 0;

	while (path[i] && path[i] == want[i])
		i++;
	if (path[i] != want[i] || *(const char *)mreg[1] != 'r' || t_flags & T_NO_FILE)
		return 0;
	if (t_flags & T_GONE && t.opens)
		return 0;
	t.opens++;
	t.open_reads = 0;
	t.pos = 0;
	return T_FP;
}

/* size * n bytes clamped to what is left of the file; items read, 0 on error. */
uint32_t c_rpc_fread(void)
{
	char *buf = (char *)mreg[0];
	uint32_t size = mreg[2], want = mreg[2] * mreg[3], n = 0;

	t.reads++;
	t.open_reads++;
	if (mreg[1] != T_FP || !size)
		return 0;
	if (t_flags & T_READ_ERR && t.opens == 2 && t.open_reads == 2)
		return 0;
	t.chunk = buf;
	t.chunk_len = want;
	t.bad_chunks += (uint32_t)buf >> 29 != 5u || (uint32_t)buf & 63u || want & 63u;
	while (n < want && t.pos < t_len)
		buf[n++] = t_file[t.pos++];
	return n / size;
}

uint32_t c_rpc_fclose(void)
{
	if (mreg[0] != T_FP)
		return 0;
	t.closes++;
	/* junk in the read chunk: nothing the entries or the log name may point into it */
	for (uint32_t i = 0; t.chunk && i < t.chunk_len; i++)
		t.chunk[i] = '?';
	return 0;
}

/* --- the run --- */

static void t_entries(void)
{
	t_puts("\"adds\":[");
	for (uint32_t i = 0; i < t.nadds; i++) {
		const struct fenykl_pmode *e = t.adds[i].e;

		t_puts(i ? ",{\"id\":" : "{\"id\":");
		t_str(e->id);
		t_puts(",\"title\":");
		t_str(e->title);
		t_puts(",\"value\":");
		t_uint(e->value, 10);
		t_puts(",\"icon\":");
		t_uint(e->icon, 10);
		t_puts(",\"on_change\":");
		t_puts(e->on_change ? "true" : "false");
		t_puts(",\"subs\":");
		t_puts(e->subs ? "true" : "false");
		t_puts(",\"ret\":");
		t_int(t.adds[i].r);
		t_puts("}");
	}
	t_puts("]");
}

/* A stock mode -> first look -> second look -> another module's entry, as the pmode library
   delivers them: the look function is called only when an old or new entry is a look's. The status
   after each look change logs the current look. */
static void t_changes(void)
{
	static const struct fenykl_pmode other = { .id = "other", .title = "Other", .value = 0x16 };
	const struct fenykl_pmode *a = t.adds[0].e, *b = t.adds[1].e;

	a->on_change(NULL, a);
	main_looks_status();
	a->on_change(a, b);
	main_looks_status();
	b->on_change(b, &other);
}

/* Junk over the frames the start left on the stack: nothing kept may point into them. */
static void __attribute__((noinline)) t_junk_stack(void)
{
	volatile char junk[4096];

	for (uint32_t i = 0; i < sizeof(junk); i++)
		junk[i] = '?';
}

void plugin_main(uint32_t load_base, uint32_t image_size)
{
	(void)load_base;
	(void)image_size;
	main_looks_on = !(t_flags & T_OFF);
	main_looks_start();
	t_junk_stack();
	if (t_flags & T_CHANGES && t.nadds >= 2)
		t_changes();
	if (t_flags & T_APPLY)
		t_apply();
	main_looks_status();
	t_puts("{");
	t_log();
	t_entries();
	t_puts(",\"opens\":");
	t_uint(t.opens, 10);
	t_puts(",\"reads\":");
	t_uint(t.reads, 10);
	t_puts(",\"blocks\":");
	t_uint(t_blocks, 10);
	t_puts(",\"apply\":");
	t_str(t_apply_out);
	t_puts("}\n");
	sim_write(out, nout);
	sim_exit_code = t_apply_fail ? 100 + t_apply_fail :
				      t.opens != t.closes || t.lost || t.bad_chunks || t.bad_strs;
}

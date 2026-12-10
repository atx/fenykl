/*
 * The look compiler (sdk/lib/looks_compile.c) in the GDB simulator. First the properties: the zero
 * look, monotone curves over the parameter corners and a pseudo-random sample, the tone knobs'
 * directions, composition with identity tables, row sums, the matrix shrink and the gain tables.
 * Then one JSON line per case of t_cases (tests/data/looks/compile, assembled by
 * tests/test_looks_compile.py) with the compiled tables, which the test compares with the vectors.
 * Exit 0, or the number of the first failed check.
 */
#include <fenykl.h>
#include <looks_compile.h>

uint32_t sim_exit_code = 99;
static uint32_t first_fail;

#define CHECK(n, cond)                          \
	do {                                    \
		if (!(cond) && !first_fail)     \
			first_fail = (n);       \
	} while (0)

void sim_write(const char *buf, unsigned int len);

enum t_kind { T_TONE, T_COMPOSE, T_MIX, T_FIT, T_CBCR, T_WB, T_SIXAXIS, T_SHARP };

/* in: npairs, (key index, value) x npairs, then the kind's inputs (tests/test_looks_compile.py). */
struct t_case {
	const char *name;
	uint32_t kind;
	const int32_t *in;
};

extern const struct t_case t_cases[];	/* ends with a NULL name */

#define N FENYKL_LOOKS_TONE_N
#define T_FIT_MAX 16u

#define M FENYKL_LOOKS_TONE_MAP_N

static uint16_t a[M], ts[N], x[N];

/* ---- output ---- */

static char out[8192];
static uint32_t nout;

static void t_flush(void)
{
	sim_write(out, nout);
	nout = 0;
}

static void t_puts(const char *s)
{
	while (*s) {
		if (nout == sizeof(out))
			t_flush();
		out[nout++] = *s++;
	}
}

static void t_int(int32_t v)
{
	char d[12];
	uint32_t i = sizeof(d) - 1;
	uint32_t u = v < 0 ? (uint32_t)-v : (uint32_t)v;

	d[i] = 0;
	do {
		d[--i] = (char)('0' + u % 10);
		u /= 10;
	} while (u);
	if (v < 0)
		d[--i] = '-';
	t_puts(d + i);
}

static void t_key(const char *k)
{
	t_puts(",\"");
	t_puts(k);
	t_puts("\":");
}

static void t_u16s(const char *k, const uint16_t *v, uint32_t n)
{
	uint32_t i;

	if (k)
		t_key(k);
	for (i = 0; i < n; i++) {
		t_puts(i ? "," : "[");
		t_int(v[i]);
	}
	t_puts("]");
}

static void t_s16s(const char *k, const int16_t *v, uint32_t n)
{
	uint32_t i;

	if (k)
		t_key(k);
	for (i = 0; i < n; i++) {
		t_puts(i ? "," : "[");
		t_int(v[i]);
	}
	t_puts("]");
}

/* ---- properties ---- */

static struct fenykl_look_params p;

static void t_zero(void)
{
	uint32_t i;

	for (i = 0; i < sizeof(p); i++)
		((uint8_t *)&p)[i] = 0;
}

static bool t_monotone(const uint16_t *v, uint32_t n)
{
	uint32_t i;

	for (i = 1; i < n; i++)
		if (v[i] < v[i - 1])
			return false;
	return true;
}

/* Monotone, within 0..1024, and the ends the clip and lift parameters ask for. */
static bool t_map_ok(const struct fenykl_look_tone *t, const uint16_t *m)
{
	if (!t_monotone(m, M) || m[M - 1] > 4 * (M - 1))
		return false;
	if ((t->blacks > 0) != (m[0] > 0) || (t->blacks < 0 && m[1] != 0))
		return false;
	if ((t->whites < 0) != (m[M - 1] < 4 * (M - 1)) ||
	    (t->whites > 0 && m[M - 2] != 4 * (M - 1)))
		return false;
	return true;
}

static uint32_t t_seed = 12345;

static int32_t t_rand(int32_t lo, int32_t hi)
{
	t_seed = t_seed * 1103515245u + 12345u;
	return lo + (int32_t)((t_seed >> 16) % (uint32_t)(hi - lo + 1));
}

static void t_tone_random(struct fenykl_look_tone *t)
{
	t->blacks = (int8_t)t_rand(-7, 7);
	t->whites = (int8_t)t_rand(-7, 7);
	t->shadows = (int8_t)t_rand(-7, 7);
	t->midtones = (int8_t)t_rand(-7, 7);
	t->highlights = (int8_t)t_rand(-7, 7);
	t->contrast = (int8_t)t_rand(-5, 5);
}

static void t_tone(void)
{
	struct fenykl_look_tone *t = &p.tone;
	int8_t *k[6] = { &t->blacks, &t->whites, &t->shadows, &t->midtones, &t->highlights,
			 &t->contrast };
	const int8_t lim[6] = { 7, 7, 7, 7, 7, 5 };
	uint32_t i, j, corner, bad = 0;

	t_zero();
	fenykl_looks_tone_map(t, a);
	for (i = 0; i < M; i++)
		CHECK(20, a[i] == 4 * i);

	/* every corner: each parameter at its minimum, 0 or maximum */
	for (corner = 0; corner < 729; corner++) {
		uint32_t c = corner;

		for (j = 0; j < 6; j++, c /= 3)
			*k[j] = (int8_t)(((int32_t)(c % 3) - 1) * lim[j]);
		fenykl_looks_tone_map(t, a);
		bad += !t_map_ok(t, a);
	}
	CHECK(22, bad == 0);
	for (i = 0; i < 1500; i++) {
		t_tone_random(t);
		fenykl_looks_tone_map(t, a);
		bad += !t_map_ok(t, a);
	}
	CHECK(23, bad == 0);

	/*
	 * Each knob moves its own knot (levels 256, 512, 768 at samples 64, 128, 192), 12 levels per
	 * step of a positive value and 9 per step of a negative one.
	 */
	t_zero();
	t->shadows = 3;
	fenykl_looks_tone_map(t, a);
	CHECK(24, a[64] == 256 + 36 && a[128] == 512 && a[192] == 768);
	t_zero();
	t->midtones = -3;
	fenykl_looks_tone_map(t, a);
	CHECK(25, a[64] == 256 && a[128] == 512 - 27 && a[192] == 768);
	t_zero();
	t->highlights = 3;
	fenykl_looks_tone_map(t, a);
	CHECK(26, a[64] == 256 && a[128] == 512 && a[192] == 768 + 36);
	t_zero();
	t->contrast = 2;
	fenykl_looks_tone_map(t, a);
	CHECK(27, a[64] == 256 - 24 && a[128] == 512 && a[192] == 768 + 24);
	t->contrast = -2;
	fenykl_looks_tone_map(t, a);
	CHECK(28, a[64] == 256 + 18 && a[128] == 512 && a[192] == 768 - 18);
	/* each term steps by its own sign, then they sum */
	t->shadows = 2;
	fenykl_looks_tone_map(t, a);
	CHECK(29, a[64] == 256 + 24 + 18 && a[128] == 512 && a[192] == 768 - 18);
	t_zero();
	t->blacks = 2;
	t->whites = -2;
	fenykl_looks_tone_map(t, a);
	CHECK(30, a[0] > 0 && a[64] == 256 && a[192] == 768 && a[M - 1] < 4 * (M - 1));
}

static void t_compose(void)
{
	uint32_t i, j, bad = 0;

	/* the zero look gives back any stock table, values above 0x3FF clamped */
	t_zero();
	fenykl_looks_tone_map(&p.tone, a);
	for (j = 0; j < 20; j++) {
		for (i = 0; i < N; i++)
			ts[i] = (uint16_t)t_rand(0, FENYKL_LOOKS_TONE_MAX);
		ts[0] = 0;
		ts[1] = FENYKL_LOOKS_TONE_MAX;
		ts[2] = FENYKL_LOOKS_TONE_MAX + 1;
		ts[3] = UINT16_MAX;
		fenykl_looks_tone_compose(a, ts, x);
		for (i = 0; i < N; i++)
			bad += x[i] != (ts[i] > FENYKL_LOOKS_TONE_MAX ? FENYKL_LOOKS_TONE_MAX : ts[i]);
	}
	CHECK(40, bad == 0);

	/* any look keeps a monotone stock table monotone and within 0..0x3FF; every level is reached */
	for (j = 0; j < 300; j++) {
		t_tone_random(&p.tone);
		fenykl_looks_tone_map(&p.tone, a);
		for (i = 0; i < N; i++)
			ts[i] = (uint16_t)(4 * i + (i == N - 1 ? 3 : (uint32_t)t_rand(0, 3)));
		fenykl_looks_tone_compose(a, ts, x);
		bad += !t_monotone(x, N) || x[N - 1] > FENYKL_LOOKS_TONE_MAX;
		/* the samples themselves come back at levels 4 j */
		for (i = 0; i < N; i++)
			ts[i] = (uint16_t)(4 * i);
		fenykl_looks_tone_compose(a, ts, x);
		for (i = 0; i < N; i++)
			bad += x[i] != (a[i] > FENYKL_LOOKS_TONE_MAX ? FENYKL_LOOKS_TONE_MAX : a[i]);
	}
	CHECK(41, bad == 0);
}

static bool t_rows_sum(const int16_t *m)
{
	uint32_t r;

	for (r = 0; r < 3; r++)
		if (m[3 * r] + m[3 * r + 1] + m[3 * r + 2] != FENYKL_LOOKS_MAT_ONE)
			return false;
	return true;
}

static bool t_within(const int16_t *l, const int16_t *b, bool swap)
{
	int16_t m[FENYKL_LOOKS_MAT_N];
	uint32_t r, c;

	fenykl_looks_matrix_mul(l, b, swap, m);
	for (r = 0; r < 3; r++) {
		int32_t off = 0;

		for (c = 0; c < 3; c++) {
			if (m[3 * r + c] > FENYKL_LOOKS_MAT_LIMIT || m[3 * r + c] < -FENYKL_LOOKS_MAT_LIMIT)
				return false;
			if (c != r)
				off += m[3 * r + c];
		}
		if (FENYKL_LOOKS_MAT_ONE - off > FENYKL_LOOKS_MAT_LIMIT ||
		    FENYKL_LOOKS_MAT_ONE - off < -FENYKL_LOOKS_MAT_LIMIT)
			return false;
	}
	return true;
}

static void t_matrix(void)
{
	static const int16_t id[FENYKL_LOOKS_MAT_N] = { 128, 0, 0, 0, 128, 0, 0, 0, 128 };
	/* a per-light product in the range of the camera's (synthetic) */
	static const int16_t b[2][FENYKL_LOOKS_MAT_N] = {
		{ 230, -80, -22, -40, 200, -32, 8, -70, 190 },
		{ 180, -40, -12, -30, 170, -12, 4, -50, 174 },
	};
	int16_t m[FENYKL_LOOKS_MAT_N], s[FENYKL_LOOKS_MAT_N], u[FENYKL_LOOKS_MAT_N];
	int8_t *mix = &p.colour.mix_r_g;
	uint32_t i, j, bad = 0, shrunk = 0;
	int t;

	t_zero();
	fenykl_looks_mix_matrix(&p.colour, m);
	for (i = 0; i < FENYKL_LOOKS_MAT_N; i++)
		CHECK(60, m[i] == id[i]);
	for (j = 0; j < 300; j++) {
		for (i = 0; i < 6; i++)
			mix[i] = (int8_t)t_rand(-50, 50);
		fenykl_looks_mix_matrix(&p.colour, m);
		bad += !t_rows_sum(m);
		bad += (m[1] > 0) != (p.colour.mix_r_g > 0) || (m[7] < 0) != (p.colour.mix_b_g < 0);
	}
	CHECK(61, bad == 0);

	/* the identity look and the swap: S x I x b is b with rows 0 and 2 exchanged */
	fenykl_looks_matrix_mul(id, b[0], true, s);
	for (i = 0; i < 3; i++)
		CHECK(62, s[i] == b[0][6 + i] && s[3 + i] == b[0][3 + i] && s[6 + i] == b[0][i]);

	/* a look that fits stays as it is */
	t_zero();
	p.colour.mix_r_g = 10;
	fenykl_looks_mix_matrix(&p.colour, m);
	for (i = 0; i < FENYKL_LOOKS_MAT_N; i++)
		u[i] = m[i];
	CHECK(63, fenykl_looks_matrix_fit(m, b, 2, false) == FENYKL_LOOKS_MAT_ONE);
	for (i = 0; i < FENYKL_LOOKS_MAT_N; i++)
		CHECK(64, m[i] == u[i]);

	/* every +-50 corner of the mix, both swaps: t is the largest that fits, t + 1 would not */
	for (j = 0; j < 128; j++) {
		bool swap = j & 1;

		for (i = 0; i < 6; i++)
			mix[i] = (int8_t)((j >> (i + 1)) & 1 ? 50 : -50);
		fenykl_looks_mix_matrix(&p.colour, m);
		for (i = 0; i < FENYKL_LOOKS_MAT_N; i++)
			u[i] = m[i];
		t = fenykl_looks_matrix_fit(m, b, 2, swap);
		bad += t < 0 || !t_rows_sum(m) || !t_within(m, b[0], swap) || !t_within(m, b[1], swap);
		if (t < 0 || t == FENYKL_LOOKS_MAT_ONE)
			continue;
		shrunk++;
		fenykl_looks_matrix_blend(u, t + 1, s);
		bad += t_within(s, b[0], swap) && t_within(s, b[1], swap);
	}
	CHECK(68, shrunk > 0);
	CHECK(65, bad == 0);

	/* a product beyond the limit with the identity look: no t fits */
	for (i = 0; i < FENYKL_LOOKS_MAT_N; i++)
		s[i] = m[i] = id[i];
	s[0] = FENYKL_LOOKS_MAT_LIMIT + 1;
	CHECK(66, fenykl_looks_matrix_fit(m, (const int16_t (*)[FENYKL_LOOKS_MAT_N])s, 1, false) ==
			  FENYKL_LOOKS_EINVAL);
	for (i = 0; i < FENYKL_LOOKS_MAT_N; i++)
		CHECK(67, m[i] == id[i]);
}

static void t_gains(void)
{
	uint16_t stock[FENYKL_LOOKS_CBCR_N][2], g[FENYKL_LOOKS_CBCR_N][2], h[FENYKL_LOOKS_CBCR_N][2];
	uint16_t sharp[FENYKL_LOOKS_SHARP_N], sh[FENYKL_LOOKS_SHARP_N];
	int16_t sa[FENYKL_LOOKS_SIXAXIS_N], sd[FENYKL_LOOKS_SIXAXIS_N];
	int16_t a1[FENYKL_LOOKS_SIXAXIS_N], d0[FENYKL_LOOKS_SIXAXIS_N];
	int8_t ab, gm;
	uint32_t i;

	for (i = 0; i < FENYKL_LOOKS_CBCR_N; i++) {
		stock[i][0] = (uint16_t)(150 + 25 * i);
		stock[i][1] = (uint16_t)(140 + 30 * i);
	}
	t_zero();
	fenykl_looks_cbcr_table(&p.colour, stock, g);
	for (i = 0; i < FENYKL_LOOKS_CBCR_N; i++)
		CHECK(80, g[i][0] == stock[i][0] && g[i][1] == stock[i][1]);
	p.colour.saturation = 1;
	fenykl_looks_cbcr_table(&p.colour, stock, h);
	for (i = 0; i < FENYKL_LOOKS_CBCR_N; i++)
		CHECK(81, h[i][0] > g[i][0] && h[i][1] > g[i][1]);
	p.colour.cb = -2;
	p.colour.cr = 2;
	fenykl_looks_cbcr_table(&p.colour, stock, g);
	for (i = 0; i < FENYKL_LOOKS_CBCR_N; i++)
		CHECK(82, g[i][0] < h[i][0] && g[i][1] > h[i][1]);
	p.colour.mono = 1;
	fenykl_looks_cbcr_table(&p.colour, stock, g);
	for (i = 0; i < FENYKL_LOOKS_CBCR_N; i++)
		CHECK(83, g[i][0] == 0 && g[i][1] == 0);
	p.colour.mono = 0;
	p.colour.saturation = 10;
	p.colour.cb = p.colour.cr = 5;
	stock[10][0] = stock[10][1] = 2000;
	fenykl_looks_cbcr_table(&p.colour, stock, g);
	CHECK(84, g[10][0] == FENYKL_LOOKS_CB_MAX && g[10][1] == FENYKL_LOOKS_CR_MAX);

	t_zero();
	fenykl_looks_wb(&p.colour, 3, -2, &ab, &gm);
	CHECK(85, ab == 3 && gm == -2);
	p.colour.warmth = 7;
	p.colour.tint = 7;
	fenykl_looks_wb(&p.colour, 3, -2, &ab, &gm);
	CHECK(86, ab == FENYKL_LOOKS_WB_MAX && gm == -FENYKL_LOOKS_WB_MAX);
	p.colour.warmth = -7;
	p.colour.tint = -7;
	fenykl_looks_wb(&p.colour, 0, 0, &ab, &gm);
	CHECK(87, ab == -FENYKL_LOOKS_WB_MAX && gm == FENYKL_LOOKS_WB_MAX);

	for (i = 0; i < FENYKL_LOOKS_SIXAXIS_N; i++) {
		sa[i] = (int16_t)(10 * i - 20);
		sd[i] = (int16_t)(5 - 3 * i);
	}
	t_zero();
	fenykl_looks_sixaxis(&p.sixaxis, sa, sd, a1, d0);
	for (i = 0; i < FENYKL_LOOKS_SIXAXIS_N; i++)
		CHECK(88, a1[i] == sa[i] && d0[i] == sd[i]);
	/* The camera's sector order is R, G, B, Y, C, M: y lands at index 3, g at index 1. */
	p.sixaxis.y_sat = 10;
	fenykl_looks_sixaxis(&p.sixaxis, sa, sd, a1, d0);
	for (i = 0; i < FENYKL_LOOKS_SIXAXIS_N; i++)
		CHECK(91, (a1[i] != sa[i]) == (i == 3) && d0[i] == sd[i]);
	t_zero();
	p.sixaxis.g_sat = 10;
	fenykl_looks_sixaxis(&p.sixaxis, sa, sd, a1, d0);
	for (i = 0; i < FENYKL_LOOKS_SIXAXIS_N; i++)
		CHECK(92, (a1[i] != sa[i]) == (i == 1) && d0[i] == sd[i]);

	for (i = 0; i < FENYKL_LOOKS_SHARP_N; i++)
		sharp[i] = (uint16_t)(64 + 20 * i);
	fenykl_looks_sharp_table(0, sharp, sh);
	for (i = 0; i < FENYKL_LOOKS_SHARP_N; i++)
		CHECK(89, sh[i] == sharp[i]);
	sharp[0] = 60000;
	fenykl_looks_sharp_table(2, sharp, sh);
	CHECK(90, sh[0] == UINT16_MAX && sh[1] == 107);
}

/* ---- vectors ---- */

static const int32_t *t_params(const int32_t *in)
{
	int32_t n = *in++;

	t_zero();
	p.look.icon = FENYKL_LOOK_ICON_CUSTOM;
	for (; n > 0; n--, in += 2)
		*((int8_t *)&p + fenykl_looks_keys[in[0]].offset) = (int8_t)in[1];
	return in;
}

static void t_case(const struct t_case *c)
{
	const int32_t *in = t_params(c->in);
	static int16_t fp[T_FIT_MAX][FENYKL_LOOKS_MAT_N];
	int16_t m[FENYKL_LOOKS_MAT_N], o[FENYKL_LOOKS_MAT_N];
	uint16_t g[FENYKL_LOOKS_CBCR_N][2], st[FENYKL_LOOKS_CBCR_N][2], pair[2];
	uint16_t sh[FENYKL_LOOKS_SHARP_N], shs[FENYKL_LOOKS_SHARP_N];
	int16_t sa[FENYKL_LOOKS_SIXAXIS_N], sd[FENYKL_LOOKS_SIXAXIS_N];
	int16_t a1[FENYKL_LOOKS_SIXAXIS_N], d0[FENYKL_LOOKS_SIXAXIS_N];
	uint32_t i, j, n;
	int8_t ab, gm;
	bool swap;
	int r;

	t_puts("{\"case\":\"");
	t_puts(c->name);
	t_puts("\"");
	switch (c->kind) {
	case T_TONE:
		fenykl_looks_tone_map(&p.tone, a);
		t_u16s("map", a, M);
		break;
	case T_COMPOSE:
		for (i = 0; i < N; i++)
			ts[i] = (uint16_t)in[i];
		fenykl_looks_tone_map(&p.tone, a);
		fenykl_looks_tone_compose(a, ts, x);
		t_u16s("out", x, N);
		break;
	case T_MIX:
		fenykl_looks_mix_matrix(&p.colour, m);
		t_s16s("matrix", m, FENYKL_LOOKS_MAT_N);
		break;
	case T_FIT:
		swap = in[0] != 0;
		for (i = 0; i < FENYKL_LOOKS_MAT_N; i++)
			m[i] = (int16_t)in[1 + i];
		n = (uint32_t)in[10];
		CHECK(100, n <= T_FIT_MAX);
		if (n > T_FIT_MAX)
			n = T_FIT_MAX;
		for (j = 0; j < n; j++)
			for (i = 0; i < FENYKL_LOOKS_MAT_N; i++)
				fp[j][i] = (int16_t)in[11 + 9 * j + i];
		r = fenykl_looks_matrix_fit(m, (const int16_t (*)[FENYKL_LOOKS_MAT_N])fp, n, swap);
		t_key("t");
		t_int(r);
		t_s16s("matrix", m, FENYKL_LOOKS_MAT_N);
		t_key("out");
		for (j = 0; j < n; j++) {
			fenykl_looks_matrix_mul(m, fp[j], swap, o);
			t_puts(j ? "," : "[");
			t_s16s(NULL, o, FENYKL_LOOKS_MAT_N);
		}
		t_puts(n ? "]" : "[]");
		break;
	case T_CBCR:
		for (i = 0; i < FENYKL_LOOKS_CBCR_N; i++) {
			st[i][0] = (uint16_t)in[2 * i];
			st[i][1] = (uint16_t)in[2 * i + 1];
		}
		fenykl_looks_cbcr_pair(&p.colour, pair);
		fenykl_looks_cbcr_table(&p.colour, st, g);
		t_u16s("pair", pair, 2);
		t_u16s("table", &g[0][0], 2 * FENYKL_LOOKS_CBCR_N);
		break;
	case T_WB:
		fenykl_looks_wb(&p.colour, (int8_t)in[0], (int8_t)in[1], &ab, &gm);
		t_key("ab");
		t_int(ab);
		t_key("gm");
		t_int(gm);
		break;
	case T_SIXAXIS:
		for (i = 0; i < FENYKL_LOOKS_SIXAXIS_N; i++) {
			sa[i] = (int16_t)in[i];
			sd[i] = (int16_t)in[FENYKL_LOOKS_SIXAXIS_N + i];
		}
		fenykl_looks_sixaxis(&p.sixaxis, sa, sd, a1, d0);
		t_s16s("a1", a1, FENYKL_LOOKS_SIXAXIS_N);
		t_s16s("d0", d0, FENYKL_LOOKS_SIXAXIS_N);
		break;
	case T_SHARP:
		for (i = 0; i < FENYKL_LOOKS_SHARP_N; i++)
			shs[i] = (uint16_t)in[i];
		fenykl_looks_sharp_table(p.look.sharpness, shs, sh);
		t_u16s("table", sh, FENYKL_LOOKS_SHARP_N);
		break;
	default:
		CHECK(101, false);
	}
	t_puts("}\n");
	t_flush();
}

void plugin_main(uint32_t load_base, uint32_t image_size)
{
	const struct t_case *c;

	(void)load_base;
	(void)image_size;
	t_tone();
	t_compose();
	t_matrix();
	t_gains();
	for (c = t_cases; c->name; c++)
		t_case(c);
	sim_exit_code = first_fail;
}

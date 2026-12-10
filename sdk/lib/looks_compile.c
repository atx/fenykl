/*
 * Look compiler (sdk/docs/looks.md 8, sdk/include/looks_compile.h). Every intermediate stays within
 * 32 bits; every division rounds half away from zero (flkc_div), so that a port gives the same
 * tables.
 */
#include <looks_compile.h>

/* n / d rounded half away from zero, d > 0. */
static int32_t flkc_div(int32_t n, int32_t d)
{
	if (n < 0)
		return -((-n + d / 2) / d);
	return (n + d / 2) / d;
}

static int32_t flkc_clamp(int32_t v, int32_t lo, int32_t hi)
{
	if (v < lo)
		return lo;
	if (v > hi)
		return hi;
	return v;
}

/* Tone knots: x in samples (4 levels), y in output levels; both rise strictly for any parameters. */
#define FLKC_KNOTS 5

struct flkc_spline {
	int32_t x[FLKC_KNOTS], y[FLKC_KNOTS];
	/* Tangent times segment width at the left (d0) and right (d1) end of each segment, x4. */
	int32_t d0[FLKC_KNOTS - 1], d1[FLKC_KNOTS - 1];
};

/* The knot move of a tone slider at value v. */
static int32_t flkc_tone_step(int32_t v)
{
	return v * (v > 0 ? FENYKL_LOOKS_TONE_STEP_PLUS : FENYKL_LOOKS_TONE_STEP_MINUS);
}

static void flkc_knots(const struct fenykl_look_tone *t, struct flkc_spline *s)
{
	const int32_t top = FENYKL_LOOKS_TONE_MAP_N - 1;
	int32_t c = flkc_tone_step(t->contrast);

	s->x[0] = t->blacks < 0 ? -t->blacks * FENYKL_LOOKS_TONE_CLIP_STEP : 0;
	s->y[0] = t->blacks > 0 ? t->blacks * FENYKL_LOOKS_TONE_END_STEP : 0;
	s->x[1] = 64;
	s->y[1] = 256 + flkc_tone_step(t->shadows) - c;
	s->x[2] = 128;
	s->y[2] = 512 + flkc_tone_step(t->midtones);
	s->x[3] = 192;
	s->y[3] = 768 + flkc_tone_step(t->highlights) + c;
	s->x[4] = top - (t->whites > 0 ? t->whites * FENYKL_LOOKS_TONE_CLIP_STEP : 0);
	s->y[4] = 4 * top + (t->whites < 0 ? t->whites * FENYKL_LOOKS_TONE_END_STEP : 0);
}

/*
 * Fritsch-Butland tangents: the harmonic mean of the neighbouring slopes inside, the three-point
 * end condition (3 slope - inner tangent) / 2 at the ends. Both keep the cubic monotone.
 */
static void flkc_tangents(struct flkc_spline *s)
{
	int32_t k;

	for (k = 1; k < FLKC_KNOTS - 1; k++) {
		int32_t ha = s->x[k] - s->x[k - 1], hb = s->x[k + 1] - s->x[k];
		int32_t da = s->y[k] - s->y[k - 1], db = s->y[k + 1] - s->y[k];
		int32_t den = da * hb + db * ha;

		s->d1[k - 1] = flkc_div(8 * da * db * ha, den);
		s->d0[k] = flkc_div(8 * da * db * hb, den);
	}
	/* Never negative: an inner tangent is at most twice the slope of either segment. */
	s->d0[0] = flkc_div(12 * (s->y[1] - s->y[0]) - s->d1[0], 2);
	k = FLKC_KNOTS - 2;
	s->d1[k] = flkc_div(12 * (s->y[k + 1] - s->y[k]) - s->d0[k], 2);
}

/* Cubic Hermite on segment k at sample x: y = y_k + (4 dy A + d0 B - d1 C) / (4 h^3). */
static int32_t flkc_hermite(const struct flkc_spline *s, int32_t k, int32_t x)
{
	int32_t h = s->x[k + 1] - s->x[k], u = x - s->x[k], v = h - u;
	int32_t a = u * u * (3 * h - 2 * u), b = u * v * v, c = u * u * v;
	int32_t n = 4 * (s->y[k + 1] - s->y[k]) * a + s->d0[k] * b - s->d1[k] * c;

	return s->y[k] + flkc_div(n, 4 * h * h * h);
}

void fenykl_looks_tone_map(const struct fenykl_look_tone *tone, uint16_t a[FENYKL_LOOKS_TONE_MAP_N])
{
	struct flkc_spline s;
	int32_t j, k = 0;

	flkc_knots(tone, &s);
	flkc_tangents(&s);
	for (j = 0; j < (int32_t)FENYKL_LOOKS_TONE_MAP_N; j++) {
		if (j <= s.x[0]) {
			a[j] = (uint16_t)s.y[0];
			continue;
		}
		if (j >= s.x[FLKC_KNOTS - 1]) {
			a[j] = (uint16_t)s.y[FLKC_KNOTS - 1];
			continue;
		}
		while (j >= s.x[k + 1])
			k++;
		a[j] = (uint16_t)flkc_hermite(&s, k, j);
	}
}

void fenykl_looks_tone_compose(const uint16_t a[FENYKL_LOOKS_TONE_MAP_N],
			       const uint16_t ts[FENYKL_LOOKS_TONE_N], uint16_t out[FENYKL_LOOKS_TONE_N])
{
	uint32_t i;

	for (i = 0; i < FENYKL_LOOKS_TONE_N; i++) {
		int32_t y = flkc_clamp(ts[i], 0, FENYKL_LOOKS_TONE_MAX), j = y / 4;
		int32_t v = a[j] + flkc_div((a[j + 1] - a[j]) * (y % 4), 4);

		out[i] = (uint16_t)flkc_clamp(v, 0, FENYKL_LOOKS_TONE_MAX);
	}
}

void fenykl_looks_mix_matrix(const struct fenykl_look_colour *c, int16_t l[FENYKL_LOOKS_MAT_N])
{
	const int8_t pct[FENYKL_LOOKS_MAT_N] = {
		0, c->mix_r_g, c->mix_r_b,
		c->mix_g_r, 0, c->mix_g_b,
		c->mix_b_r, c->mix_b_g, 0,
	};
	int16_t m[FENYKL_LOOKS_MAT_N];
	uint32_t i;

	for (i = 0; i < FENYKL_LOOKS_MAT_N; i++)
		m[i] = (int16_t)flkc_div(pct[i] * FENYKL_LOOKS_MAT_ONE, 100);
	fenykl_looks_matrix_blend(m, FENYKL_LOOKS_MAT_ONE, l);
}

void fenykl_looks_matrix_blend(const int16_t l[FENYKL_LOOKS_MAT_N], int32_t t,
			       int16_t out[FENYKL_LOOKS_MAT_N])
{
	uint32_t r, c;

	for (r = 0; r < 3; r++) {
		int32_t sum = 0;

		for (c = 0; c < 3; c++) {
			int32_t v;

			if (c == r)
				continue;
			v = flkc_div(t * l[3 * r + c], FENYKL_LOOKS_MAT_ONE);
			out[3 * r + c] = (int16_t)v;
			sum += v;
		}
		out[4 * r] = (int16_t)(FENYKL_LOOKS_MAT_ONE - sum);
	}
}

static void flkc_mul(const int16_t l[FENYKL_LOOKS_MAT_N], const int16_t b[FENYKL_LOOKS_MAT_N],
		     bool swap, int32_t out[FENYKL_LOOKS_MAT_N])
{
	uint32_t r, c, j;

	for (r = 0; r < 3; r++) {
		uint32_t row = swap && r != 1 ? 2 - r : r;

		for (c = 0; c < 3; c++) {
			int32_t sum = 0;

			for (j = 0; j < 3; j++)
				sum += l[3 * r + j] * b[3 * j + c];
			out[3 * row + c] = flkc_div(sum, FENYKL_LOOKS_MAT_ONE);
		}
	}
}

void fenykl_looks_matrix_mul(const int16_t l[FENYKL_LOOKS_MAT_N], const int16_t b[FENYKL_LOOKS_MAT_N],
			     bool swap, int16_t out[FENYKL_LOOKS_MAT_N])
{
	int32_t m[FENYKL_LOOKS_MAT_N];
	uint32_t i;

	flkc_mul(l, b, swap, m);
	for (i = 0; i < FENYKL_LOOKS_MAT_N; i++)
		out[i] = (int16_t)m[i];
}

static bool flkc_over(int32_t v)
{
	return v > FENYKL_LOOKS_MAT_LIMIT || v < -FENYKL_LOOKS_MAT_LIMIT;
}

static bool flkc_fits(const int16_t l[FENYKL_LOOKS_MAT_N], const int16_t p[FENYKL_LOOKS_MAT_N],
		      bool swap)
{
	int32_t m[FENYKL_LOOKS_MAT_N];
	uint32_t r;

	flkc_mul(l, p, swap, m);
	for (r = 0; r < 3; r++) {
		int32_t a = m[3 * r], b = m[3 * r + 1], c = m[3 * r + 2];
		int32_t still = FENYKL_LOOKS_MAT_ONE - (a + b + c - m[4 * r]);

		if (flkc_over(a) || flkc_over(b) || flkc_over(c) || flkc_over(still))
			return false;
	}
	return true;
}

int fenykl_looks_matrix_fit(int16_t l[FENYKL_LOOKS_MAT_N], const int16_t (*p)[FENYKL_LOOKS_MAT_N],
			    uint32_t n, bool swap)
{
	int16_t m[FENYKL_LOOKS_MAT_N];
	int32_t t;
	uint32_t i;

	for (t = FENYKL_LOOKS_MAT_ONE; t >= 0; t--) {
		fenykl_looks_matrix_blend(l, t, m);
		for (i = 0; i < n; i++)
			if (!flkc_fits(m, p[i], swap))
				break;
		if (i < n)
			continue;
		for (i = 0; i < FENYKL_LOOKS_MAT_N; i++)
			l[i] = m[i];
		return t;
	}
	fenykl_looks_matrix_blend(l, 0, l);
	return FENYKL_LOOKS_EINVAL;
}

void fenykl_looks_cbcr_pair(const struct fenykl_look_colour *c, uint16_t pair[2])
{
	int32_t sat = 10 + c->saturation;

	if (c->mono) {
		pair[0] = pair[1] = 0;
		return;
	}
	pair[0] = (uint16_t)flkc_div(FENYKL_LOOKS_CBCR_ONE * sat * (10 + c->cb), 100);
	pair[1] = (uint16_t)flkc_div(FENYKL_LOOKS_CBCR_ONE * sat * (10 + c->cr), 100);
}

void fenykl_looks_cbcr_table(const struct fenykl_look_colour *c,
			     const uint16_t stock[FENYKL_LOOKS_CBCR_N][2],
			     uint16_t out[FENYKL_LOOKS_CBCR_N][2])
{
	const int32_t max[2] = { FENYKL_LOOKS_CB_MAX, FENYKL_LOOKS_CR_MAX };
	uint16_t pair[2];
	uint32_t i, j;

	fenykl_looks_cbcr_pair(c, pair);
	for (i = 0; i < FENYKL_LOOKS_CBCR_N; i++)
		for (j = 0; j < 2; j++)
			out[i][j] = (uint16_t)flkc_clamp(flkc_div(pair[j] * stock[i][j],
							      FENYKL_LOOKS_CBCR_ONE), 0, max[j]);
}

void fenykl_looks_wb(const struct fenykl_look_colour *c, int8_t user_ab, int8_t user_gm,
		     int8_t *ab, int8_t *gm)
{
	const int32_t max = FENYKL_LOOKS_WB_MAX;

	*ab = (int8_t)flkc_clamp(user_ab + c->warmth, -max, max);
	*gm = (int8_t)flkc_clamp(user_gm - c->tint, -max, max);
}

void fenykl_looks_sixaxis(const struct fenykl_look_sixaxis *s,
			  const int16_t stock_a1[FENYKL_LOOKS_SIXAXIS_N],
			  const int16_t stock_d0[FENYKL_LOOKS_SIXAXIS_N],
			  int16_t a1[FENYKL_LOOKS_SIXAXIS_N], int16_t d0[FENYKL_LOOKS_SIXAXIS_N])
{
	const int8_t sat[FENYKL_LOOKS_SIXAXIS_N] = {
		s->r_sat, s->g_sat, s->b_sat, s->y_sat, s->c_sat, s->m_sat,
	};
	const int8_t hue[FENYKL_LOOKS_SIXAXIS_N] = {
		s->r_hue, s->g_hue, s->b_hue, s->y_hue, s->c_hue, s->m_hue,
	};
	uint32_t i;

	for (i = 0; i < FENYKL_LOOKS_SIXAXIS_N; i++) {
		a1[i] = (int16_t)flkc_clamp(stock_a1[i] + sat[i] * FENYKL_LOOKS_SIXAXIS_SAT_STEP,
					    INT16_MIN, INT16_MAX);
		d0[i] = (int16_t)flkc_clamp(stock_d0[i] + hue[i] * FENYKL_LOOKS_SIXAXIS_HUE_STEP,
					    INT16_MIN, INT16_MAX);
	}
}

void fenykl_looks_sharp_table(int8_t sharpness, const uint16_t stock[FENYKL_LOOKS_SHARP_N],
			      uint16_t out[FENYKL_LOOKS_SHARP_N])
{
	/* One step = one stock Sharpness step, measured on the camera, at 0x100 = 1.0. */
	static const int32_t gain[5] = { 160, 208, 256, 288, 326 };
	int32_t g = gain[flkc_clamp(sharpness, -2, 2) + 2];
	uint32_t i;

	for (i = 0; i < FENYKL_LOOKS_SHARP_N; i++)
		out[i] = (uint16_t)flkc_clamp(flkc_div(stock[i] * g, 256), 0, UINT16_MAX);
}

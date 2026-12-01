/*
 * main: the live-view stats feedback of the pixel-art looks (main_pixel_lv.h). Plain C on plain
 * memory, no firmware call. Arcade-32's palette tracker: an 8 x 4 descriptor of the samples with
 * a 3.5 mean-difference deadband, a snap past 18, else each current entry blended (EMA 1/4) with
 * its nearest unused new entry, so entries never swap mid-pan.
 */
#include "main_pixel_lv.h"

#define MPX_HH_DEADBAND 2
#define MPX_SAMPLES_W (MPX_GRID_W / 4u)		/* 40 */
#define MPX_SAMPLES_H (MPX_GRID_H / 4u)		/* 30 */
#define MPX_DESC_CW (MPX_SAMPLES_W / MPX_DESC_W)	/* 5 samples per cell */
#define MPX_DESC_CH (MPX_SAMPLES_H / MPX_DESC_H)	/* 7; the last 2 sample rows are cropped */
#define MPX_DESC_K (MPX_DESC_CW * MPX_DESC_CH)
/* thresholds on the summed absolute difference of the cell sums: mean * K * N */
#define MPX_DESC_KEEP (7u * MPX_DESC_K * MPX_DESC_N / 2u)	/* 3.5 */
#define MPX_DESC_CUT (18u * MPX_DESC_K * MPX_DESC_N)

static int32_t mpx_abs(int32_t x)
{
	return x < 0 ? -x : x;
}

/* x / 4, rounded half away from zero */
static int32_t mpx_q4(int32_t x)
{
	return x >= 0 ? (x + 2) >> 2 : -((-x + 2) >> 2);
}

/* moves q (in 1/4 units) a quarter of the way to v, unless v lies within the deadband */
static void mpx_ema4(int32_t *q, int32_t v)
{
	if (mpx_abs(v - mpx_q4(*q)) <= MPX_HH_DEADBAND)
		return;
	*q += mpx_q4(v * 4 - *q);
}

void mpx_hh_track(struct mpx_hh_track *t, uint16_t lo, uint16_t gain, struct mpx_look_params *p)
{
	int32_t span = gain ? (int32_t)((255u << 10) / gain) : 255;
	int32_t l, s;

	if (!t->valid) {
		t->lo4 = (int32_t)lo * 4;
		t->span4 = span * 4;
		t->valid = true;
	} else {
		mpx_ema4(&t->lo4, lo);
		mpx_ema4(&t->span4, span);
	}
	l = mpx_q4(t->lo4);
	s = mpx_q4(t->span4);
	if (l > (int32_t)MPX_HANDHELD_LO_MAX)
		l = MPX_HANDHELD_LO_MAX;
	if (s < 64)
		s = 64;
	p->lo = (uint16_t)l;
	p->gain = (uint16_t)((255u << 10) / (uint32_t)s);
}

void mpx_pal_track_reset(struct mpx_pal_track *t)
{
	t->valid = false;
}

static void mpx_desc(const struct mpx_cpu_work *wk, uint16_t *d)
{
	for (unsigned int i = 0; i < MPX_DESC_N; i++)
		d[i] = 0;
	for (unsigned int y = 0; y < MPX_DESC_H * MPX_DESC_CH; y++)
		for (unsigned int x = 0; x < MPX_SAMPLES_W; x++) {
			unsigned int cell = (y / MPX_DESC_CH) * MPX_DESC_W + x / MPX_DESC_CW;

			for (unsigned int c = 0; c < 3u; c++)
				d[cell * 3u + c] += wk->pts[y * MPX_SAMPLES_W + x][c];
		}
}

enum mpx_pal_kind mpx_pal_track_diff(struct mpx_pal_track *t, const struct mpx_cpu_work *wk,
				     unsigned int n)
{
	uint16_t d[MPX_DESC_N];
	uint32_t diff = 0;
	bool first = !t->valid;

	/* only the full live-view grid has the descriptor's layout */
	if (n != MPX_SAMPLES_W * MPX_SAMPLES_H) {
		t->valid = false;
		return MPX_PAL_SNAP;
	}
	mpx_desc(wk, d);
	for (unsigned int i = 0; i < MPX_DESC_N && !first; i++)
		diff += (uint32_t)mpx_abs((int32_t)d[i] - (int32_t)t->desc[i]);
	if (!first && diff < MPX_DESC_KEEP)
		return MPX_PAL_KEEP;
	for (unsigned int i = 0; i < MPX_DESC_N; i++)
		t->desc[i] = d[i];
	return first || diff > MPX_DESC_CUT ? MPX_PAL_SNAP : MPX_PAL_BLEND;
}

static uint8_t mpx_clip(int32_t q16)
{
	int32_t v = (q16 + 8) >> 4;

	return (uint8_t)(v < 1 ? 1 : v > 254 ? 254 : v);
}

void mpx_pal_track_apply(struct mpx_pal_track *t, enum mpx_pal_kind kind,
			 const uint8_t cand[3][MPX_PAL32], uint8_t out[3][MPX_PAL32])
{
	bool used[MPX_PAL32] = { false };

	if (kind == MPX_PAL_SNAP || !t->valid) {
		for (unsigned int k = 0; k < MPX_PAL32; k++)
			for (unsigned int c = 0; c < 3u; c++)
				t->cur[k][c] = (int16_t)(cand[c][k] << 4);
		t->valid = true;
	} else if (kind == MPX_PAL_BLEND) {
		for (unsigned int i = 0; i < MPX_PAL32; i++) {
			uint32_t best = 0xFFFFFFFFu;
			unsigned int bj = 0;

			for (unsigned int j = 0; j < MPX_PAL32; j++) {
				uint32_t d2 = 0;

				if (used[j])
					continue;
				for (unsigned int c = 0; c < 3u; c++) {
					int32_t e = ((int32_t)cand[c][j] << 4) - t->cur[i][c];

					d2 += (uint32_t)(e * e);
				}
				if (d2 < best) {
					best = d2;
					bj = j;
				}
			}
			used[bj] = true;
			for (unsigned int c = 0; c < 3u; c++)
				t->cur[i][c] = (int16_t)(t->cur[i][c] +
					mpx_q4(((int32_t)cand[c][bj] << 4) - t->cur[i][c]));
		}
	}
	for (unsigned int k = 0; k < MPX_PAL32; k++)
		for (unsigned int c = 0; c < 3u; c++)
			out[c][k] = mpx_clip(t->cur[k][c]);
}

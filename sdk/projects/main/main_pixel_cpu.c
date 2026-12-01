/*
 * main: the pixel-art looks' CPU parameters (main_pixel_cpu.h). Integer only, bit-exact with the
 * looks' reference (tests/pixelart_ref.py): every rounding, tie and order below is the reference's.
 */
#include "main_pixel_cpu.h"

#define MPX_LLOYD_ITERS 5u
#define MPX_ANCHOR_GAP 18
#define MPX_CHROMA_BOOST 282	/* Q8: 1.10 */

/* Handheld-4's palette (dark to bright), planar Y, Cb, Cr. */
static const uint8_t mpx_pal4[3][MPX_PAL4] = {
	{ 39, 77, 144, 158 },
	{ 114, 111, 55, 47 },
	{ 111, 107, 124, 126 },
};

/* Median cut's span scale, Y, Cb, Cr. */
static const uint8_t mpx_span_scale[3] = { 20, 27, 27 };

/* Lloyd's distance terms 400 e^2 (Y) and 729 e^2 (Cb, Cr), e = -255 .. 256 at [255 + e]. */
#define MPX_SQ(s, e) ((s) * (e) * (e))
#define MPX_SQ4(s, e) MPX_SQ(s, e), MPX_SQ(s, e + 1), MPX_SQ(s, e + 2), MPX_SQ(s, e + 3)
#define MPX_SQ16(s, e) MPX_SQ4(s, e), MPX_SQ4(s, e + 4), MPX_SQ4(s, e + 8), MPX_SQ4(s, e + 12)
#define MPX_SQ64(s, e) MPX_SQ16(s, e), MPX_SQ16(s, e + 16), MPX_SQ16(s, e + 32), MPX_SQ16(s, e + 48)
#define MPX_SQ256(s, e) MPX_SQ64(s, e), MPX_SQ64(s, e + 64), MPX_SQ64(s, e + 128), \
	MPX_SQ64(s, e + 192)
static const uint32_t mpx_sq400[512] = { MPX_SQ256(400, -255), MPX_SQ256(400, 1) };
static const uint32_t mpx_sq729[512] = { MPX_SQ256(729, -255), MPX_SQ256(729, 1) };

static bool mpx_grid_ok(unsigned int gw, unsigned int gh)
{
	return gw >= 4u && gh >= 4u && gw <= MPX_GRID_W && gh <= MPX_GRID_H;
}

/* floor(x / 256) */
static int32_t mpx_asr8(int32_t x)
{
	return x >= 0 ? x >> 8 : -((-x + 255) >> 8);
}

/* The value of rank r (0-based) in the sorted values a histogram counts: the smallest v whose
   cumulative count exceeds r. */
static unsigned int mpx_rank(const uint16_t *hist, uint32_t r)
{
	uint32_t cum = 0;
	unsigned int v;

	for (v = 0; v < 255u; v++) {
		cum += hist[v];
		if (cum > r)
			break;
	}
	return v;
}

int mpx_cpu_handheld4(const uint8_t *stats, unsigned int gw, unsigned int gh, unsigned int pitch,
		      struct mpx_cpu_work *wk, struct mpx_look_params *p)
{
	uint16_t *hist = wk->hist;
	uint32_t n = gw * gh;
	unsigned int lo, hi, span;

	if (!mpx_grid_ok(gw, gh))
		return MPX_CPU_EARG;
	for (unsigned int v = 0; v < 256u; v++)
		hist[v] = 0;
	for (unsigned int y = 0; y < gh; y++)
		for (unsigned int x = 0; x < gw; x++)
			hist[stats[y * pitch + x]]++;
	lo = mpx_rank(hist, n * 30u / 1000u);
	hi = mpx_rank(hist, n * 970u / 1000u);
	if (lo > MPX_HANDHELD_LO_MAX)
		lo = MPX_HANDHELD_LO_MAX;
	span = hi - lo < 64u ? 64u : hi - lo;
	p->lo = (uint16_t)lo;
	p->gain = (uint16_t)((255u << 10) / span);
	return 0;
}

/* floor(cbrt(n)), n < 2^24 */
static unsigned int mpx_icbrt(uint32_t n)
{
	unsigned int r = 0;

	for (unsigned int bit = 128; bit; bit >>= 1) {
		unsigned int t = r | bit;

		if (t * t * t <= n)
			r = t;
	}
	return r;
}

static unsigned int mpx_absdiff(unsigned int a, unsigned int b)
{
	return a > b ? a - b : b - a;
}

/* A sample's weight 40 + |Cb - 128| + |Cr - 128|. */
static unsigned int mpx_weight(const uint8_t *p)
{
	return 40u + mpx_absdiff(p[1], 128) + mpx_absdiff(p[2], 128);
}

/* The weighted mean of the samples at ord[s .. s + len), rounded half up. */
static void mpx_wmean(const struct mpx_cpu_work *wk, unsigned int s, unsigned int len,
		      int32_t out[3])
{
	const uint8_t *pts = wk->pts[0];
	uint32_t tot = 0, sum[3] = { 0, 0, 0 };

	for (unsigned int i = s; i < s + len; i++) {
		const uint8_t *p = pts + wk->ord[i];
		uint32_t w = mpx_weight(p);

		tot += w;
		for (unsigned int c = 0; c < 3u; c++)
			sum[c] += p[c] * w;
	}
	for (unsigned int c = 0; c < 3u; c++)
		out[c] = (int32_t)((sum[c] + tot / 2u) / tot);
}

/* Stable counting sort of a box's samples along its axis, values lo .. hi. */
static void mpx_sort_box(struct mpx_cpu_work *wk, const struct mpx_box *bx)
{
	uint16_t *start = wk->cstart, *ord = wk->ord + bx->start, *end = ord + bx->len, *t;
	const uint8_t *pt = &wk->pts[0][bx->axis];
	unsigned int lo = bx->lo, nv = bx->hi - lo + 1u;

	for (unsigned int v = 0; v < nv; v++)
		start[v] = 0;
	for (const uint16_t *o = ord; o < end; o++)
		start[pt[*o] - lo + 1u]++;
	for (unsigned int v = 1; v < nv; v++)
		start[v] += start[v - 1u];
	for (const uint16_t *o = ord; o < end; o++)
		wk->tmp[start[pt[*o] - lo]++] = *o;
	t = wk->tmp;
	for (uint16_t *o = ord; o < end; o++)
		*o = *t++;
}

/* A box's score span[axis] * icbrt(len << 12) on its widest scaled axis (the first of equals) and
   its bounds on that axis; score -1 under 2 samples. The box is sorted along axis `sorted` (3:
   none), whose bounds are its ends. */
static void mpx_score_box(const struct mpx_cpu_work *wk, struct mpx_box *bx, unsigned int sorted)
{
	const uint16_t *ord = wk->ord + bx->start, *end = ord + bx->len;
	int32_t best = -1;

	if (bx->len < 2u) {
		bx->score = -1;
		return;
	}
	for (unsigned int c = 0; c < 3u; c++) {
		const uint8_t *pc = &wk->pts[0][c];
		unsigned int lo = 255, hi = 0;
		int32_t span;

		if (c == sorted) {
			lo = pc[ord[0]];
			hi = pc[end[-1]];
		}
		for (const uint16_t *o = ord; c != sorted && o < end; o++) {
			unsigned int v = pc[*o];

			lo = v < lo ? v : lo;
			hi = v > hi ? v : hi;
		}
		span = (int32_t)(hi - lo) * mpx_span_scale[c];
		if (span > best) {
			best = span;
			bx->axis = (uint8_t)c;
			bx->lo = (uint8_t)lo;
			bx->hi = (uint8_t)hi;
		}
	}
	bx->score = best * (int32_t)mpx_icbrt((uint32_t)bx->len << 12);
}

/* Median cut to at most MPX_PAL32 boxes; the box count. The box to split is the first with the
   highest score, while that score is above 0; it leaves the list and its halves (along the axis,
   at len / 2 of a stable sort) are appended. */
static unsigned int mpx_median_cut(struct mpx_cpu_work *wk, unsigned int n)
{
	struct mpx_box *box = wk->box;
	unsigned int nbox = 1;

	box[0].start = 0;
	box[0].len = (uint16_t)n;
	mpx_score_box(wk, &box[0], 3);
	while (nbox < MPX_PAL32) {
		struct mpx_box bx;
		int32_t best = -1;
		unsigned int b = 0;

		for (unsigned int i = 0; i < nbox; i++)
			if (box[i].score > best) {
				best = box[i].score;
				b = i;
			}
		if (best <= 0)
			break;
		bx = box[b];
		for (unsigned int i = b; i + 1u < nbox; i++)
			box[i] = box[i + 1u];
		mpx_sort_box(wk, &bx);
		box[nbox - 1u].start = bx.start;
		box[nbox - 1u].len = (uint16_t)(bx.len / 2u);
		box[nbox].start = (uint16_t)(bx.start + bx.len / 2u);
		box[nbox].len = (uint16_t)(bx.len - bx.len / 2u);
		mpx_score_box(wk, &box[nbox - 1u], bx.axis);
		mpx_score_box(wk, &box[nbox], bx.axis);
		nbox++;
	}
	return nbox;
}

/* Lloyd's search: the entries from e (exclusive) to last, step apart, until the search axis term
   ta[a] alone exceeds the best distance; the nearest by ta[a] + tb[b] + tc[c] becomes *be, equal
   distances going to the lower centroid index. */
static inline __attribute__((always_inline)) void
mpx_walk(const struct mpx_lc *e, const struct mpx_lc *last, int step, const uint32_t *ta,
	 const uint32_t *tb, const uint32_t *tc, const struct mpx_lc **be, uint32_t *best)
{
	uint32_t bd = *best;

	while (e != last) {
		uint32_t d;

		e += step;
		d = ta[e->a];
		if (d > bd)
			break;
		d += tb[e->b] + tc[e->c];
		if (d < bd || (d == bd && e->k < (*be)->k)) {
			bd = d;
			*be = e;
		}
	}
	*best = bd;
}

/* One Lloyd step: every sample to the first nearest centroid, each non-empty cluster to its
   weighted mean (rounded half up); empty clusters keep their centroid. The search axis is the one
   along which the centroids spread farthest in distance terms; the search walks the centroids
   sorted along it outward from the sample (mpx_walk). True if a centroid moved. */
static bool mpx_lloyd(struct mpx_cpu_work *wk, unsigned int n)
{
	struct mpx_lc *lc = wk->lc;
	uint16_t *pos = wk->cstart;
	unsigned int ax = 0, bx, cx;
	uint32_t far = 0;
	const uint32_t *qb;
	bool moved = false;

	for (unsigned int c = 0; c < 3u; c++) {
		unsigned int lo = 255, hi = 0;
		uint32_t f;

		for (unsigned int k = 0; k < MPX_PAL32; k++) {
			unsigned int v = (unsigned int)wk->cent[k][c];

			lo = v < lo ? v : lo;
			hi = v > hi ? v : hi;
		}
		f = (c ? mpx_sq729 : mpx_sq400)[255u + hi - lo];
		if (f > far) {
			far = f;
			ax = c;
		}
	}
	bx = ax ? 0 : 1;
	cx = ax == 2u ? 1 : 2;
	qb = ax ? mpx_sq400 : mpx_sq729;
	for (unsigned int k = 0; k < MPX_PAL32; k++) {
		unsigned int v = (unsigned int)wk->cent[k][ax], j = k;

		for (; j > 0 && lc[j - 1u].a > v; j--)
			lc[j] = lc[j - 1u];
		lc[j].a = (uint8_t)v;
		lc[j].b = (uint8_t)wk->cent[k][bx];
		lc[j].c = (uint8_t)wk->cent[k][cx];
		lc[j].k = (uint8_t)k;
	}
	/* the first sorted entry at or above v, else the last */
	for (unsigned int v = 0, j = 0; v < 256u; v++) {
		while (j + 1u < MPX_PAL32 && lc[j].a < v)
			j++;
		pos[v] = (uint16_t)j;
	}
	for (unsigned int k = 0; k < MPX_PAL32; k++)
		for (unsigned int c = 0; c < 4u; c++)
			wk->acc[k][c] = 0;
	for (unsigned int i = 0; i < n; i++) {
		const uint8_t *p = wk->pts[i];
		/* t[v] is the term of a centroid value v */
		const uint32_t *ta = &(ax ? mpx_sq729 : mpx_sq400)[255u - p[ax]];
		const uint32_t *tb = &qb[255u - p[bx]], *tc = &mpx_sq729[255u - p[cx]];
		const struct mpx_lc *e = &lc[pos[p[ax]]], *be = e;
		uint32_t best = ta[e->a] + tb[e->b] + tc[e->c];
		uint32_t *a, w = wk->w[i];

		mpx_walk(e, &lc[MPX_PAL32 - 1u], 1, ta, tb, tc, &be, &best);
		mpx_walk(e, lc, -1, ta, tb, tc, &be, &best);
		a = wk->acc[be->k];
		a[0] += w;
		a[1] += p[0] * w;
		a[2] += p[1] * w;
		a[3] += p[2] * w;
	}
	for (unsigned int k = 0; k < MPX_PAL32; k++) {
		const uint32_t *a = wk->acc[k];

		if (!a[0])
			continue;
		for (unsigned int c = 0; c < 3u; c++) {
			int32_t v = (int32_t)((a[1u + c] + a[0] / 2u) / a[0]);

			moved |= v != wk->cent[k][c];
			wk->cent[k][c] = v;
		}
	}
	return moved;
}

/* Stable insertion sort of the centroids by Y * 1024 + Cb. */
static void mpx_sort_cent(struct mpx_cpu_work *wk)
{
	for (unsigned int i = 1; i < MPX_PAL32; i++) {
		int32_t c[3] = { wk->cent[i][0], wk->cent[i][1], wk->cent[i][2] };
		int32_t key = c[0] * 1024 + c[1];
		unsigned int j = i;

		for (; j > 0 && wk->cent[j - 1u][0] * 1024 + wk->cent[j - 1u][1] > key; j--)
			for (unsigned int k = 0; k < 3u; k++)
				wk->cent[j][k] = wk->cent[j - 1u][k];
		for (unsigned int k = 0; k < 3u; k++)
			wk->cent[j][k] = c[k];
	}
}

/* Entry k becomes the plain mean (rounded half up) of the samples with Y >= thr (above) or
   Y <= thr. */
static void mpx_anchor(struct mpx_cpu_work *wk, unsigned int n, unsigned int k, int32_t thr,
		       bool above)
{
	uint32_t cnt = 0, sum[3] = { 0, 0, 0 };

	for (unsigned int i = 0; i < n; i++) {
		int32_t y = wk->pts[i][0];

		if (above ? y < thr : y > thr)
			continue;
		cnt++;
		for (unsigned int c = 0; c < 3u; c++)
			sum[c] += wk->pts[i][c];
	}
	for (unsigned int c = 0; c < 3u; c++)
		wk->cent[k][c] = (int32_t)((sum[c] + cnt / 2u) / cnt);
}

static unsigned int mpx_sum4(const uint8_t *q)
{
	return q[0] + q[1] + q[2] + q[3];
}

/* The 4 x 4 cell-block means of the planar stats rows into wk->pts (raster order) with their
   weights 40 + |Cb - 128| + |Cr - 128|; the sample count. */
static unsigned int mpx_samples(struct mpx_cpu_work *wk, const uint8_t *stats, unsigned int gw,
				unsigned int gh, unsigned int pitch)
{
	unsigned int nbx = gw / 4u, n = nbx * (gh / 4u);

	for (unsigned int by = 0; by < gh / 4u; by++)
		for (unsigned int c = 0; c < 3u; c++) {
			const uint8_t *row = stats + by * 4u * pitch + c * gw;
			uint8_t *out = &wk->pts[by * nbx][c];

			for (unsigned int bx = 0; bx < nbx; bx++, row += 4, out += 3)
				*out = (uint8_t)((mpx_sum4(row) + mpx_sum4(row + pitch) +
						  mpx_sum4(row + 2u * pitch) +
						  mpx_sum4(row + 3u * pitch) + 8u) >> 4);
		}
	for (unsigned int i = 0; i < n; i++)
		wk->w[i] = (uint16_t)mpx_weight(wk->pts[i]);
	return n;
}

unsigned int mpx_cpu_arcade32_samples(const uint8_t *stats, unsigned int gw, unsigned int gh,
				      unsigned int pitch, struct mpx_cpu_work *wk)
{
	return mpx_grid_ok(gw, gh) ? mpx_samples(wk, stats, gw, gh, pitch) : 0;
}

void mpx_cpu_arcade32_fit(struct mpx_cpu_work *wk, unsigned int n, struct mpx_look_params *p)
{
	uint16_t *hist = wk->hist;
	unsigned int nbox;
	int32_t hi, lo;

	for (unsigned int i = 0; i < n; i++)
		wk->ord[i] = (uint16_t)(i * 3u);
	nbox = mpx_median_cut(wk, n);
	for (unsigned int k = 0; k < MPX_PAL32; k++) {
		if (k < nbox) {
			mpx_wmean(wk, wk->box[k].start, wk->box[k].len, wk->cent[k]);
			continue;
		}
		for (unsigned int c = 0; c < 3u; c++)
			wk->cent[k][c] = wk->pts[k * n / MPX_PAL32][c];
	}
	/* a step that moves no centroid would repeat itself */
	for (unsigned int it = 0; it < MPX_LLOYD_ITERS; it++)
		if (!mpx_lloyd(wk, n))
			break;
	for (unsigned int k = 0; k < MPX_PAL32; k++)
		for (unsigned int c = 1; c < 3u; c++)
			wk->cent[k][c] = 128 + mpx_asr8((wk->cent[k][c] - 128) * MPX_CHROMA_BOOST + 128);
	mpx_sort_cent(wk);
	for (unsigned int v = 0; v < 256u; v++)
		hist[v] = 0;
	for (unsigned int i = 0; i < n; i++)
		hist[wk->pts[i][0]]++;
	hi = (int32_t)mpx_rank(hist, n * 993u / 1000u);
	if (hi > wk->cent[MPX_PAL32 - 1u][0] + MPX_ANCHOR_GAP)
		mpx_anchor(wk, n, MPX_PAL32 - 1u, hi, true);
	lo = (int32_t)mpx_rank(hist, n * 7u / 1000u);
	if (lo < wk->cent[0][0] - MPX_ANCHOR_GAP)
		mpx_anchor(wk, n, 0, lo, false);
	mpx_sort_cent(wk);
	for (unsigned int k = 0; k < MPX_PAL32; k++)
		for (unsigned int c = 0; c < 3u; c++) {
			int32_t v = wk->cent[k][c];

			p->pal32[c][k] = (uint8_t)(v < 1 ? 1 : v > 254 ? 254 : v);
		}
}

int mpx_cpu_arcade32(const uint8_t *stats, unsigned int gw, unsigned int gh, unsigned int pitch,
		     struct mpx_cpu_work *wk, struct mpx_look_params *p)
{
	unsigned int n = mpx_cpu_arcade32_samples(stats, gw, gh, pitch, wk);

	if (!n)
		return MPX_CPU_EARG;
	mpx_cpu_arcade32_fit(wk, n, p);
	return 0;
}

void mpx_pack_look(struct mpx_look_block *b, enum mpx_look look, const struct mpx_look_params *p,
		   unsigned int gw, unsigned int gh, unsigned int gy0, unsigned int gy1)
{
	*b = (struct mpx_look_block){
		.look = (uint16_t)look,
		.grid_w = (uint16_t)gw,
		.grid_h = (uint16_t)gh,
		.gy0 = (uint16_t)gy0,
		.gy1 = (uint16_t)gy1,
	};
	if (look == MPX_HANDHELD4) {
		b->lo = p->lo;
		b->gain = p->gain;
		for (unsigned int c = 0; c < 3u; c++)
			for (unsigned int k = 0; k < MPX_PAL4; k++)
				b->pal4[c][k] = mpx_pal4[c][k];
	} else if (look == MPX_ARCADE32) {
		for (unsigned int c = 0; c < 3u; c++)
			for (unsigned int k = 0; k < MPX_PAL32; k++)
				b->pal32[c][k] = p->pal32[c][k];
	}
}

void mpx_default_params(struct mpx_look_params *p)
{
	*p = (struct mpx_look_params){ .gain = 1020 };
}

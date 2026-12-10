/*
 * Look compiler (sdk/docs/looks.md 8): turns the parameters of one look into the camera's tables.
 * Integer arithmetic only, every intermediate within 32 bits, no allocation, no global state.
 * Stock tables are inputs (the caller reads them from the firmware at run time); none is built in.
 * Parameters must lie in their schema ranges, as fenykl_looks_parse gives them.
 * The web page's port must give the same results for tests/data/looks/compile.
 */
#ifndef _FENYKL_LOOKS_COMPILE_H
#define _FENYKL_LOOKS_COMPILE_H

#include <stdbool.h>
#include <stdint.h>
#include <looks.h>

/* Stock tone tables: u16[256], output levels 0..FENYKL_LOOKS_TONE_MAX. */
#define FENYKL_LOOKS_TONE_N 256u
#define FENYKL_LOOKS_TONE_MAX 0x3FF
/* The look's tone map A, sampled at output levels 4 j for j = 0..256 (level 1024 one past the top). */
#define FENYKL_LOOKS_TONE_MAP_N 257u

/*
 * Tone slider steps, in output levels: a slider moves its knot by PLUS per step of a positive value
 * and by MINUS per step of a negative one (shadows/midtones/highlights: their knot at 256/512/768;
 * contrast: 768 up and 256 down by the same amount). That is half a stock Contrast step: Natural's
 * stock tone tables move both the 256 and the 768 knot by about 22-26 per step of Contrast +1/+2
 * and by about 17-19 per step of Contrast -1/-2.
 */
#define FENYKL_LOOKS_TONE_STEP_PLUS 12
#define FENYKL_LOOKS_TONE_STEP_MINUS 9
/* End steps (to be calibrated on the camera), in output levels unless noted. */
#define FENYKL_LOOKS_TONE_END_STEP 8	/* blacks > 0 lift black, whites < 0 lower white */
#define FENYKL_LOOKS_TONE_CLIP_STEP 3	/* blacks < 0, whites > 0: clip point, in samples (4 levels) */

/*
 * The look's tone map A (sdk/docs/looks.md 8.1), a monotone map of output levels: a monotone cubic
 * through five knots, sampled into a[j] = A(4 j), values 0..1024. All zero gives a[j] = 4 j, the
 * identity.
 */
void fenykl_looks_tone_map(const struct fenykl_look_tone *tone, uint16_t a[FENYKL_LOOKS_TONE_MAP_N]);

/*
 * out[i] = A(ts[i]) for one stock tone table ts (sdk/docs/looks.md 8.2): A interpolated linearly
 * between its samples, ts values above 0x3FF taken as 0x3FF, out clamped to 0x3FF. With A the
 * identity, out = ts (clamped).
 */
void fenykl_looks_tone_compose(const uint16_t a[FENYKL_LOOKS_TONE_MAP_N],
			       const uint16_t ts[FENYKL_LOOKS_TONE_N], uint16_t out[FENYKL_LOOKS_TONE_N]);

/* Colour matrices: s16[9], row-major, out = M x in, 0x80 = 1.0 (FENYKL_LOOKS_MAT_ONE). */
#define FENYKL_LOOKS_MAT_N 9u
#define FENYKL_LOOKS_MAT_ONE 0x80
/* Largest |c| of a per-light product at 0x80 = 1.0 that the camera develops correctly. */
#define FENYKL_LOOKS_MAT_LIMIT 470

/* The look matrix L from colour.mix: every row sums to 0x80. */
void fenykl_looks_mix_matrix(const struct fenykl_look_colour *c, int16_t l[FENYKL_LOOKS_MAT_N]);

/* L_t = I + t (L - I) / 0x80 on the off-diagonals, each diagonal 0x80 minus its row's off-diagonals. */
void fenykl_looks_matrix_blend(const int16_t l[FENYKL_LOOKS_MAT_N], int32_t t,
			       int16_t out[FENYKL_LOOKS_MAT_N]);

/*
 * out = S x L x b (rounded, in b's scale), S the R/B swap (rows 0 and 2 exchanged) when swap.
 * Input contract: every row of l has sum |l[r][j]| <= 384 (true for any mix or blend result) and b
 * is any s16 matrix, so the 32-bit sums cannot overflow. Each value is truncated to s16; for a
 * stock base and an L that fenykl_looks_matrix_fit returned, the values stay far inside it.
 */
void fenykl_looks_matrix_mul(const int16_t l[FENYKL_LOOKS_MAT_N], const int16_t b[FENYKL_LOOKS_MAT_N],
			     bool swap, int16_t out[FENYKL_LOOKS_MAT_N]);

/*
 * Shrinks l in place to fenykl_looks_matrix_blend(l, t) with the largest t in 0..0x80 for which
 * S x L_t x p fits FENYKL_LOOKS_MAT_LIMIT for each of the n products p[] (per-light products at
 * 0x80 = 1.0) in both the live-view form and the stills form (each diagonal replaced by 0x80 minus
 * its row's off-diagonals). Returns t (0x80: l unchanged), or FENYKL_LOOKS_EINVAL if no t in
 * 0..0x80 fits (l becomes the identity).
 */
int fenykl_looks_matrix_fit(int16_t l[FENYKL_LOOKS_MAT_N], const int16_t (*p)[FENYKL_LOOKS_MAT_N],
			    uint32_t n, bool swap);

/* Cb/Cr gain table: 11 pairs {Cb, Cr}, the stock pair at index 5 being 1.0 for Natural. */
#define FENYKL_LOOKS_CBCR_N 11u
#define FENYKL_LOOKS_CBCR_ONE 282	/* the gain pair of 1.0 in the table's units */
#define FENYKL_LOOKS_CB_MAX 1820	/* larger Cb or Cr gains act as these */
#define FENYKL_LOOKS_CR_MAX 1439

/* The look's gain pair: 1.0 = FENYKL_LOOKS_CBCR_ONE, {0, 0} for mono. */
void fenykl_looks_cbcr_pair(const struct fenykl_look_colour *c, uint16_t pair[2]);

/* out[i] = pair x stock[i] / FENYKL_LOOKS_CBCR_ONE, clamped to FENYKL_LOOKS_CB_MAX / _CR_MAX. */
void fenykl_looks_cbcr_table(const struct fenykl_look_colour *c,
			     const uint16_t stock[FENYKL_LOOKS_CBCR_N][2],
			     uint16_t out[FENYKL_LOOKS_CBCR_N][2]);

/* WB fine-tune: camera steps -7..+7, A-B positive toward A (amber), G-M positive toward G. */
#define FENYKL_LOOKS_WB_MAX 7

/*
 * The WB fine-tune while the look is current: the user's ab / gm plus warmth (toward A) and tint
 * (toward M), one camera step per look step, clamped to -7..+7.
 */
void fenykl_looks_wb(const struct fenykl_look_colour *c, int8_t user_ab, int8_t user_gm,
		     int8_t *ab, int8_t *gm);

/*
 * Six-axis arrays: s16[6] in the camera's sector order R, G, B, Y, C, M (camera: the fitted
 * centres of entries 0..5 lie at the JPEG hue angles of red, green, blue, yellow, cyan and
 * magenta). Per step, the A1 array (chroma) moves by SAT_STEP, the D0 array (hue) by HUE_STEP.
 * Measured on the camera on weak colours: chroma gain 1 + a1 / 145 for increases and about
 * 1 + a1 / 150-160 for decreases, so +10 / -10 give about x1.24-1.30 / x0.73-0.76, and increases
 * compress on strong colours (about x1.16 at chroma 50); the hue turns by atan(-d0 / 66), about
 * 16-21 degrees at +-10.
 */
#define FENYKL_LOOKS_SIXAXIS_N 6u
#define FENYKL_LOOKS_SIXAXIS_SAT_STEP 4
#define FENYKL_LOOKS_SIXAXIS_HUE_STEP (-2)

/* a1 / d0 = the stock arrays plus the look's steps, clamped to s16. */
void fenykl_looks_sixaxis(const struct fenykl_look_sixaxis *s,
			  const int16_t stock_a1[FENYKL_LOOKS_SIXAXIS_N],
			  const int16_t stock_d0[FENYKL_LOOKS_SIXAXIS_N],
			  int16_t a1[FENYKL_LOOKS_SIXAXIS_N], int16_t d0[FENYKL_LOOKS_SIXAXIS_N]);

/* Sharpness gain table: u16[11], indexed by sharpness class + the user's step. */
#define FENYKL_LOOKS_SHARP_N 11u

/*
 * Every entry of stock times the step's gain (0x100 = 1.0: 160, 208, 256, 288, 326; one step is one
 * stock Sharpness step), rounded, in u16. sharpness outside -2..+2 is clamped to it.
 */
void fenykl_looks_sharp_table(int8_t sharpness, const uint16_t stock[FENYKL_LOOKS_SHARP_N],
			      uint16_t out[FENYKL_LOOKS_SHARP_N]);

#endif /* _FENYKL_LOOKS_COMPILE_H */

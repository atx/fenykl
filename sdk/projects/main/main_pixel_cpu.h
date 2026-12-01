/*
 * main: the pixel-art looks' CPU parameters (main_pixel_cpu.c), computed from the look kernel's
 * stats side output: Handheld-4's auto-contrast and Arcade-32's 32-colour palette. Plain C on
 * plain memory, no firmware call: the still callback and the live view task use the same code,
 * and the simulator tests check it against the reference's vectors (tests/data/pixelart).
 */
#ifndef _MAIN_PIXEL_CPU_H
#define _MAIN_PIXEL_CPU_H

#include <stdbool.h>
#include "main_pixel_abi.h"

#define MPX_SAMPLES_MAX ((MPX_GRID_W / 4u) * (MPX_GRID_H / 4u))

#define MPX_CPU_EARG (-1)	/* a grid larger than MPX_GRID_W x MPX_GRID_H, or under 4 x 4 */

struct mpx_look_params {
	uint16_t lo, gain;		/* Handheld-4 */
	uint8_t pal32[3][MPX_PAL32];	/* Arcade-32, planar Y, Cb, Cr */
};

/* A median-cut box: samples ord[start .. start + len), its score (-1 under 2 samples), the axis
   it would split along and its bounds on that axis. */
struct mpx_box {
	uint16_t start, len;
	int32_t score;
	uint8_t axis, lo, hi;
};

/* Work memory (~13 KB): static storage, not a task stack; one per task that computes parameters. */
struct mpx_cpu_work {
	uint16_t hist[256];
	uint16_t cstart[257];		/* counting sort; Lloyd: the entry to start at per value */
	uint8_t pts[MPX_SAMPLES_MAX][3];
	uint16_t w[MPX_SAMPLES_MAX];
	uint16_t ord[MPX_SAMPLES_MAX];	/* sample offsets in pts (3 i), each box a contiguous range */
	uint16_t tmp[MPX_SAMPLES_MAX];
	struct mpx_box box[MPX_PAL32];
	int32_t cent[MPX_PAL32][3];
	uint32_t acc[MPX_PAL32][4];	/* Lloyd sums: weight, then weighted Y, Cb, Cr */
	/* Lloyd: the centroids sorted along the search axis (a), the other two components, index */
	struct mpx_lc { uint8_t a, b, c, k; } lc[MPX_PAL32];
};

/* Handheld-4 from the inked Y rows (gw bytes each, pitch apart): lo = the 3rd percentile, at most
   MPX_HANDHELD_LO_MAX, hi the 97th, gain = (255 << 10) / max(hi - lo, 64). 0 or MPX_CPU_EARG. */
int mpx_cpu_handheld4(const uint8_t *stats, unsigned int gw, unsigned int gh, unsigned int pitch,
		      struct mpx_cpu_work *wk, struct mpx_look_params *p);

/* Arcade-32 from the graded planar rows (Y[gw], Cb[gw], Cr[gw], pitch apart): the means of 4 x 4
   cell blocks, then median cut and five weighted Lloyd steps to 32 colours, chroma boost, the
   darkest and brightest entries anchored, sorted by Y then Cb. 0 or MPX_CPU_EARG. */
int mpx_cpu_arcade32(const uint8_t *stats, unsigned int gw, unsigned int gh, unsigned int pitch,
		     struct mpx_cpu_work *wk, struct mpx_look_params *p);
/* mpx_cpu_arcade32 in two steps, so live view can take the samples off a frame's stats at once and
   fit the palette later in another task: the 4 x 4 cell-block means into wk->pts and wk->w (their
   count, 0 for a bad grid), then the palette from them. */
unsigned int mpx_cpu_arcade32_samples(const uint8_t *stats, unsigned int gw, unsigned int gh,
				      unsigned int pitch, struct mpx_cpu_work *wk);
void mpx_cpu_arcade32_fit(struct mpx_cpu_work *wk, unsigned int n, struct mpx_look_params *p);

/* The look block of one look job: header, then the look's parameters (p unused for Crisp). */
void mpx_pack_look(struct mpx_look_block *b, enum mpx_look look, const struct mpx_look_params *p,
		   unsigned int gw, unsigned int gh, unsigned int gy0, unsigned int gy1);

/* Parameters for a look pass whose pixels are not used (the still's stats pass): Handheld-4 with
   the full range (lo 0, gain 1020), Arcade-32 with an all-zero palette. */
void mpx_default_params(struct mpx_look_params *p);

#endif

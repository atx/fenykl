/*
 * main: the pixel-art Picture Modes' DSP interface (docs/pixelart.md): the looks, the geometry,
 * the parameter block every kernel reads and the job plans of the still. The kernel side and this
 * header must agree byte for byte; the static asserts pin every offset.
 */
#ifndef _MAIN_PIXEL_ABI_H
#define _MAIN_PIXEL_ABI_H

#include <stddef.h>
#include <stdint.h>

/* The looks, in Picture Mode entry order (entry i is look i + 1). */
enum mpx_look {
	MPX_LOOK_NONE = 0,	/* no pixel entry current */
	MPX_CRISP = 1,		/* Pixel Crisp: no CPU parameters */
	MPX_ARCADE32 = 2,	/* Arcade-32: a 32-colour palette from the image */
	MPX_HANDHELD4 = 3,	/* Handheld-4: auto-contrast lo/gain, a fixed 4-tone palette */
};
#define MPX_LOOKS 3u

/* The 4x image every look works on (the LCD live view's size) and its 4x4-pixel grid. */
#define MPX_DEC_W 640u
#define MPX_DEC_H 480u
#define MPX_DEC_PITCH (MPX_DEC_W * 2u)
#define MPX_GRID_W (MPX_DEC_W / 4u)
#define MPX_GRID_H (MPX_DEC_H / 4u)

/* The still: LN 4:3, box widths 7,7,7,7,8 in both axes (36 pixels -> 5) to the 4x image. */
#define MPX_STILL_W 4608u
#define MPX_STILL_H 3456u
#define MPX_STILL_PITCH (MPX_STILL_W * 2u)
#define MPX_PERIOD 36u			/* still pixels per period */
#define MPX_PERIOD_DEC 5u		/* 4x-image pixels per period */

/* Stats side output of the look kernel, one zero-padded 512-byte row per grid row: Handheld-4
   the inked Y[160], Arcade-32 the graded planar Y[160], Cb[160], Cr[160]; Crisp none. */
#define MPX_STATS_PITCH 512u
#define MPX_STATS_MAX (MPX_STATS_PITCH * MPX_GRID_H)

#define MPX_PAL32 32u
#define MPX_PAL4 4u
#define MPX_HANDHELD_LO_MAX (255u - 64u)	/* a flat bright frame maps to the brightest tone */

/* Bytes 0x00..0x7F: the look block, little-endian, as the reference packs it. */
struct mpx_look_block {
	uint16_t look;		/* enum mpx_look; 0 for the decimation and expansion kernels */
	uint16_t grid_w, grid_h;
	uint16_t gy0, gy1;	/* the job's grid rows [gy0, gy1): Bayer phase, top and bottom edge */
	uint16_t rsv0[3];
	uint16_t lo, gain;	/* Handheld-4 auto-contrast */
	uint8_t pal4[3][MPX_PAL4];	/* Handheld-4 palette, planar Y, Cb, Cr, dark to bright */
	uint8_t pal32[3][MPX_PAL32];	/* Arcade-32 palette, planar Y, Cb, Cr */
};

/* The look kernel's block: 1 KiB, the look block, then the buffers. Addresses are DRAM, uncached
   alias, 16-byte aligned: src and dst row 0 of the 640 x 480 images (the kernel reads strips
   gy0 - 1 .. gy1 for its halo), stats row 0 of the side output (0 for Crisp; Handheld-4 and
   Arcade-32 always write it). */
struct mpx_look_param {
	struct mpx_look_block look;
	uint32_t magic;		/* MPX_LOOK_MAGIC: the kernel ends at once on any other value */
	uint32_t src, dst;
	uint32_t src_pitch, dst_pitch;	/* bytes, multiples of 16 */
	uint32_t stats, stats_pitch;	/* stats_pitch >= MPX_STATS_PITCH, or 0: every row onto one */
	uint8_t rsv[0x400 - 0x9C];
};

#define MPX_LOOK_MAGIC 0x31415850u	/* "PXA1" */
#define MPX_LOOK_LEN 1024u

/* The decimation and expansion kernels' block: 256 bytes. A job covers whole groups (36 still
   rows, 5 rows of the 4x image), so it starts at pattern phase 0. */
struct mpx_still_param {
	uint32_t magic;		/* MPX_DECIMATE_MAGIC / MPX_EXPAND_MAGIC */
	uint32_t src, dst;	/* the job's first source and destination rows */
	uint32_t src_pitch, dst_pitch;
	uint32_t groups;
	uint32_t tbl;		/* the kernel's constant table in DRAM, uncached */
	uint32_t src_last;	/* expand: the job's last source row (prefetch clamp); decimate 0 */
	uint32_t rsv[56];
};

#define MPX_DECIMATE_MAGIC 0x31445850u	/* "PXD1" */
#define MPX_EXPAND_MAGIC 0x31455850u	/* "PXE1" */
#define MPX_STILL_LEN 256u

_Static_assert(sizeof(struct mpx_look_block) == 0x80, "look block size");
_Static_assert(offsetof(struct mpx_look_block, gy1) == 0x08, "gy1");
_Static_assert(offsetof(struct mpx_look_block, lo) == 0x10, "lo");
_Static_assert(offsetof(struct mpx_look_block, gain) == 0x12, "gain");
_Static_assert(offsetof(struct mpx_look_block, pal4) == 0x14, "pal4");
_Static_assert(offsetof(struct mpx_look_block, pal32) == 0x20, "pal32");
_Static_assert(offsetof(struct mpx_look_param, magic) == 0x80, "look magic");
_Static_assert(offsetof(struct mpx_look_param, stats) == 0x94, "stats");
_Static_assert(offsetof(struct mpx_look_param, stats_pitch) == 0x98, "stats pitch");
_Static_assert(sizeof(struct mpx_look_param) == MPX_LOOK_LEN, "look block length");
_Static_assert(offsetof(struct mpx_still_param, groups) == 0x14, "groups");
_Static_assert(offsetof(struct mpx_still_param, src_last) == 0x1C, "src_last");
_Static_assert(sizeof(struct mpx_still_param) == MPX_STILL_LEN, "still block length");

/*
 * Job plans of the still: units per job of each stage; the number of jobs follows from the image.
 * A job must stay well inside the firmware's 8 ms DSP timeout (docs/dsp.md 2.1). Emulated:
 * decimation 5.35 ms per 16 groups, expansion 5.44 ms per 32 groups, a whole-frame look job
 * 2.4-3.6 ms; the first ETIMEOUT turns the DSP off for the boot, so the still kernels start at
 * half those sizes (~2.7 ms per job). A look pass is one job over the whole grid.
 */
#define MPX_GROUPS (MPX_STILL_H / MPX_PERIOD)	/* 96 */
#define MPX_DEC_JOB_GROUPS 8u		/* 12 jobs */
#define MPX_EXP_JOB_GROUPS 16u		/* 6 jobs */

_Static_assert(MPX_STILL_W / MPX_PERIOD * MPX_PERIOD_DEC == MPX_DEC_W &&
	       MPX_GROUPS * MPX_PERIOD_DEC == MPX_DEC_H, "still geometry");

#endif

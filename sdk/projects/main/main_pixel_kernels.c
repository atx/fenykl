/*
 * main: the pixel-art kernels (main_pixel.h). Each header is generated at build time by the
 * pixelart package in this directory (plugin.toml [generate.pixelart]): one packed body,
 * pixelart_<name> (struct fenykl_dsp_kernel, assembled at origin 10), the still kernels also
 * pixelart_<name>_table, a constant table the kernel reads from DRAM. The DSP module decodes a body
 * into its one image when the kernel is loaded.
 */
#include "main_pixel.h"
#include "pixelart_still_decimate.h"
#include "pixelart_still_expand.h"
#include "pixelart_crisp.h"
#include "pixelart_arcade32.h"
#include "pixelart_handheld4.h"

_Static_assert(sizeof(pixelart_still_decimate_table) <= MPX_TABLE_MAX &&
	       sizeof(pixelart_still_expand_table) <= MPX_TABLE_MAX, "a kernel table is too long");
#define MPX_FITS(words) ((words) <= FENYKL_DSP_BODY_MAX)	/* frame + body + tail <= 2048 */
_Static_assert(MPX_FITS(PIXELART_STILL_DECIMATE_WORDS) && MPX_FITS(PIXELART_STILL_EXPAND_WORDS) &&
	       MPX_FITS(PIXELART_CRISP_WORDS) && MPX_FITS(PIXELART_ARCADE32_WORDS) &&
	       MPX_FITS(PIXELART_HANDHELD4_WORDS), "a kernel body is too long for the DSP image");
_Static_assert(PIXELART_STILL_DECIMATE_MAGIC == MPX_DECIMATE_MAGIC &&
	       PIXELART_STILL_EXPAND_MAGIC == MPX_EXPAND_MAGIC, "still kernel of another ABI");

const struct mpx_table mpx_tables[MPX_TABLES] = {
	[MPX_T_DECIMATE] = { pixelart_still_decimate_table, sizeof(pixelart_still_decimate_table) },
	[MPX_T_EXPAND] = { pixelart_still_expand_table, sizeof(pixelart_still_expand_table) },
};

const struct fenykl_dsp_kernel *const mpx_kernels[MPX_K_N] = {
	[MPX_K_DECIMATE] = &pixelart_still_decimate,
	[MPX_K_EXPAND] = &pixelart_still_expand,
	[MPX_K_LOOK + MPX_CRISP - 1] = &pixelart_crisp,
	[MPX_K_LOOK + MPX_ARCADE32 - 1] = &pixelart_arcade32,
	[MPX_K_LOOK + MPX_HANDHELD4 - 1] = &pixelart_handheld4,
};

const char *const mpx_kernel_names[MPX_K_N] = {
	[MPX_K_DECIMATE] = "decimate",
	[MPX_K_EXPAND] = "expand",
	[MPX_K_LOOK + MPX_CRISP - 1] = "crisp",
	[MPX_K_LOOK + MPX_ARCADE32 - 1] = "arcade32",
	[MPX_K_LOOK + MPX_HANDHELD4 - 1] = "handheld4",
};

int mpx_kernels_init(unsigned int *failed)
{
	for (unsigned int i = 0; i < MPX_K_N; i++) {
		const struct fenykl_dsp_kernel *k = mpx_kernels[i];
		int r = fenykl_dsp_load(k);

		if (r) {
			*failed = i;
			return r;
		}
		fenykl_log_info(&mpx_log, "kernel %s: %u words from %u bytes", mpx_kernel_names[i],
				k->n, k->len);
	}
	return 0;
}

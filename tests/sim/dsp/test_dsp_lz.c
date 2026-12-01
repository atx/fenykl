/*
 * The packed-body decoder (sdk/lib/dsp_lz.c) in the GDB simulator, on the cases test_dsp.py
 * generates into lz.c: a real kernel's packed body (decoded = the slots Python decoded, CRC checked
 * there), valid edge cases, and malformed streams. Every case decodes into the DSP image region
 * after a guard; the bytes before dst and after dst + cap must stay untouched.
 * plugin_main sets sim_exit_code to 1 + the first failing case, 0 = pass.
 */
#include "../../../sdk/lib/dsp_int.h"

#define T_GUARD 64u
#define T_FILL 0xA5u

struct t_case {
	const uint8_t *src;
	uint32_t len, cap;
	const uint8_t *want;	/* the decoded bytes, NULL: the stream is malformed */
};

/* lz.c */
extern const struct t_case t_cases[];
extern const unsigned int t_ncases;

uint32_t sim_exit_code = 99;

static bool t_case_ok(const struct t_case *c)
{
	volatile uint8_t *img = (volatile uint8_t *)FDSP_IMAGE;
	volatile uint8_t *dst = img + T_GUARD;
	uint32_t span = T_GUARD + c->cap + T_GUARD;
	int r;

	if (span > FENYKL_DSP_IMAGE_SIZE)
		return false;
	for (uint32_t i = 0; i < span; i++)
		img[i] = T_FILL;
	r = fdsp_lz_decode(dst, c->cap, c->src, c->len);
	for (uint32_t i = 0; i < T_GUARD; i++)
		if (img[i] != T_FILL || dst[c->cap + i] != T_FILL)
			return false;
	if (!c->want)
		return r == -1;
	if (r)
		return false;
	for (uint32_t i = 0; i < c->cap; i++)
		if (dst[i] != c->want[i])
			return false;
	return true;
}

void plugin_main(uint32_t load_base, uint32_t image_size)
{
	(void)load_base;
	(void)image_size;
	for (unsigned int i = 0; i < t_ncases; i++) {
		if (!t_case_ok(&t_cases[i])) {
			sim_exit_code = 1u + i;
			return;
		}
	}
	sim_exit_code = 0;
}

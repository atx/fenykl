/* The pixel-art looks' CPU parameters (sdk/projects/main/main_pixel_cpu.c) in the GDB simulator
   against the reference's vectors (tests/data/pixelart, compiled in by tests/test_pixelart.py as
   t_cases): each case's stats side output in, its whole-frame look block out, byte for byte.
   plugin_main sets sim_exit_code: 0 pass, else 1 + the index of the first failing case (the
   differing bytes go to stdout); 200 a look other than Arcade-32 / Handheld-4 in a vector. */
#include <stdint.h>
#include "../../../sdk/projects/main/main_pixel_cpu.h"

void sim_write(const char *buf, unsigned int len);

struct t_case {
	const char *name;
	const uint8_t *stats;
	const uint8_t *block;	/* 128 bytes, the reference's look block */
};

extern const struct t_case t_cases[];
extern const unsigned int t_ncases;

uint32_t sim_exit_code = 99;

static struct mpx_cpu_work t_work;

static unsigned int t_u16(const uint8_t *p)
{
	return p[0] | (unsigned int)p[1] << 8;
}

static void t_hex(unsigned int v, unsigned int digits)
{
	char b[8];

	for (unsigned int i = 0; i < digits; i++)
		b[i] = "0123456789abcdef"[(v >> (4u * (digits - 1u - i))) & 15u];
	sim_write(b, digits);
}

static void t_puts(const char *s)
{
	unsigned int n = 0;

	while (s[n])
		n++;
	sim_write(s, n);
}

/* 0 when the block matches; prints offset, got and expected of every differing byte */
static int t_case(const struct t_case *c)
{
	unsigned int look = t_u16(c->block), gw = t_u16(c->block + 2), gh = t_u16(c->block + 4);
	struct mpx_look_params p;
	struct mpx_look_block b;
	const uint8_t *got = (const uint8_t *)&b;
	int bad = 0, r;

	if (look == MPX_HANDHELD4)
		r = mpx_cpu_handheld4(c->stats, gw, gh, gw, &t_work, &p);
	else if (look == MPX_ARCADE32)
		r = mpx_cpu_arcade32(c->stats, gw, gh, 3u * gw, &t_work, &p);
	else
		return 200;
	if (r)
		return 1;
	mpx_pack_look(&b, (enum mpx_look)look, &p, gw, gh, 0, gh);
	for (unsigned int i = 0; i < sizeof(b); i++) {
		if (got[i] == c->block[i])
			continue;
		if (!bad)
			t_puts(c->name);
		t_puts(" +");
		t_hex(i, 2);
		t_puts(": ");
		t_hex(got[i], 2);
		t_puts(" want ");
		t_hex(c->block[i], 2);
		bad = 1;
	}
	if (bad)
		t_puts("\n");
	return bad;
}

void plugin_main(uint32_t load_base, uint32_t image_size)
{
	(void)load_base;
	(void)image_size;
	for (unsigned int i = 0; i < t_ncases; i++) {
		int r = t_case(&t_cases[i]);

		if (r) {
			sim_exit_code = r == 200 ? 200u : 1u + i;
			return;
		}
	}
	sim_exit_code = 0;
}

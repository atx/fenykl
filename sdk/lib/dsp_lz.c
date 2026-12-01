/* Own DSP programs: the decoder of packed kernel bodies (py/fenykl/dsp_pack.py, docs/dsp.md 3), an
   LZ4-style block format. Sequences of a token (high nibble literal count, low nibble match length
   - 4), a literal count extension, the literals and, unless the input ends there, a 16-bit
   little-endian offset and a match length extension; an extension adds bytes while they are 255,
   plus the first that is not. Every count is checked against what is left of src and dst.

   dst is uncached, so the output goes out as whole u32 stores: bytes collect in acc until their
   u32 is complete. A match whose offset is a multiple of 4 (nearly all: the slots repeat at 64
   bytes) moves whole u32s, masked at its ends; the bytes of other matches come from acc or from
   the u32 that holds them. */
#include "dsp_int.h"

#define FDSP_LZ_MIN_MATCH 4u

struct fdsp_lz_out {
	volatile uint32_t *d;
	uint32_t o;		/* bytes written */
	uint32_t acc;		/* the bytes o & ~3 .. o - 1, not stored yet */
};

/* The extension of a nibble that is 15 added to *n: the input after it, NULL on an input overrun
   or a count past cap. */
static const uint8_t *fdsp_lz_count(const uint8_t *in, const uint8_t *end, uint32_t cap,
				    uint32_t *n)
{
	uint32_t b;

	do {
		if (in == end)
			return NULL;
		b = *in++;
		*n += b;
		if (*n > cap)
			return NULL;
	} while (b == 255u);
	return in;
}

/* n > 0 bytes to the output: the literals at lit, or (lit NULL) the output's bytes off back. */
static void fdsp_lz_bytes(struct fdsp_lz_out *z, const uint8_t *lit, uint32_t off, uint32_t n)
{
	volatile uint32_t *d = z->d;
	uint32_t o = z->o, acc = z->acc;

	do {
		uint32_t b, p, v;

		if (lit) {
			b = *lit++;
		} else {
			p = o - off;
			v = p >= (o & ~3u) ? acc : d[p / 4u];
			b = (v >> 8 * (p & 3u)) & 0xFFu;
		}
		acc |= b << 8 * (o & 3u);
		if (!(++o & 3u)) {
			d[o / 4u - 1u] = acc;
			acc = 0;
		}
	} while (--n);
	z->o = o;
	z->acc = acc;
}

/* k > 0 u32 to d, each from offw u32 back (ascending: a match may overlap its own output). */
static __attribute__((noinline)) void fdsp_lz_words(volatile uint32_t *d, uint32_t offw,
						    uint32_t k)
{
	const volatile uint32_t *s = d - offw;
	volatile uint32_t *e = d + k;

	do
		*d++ = *s++;
	while (d != e);
}

static void fdsp_lz_match(struct fdsp_lz_out *z, uint32_t off, uint32_t n)
{
	volatile uint32_t *d = z->d;
	uint32_t o = z->o, lane = o & 3u, k;

	if (off & 3u) {
		fdsp_lz_bytes(z, NULL, off, n);
		return;
	}
	/* off in whole u32s: every byte keeps its lane and its source u32 is complete, so up to the
	   next u32 boundary, the u32s, and the rest each take one u32 */
	if (lane) {
		k = n < 4u - lane ? n : 4u - lane;
		z->acc |= d[(o - off) / 4u] & ((1u << 8 * k) - 1u) << 8 * lane;
		o += k;
		n -= k;
		if (!(o & 3u)) {
			d[o / 4u - 1u] = z->acc;
			z->acc = 0;
		}
	}
	k = n / 4u;
	if (k) {
		fdsp_lz_words(d + o / 4u, off / 4u, k);
		o += 4u * k;
	}
	n &= 3u;
	if (n)
		z->acc = d[(o - off) / 4u] & ((1u << 8 * n) - 1u);
	z->o = o + n;
}

int fdsp_lz_decode(volatile uint8_t *dst, uint32_t cap, const uint8_t *src, uint32_t len)
{
	struct fdsp_lz_out z = { (volatile uint32_t *)dst, 0, 0 };
	const uint8_t *in = src, *end = src + len;

	if (!len)
		return cap ? -1 : 0;
	for (;;) {
		uint32_t token, n, off;

		/* also a stream that ends after a match */
		if (in == end)
			return -1;
		token = *in++;
		n = token >> 4;
		if (n == 15u && !(in = fdsp_lz_count(in, end, cap, &n)))
			return -1;
		if (n > (uint32_t)(end - in) || n > cap - z.o)
			return -1;
		if (n)
			fdsp_lz_bytes(&z, in, 0, n);
		in += n;
		if (in == end)
			break;
		if (end - in < 2)
			return -1;
		off = in[0] | (uint32_t)in[1] << 8;
		in += 2;
		n = token & 15u;
		if (!off || off > z.o || (n == 15u && !(in = fdsp_lz_count(in, end, cap, &n))))
			return -1;
		n += FDSP_LZ_MIN_MATCH;
		if (n > cap - z.o)
			return -1;
		fdsp_lz_match(&z, off, n);
	}
	if (z.o != cap)
		return -1;
	/* a cap that is not whole u32s: its last bytes one by one */
	for (uint32_t p = z.o & ~3u; p < z.o; p++)
		dst[p] = (uint8_t)(z.acc >> 8 * (p & 3u));
	return 0;
}

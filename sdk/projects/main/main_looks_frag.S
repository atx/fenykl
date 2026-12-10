/*
 * main: the six-axis fragments of main_looks_apply.c, one per side, entered in place of Natural's
 * six-axis fn by the colour arrays dispatcher's jump inside its frame: no call, no stack. A1 and
 * D0 = side k's two s16[6] arrays (mla_sx in .shared, through the uncached alias, so any core
 * reads what the task wrote), then the stock fn's tail (mla_sx_tail, a body.h fact), where A0 is
 * free. They ignore the colour space: AdobeRGB gets the sRGB-based arrays too.
 */
	.section .text.mla_frag,"ax"
	.macro	FRAG name, k
	.global	_\name
_\name:
	mov	_mla_sx+0x40000000+24*\k,a1
	mov	_mla_sx+0x40000000+24*\k+12,d0
	mov	(_mla_sx_tail),a0
	jmp	(a0)
	.endm

	FRAG	mla_frag0, 0
	FRAG	mla_frag1, 1

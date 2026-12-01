/*
 * Mock firmware for the pixel-art live-view test (test_pixel_lv.c), at the real firmware
 * addresses with the jmp trick: each mock forwards to c_<name>; its RET matches the stock CALL
 * operands (firmware.toml).
 */
	.macro	CMOCK name, ret
	.section .fw.\name,"ax"
	jmp	_mock_\name
	.section .mock,"ax"
_mock_\name:
	add	-12,sp
	call	_c_\name,[],0
	add	12,sp
	mov	d0,a0
	\ret
	.endm

	CMOCK	irq_lock, "ret [d2],8"
	CMOCK	irq_unlock, "ret [d2],8"
	CMOCK	dcache_flush_all, "ret [d2],8"

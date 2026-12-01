/*
 * Mock firmware for the pixel-art still pass and Rec View tests (test_pixel_still.c,
 * test_pixel_recview.c), at the real firmware addresses with the jmp trick: each mock forwards to
 * c_<name>; its RET matches the stock CALL operands (firmware.toml).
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

	CMOCK	psw_get, "ret [],0"
	CMOCK	irq_disable_all, "ret [],0"
	CMOCK	irq_mask_restore, "ret [],0"
	CMOCK	OlyTaskSleep, "ret [d2],8"

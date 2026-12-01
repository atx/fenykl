/*
 * Mock firmware for the DSP test (test_dsp.c), placed at the real firmware addresses with the jmp
 * trick. Each mock stores A0, A1, D0, D1 in mreg[] and forwards to c_<name>; its RET matches the
 * stock CALL operands (firmware.toml).
 */
	.macro	CMOCK name, ret
	.section .fw.\name,"ax"
	jmp	_mock_\name
	.section .mock,"ax"
_mock_\name:
	mov	a0,(_mreg)
	mov	a1,(_mreg+4)
	mov	d0,(_mreg+8)
	mov	d1,(_mreg+12)
	add	-12,sp
	call	_c_\name,[],0
	add	12,sp
	mov	d0,a0
	\ret
	.endm

	CMOCK	psw_get, "ret [],0"
	CMOCK	irq_disable_all, "ret [],0"
	CMOCK	irq_mask_restore, "ret [],0"
	CMOCK	irq_lock, "ret [d2],8"
	CMOCK	irq_unlock, "ret [d2],8"
	CMOCK	dcache_flush_all, "ret [d2],8"
	CMOCK	OlyTaskSleep, "ret [d2],8"
	CMOCK	cpucall_post, "ret [d2,d3,a2,a3],0x28"
	CMOCK	dsp_cmd, "ret [d2,d3,a2,a3],0x20"

/* The stock cmd 0xF setup at 0x6045D64E (entered `calls`, A0 = record + 8): the request words to
   local memory 0..8 and the stock program to the program register, as the firmware's; and a count. */
	.section .fw.dsp_setup_f,"ax"
	mov	(a0),d0
	mov	d0,(0x9d000000)
	mov	(4,a0),d0
	mov	d0,(0x9d000004)
	mov	(8,a0),d0
	mov	d0,(0x9d000008)
	mov	0xa3260c00,d0
	mov	d0,(0x9d200010)
	mov	(_t_stock_setups),d0
	add	1,d0
	mov	d0,(_t_stock_setups)
	retf	[],0

/* Mock firmware for the live-view stage test (test_lvc1.c), at the real addresses (sections placed
   by tests/test_lvc1.py): gate_chk 0x6053CD7D as its stock bytes (the test checks them against the
   stock image), the frame selector 0x6051E549's head, the getter 0x6052F984 both call, the stock
   cmd 0xE and cmd 0xF setups; the primitives the SDK calls are jmp mocks. */

	.section .fw.gate_chk,"ax"
_mock_gate_chk:
	.byte	0x92, 0x3c, 0x50, 0xdd, 0x04, 0x2c, 0xff, 0xff, 0x00, 0x00, 0xf8, 0xb8, 0x04, 0xa0
	.byte	0x00, 0xc8, 0x09, 0xf8, 0x42, 0x4c, 0xa0, 0x01, 0xc8, 0x05, 0x00, 0xca, 0x1b, 0xf8
	.byte	0x46, 0x0e, 0x00, 0xa5, 0x02, 0xc8, 0x13, 0xf8, 0x42, 0x38, 0xa0, 0x00, 0xc8, 0x0a
	.byte	0xf8, 0x06, 0x2c, 0x00, 0xa5, 0x02, 0xc8, 0x04, 0x80, 0x01, 0x14, 0xdf, 0x20, 0x0c

/* The getter's path for A0 != 0: the gate byte to (A0), return through MDR. */
	.section .fw.gate_getter,"ax"
	movbu	(0xa1c2eeb0),d1
	movbu	d1,(a0)
	clr	d0
	retf	[],0

/* The selector's head is its stock bytes up to and including the getter call except the
   record-offset multiply at 0x6051E556 (`fb 14 60 02`, a UDF form the simulator lacks), four nops:
   A2 = the caller's A0, A3 = mvr_rec_idx[1]. After the call A2 and A3 go to t_sel_a2 / t_sel_a3
   (the stock selector uses both after the call; its `ret` would restore the caller's) and the
   gate byte (4,SP) is returned. */
	.section .fw.selector,"ax"
_mock_selector:
	.byte	0x00, 0xf8, 0x92, 0x04, 0xfc, 0xac, 0x8c, 0xbe, 0xc2, 0xa1, 0x92, 0x3c, 0x50
	.byte	0xcb, 0xcb, 0xcb, 0xcb
	.byte	0xf1, 0xe3
	.byte	0xdd, 0x28, 0x14, 0x01, 0x00, 0x00, 0x00
	mov	a2,(_t_sel_a2)
	mov	a3,(_t_sel_a3)
	movbu	(4,sp),d0
	ret	[a2,a3],16

/* The stock cmd 0xE setup (entered `calls`, A0 = record + 8): a count and A0. */
	.section .fw.dsp_setup_e,"ax"
	mov	a0,(_t_stock_e_a0)
	mov	(_t_stock_e),d0
	add	1,d0
	mov	d0,(_t_stock_e)
	retf	[],0

/* The stock cmd 0xF setup: the request words to local memory 0..8, the stock program to the
   program register, as the firmware's. */
	.section .fw.dsp_setup_f,"ax"
	mov	(a0),d0
	mov	d0,(0x9d000000)
	mov	(4,a0),d0
	mov	d0,(0x9d000004)
	mov	(8,a0),d0
	mov	d0,(0x9d000008)
	mov	0xa3260c00,d0
	mov	d0,(0x9d200010)
	retf	[],0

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

/* int call_gate(void): calls gate_chk as its callers do (`call ..,[a2],12`, A0 = the Qpkt) with
   sentinels in D2/D3/A1/A2/A3; its result, or 0xbad if a sentinel or SP changed. */
	.section .mock,"ax"
_gate_caller:
	mov	0x5a5a0002,d2
	mov	0x5a5a0003,d3
	mov	0x5a5a000a,a2
	mov	0x5a5a000b,a3
	mov	sp,a1
	mov	a1,(4,sp)
	mov	0x5a5a0001,a1
	mov	0x6eb0f000,a0
	call	_mock_gate_chk,[a2],12
	cmp	0x5a5a0001,a1
	bne	1f
	cmp	0x5a5a0002,d2
	bne	1f
	cmp	0x5a5a0003,d3
	bne	1f
	cmp	0x5a5a000a,a2
	bne	1f
	cmp	0x5a5a000b,a3
	bne	1f
	mov	(4,sp),a1
	mov	sp,a0
	cmp	a1,a0
	bne	1f
	ret	[d2,d3,a2,a3],0x18
1:	mov	0xbad,d0
	ret	[d2,d3,a2,a3],0x18

/* int call_selector(void): calls the selector as its caller 0x6053DF66 does
   (`call ..,[a2,a3],16`, A0 = the take-info record) with sentinels in D2/D3/A1/A2/A3; the gate
   byte, or 0xbad if a sentinel or SP changed. */
_selector_caller:
	mov	0x5a5a0002,d2
	mov	0x5a5a0003,d3
	mov	0x5a5a000a,a2
	mov	0x5a5a000b,a3
	mov	sp,a1
	mov	a1,(4,sp)
	mov	0x5a5a0001,a1
	mov	0x6eb0f000,a0
	call	_mock_selector,[a2,a3],16
	cmp	0x5a5a0001,a1
	bne	1f
	cmp	0x5a5a0002,d2
	bne	1f
	cmp	0x5a5a0003,d3
	bne	1f
	cmp	0x5a5a000a,a2
	bne	1f
	cmp	0x5a5a000b,a3
	bne	1f
	mov	(4,sp),a1
	mov	sp,a0
	cmp	a1,a0
	bne	1f
	ret	[d2,d3,a2,a3],0x18
1:	mov	0xbad,d0
	ret	[d2,d3,a2,a3],0x18

/* GCC -> Panasonic; the CALL writes its return address to (SP), below the GCC caller's. */
	.global	_call_selector
_call_selector:
	add	-4,sp
	call	_selector_caller,[d2,d3,a2,a3],0x18
	ret	[],4

	.global	_call_gate
_call_gate:
	add	-4,sp
	call	_gate_caller,[d2,d3,a2,a3],0x18
	ret	[],4

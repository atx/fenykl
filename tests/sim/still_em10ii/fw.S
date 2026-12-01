/* Mock firmware for the still pixel hook test (test_still.c). The four hook targets sit at their
   real addresses with their real relocate spans and the stock CALL operands; rec_jpeg_exec runs
   the stock sequence of its develop paths on a fake job:
     rec_yc_route(job) ? two-stage : one pass
     two-stage: found = 0; r = rec_face_detect(job, &found);
                r == 0 && found: r = rec_beauty(job)
                r == 0 && found: encode, else job +0xDF = 1 and the one-pass develop (which asks
                rec_yc_route again, as rec_src_yc does); job +0x0E = r
   The stock bodies of route, face and beauty are stand-ins: rec_yc_route calls c_route(), then
   gives 1 for kind 0x1001 with Picture Mode 8 unless job +0xDF == 1; rec_face_detect gives *found = job u16 +0xE2 and
   D0 = job u16 +0xE4 after calling c_face(); rec_beauty returns 0. rec_src_yc copies the 0x1C-byte
   descriptor from job +0x120. rec_view_develop (REC_VIEW's develop) returns job u16 +0xE6 and
   stores it to job +0x0E; rec_view_dst copies the 0x18-byte destination from job +0x140; rec_plan
   is the REC set-up's mode choice (below). Counters in mock[] (test_still.c MK_*). */
	.equ	MOCK, _mock

	.macro	BUMP n, reg
	mov	(MOCK+4*\n),\reg
	inc	\reg
	mov	\reg,(MOCK+4*\n)
	.endm

/* unsigned rec_jpeg_exec(job@A0), entered with [d2,d3,a2,a3],0x20. */
	.section .fw.rec_jpeg_exec,"ax"
	.byte	0x93				/* mov a0,a3 -- relocate span, 5 bytes */
	.byte	0xfa,0x0f,0xbc,0x00		/* mov (0xbc,a3),d3 */
	clr	d2
	mov	a3,a0
	call	fw_addr_rec_yc_route,[a2],4
	exthu	d0
	cmp	0,d0
	beq	.Lone
	BUMP	0,d1				/* two-stage */
	clr	d0
	movhu	d0,(16,sp)
	mov	a3,a0
	mov	sp,a1
	add	16,a1
	call	fw_addr_rec_face_detect,[d2,d3,a2,a3],0x34
	exthu	d0
	mov	d0,d2
	cmp	0,d2
	bne	.Lfall
	movhu	(16,sp),d1
	cmp	0,d1
	beq	.Lfall
	mov	a3,a0
	call	fw_addr_rec_beauty,[d2,d3,a2,a3],0x70
	exthu	d0
	mov	d0,d2
	cmp	0,d2
	bne	.Lfall
	movhu	(16,sp),d1
	cmp	0,d1
	beq	.Lfall
	BUMP	1,d1				/* encode from the YC */
	bra	.Lend
.Lfall:	mov	1,d0
	movbu	d0,(0xdf,a3)
	BUMP	2,d1
	mov	a3,a0
	call	fw_addr_rec_yc_route,[a2],4
	exthu	d0
	mov	d0,(MOCK+4*7)			/* the route the one-pass develop saw */
	bra	.Lend
.Lone:	BUMP	3,d1
	mov	a3,a0				/* rec_src_yc's ask */
	call	fw_addr_rec_yc_route,[a2],4
	exthu	d0
	mov	d0,(MOCK+4*7)
.Lend:	movhu	d2,(14,a3)
	clr	d0
	ret	[d2,d3,a2,a3],0x20

/* unsigned rec_yc_route(job@A0), entered with [a2],4. */
	.section .fw.rec_yc_route,"ax"
	.byte	0x9a,0x44			/* mov 0x44,a2 -- relocate span, 6 bytes */
	.byte	0xf1,0x72			/* add a0,a2 */
	.byte	0xf0,0x66			/* movhu (a2),d1: the kind */
	BUMP	6,d0
	add	-12,sp
	call	_c_route,[],0
	add	12,sp
	mov	a2,a0				/* c_route clobbers D0/D1/A0/A1 */
	add	-0x44,a0
	movhu	(a2),d1
	movbu	(0xdf,a0),d0
	cmp	1,d0
	beq	0f
	cmp	0x1001,d1
	bne	0f
	mov	(0xbc,a0),a1
	movbu	(0x482b,a1),d0
	cmp	8,d0
	bne	0f
	mov	1,d0
	ret	[a2],4
0:	clr	d0
	ret	[a2],4

/* unsigned rec_face_detect(job@A0, found@A1), entered with [d2,d3,a2,a3],0x34. */
	.section .fw.rec_face_detect,"ax"
	.byte	0x47,0x08			/* mov a1,(8,sp) -- relocate span, 7 bytes */
	.byte	0x93				/* mov a0,a3 */
	.byte	0xfa,0x0f,0xbc,0x00		/* mov (0xbc,a3),d3 */
	BUMP	4,d1
	add	-12,sp
	call	_c_face,[],0
	add	12,sp
	mov	(8,sp),a1
	movhu	(0xe2,a3),d0
	movhu	d0,(a1)
	movhu	(0xe4,a3),d0
	ret	[d2,d3,a2,a3],0x34

/* unsigned rec_beauty(job@A0), entered with [d2,d3,a2,a3],0x70. */
	.section .fw.rec_beauty,"ax"
	.byte	0x93				/* mov a0,a3 -- relocate span, 6 bytes */
	.byte	0x2f,0xbc,0x00			/* mov 0xbc,d3 */
	.byte	0xf1,0x5f			/* add a3,d3 */
	BUMP	5,d1
	clr	d0
	ret	[d2,d3,a2,a3],0x70

/* void rec_src_yc(job@A0, desc@A1), entered with [d2,d3,a2,a3],0x2C. */
	.section .fw.rec_src_yc,"ax"
	mov	(0x120,a0),d0
	mov	d0,(a1)
	mov	(0x124,a0),d0
	mov	d0,(4,a1)
	mov	(0x128,a0),d0
	mov	d0,(8,a1)
	mov	(0x12c,a0),d0
	mov	d0,(12,a1)
	mov	(0x130,a0),d0
	mov	d0,(16,a1)
	mov	(0x134,a0),d0
	mov	d0,(20,a1)
	mov	(0x138,a0),d0
	mov	d0,(24,a1)
	ret	[d2,d3,a2,a3],0x2c

/* unsigned rec_view_develop(job@A0), entered with [a2,a3],0x3C. */
	.section .fw.rec_view_develop,"ax"
	.byte	0x93				/* mov a0,a3 -- relocate span, 5 bytes */
	.byte	0x00				/* clr d0 */
	.byte	0xf8,0x93,0x10			/* movhu d0,(0x10,sp) */
	BUMP	9,d1
	movhu	(0xe6,a3),d0
	movhu	d0,(14,a3)
	ret	[a2,a3],0x3c

/* void rec_view_dst(job@A0, desc@A1), entered with [d2,d3,a2,a3],0x2C. */
	.section .fw.rec_view_dst,"ax"
	mov	(0x140,a0),d0
	mov	d0,(a1)
	mov	(0x144,a0),d0
	mov	d0,(4,a1)
	mov	(0x148,a0),d0
	mov	d0,(8,a1)
	mov	(0x14c,a0),d0
	mov	d0,(12,a1)
	mov	(0x150,a0),d0
	mov	d0,(16,a1)
	mov	(0x154,a0),d0
	mov	d0,(20,a1)
	ret	[d2,d3,a2,a3],0x2c

/* void rec_plan(void), entered with [],4: the REC set-up's mode choice, a stand-in for
   0x604F9E9D with its two mode-0 exits (the 0xE2D1 jmp, left stock, and the sv ble) as the stock
   bytes at their real addresses (section .planexit, placed at 0x604FA081 by test_still.py), so
   the library's code patch steers it.
   Inputs (test_still.c): plan_in[0] prop 0xE2D1, [1] a mode-1 case, [2] the sv, [3] the
   threshold. The chosen mode goes to u16 0xA1C2B048 (data.imgwork_mode), the runs to mock[10].
   Uses D0/D1/A0 only (the stock caller's CALL saves the rest). */
	.section .fw.rec_plan,"ax"
	BUMP	10,d0
	mov	(_plan_in),d0
	cmp	0,d0
	beq	0f
	mov	0x604fa081,a0
	jmp	(a0)
0:	mov	(_plan_in+4),d0
	cmp	0,d0
	beq	1f
	mov	1,d0
	mov	0x604fa139,a0
	jmp	(a0)
1:	mov	(_plan_in+8),d1
	mov	(_plan_in+12),d0
	mov	0x604fa131,a0
	jmp	(a0)

	.section .planexit,"ax"
	.byte	0xcc,0xb7,0x00			/* 0x604FA081: jmp 0x604FA138 (E2D1 exit) */
	.skip	0x604fa131 - 0x604fa084
	.byte	0xa1				/* 0x604FA131: cmp d0,d1 */
	.byte	0xc3,0x06			/* ble 0x604FA138 (sv exit) */
	.byte	0x80,0x02			/* 0x604FA134: mov 2,d0 */
	.byte	0xca,0x03			/* bra 0x604FA139 */
	.byte	0x00				/* 0x604FA138: clr d0 */
	movhu	d0,(0xa1c2b048)			/* 0x604FA139: the mode setter */
	ret	[],4

	.macro	JMOCK name
	.section .fw.\name,"ax"
	jmp	_mock_\name
	.section .mock,"ax"
_mock_\name:
	.endm

	JMOCK	psw_get
	mov	0x0f00,d0
	ret	[],0

	JMOCK	irq_disable_all
	ret	[],0

	JMOCK	irq_mask_restore
	ret	[],0

	JMOCK	irq_lock
	mov	0x80000700,d0
	clr	d2
	ret	[d2],8

	JMOCK	irq_unlock
	clr	d2
	ret	[d2],8

/* counts in mock[8] */
	JMOCK	dcache_flush_all
	BUMP	8,d0
	clr	d2
	ret	[d2],8

/* GCC -> Panasonic: unsigned call_exec(uint32_t job). */
	.section .mock,"ax"
	.global	_call_exec
_call_exec:
	add	-4,sp
	mov	d0,a0
	call	fw_addr_rec_jpeg_exec,[d2,d3,a2,a3],0x20
	ret	[],4

/* GCC -> Panasonic: unsigned call_view(uint32_t job). */
	.section .mock,"ax"
	.global	_call_view
_call_view:
	add	-4,sp
	mov	d0,a0
	call	fw_addr_rec_view_develop,[a2,a3],0x3c
	ret	[],4

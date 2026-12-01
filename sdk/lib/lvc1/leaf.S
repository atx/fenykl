/* The armed gate leaf of gate_chk 0x6053CD7D (lib/lvc1_em10ii.c), for the boot1 0xFF padding at
   0x6005C000 (leaf.ld). gate_chk's `call 0x6052F984,[],0` at 0x6053CD80 is patched to
   `call 0x6005C000,[],0`: the leaf is entered with A0 = gate_chk's SP + 4 (the gate byte out), A2
   = the Qpkt, MDR = (SP) = 0x6053CD87 and SP unchanged by the call.
   - armed word 0, gate byte != 0 (movie) or device word 0: a tail jump to the getter 0x6052F984,
     which stores the gate byte at (A0) and returns to MDR (`retf [],0`), as stock;
   - else entries + 1, and with Qpkt +0x28 (u32, the display index of the frame's DispAddr) == 0
     taken + 1 and a jump to 0x6053CD98, past the gate and peaking tests: the stock tests left
     (MovTeleStat, +0x38 / +0x2C) return 1 through `extbu d0; ret [a2],12`.
   It reads the control words through the uncached alias, keeps A0, A1, A2, A3, MDR and SP and
   clobbers D0 and the flags, which gate_chk rewrites after the call. lvc1_em10ii.c pins the
   linked bytes (tests/test_lvc1.py). */
	.equ	ARMED, 0xa005c100
	.equ	DEV, 0xa005c104
	.equ	ENTRIES, 0xa005c108
	.equ	TAKEN, 0xa005c10c
	.equ	GATE, 0xa1c2eeb0

	.text
	.global	_lvc1_leaf
_lvc1_leaf:
	mov	(ARMED),d0
	cmp	0,d0
	beq	1f
	movbu	(GATE),d0
	cmp	0,d0
	bne	1f
	mov	(DEV),d0
	cmp	0,d0
	beq	1f
	mov	(ENTRIES),d0
	inc	d0
	mov	d0,(ENTRIES)
	mov	(40,a2),d0
	cmp	0,d0
	bne	1f
	mov	(TAKEN),d0
	inc	d0
	mov	d0,(TAKEN)
	jmp	_lvc1_tests		/* 0x6053CD98, leaf.ld */
1:	jmp	_lvc1_getter		/* 0x6052F984, leaf.ld */

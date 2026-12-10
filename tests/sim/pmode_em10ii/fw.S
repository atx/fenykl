/*
 * Mock firmware for the Picture Mode entry test (test_pmode.c), placed at the real firmware
 * addresses with the jmp trick. Each mock stores A0, A1, D0, D1 in mreg[] and forwards to
 * c_<name>; its RET matches the stock CALL operands (firmware.toml). The stock live-view icon
 * callback, the SCP cell and header callbacks and the SCP panel's fill and data-change methods
 * (sections placed at their addresses by test_pmode.py) are entered with calls.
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
	CMOCK	setting_member_write, "ret [d2,d3,a2,a3],24"
	CMOCK	gui_res_string, "ret [d2],8"
	CMOCK	gui_widget_set_text, "ret [d2,d3,a2,a3],24"
	CMOCK	setting_get_sel, "ret [d2],8"
	CMOCK	setting_set_sel, "ret [d2,a2],12"
	CMOCK	pmode_sync, "ret [d2],84"
	CMOCK	rec_mode_notify, "ret [],4"
	CMOCK	ui_key_get_state, "ret [d2,d3,a2],0x18"
	CMOCK	fileif_get_media_status, "ret [d2,a2],0xC"
	CMOCK	rpc_fopen, "ret [],4"

/* A `calls` target at a stock address (test_pmode.py places .fw.<name>): forwards to c_<name>,
   the result in D0 and A0. */
	.macro	CALLS name
	.section .fw.\name,"ax"
	add	-4,sp
	mov	a0,(_mreg)
	mov	a1,(_mreg+4)
	mov	d0,(_mreg+8)
	mov	d1,(_mreg+12)
	add	-12,sp
	call	_c_\name,[],0
	add	12,sp
	mov	d0,a0
	ret	[],4
	.endm

	/* the sub-settings' stock functions: the after-set hooks of 0x6F and of Natural's stores,
	   the detail SCP actuator's factory and re-latch, the SCP Sharpness and Contrast cells */
	CALLS	hook_sync_stock
	CALLS	hook_store_stock
	CALLS	factory_stock
	CALLS	relatch_stock
	CALLS	cell_sharp_stock
	CALLS	cell_contrast_stock

	.section .fw.lv_icon_stock,"ax"
	add	-4,sp
	mov	a0,(_mreg)
	mov	a1,(_mreg+4)
	mov	d0,(_mreg+8)
	mov	d1,(_mreg+12)
	add	-12,sp
	call	_c_lv_icon_stock,[],0
	add	12,sp
	ret	[],4

	.section .fw.scp_cell_stock,"ax"
	add	-4,sp
	mov	a0,(_mreg)
	mov	a1,(_mreg+4)
	mov	d0,(_mreg+8)
	mov	d1,(_mreg+12)
	add	-12,sp
	call	_c_scp_cell_stock,[],0
	add	12,sp
	ret	[],4

	.section .fw.scp_label_stock,"ax"
	add	-4,sp
	mov	a0,(_mreg)
	mov	a1,(_mreg+4)
	mov	d0,(_mreg+8)
	mov	d1,(_mreg+12)
	add	-12,sp
	call	_c_scp_label_stock,[],0
	add	12,sp
	ret	[],4

	.section .fw.scp_panel_fill_stock,"ax"
	add	-4,sp
	mov	a0,(_mreg)
	mov	a1,(_mreg+4)
	mov	d0,(_mreg+8)
	mov	d1,(_mreg+12)
	add	-12,sp
	call	_c_scp_panel_fill_stock,[],0
	add	12,sp
	ret	[],4

	.section .fw.scp_panel_data_stock,"ax"
	add	-4,sp
	mov	a0,(_mreg)
	mov	a1,(_mreg+4)
	mov	d0,(_mreg+8)
	mov	d1,(_mreg+12)
	add	-12,sp
	call	_c_scp_panel_data_stock,[],0
	add	12,sp
	ret	[],4

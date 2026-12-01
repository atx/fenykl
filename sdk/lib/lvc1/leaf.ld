/* Links leaf.S at its run address in the boot1 padding (tests/test_lvc1.py). */
_lvc1_getter = 0x6052f984;	/* the gate getter gate_chk calls */
_lvc1_tests = 0x6053cd98;	/* gate_chk's tests after the gate and peaking tests */

SECTIONS
{
	.text 0x6005c000 : { *(.text) }
	/DISCARD/ : { *(*) }
}

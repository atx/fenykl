"""A look's effects (sdk/projects/main/main_looks_apply.c, main_cmx.c) in the simulator, on the
stock image's bytes of every table they check and write: tests/sim/main/test_main_looks_apply.c
runs its checks after main_looks.c has added the rows of a file with the looks A, B (the fast
stages of a camera run's looks), Z (all zero), S (sharpness only), C (matrix only) and W (warmth
only). The tables'
FNVs must equal those the camera logged for the same looks; the six-axis fn word must point at a
fragment that loads the compiler's arrays; C's matrix must fit as on the camera (t 88), also
after an R/B swap toggle. A's and B's warmth and tint go onto copies of the stored WB fine-tune,
which is never written."""

from conftest import needs_toolchain
from test_main_looks import APPLY, NO_HEAP, WB_BAD, WB_ENTRY, WB_GM, WB_NOCACHE, lks, look, run

pytestmark = needs_toolchain

SAT = "".join(f"sixaxis.{s}.sat={{0}}\n" for s in "rygcbm")
LOOK_A = (
    "sharpness=+2\ntone.blacks=+7\ntone.highlights=-3\ncolour.warmth=+10\n"
    "colour.mix.r.g=+30\ncolour.mix.g.b=+30\ncolour.mix.b.r=+30\ncolour.cb=+4\ncolour.cr=-3\n"
    + SAT.format("+10")
)
LOOK_B = (
    "sharpness=-2\ntone.shadows=-2\ntone.contrast=+5\ncolour.warmth=-10\ncolour.tint=+5\n"
    "colour.saturation=-5\n" + SAT.format("-10")
)
# Every mix -50: the camera's fit shrank it to t 88.
LOOK_C = "".join(f"colour.mix.{m}=-50\n" for m in ("r.g", "r.b", "g.r", "g.b", "b.r", "b.g"))
FILE = lks(
    look("a", "A", LOOK_A),
    look("b", "B", LOOK_B),
    look("z", "Z"),
    look("s", "S", "sharpness=+1\n"),
    look("c", "C", LOOK_C),
    look("w", "W", "colour.warmth=+10\n"),
)
# Tone tables c-2, c-1, c0, c+1, c+2, high key, low key, and the sharpness gains, as the camera
# logged them with these looks in.
CAMERA_A = "4e92787b 54bf9a8b b494d2db b28d9743 547f0a57 8bcf0e38 4b1a75a5 sharp 3f9ea252"
CAMERA_B = "786bad8a 92b11480 2adeacca a07008bb 9d4d2777 efe84cf8 b74b02f4"
# The registry word of the A-B fine-tune prop 0x84F9 (data.prop_table + 8 x (id >> 4) + 4).
WB_AB_SLOT = f"{0xA1BE81F4 + 8 * (0x84F9 >> 4) + 4:08x}"
WB_GM_SLOT = f"{0xA1BE81F4 + 8 * (0x9679 >> 4) + 4:08x}"
# Its word in the override table (data.prop_override).
WB_AB_OVR = f"{0xA1BF01F4 + 8 * (0x84F9 >> 4) + 4:08x}"


def test_the_looks_tables_match_the_camera(tmp_path):
    r = run(tmp_path, FILE, APPLY)
    lines = r.apply.splitlines()
    assert lines[0] == "A " + CAMERA_A
    assert lines[1].startswith("B " + CAMERA_B + " sharp ")
    assert "I looks: ready: failed stages 00" in r.log
    assert "I rbswap: matrix look t 88 swap 0" in r.log
    assert "I rbswap: matrix look t 88 swap 1" in r.log


def test_the_log_of_a_run(tmp_path):
    """Neutral stages write nothing (a tone pass from stock to S logs nothing); refused stages are
    logged and stay off for the boot. A set logs the cheap stages, the tick the tone tables and
    the refresh with the tone bit. Both loops stop at their pass cap twice, logged once."""
    r = run(tmp_path, FILE, APPLY)
    assert "I looks: look 2 in: 00, failed 00" in r.log
    assert "I looks: look 3 in: 02, failed 00" in r.log
    assert not any(line.startswith("I looks: tone 3 in: ") for line in r.log)
    assert "I looks: tone 1 in: 01, failed 00" in r.log
    assert "I looks: gate closed" in r.log
    assert any(line.startswith("E looks: gains [5] = 605ed1fe, not ours") for line in r.log)
    assert any(line.startswith("E looks: tone 605df54e: FNV ") for line in r.log)
    assert "E looks: gains [5] = 605ed1fe: stage off" in r.log
    assert "E looks: six-axis fn 604b7d00, not ours: left" in r.log
    assert "E looks: six-axis fn 604b7d00: stage off" in r.log
    assert "I looks: look 0 in: 0e, failed 00" in r.log
    assert "I looks: tone 0 in: 01, failed 00" in r.log
    assert "I looks: tone 0 in: 00, failed 01" in r.log
    # a gain word rewritten to stock is gone until the next switch takes it back
    assert r.log.count("E looks: gains [5] = 605ed212, not ours: left") == 2
    assert r.log.count("E looks: bracketing unreadable: gate closed") == 1
    assert r.log[-3].startswith("I looks:   set max ") and r.log[-3].endswith(", gate 1, cap 2")
    assert r.log[-2].startswith("I looks:   tone -1 cap 2, max ")
    assert r.log.count("W looks: settle: 3 passes, rest next tick") == 1
    assert r.log.count("W looks: tone: 3 passes, rest next tick") == 1
    # A to B: the cheap stages by the set, tone (01) by the tick, the matrix and WB with it
    b_on = r.log.index("I looks: look b on")
    refresh = next(line for line in r.log[b_on:] if line.startswith("I looks: lv refresh: "))
    assert refresh == "I looks: lv refresh: stages 3f"
    assert r.log[-5].endswith("failed 0d gone 00")
    assert any(line.startswith("I looks: lv refresh: stages ") for line in r.log)


def test_the_wb_log(tmp_path):
    """Cache words resolved into a copy are repaired while in (counted) and cleared after, also
    one filled after the restore; a word's index is 20 x prop + element. An unreadable WB kind
    counts as CWB (logged once); a foreign fine-tune word turns the stage off for the boot."""
    r = run(tmp_path, FILE, APPLY)
    cache = [line for line in r.log if line.startswith("W looks: wb cache ")]
    # A-B Auto and page 1's six preset rows, G-M page 1's rows and Flash; a word on the other
    # copy set; one cleared at the restore and one after it
    repaired = [1, 2, 6, 10, 11, 13, 19, 22, 26, 30, 31, 33, 35, 39, 19]
    assert [int(c.split()[4]) for c in cache] == [*repaired, 11, 39]
    assert [c.split()[-1] for c in cache] == ["1)"] * len(repaired) + ["0)", "0)"]
    refused = [line for line in r.log if line.endswith(": stage off") and " wb " in line]
    assert len(refused) == 1 and refused[0].startswith(f"E looks: wb 0: {WB_AB_SLOT} holds ")
    assert r.log.count("E looks: wb kind unreadable: as CWB") == 1
    assert r.log[-1].startswith("I looks:   wb in 0 off 1 resyncs ")
    assert r.log[-1].endswith(f" repairs {len(repaired)}")


def test_a_wrong_wb_entry_leaves_the_fine_tune_stock(tmp_path):
    """The A-B entry's head is not the prop's at ready: the stage is off, no word written."""
    r = run(tmp_path, FILE, APPLY | WB_BAD)
    assert any(line.startswith(f"E looks: stock wb 0: slot {WB_AB_SLOT} obj ") for line in r.log)
    assert not any(line.startswith("I looks: wb side ") for line in r.log)
    assert r.log[-1] == "I looks:   wb in 0 off 1 resyncs 0 repairs 0"


def test_without_the_setting_layer_cache_the_fine_tune_stays_stock(tmp_path):
    """Cache flag 0 at ready: the setting layer would edit the copies, so the stage is off."""
    r = run(tmp_path, FILE, APPLY | WB_NOCACHE)
    assert [line for line in r.log if line.startswith("E looks: wb")] == [
        "E looks: wb cache flag 0: stage off"
    ]
    assert not any(line.startswith("I looks: wb side ") for line in r.log)
    assert r.log[-1] == "I looks:   wb in 0 off 1 resyncs 0 repairs 0"


def test_a_wrong_wb_override_entry_turns_the_stage_off(tmp_path):
    """While in, the lookup moves A-B to an override entry whose head is not the prop's."""
    r = run(tmp_path, FILE, APPLY | WB_ENTRY)
    refused = [line for line in r.log if line.endswith(": stage off") and " wb " in line]
    assert refused == [f"E looks: wb 0: entry {WB_AB_OVR}: stage off"]
    # the one resync: A to B while in, before the stage went off
    assert r.log[-1] == "I looks:   wb in 0 off 1 resyncs 1 repairs 0"


def test_a_foreign_gm_word_turns_the_stage_off(tmp_path):
    r = run(tmp_path, FILE, APPLY | WB_GM)
    refused = [line for line in r.log if line.endswith(": stage off") and " wb " in line]
    assert len(refused) == 1 and refused[0].startswith(f"E looks: wb 1: {WB_GM_SLOT} holds ")
    assert r.log[-1] == "I looks:   wb in 0 off 1 resyncs 1 repairs 0"


def test_a_refused_heap_block_leaves_the_rows_stock(tmp_path):
    """No block: the rows are there, no stage is ever written (the checks run but find stock)."""
    r = run(tmp_path, FILE, NO_HEAP)
    assert [a["id"] for a in r.adds] == ["look.a", "look.b", "look.z", "look.s", "look.c", "look.w"]
    assert "E looks: heap 4098 B refused: no effects" in r.log

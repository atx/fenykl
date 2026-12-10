"""A look's effects (sdk/projects/main/main_looks_apply.c, main_cmx.c) in the simulator, on the
stock image's bytes of every table they check and write: tests/sim/main/test_main_looks_apply.c
runs its checks after main_looks.c has added the rows of a file with the looks A, B (the fast
stages of a camera run's looks), Z (all zero), S (sharpness only), C (matrix only) and W (warmth
only). The tables' FNVs must equal those read from the camera's RAM with these looks in; the
six-axis fn word must point at a fragment that
loads the compiler's arrays; C's matrix must fit as on the camera (t 88), also after an R/B swap
toggle. A's and B's warmth and tint go onto copies of the stored WB fine-tune,
which is never written. The live-view recompute runs on fake MVR modules (FILE_LV, flag LV)."""

import itertools
import re

import pytest
from conftest import needs_toolchain
from test_main_looks import (
    APPLY,
    LV,
    LV_EPOST,
    NO_HEAP,
    WB_BAD,
    WB_ENTRY,
    WB_GM,
    WB_NOCACHE,
    lks,
    look,
    run,
)

pytestmark = needs_toolchain

SAT = "".join(f"sixaxis.{s}.sat={{0}}\n" for s in "rygcbm")
LOOK_A = (
    "sharpness=+2\ntone.blacks=+7\ntone.highlights=-3\ncolour.warmth=+7\n"
    "colour.mix.r.g=+30\ncolour.mix.g.b=+30\ncolour.mix.b.r=+30\ncolour.cb=+4\ncolour.cr=-3\n"
    + SAT.format("+10")
)
LOOK_B = (
    "sharpness=-2\ntone.shadows=-2\ntone.contrast=+5\ncolour.warmth=-7\ncolour.tint=+4\n"
    "colour.saturation=-5\n" + SAT.format("-10")
)
# Every mix -50: the camera's fit shrank it to t 88.
LOOK_C = "".join(f"colour.mix.{m}=-50\n" for m in ("r.g", "r.b", "g.r", "g.b", "b.r", "b.g"))
LOOKS = (
    look("a", "A", LOOK_A),
    look("b", "B", LOOK_B),
    look("z", "Z"),
    look("s", "S", "sharpness=+1\n"),
    look("c", "C", LOOK_C),
    look("w", "W", "colour.warmth=+7\n"),
)
FILE = lks(*LOOKS)
# The live-view recompute's run also has T (tone only).
FILE_LV = lks(*LOOKS, look("t", "T", "tone.contrast=+5\n"))
# FNVs of the tone tables c-2, c-1, c0, c+1, c+2, high key, low key and the sharpness gains, with
# these looks in, as read from the camera's RAM.
TABLES_A = "4cc93c2b 66728d24 98a2ddba f404df36 e21df55c ae7e29ae a88ff251 sharp bed1230c"
TABLES_B = "32a66313 6158f5ef 7635f4c6 78591433 82e4d60b 06fd737c e6bed998"
# The registry word of the A-B fine-tune prop 0x84F9 (data.prop_table + 8 x (id >> 4) + 4).
WB_AB_SLOT = f"{0xA1BE81F4 + 8 * (0x84F9 >> 4) + 4:08x}"
WB_GM_SLOT = f"{0xA1BE81F4 + 8 * (0x9679 >> 4) + 4:08x}"
# Its word in the override table (data.prop_override).
WB_AB_OVR = f"{0xA1BF01F4 + 8 * (0x84F9 >> 4) + 4:08x}"


def test_the_looks_tables_match_the_snapshot(tmp_path):
    r = run(tmp_path, FILE, APPLY)
    lines = r.apply.splitlines()
    assert lines[0] == "A " + TABLES_A
    assert lines[1].startswith("B " + TABLES_B + " sharp ")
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
    assert r.log[-7].endswith("failed 0d gone 00")
    assert any(line.startswith("I looks: lv refresh: stages ") for line in r.log)


def test_the_matrix_stocks_are_logged_once_a_boot(tmp_path):
    """Each base's stock object is logged at the first store over it (and flushed before it), not
    again at the many later enables; base 0's new object from a rebuilt registry is logged, and
    the image's once more when it comes back."""
    r = run(tmp_path, FILE, APPLY)
    head = re.compile(r"I rbswap: base (\d) slot \S+ head ")
    assert [m[1] for line in r.log if (m := head.match(line))] == ["0", "1", "2", "0", "0"]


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


# --- the live-view recompute (main_looks_apply.c mla_lv_tick, body.h fenykl_look_lv_recompute) ---
# test_main_looks_apply.c t_lv: MVR handles and ctx in sim RAM, cpucall_post running the call at
# once (or holding, dropping or refusing it); the run's log is split at its "t lv N" lines. The
# run ends with lost posts, or with refused ones (LV_EPOST).

ANSWER = "I looks: lv recompute: ctx {:04x}, written {:04x}"


def lv_run(tmp_path_factory, flags):
    r = run(tmp_path_factory.mktemp("lv"), FILE_LV, APPLY | LV | flags)
    marks = [i for i, line in enumerate(r.log) if line.startswith("I looks: t lv ")]
    assert len(marks) == 14
    return r, [r.log[a + 1 : b] for a, b in itertools.pairwise(marks)]


@pytest.fixture(scope="module")
def lv(tmp_path_factory):
    return lv_run(tmp_path_factory, 0)


@pytest.fixture(scope="module")
def lv_epost(tmp_path_factory):
    return lv_run(tmp_path_factory, LV_EPOST)


def answers(phase):
    return [line for line in phase if line.startswith("I looks: lv recompute: ")]


def test_a_key_gated_set_posts_once_and_is_answered_next_tick(lv):
    """S from stock: the tick posts, CPU2 writes the Natural-keyed ctx; the answer is collected in
    the next tick, not in the posting one."""
    _, phase = lv
    assert answers(phase[0]) == []
    assert answers(phase[1]) == [ANSWER.format(1, 1)]


def test_sets_in_one_tick_or_while_unanswered_share_a_post(lv):
    """A and B in one tick: one post. A posted and held, S and B set in the next ticks: one more
    post once the held one answered (then stock is set, its own post)."""
    _, phase = lv
    assert answers(phase[2]) == [ANSWER.format(1, 1)]
    assert answers(phase[3]) == [ANSWER.format(1, 1)] * 3


def test_tone_matrix_or_wb_alone_do_not_post(lv):
    """T (tone), C (matrix) and W (WB) in and out post nothing; S afterwards posts."""
    _, phase = lv
    refresh = [line for line in phase[4] if line.startswith("I looks: lv refresh: ")]
    assert refresh[:6] == [f"I looks: lv refresh: stages {s:02x}" for s in (1, 1, 16, 16, 32, 32)]
    assert answers(phase[4]) == [ANSWER.format(1, 1)]


def test_a_gate_change_posts(lv):
    """Bracketing on with S in: the stock tables go back, posted; off: S again, posted."""
    _, phase = lv
    assert "I looks: gate closed" in phase[5] and "I looks: gate open" in phase[5]
    assert answers(phase[5]) == [ANSWER.format(1, 1)] * 2


def test_found_but_not_written_posts_again_up_to_three_posts(lv):
    """An ART key on the only ctx: three posts, none written, then no more."""
    _, phase = lv
    assert answers(phase[6]) == [ANSWER.format(1, 0)] * 3


def test_only_the_natural_keyed_ctx_is_written(lv):
    """Handle 0 keeps the ART key, handle 2 is Natural's: only 2 written, so no retry."""
    _, phase = lv
    assert answers(phase[7]) == [ANSWER.format(0b101, 0b100)]


def test_no_module_found_is_final(lv):
    _, phase = lv
    assert answers(phase[8]) == [ANSWER.format(0, 0)]


def test_implausible_pointers_are_not_followed(lv):
    """Handles not in DRAM, misaligned, a ctx not in DRAM, a module or ctx running past the DRAM
    end: not found (a read of the unmapped ones would stop the simulator); handle 12 is."""
    _, phase = lv
    assert answers(phase[9]) == [ANSWER.format(1 << 12, 1 << 12)]


def test_a_refused_post_is_kept_and_logged_once(lv):
    _, phase = lv
    assert [line for line in phase[10] if line.startswith("W looks: lv ")] == [
        "W looks: lv recompute: post -3"
    ]
    assert answers(phase[10]) == [ANSWER.format(1, 1)]


def test_another_mode_is_not_written_and_a_rearmed_post_is_no_retry(lv):
    """Natural's group and type with another mode: four posts, none written. The held first
    post's answer came after S re-armed the post: two retries, not three."""
    _, phase = lv
    assert answers(phase[11]) == [ANSWER.format(1, 0)] * 4


def test_lost_posts_are_logged_and_stop_posting_at_three(lv):
    """One W line per loss and one when posting stops; the direct posts' answer and loss have no
    log line, as no tick collected them."""
    r, phase = lv
    assert answers(phase[12]) == [ANSWER.format(1, 1)]
    assert [line for line in phase[12] if line.startswith("W looks: lv ")] == [
        "W looks: lv recompute: post lost (1)",
        "W looks: lv recompute: post lost (2)",
        "W looks: lv recompute: post lost (3)",
        "W looks: lv recompute: off, 3 posts lost",
    ]
    # posts: 5 before the marks (no module), then 1, 1, 2, 1 (stock), 1, 2, 3, 1, 1, 1, 1, 4,
    # two direct ones (not the plugin's), 1, 1, 2 and none after the last; written by all but the
    # three ART ones, the four with none, the four of another mode and the three lost
    assert "I looks:   lv posts 28 forced 12 retries 4" in r.log
    assert "I looks:   lv lost 3 refused 3, off 1" in r.log


def test_refused_posts_stop_after_twenty_in_a_row(lv_epost):
    r, phase = lv_epost
    assert [line for line in phase[12] if line.startswith("W looks: lv ")] == [
        "W looks: lv recompute: off, 20 posts refused in a row"
    ]
    assert "I looks:   lv lost 0 refused 23, off 1" in r.log

"""The main plugin's pixel-art Picture Modes (sdk/projects/main/main_pixel*.c, docs/pixelart.md) in
the GDB simulator:

- pixel_cpu: Handheld-4's auto-contrast and Arcade-32's palette extractor (main_pixel_cpu.c)
  against the looks' reference vectors in tests/data/pixelart (tests/test_pixelart_vectors.py):
  per case the stats side output of the look kernel and the reference's 128-byte look block for
  the whole frame. lv_* are a photo's full frame, crop_* a crop of it, syn_* the reference's
  synthetic strips; the fit_* cases are hand-built stats for the palette fit's corners: equal
  distances (the lower index must win), few colours, flat Y (the search runs along a chroma
  axis), random, under 32 samples.
- pixel_still: the still pass (main_pixel_still.c) with the DSP module stubbed: kernel loads, job
  order and count per look, every parameter block, the stages chained through the scratch, the
  reference's look block reaching the final look jobs, the error, time cap, busy and size paths
  (tests/sim/pixelart/test_pixel_still.c).
- pixel_recview: the Rec View look (main_pixel_recview.c) with the DSP module, the Picture Mode
  entry and the preview's parameters stubbed: the gate, the one in-place job
  and its block, the skips while the DSP is held (still pass, busy wait, off, refused load, time
  cap) and a job error (tests/sim/pixelart/test_pixel_recview.c).
- pixel_lv: the live-view preview, the controller of the live-view DSP stage (main_pixel_lv.c,
  main_pixel_track.c) with the stage, the lvfx gate, the DSP module and the Picture Mode library
  stubbed: the arm and its program, the gates, the shot's disarm, the watchdog, the look change
  through the stage's EBUSY, the stats feedback of Arcade-32 and Handheld-4 between two jobs and
  a lost run (tests/sim/pixelart/test_pixel_lv.c).
"""

from pathlib import Path

from conftest import SIM, assert_exit, needs_toolchain, region, run_in_simulator

from fenykl import sdk

pytestmark = needs_toolchain

EM10II = sdk.target("em10ii")
MAIN = sdk.SDK / "projects" / "main"
DATA = Path(__file__).resolve().parent / "data" / "pixelart"
PIXEL = SIM / "pixelart"
DRAM = ("--memory-alias", "0x60000000,0x2000000,0xa0000000")
MOCKS = region("0x6eb00000,0x10000")
TIMER = region("0x98900000,0x100")
BLOCK = 128


def _c_bytes(data: bytes) -> str:
    return ",".join(str(b) for b in data)


def _cases_source(workdir: Path) -> Path:
    """t_cases: every vector directory's stats.raw and block.raw as C arrays."""
    cases = sorted(p for p in DATA.iterdir() if p.is_dir())
    lines = ["#include <stdint.h>", ""]
    for i, case in enumerate(cases):
        block = (case / "block.raw").read_bytes()
        assert len(block) == BLOCK, case
        lines.append(
            f"static const uint8_t s{i}[] = {{{_c_bytes((case / 'stats.raw').read_bytes())}}};"
        )
        lines.append(f"static const uint8_t b{i}[] = {{{_c_bytes(block)}}};")
    lines.append("struct t_case { const char *name; const uint8_t *stats, *block; };")
    rows = ",\n".join(f'\t{{"{c.name}", s{i}, b{i}}}' for i, c in enumerate(cases))
    lines.append(f"const struct t_case t_cases[] = {{\n{rows}\n}};")
    lines.append(f"const unsigned int t_ncases = {len(cases)};")
    path = workdir / "cases.c"
    path.write_text("\n".join(lines) + "\n")
    return path


def _lv_source(workdir: Path) -> Path:
    """The full-frame (640 x 480) stats and look blocks of Handheld-4 and Arcade-32."""
    lines = ["#include <stdint.h>"]
    for name, look in (("hh", "handheld4"), ("ar", "arcade32")):
        case = DATA / f"lv_640x480_{look}"
        stats = _c_bytes((case / "stats.raw").read_bytes())
        lines.append(f"const uint8_t t_stats_{name}[] = {{{stats}}};")
        lines.append(
            f"const uint8_t t_block_{name}[] = {{{_c_bytes((case / 'block.raw').read_bytes())}}};"
        )
    path = workdir / "lv.c"
    path.write_text("\n".join(lines) + "\n")
    return path


def test_cpu_params_match_the_reference(tmp_path):
    result = run_in_simulator(
        tmp_path,
        "pixelcpusim",
        [
            PIXEL / "test_pixel_cpu.c",
            MAIN / "main_pixel_cpu.c",
            _cases_source(tmp_path),
            SIM / "hooks_em10ii" / "sim_start.S",
            SIM / "devmon" / "sim_write.S",
        ],
        [DRAM, MOCKS],
        target=EM10II,
        timeout=300,
    )
    assert_exit(result, 0, "tests/sim/pixelart/test_pixel_cpu.c")


def test_still_pass_with_a_stub_dsp(tmp_path, main_kernels):
    result = run_in_simulator(
        tmp_path,
        "pixelstillsim",
        [
            PIXEL / "test_pixel_still.c",
            MAIN / "main_pixel_still.c",
            MAIN / "main_pixel_cpu.c",
            MAIN / "main_pixel_kernels.c",
            _lv_source(tmp_path),
            PIXEL / "fw.S",
            SIM / "hooks_em10ii" / "sim_start.S",
        ],
        # DRAM with its uncached alias, the scratch's start with its own, the mock bodies, the timer
        [DRAM, ("--memory-alias", "0x69e00000,0x100000,0xa9e00000"), MOCKS, TIMER],
        mocked=["psw_get", "irq_disable_all", "irq_mask_restore", "OlyTaskSleep"],
        target=EM10II,
        timeout=300,
        include_dirs=[main_kernels],
    )
    assert_exit(result, 0, "tests/sim/pixelart/test_pixel_still.c")


def test_rec_view_with_a_stub_dsp(tmp_path):
    result = run_in_simulator(
        tmp_path,
        "pixelrvsim",
        [
            PIXEL / "test_pixel_recview.c",
            MAIN / "main_pixel_recview.c",
            MAIN / "main_pixel_cpu.c",
            PIXEL / "fw.S",
            SIM / "hooks_em10ii" / "sim_start.S",
        ],
        # DRAM with its uncached alias, the mock bodies, the timer
        [DRAM, MOCKS, TIMER],
        mocked=["psw_get", "irq_disable_all", "irq_mask_restore", "OlyTaskSleep"],
        target=EM10II,
        timeout=300,
    )
    assert_exit(result, 0, "tests/sim/pixelart/test_pixel_recview.c")


def test_live_view_stage_controller_with_stubs(tmp_path):
    result = run_in_simulator(
        tmp_path,
        "pixellvsim",
        [
            PIXEL / "test_pixel_lv.c",
            MAIN / "main_pixel_lv.c",
            MAIN / "main_pixel_track.c",
            MAIN / "main_pixel_cpu.c",
            PIXEL / "fw_lv.S",
            SIM / "hooks_em10ii" / "sim_start.S",
        ],
        # DRAM with its uncached alias (the pool blocks at 0x61000000..), the mock bodies, the timer
        [DRAM, MOCKS, TIMER],
        mocked=["irq_lock", "irq_unlock", "dcache_flush_all"],
        target=EM10II,
        timeout=300,
    )
    assert_exit(result, 0, "tests/sim/pixelart/test_pixel_lv.c")

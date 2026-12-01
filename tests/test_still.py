"""Still pixel hook (sdk/lib/still_em10ii.c) in the GDB simulator: the four REC hooks on mocks at
their real addresses with their real entry spans, jobs through a mock of the stock develop paths:
install refusals, unarmed and e-Portrait jobs stock, the armed Natural job's route, callback and
skipped beauty, every failure ending in the stock one-pass develop, the settings gate and the per-job
latch; the Rec View hook's callback on the view area, its gate and the second develop after a failed
callback; the imgwork plan's code patch on a stand-in of the REC set-up, its busy refusals and an
unexpected byte (tests/sim/still_em10ii/test_still.c). And the patched byte against the stock
image."""

import re
import subprocess

from conftest import (
    EM10II,
    SIM,
    assert_exit,
    needs_toolchain,
    region,
    run_in_simulator,
    stock_code,
)

from fenykl import fwapi, sdk

STILL = SIM / "still_em10ii"
PLAN_START = 0x604F9E9D  # the REC set-up's body
PLAN_END = 0x604FA151  # its e-Portrait block, past the final ret
PLAN_MODE0 = 0x604FA138  # clr d0, then the mode setter's call
PLAN_E2D1_JMP = 0x604FA081  # the 0xE2D1 case's jmp to PLAN_MODE0, left stock
_INSN = re.compile(r"^\s*([0-9a-f]+):\t[0-9a-f ]+\t(\S+)\s*(.*)$")


@needs_toolchain
def test_em10ii_still_runs_in_the_simulator(tmp_path):
    target = sdk.target("em10ii")
    result = run_in_simulator(
        tmp_path,
        "stillsim",
        [
            STILL / "test_still.c",
            SIM / "hooks_em10ii" / "sim_start.S",
            STILL / "fw.S",
        ],
        # DRAM up to the REC code, the registry and the pools with its uncached alias, the YC in
        # the image arena with its own, the timer, the mock bodies.
        [
            ("--memory-alias", "0x60000000,0x2000000,0xa0000000"),
            ("--memory-alias", "0x63000000,0x1000000,0xa3000000"),
            region("0x98900000,0x100"),
            region("0x6eb00000,0x10000"),
        ],
        mocked=[
            "rec_jpeg_exec",
            "rec_yc_route",
            "rec_face_detect",
            "rec_beauty",
            "rec_src_yc",
            "rec_view_develop",
            "rec_view_dst",
            "rec_plan",
            "psw_get",
            "irq_disable_all",
            "irq_mask_restore",
            "irq_lock",
            "irq_unlock",
            "dcache_flush_all",
        ],
        # the REC set-up's two mode-0 exits at their real addresses (fw.S .planexit)
        ldflags=[f"-Wl,--section-start=.planexit=0x{PLAN_E2D1_JMP:x}"],
        target=target,
    )
    assert_exit(result, 0, "tests/sim/still_em10ii/test_still.c")


def test_em10ii_plan_exit_is_the_stock_branch():
    """The byte the arm patches is the displacement of the REC set-up's sv mode-0 exit, and the
    patched displacement lands on its mode-2 exit."""
    data = fwapi.load(sdk.target("em10ii").dir / "firmware.toml").data
    ble = data["rec_plan_sv_exit"].address - 1
    assert stock_code("em10ii", ble, 2) == bytes.fromhex("c3 06")  # ble 0x604FA138
    # bcc d8 counts from its own address
    assert ble + 0x06 == PLAN_MODE0
    assert stock_code("em10ii", ble + 0x02, 2) == bytes.fromhex("80 02")  # mov 2,d0
    assert stock_code("em10ii", PLAN_MODE0, 2) == bytes.fromhex("00 dd")
    # jmp 0x604FA138, where the simulator's stand-in starts
    assert stock_code("em10ii", PLAN_E2D1_JMP, 3) == bytes.fromhex("cc b7 00")


def plan_branches_to(code: bytes, target: int, tmp_path) -> dict[int, str]:
    """Linear disassembly of the set-up body: the instructions naming `target`, by address.
    Asserts the sweep ends on the final ret and finds no indirect jump."""
    path = tmp_path / "plan.bin"
    path.write_bytes(code)
    out = subprocess.run(
        [
            EM10II.tool("objdump"),
            "-D",
            "-b",
            "binary",
            "-m",
            "mn10300",
            f"--adjust-vma=0x{PLAN_START:x}",
            str(path),
        ],
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    insns = []
    for line in out.splitlines():
        m = _INSN.match(line)
        if m:
            insns.append((int(m[1], 16), m[2], m[3]))
    assert insns[-1][:2] == (PLAN_END - 3, "ret")
    assert not [i for i in insns if i[1] == "jmp" and i[2].startswith("(")]
    # the mode-0 exit is reached by branches only, not by falling into it
    prev = [i for i in insns if i[0] < target][-1]
    assert prev[1] == "bra"
    return {a: m for a, m, o in insns if f"0x{target:x}" in o.split(",")[0]}


@needs_toolchain
def test_em10ii_plan_mode0_exit_has_two_branches(tmp_path):
    """Only the 0xE2D1 case's jmp (left stock) and the sv ble (patched while armed) reach the
    mode-0 exit: while armed, mode 0 comes from the set-up only through prop 0xE2D1."""
    code = stock_code("em10ii", PLAN_START, PLAN_END - PLAN_START)
    sv_ble = (
        fwapi.load(EM10II.dir / "firmware.toml").data["rec_plan_sv_exit"].address - 1
    )
    assert plan_branches_to(code, PLAN_MODE0, tmp_path) == {
        PLAN_E2D1_JMP: "jmp",
        sv_ble: "ble",
    }

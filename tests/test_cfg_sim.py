"""Configuration library (sdk/lib/cfg.c) in the GDB simulator (tests/sim/cfg/): slot selection
by CRC and seq (torn and short files fall back to the older slot, seq wraps), the line parser
(good, invalid, out-of-range, duplicate, unknown and malformed lines, enum names), lines carried
verbatim through saves, the one-shot import through the same parser, the remove-before-write rule,
carried lines of exactly FENYKL_CFG_RAW bytes and one byte more (from the import, and from a slot
next to a valid older one), options that do not fit the file, the card gate and a failed read.
test_cfg.c checks return codes, counters and that no slot is touched by a refused save (exit
status); this file crafts the input files (CRC from zlib) and checks the files the library wrote."""

import re
import zlib
from pathlib import Path

import pytest
from conftest import (
    SIM,
    assert_exit,
    needs_toolchain,
    region,
    run_in_simulator,
)

from fenykl import sdk

pytestmark = needs_toolchain

CFG = SIM / "cfg"
MOCKED = [
    "psw_get",
    "irq_disable_all",
    "irq_mask_restore",
    "irq_lock",
    "irq_unlock",
    "dcache_flush_all",
    "OlyTaskSleep",
    "sprintf",
    "ui_key_get_state",
    "fileif_get_media_status",
    "malloc",
    "free",
    "rpc_fopen",
    "rpc_fclose",
    "rpc_fread",
    "rpc_fwrite",
    "rpc_fremove",
]
# DRAM with its uncached alias, the timer, the mock bodies.
MEMORY = [
    ("--memory-alias", "0x60000000,0x1000000,0xa0000000"),
    region("0x98900000,0x100"),
    region("0x6eb00000,0x10000"),
]
SLOTS = ("C:\\FENYKL.CF0", "C:\\FENYKL.CF1", "C:\\FENYKL.CFG")
RAW = int(
    re.search(
        r"#define FENYKL_CFG_RAW (\d+)u", (sdk.SDK / "include" / "cfg.h").read_text()
    )[1]
)
CARRY_LINE = 64
# Options of the sim_full run: 23-byte names, 26-byte lines at 0, 36 at the minimum; 120 of
# them fit the 4 KiB file at 0 and overflow it at the minimum.
FULL_OPTIONS = 120


def slot_file(seq: int, lines: list[str], version: int = 1) -> bytes:
    text = f"fenykl-cfg {version} seq={seq}\n" + "".join(f"{line}\n" for line in lines)
    return text.encode() + f"crc={zlib.crc32(text.encode()):08X}\n".encode()


def unknown_lines(total: int) -> list[str]:
    """Unknown lines of `total` bytes with their '\n': CARRY_LINE bytes each, the last one longer by
    the rest."""
    n = total // CARRY_LINE
    return [
        f"x.c{i:03}="
        + "v" * (CARRY_LINE - 8 + (total % CARRY_LINE if i == n - 1 else 0))
        for i in range(n)
    ]


PARSER = [
    "t.bool=on",
    "t.int=7",
    "t.enum=ccc",
    "t.big=abc",
    "future.opt=7",
    "garbage",
    "=x",
    "t.int=200",
    "t.enum=a",
]
CRAFTED = {
    "parser0": slot_file(100, PARSER),
    "parser1": slot_file(200, ["t.bool=off"], version=2),
    "wrap0": slot_file(0xFFFFFFFF, ["t.int=30"]),
    "wrap1": slot_file(0, ["t.int=25"]),
    "import": b"t.enum=a\r\nfuture.opt=9\r\nnew.thing=1\r\n\r\nt.int=abc\r\n",
    "readfail": b"t.int=50\r\nread.fail=1\r\n",
    "older0": slot_file(1, ["t.int=30"]),
    "over1": slot_file(2, unknown_lines(RAW + 1)),
}


def crafted_c(path: Path, full_options: int = 0) -> Path:
    """The crafted files; `full_options` > 0 sets sim_full and declares that many options."""
    out = [
        "#include <fenykl.h>",
        '#include "cfg.h"',
        f"const unsigned int sim_full = {int(full_options > 0)};",
    ]
    out += [
        f'FENYKL_CFG_INT(sim_f{i:03}, "f.long.option.name.n{i:03}", NULL, NULL, 0, '
        "-2147483647, 0, 1);"
        for i in range(full_options)
    ]
    for name, data in CRAFTED.items():
        body = ", ".join(str(b) for b in data)
        out.append(f"const char sim_{name}[] = {{ {body} }};")
        out.append(f"const unsigned int sim_{name}_len = {len(data)};")
    path.write_text("\n".join(out) + "\n")
    return path


def simulate(tmp: Path, full_options: int = 0):
    return run_in_simulator(
        tmp,
        "cfgsim",
        [
            CFG / "test_cfg.c",
            crafted_c(tmp / "crafted.c", full_options),
            CFG / "fw.S",
            SIM / "devmon" / "sim_write.S",
            SIM / "hooks_em10ii" / "sim_start.S",
        ],
        MEMORY,
        mocked=MOCKED,
        timeout=120,
    )


@pytest.fixture(scope="module")
def dumps(tmp_path_factory) -> dict[str, dict[str, str | None]]:
    """The files after each scenario: {scenario: {path: text or None}}."""
    result = simulate(tmp_path_factory.mktemp("cfgsim"))
    assert_exit(result, 0, "tests/sim/cfg/test_cfg.c")
    out = result.stdout.decode("latin-1").removesuffix("\n")
    scenarios = {}
    for block in out.split("\n#### ")[1:]:
        tag, *files = block.split("\n-- ")
        scenarios[tag] = {}
        for f in files:
            path, text = f.split("\n", 1)
            scenarios[tag][path] = None if text.rstrip("\n") == "(none)" else text
    return scenarios


def body(text: str) -> tuple[int, list[str]]:
    """Checks the header and the CRC of a slot file; returns its seq and option lines."""
    *lines, crc = text.split("\n")[:-1]
    assert crc == f"crc={zlib.crc32(('\n'.join(lines) + '\n').encode()):08X}"
    version, seq = lines[0].split(" seq=")
    assert version == "fenykl-cfg 1"
    return int(seq), lines[1:]


def test_first_save_writes_all_options_into_cf0(dumps):
    files = dumps["fresh"]
    assert body(files[SLOTS[0]]) == (
        1,
        ["t.bool=off", "t.int=15", "t.enum=bb", "t.big=1000"],
    )
    assert files[SLOTS[1]] is None


def test_saves_alternate_between_the_slots(dumps):
    files = dumps["alternate"]
    assert body(files[SLOTS[0]])[0] == 1
    assert body(files[SLOTS[1]]) == (
        2,
        ["t.bool=on", "t.int=15", "t.enum=bb", "t.big=1000"],
    )


def test_a_failed_remove_or_write_leaves_the_current_slot_alone(dumps):
    files = dumps["failures"]
    assert body(files[SLOTS[1]])[0] == 2
    assert body(files[SLOTS[0]]) == (
        3,
        ["t.bool=on", "t.int=20", "t.enum=bb", "t.big=1000"],
    )


def test_unknown_and_invalid_lines_are_carried_verbatim(dumps):
    seq, lines = body(dumps["parser"][SLOTS[1]])
    assert seq == 101
    assert lines == [
        "t.bool=off",
        "t.enum=a",
        "t.big=abc",
        "future.opt=7",
        "t.int=200",
    ]


def test_setting_an_option_replaces_its_carried_line(dumps):
    seq, lines = body(dumps["parser-set"][SLOTS[0]])
    assert seq == 102
    assert lines == ["t.bool=off", "t.int=10", "t.enum=a", "t.big=abc", "future.opt=7"]


def test_import_is_applied_carried_saved_and_deleted(dumps):
    files = dumps["import"]
    seq, lines = body(files[SLOTS[1]])
    assert seq == 103
    assert lines == [
        "t.bool=off",
        "t.enum=a",
        "t.big=abc",
        "future.opt=9",
        "new.thing=1",
        "t.int=abc",
    ]
    assert files[SLOTS[2]] is None


def test_late_load_after_a_closed_gate_keeps_values_set_meanwhile(dumps):
    seq, lines = body(dumps["gate"][SLOTS[0]])
    assert seq == 104
    assert lines == [
        "t.bool=off",
        "t.enum=a",
        "t.big=7",
        "future.opt=9",
        "new.thing=1",
        "t.int=abc",
    ]


def test_a_failed_import_read_keeps_the_file_and_applies_nothing(dumps):
    """A failed rpc_fread is no empty import: the next save would delete the file."""
    files = dumps["read-fail"]
    assert files[SLOTS[2]] == CRAFTED["readfail"].decode()
    _, lines = body(files[SLOTS[1]])
    assert "t.int=50" not in lines
    assert "read.fail=1" not in lines


def test_carried_lines_filling_the_limit_are_written_back(dumps):
    """Exactly FENYKL_CFG_RAW bytes of unknown lines, carried through two saves."""
    seq, lines = body(dumps["carry-full"][SLOTS[1]])
    assert seq == 2
    assert lines[:4] == ["t.bool=off", "t.int=20", "t.enum=bb", "t.big=1000"]
    assert all(line.startswith("x.c") for line in lines[4:])
    assert sum(len(line) + 1 for line in lines[4:]) == RAW


def test_options_that_do_not_fit_are_refused_not_truncated(tmp_path):
    """FULL_OPTIONS options at their minimum overflow the file: ENOSPC, both slots kept byte for
    byte (test_cfg.c, sim_check_nospace)."""
    assert_exit(simulate(tmp_path, FULL_OPTIONS), 0, "tests/sim/cfg/test_cfg.c")

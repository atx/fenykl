"""Own DSP programs (sdk/lib/dsp_em10ii.c, dsp_cpu1_em10ii.c, dsp_lz.c, docs/dsp.md): the runtime in
the GDB simulator against mocks of the driver (tests/sim/dsp/test_dsp.c: arm, loads and admission,
request checks, a job, the wrapper on foreign records and its bound check, the error statuses, the
ETIMEOUT shutdowns (the job's own 0xA111 and a second callback) and EWEDGE, a refused arm, a
changed frame), the packed-body decoder on the main plugin's real kernels and on malformed streams
(tests/sim/dsp/test_dsp_lz.c), the rule that the CPU1 part reads no cached data and stores to no
DSP register but the program address, and the opt-in link."""

import random
import re
import struct
import subprocess
import zlib
from pathlib import Path

import pytest
from conftest import (
    SIM,
    assert_exit,
    needs_toolchain,
    region,
    run_in_simulator,
    stock_image,
    symbol_sections,
    uncached_only_references,
)

from fenykl import dsp_pack, plugin, sdk
from fenykl.firmware import HEAD_TAIL_SIZE, unpack_firmware

pytestmark = needs_toolchain

EM10II = sdk.target("em10ii")
WORD = struct.Struct("<10I")
SLOT_BYTES = 64
FRAME = 10
ITEM_WORDS = 66
# The cmd 0xF program: item 16 of the main-b106 resource's slot 5, {flash address, size, 0, 0}
# directory entries.
DIR_ENTRY = struct.Struct("<IIII")
RESOURCE_SLOT, ITEM = 5, 16
MODES = {
    "boot": 0,
    "wedge": 1,
    "arm_refused": 2,
    "frame_changed": 3,
    "timeout": 4,
    "check_wedge": 5,
    "claim_window": 6,
}


def _item_words() -> list[tuple[int, ...]]:
    """Words 0..65 of the stock cmd 0xF program (the frame 0..9 and the copy's own words), from
    the stock image (skips without it)."""
    fw = unpack_firmware(stock_image("em10ii"))
    block = fw.blocks[fw.find_block("main-b106")]
    body, base = block.body, block.header.load_address + HEAD_TAIL_SIZE
    nested = DIR_ENTRY.unpack_from(body, RESOURCE_SLOT * DIR_ENTRY.size)[0]
    directory = nested - base + HEAD_TAIL_SIZE
    addr = DIR_ENTRY.unpack_from(body, directory + ITEM * DIR_ENTRY.size)[0] - base
    return [WORD.unpack_from(body, addr + SLOT_BYTES * i) for i in range(ITEM_WORDS)]


def _with_target(word: tuple[int, ...], target: int) -> tuple[int, ...]:
    """word as a control form: op (bits 313..319) 0, target T in bits 15..22 and 128..132."""
    w = list(word)
    w[0] = (w[0] & ~(0xFF << 15)) | (target & 0xFF) << 15
    w[4] = (w[4] & ~0x1F) | target >> 8
    w[9] &= 0x01FFFFFF
    return tuple(w)


def _kernel(
    name: str,
    words: list[tuple[int, ...]],
    crc_delta: int = 0,
    n_delta: int = 0,
    lz_cut: int = 0,
) -> str:
    """A packed kernel (dsp_pack); crc_delta, n_delta and lz_cut spoil its CRC, its word count or
    the end of its packed bytes."""
    data = b"".join(WORD.pack(*w) for w in words)
    lz = dsp_pack.compress(dsp_pack.slots(data))
    lz = lz[: len(lz) - lz_cut]
    crc = (zlib.crc32(data) + crc_delta) & 0xFFFFFFFF
    values = ", ".join(str(b) for b in lz)
    return (
        f"static const uint8_t {name}_lz[] = {{{values}}};\n"
        f"const struct fenykl_dsp_kernel {name} = "
        f"{{{name}_lz, {len(lz)}u, {len(words) + n_delta}u, 0x{crc:08x}u}};\n"
    )


def _rows(words: list[tuple[int, ...]]) -> str:
    return ",\n".join("\t{" + ", ".join(f"0x{v:08x}u" for v in w) + "}" for w in words)


def _real_kernels(item: list[tuple[int, ...]], kernels: Path) -> str:
    """t_k_real: generated kernels (the main plugin's largest body), with t_real_crc, the CRC-32 of
    the whole image each one's load must leave (frame, body slots as Python decodes them, halt,
    idles)."""
    out, names, crcs = "", [], []
    for path in (kernels / "pixelart_still_decimate.h",):
        name = path.stem.removeprefix("pixelart_")
        text = path.read_text()
        lz, body = _packed_kernel(path)
        n, crc = _HEADER.search(text).groups()
        head = item[:FRAME]
        tail = [item[5]] + [item[3]] * 4
        image = (
            dsp_pack.slots(b"".join(WORD.pack(*w) for w in head))
            + body
            + dsp_pack.slots(b"".join(WORD.pack(*w) for w in tail))
        )
        values = ", ".join(str(b) for b in lz)
        out += (
            f"static const uint8_t t_real_{name}_lz[] = {{{values}}};\n"
            f"static const struct fenykl_dsp_kernel t_real_{name} = "
            f"{{t_real_{name}_lz, {len(lz)}u, {n}u, {crc}u}};\n"
        )
        names.append(f"&t_real_{name}")
        crcs.append(f"{{{len(image) // SLOT_BYTES}u, 0x{zlib.crc32(image):08x}u}}")
    return (
        out
        + f"const struct fenykl_dsp_kernel *const t_k_real[] = {{{', '.join(names)}}};\n"
        + f"const uint32_t t_real_crc[][2] = {{{', '.join(crcs)}}};\n"
        + f"const unsigned int t_nreal = {len(names)};\n"
    )


def _image_source(workdir: Path, mode: int, kernels: Path) -> Path:
    """t_mode, t_item16 (the stock words 0..65), the test kernels: three body words each (an image
    of 18 words); the middle one a control word with its target at 11, 12, n - 1 or n. And the
    real kernels."""
    item = _item_words()
    idle = item[3]
    n = FRAME + 3 + 5
    good = [idle, _with_target(idle, 12), idle]
    path = workdir / "image.c"
    path.write_text(
        "#include <dsp.h>\n\n"
        f"const unsigned int t_mode = {mode};\n"
        f"const uint32_t t_item16[{ITEM_WORDS}][10] = {{\n{_rows(item)}\n}};\n"
        f"const uint32_t t_k_good_words[3][10] = {{\n{_rows(good)}\n}};\n"
        + _kernel("t_k_empty", [])
        + _kernel("t_k_good", good)
        + _kernel("t_k_good2", [idle, _with_target(idle, 11), idle])
        + _kernel("t_k_edge", [idle, _with_target(idle, n - 1), idle])
        + _kernel("t_k_far", [idle, _with_target(idle, n), idle])
        + _kernel("t_k_badcrc", good, crc_delta=1)
        + _kernel("t_k_badlz", good, lz_cut=1)
        + _kernel("t_k_long", good, n_delta=1)
        + _real_kernels(item, kernels)
    )
    return path


@pytest.mark.parametrize("mode", list(MODES))
def test_dsp_runs_in_the_simulator(mode, tmp_path, main_kernels):
    result = run_in_simulator(
        tmp_path,
        f"dspsim_{mode}",
        [
            SIM / "dsp" / "test_dsp.c",
            _image_source(tmp_path, MODES[mode], main_kernels),
            SIM / "hooks_em10ii" / "sim_start.S",
            SIM / "dsp" / "fw.S",
        ],
        # DRAM with its uncached alias (payload, the setup table, the MVR gate), the program item's
        # DRAM, DSP local memory and control registers, the KCB pointers, the timer, the mocks.
        [
            ("--memory-alias", "0x60000000,0x2000000,0xa0000000"),
            ("--memory-alias", "0x63000000,0x400000,0xa3000000"),
            region("0x9d000000,0x100"),
            region("0x9d200000,0x100"),
            region("0x8ff00000,0x100"),
            region("0x98900000,0x100"),
            region("0x6eb00000,0x10000"),
        ],
        mocked=[
            "psw_get",
            "irq_disable_all",
            "irq_mask_restore",
            "irq_lock",
            "irq_unlock",
            "dcache_flush_all",
            "OlyTaskSleep",
            "cpucall_post",
            "dsp_cmd",
        ],
        ldflags=["-Wl,--section-start=.fw.dsp_setup_f=0x6045d64e"],
        target=EM10II,
        opted_in=["dsp"],
    )
    assert_exit(result, 0, "tests/sim/dsp/test_dsp.c")


_LZ = re.compile(r"pixelart_\w+_lz\[\d+\] = \{(.*?)\};", re.DOTALL)
_HEADER = re.compile(r"_WORDS (\d+)u\n.*\.crc = (0x[0-9a-f]+)u", re.DOTALL)


def _packed_kernel(path: Path) -> tuple[bytes, bytes]:
    """A generated kernel header's packed bytes and its slots, decoded in Python and checked
    against the header's word count and CRC (of the 40-byte words) and for zero slot tails."""
    text = path.read_text()
    lz = bytes(
        int(v, 16) for v in re.findall(r"0x[0-9a-f]{2}\b", _LZ.search(text).group(1))
    )
    n, crc = _HEADER.search(text).groups()
    slots = dsp_pack.decompress(lz)
    assert len(slots) == int(n) * SLOT_BYTES
    words = [slots[i : i + SLOT_BYTES] for i in range(0, len(slots), SLOT_BYTES)]
    assert all(not any(w[40:]) for w in words)
    assert zlib.crc32(b"".join(w[:40] for w in words)) == int(crc, 16)
    return lz, slots


def _malformed() -> list[tuple[bytes, int]]:
    """(stream, cap) pairs the decoder must refuse."""
    data = bytes(range(40)) + bytes(24) + bytes(range(40)) + bytes(24)
    good = dsp_pack.compress(data)
    cases = [(good[:i], len(data)) for i in range(len(good))]
    cases += [(good, len(data) - 1), (good, len(data) + 1)]
    return cases + [
        (bytes([0x10, 0x41, 0x00, 0x00, 0x00]), 5),  # offset 0
        (bytes([0x10, 0x41, 0x02, 0x00, 0x00]), 5),  # offset past the bytes written
        (bytes([0x10, 0x41, 0x01, 0x00]), 5),  # ends after a match
        (bytes([0x10, 0x41, 0x01]), 5),  # offset cut
        (bytes([0xF0, 0xFF]), 1000),  # literal count extension cut
        (bytes([0xF0, *[0xFF] * 600, 0x00]), 100),  # literal count past cap
        (bytes([0x1F, 0x41, 0x01, 0x00, 0x10, 0x00]), 20),  # match past cap
        (bytes([0x50, 0x41, 0x42]), 5),  # literals past the input
        (bytes([0x50, 0x41, 0x42, 0x43, 0x44, 0x45]), 4),  # literals past cap
    ]


def _lz_cases_source(workdir: Path, kernel: str | None, kernels: Path) -> Path:
    """t_cases: the generated kernel's packed body and its slots, or the valid edge cases and the
    malformed streams."""
    if kernel:
        cases = [_packed_kernel(kernels / f"pixelart_{kernel}.h")]
    else:
        rng = random.Random(5)
        slot = rng.randbytes(64)
        valid = [b"", b"A" * 1000, rng.randbytes(600), rng.randbytes(64) * 9]
        # whole-u32 offsets that start and end inside a u32, and a cap of no whole u32s
        valid += [b"\x01\x02\x03" + slot * 2 + b"\x09" + slot[:7], slot[:7] * 3]
        cases = [(b"", b""), (bytes([0]), b"")]
        cases += [(dsp_pack.compress(d), d) for d in valid]
        cases += [(s, cap) for s, cap in _malformed()]
    lines = ["#include <stdint.h>", "#include <stddef.h>"]
    rows = []
    for i, (src, want) in enumerate(cases):
        lines.append(
            f"static const uint8_t s{i}[] = {{{','.join(map(str, src)) or '0'}}};"
        )
        if isinstance(want, bytes):
            lines.append(
                f"static const uint8_t w{i}[] = {{{','.join(map(str, want)) or '0'}}};"
            )
            rows.append(f"\t{{s{i}, {len(src)}u, {len(want)}u, w{i}}}")
        else:
            rows.append(f"\t{{s{i}, {len(src)}u, {want}u, NULL}}")
    lines.append(
        "struct t_case { const uint8_t *src; uint32_t len, cap; const uint8_t *want; };"
    )
    lines.append("const struct t_case t_cases[] = {\n" + ",\n".join(rows) + "\n};")
    lines.append(f"const unsigned int t_ncases = {len(cases)};")
    path = workdir / "lz.c"
    path.write_text("\n".join(lines) + "\n")
    return path


@pytest.mark.parametrize(
    "kernel",
    ["crisp", "arcade32", "handheld4", "still_decimate", "still_expand", None],
    ids=lambda k: k or "edge_and_malformed",
)
def test_dsp_lz_decodes_the_kernels_and_refuses_malformed_input(
    kernel, tmp_path, main_kernels
):
    result = run_in_simulator(
        tmp_path,
        f"dsplzsim_{kernel or 'edge'}",
        [
            SIM / "dsp" / "test_dsp_lz.c",
            _lz_cases_source(tmp_path, kernel, main_kernels),
            SIM / "hooks_em10ii" / "sim_start.S",
        ],
        [
            ("--memory-alias", "0x60000000,0x2000000,0xa0000000"),
            region("0x6eb00000,0x10000"),
        ],
        target=EM10II,
        opted_in=["dsp"],
        timeout=300,
    )
    assert_exit(result, 0, "tests/sim/dsp/test_dsp_lz.c")


def test_dsp_cpu1_code_reads_no_cached_data_and_stores_only_the_program_address(
    tmp_path,
):
    """dsp_cpu1_em10ii.c runs on CPU1 (the cmd 0xF and cmd 0xE wrappers): every symbol it
    references lives in .text, .rodata or .shared, and its only DSP address is the program register
    0x9D200010."""
    plugin.build(
        sdk.SDK / "projects" / "hello", tmp_path, EM10II, with_capabilities=["dsp"]
    )
    objdump = EM10II.tool("objdump")
    obj = tmp_path / "obj" / "lib_dsp_cpu1_em10ii.c.o"
    refs = uncached_only_references(objdump, tmp_path / "plugin.elf", obj)
    assert {"_fdsp_sh", "_fdsp_esh"} <= set(refs)
    disasm = subprocess.run(
        [objdump, "-d", str(obj)], check=True, capture_output=True, text=True
    ).stdout
    # absolute operands "(9d200010 <sym+off>)" and immediates "0x9d...", not the "+0x..." offsets
    dsp = set(re.findall(r"(?:\(|(?<!\+)0x)(9d[0-9a-f]{6})\b", disasm))
    assert dsp == {"9d200010"}


def test_dsp_is_linked_only_on_opt_in(tmp_path):
    plugin.build(sdk.SDK / "projects" / "hello", tmp_path, EM10II)
    syms = symbol_sections(EM10II.tool("objdump"), tmp_path / "plugin.elf")
    assert not [s for s in syms if s.startswith("_fdsp_")]

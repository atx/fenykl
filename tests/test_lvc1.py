"""The live-view stage (sdk/lib/lvc1_em10ii.c, lvc1/leaf.S, the cmd 0xE wrapper in
dsp_cpu1_em10ii.c, docs/dsp.md 7): the pinned leaf bytes are the assembled source at its run
address and use no call, mul or div; the two call words are the stock getter call of gate_chk and
the call of the leaf; gate_chk's mock is its stock bytes; the padding and the firmware addresses
the leaf and the wrapper rely on are those of the stock image and firmware.toml; the selector's
call word and register contract are the stock image's, its mock head is its stock bytes and the
payload lies where a call of the flag leaf changes only that word; the install, both leaves, the
flag's order, the wrapper and the hold run in the simulator (tests/sim/lvc1); and the linked flag
leaf jumps to the getter and touches only its control words and mvr_shown."""

import re
import subprocess
from pathlib import Path

import pytest
from conftest import (
    EM10II,
    SIM,
    assert_exit,
    needs_toolchain,
    region,
    run_in_simulator,
    stock_image,
)
from test_dsp import ITEM_WORDS, _item_words, _kernel, _rows

from fenykl import fwapi, sdk
from fenykl.firmware import TARGETS, unpack_firmware

pytestmark = needs_toolchain

LIB = sdk.SDK / "lib"
LEAF = 0x6005C000
BLOCK = 0x6005C100
BLOCK_SIZE = 0x20
CALL = 0x6053CD80
GETTER = 0x6052F984
TESTS = 0x6053CD98
GATE_CHK = 0x6053CD7D
GATE_CHK_SIZE = 0x38
STOCK_CALL = bytes.fromhex("dd 04 2c ff ff 00 00")
SELECTOR = 0x6051E549
SELECTOR_END = 0x6051E5AC
SEL_CALL = 0x6051E55C
SEL_STOCK_CALL = bytes.fromhex("dd 28 14 01 00 00 00")
UDF = 0x6051E556  # `fb 14 60 02`, nops in the mock


def _run(cmd: list[str]) -> str:
    return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout


def _source() -> str:
    return (LIB / "lvc1_em10ii.c").read_text()


def _pinned() -> bytes:
    body = re.search(r"flvc1_leaf\[\] = \{(.*?)\};", _source(), re.DOTALL).group(1)
    return bytes(int(v, 16) for v in re.findall(r"0x[0-9a-f]{2}\b", body))


def _define(name: str) -> int:
    return int(re.search(rf"#define {name} (0x[0-9A-F]+)u", _source()).group(1), 16)


def _disassemble(code: bytes, address: int, workdir: Path) -> str:
    raw = workdir / f"{address:08x}.bin"
    raw.write_bytes(code)
    return _run(
        [
            EM10II.tool("objdump"),
            "-D",
            "-b",
            "binary",
            "-m",
            "am33-2",
            f"--adjust-vma=0x{address:x}",
            str(raw),
        ]
    )


def _main_code() -> tuple[bytes, int]:
    firmware = unpack_firmware(stock_image("em10ii"))
    body = firmware.blocks[firmware.find_block("main-code-01")].body
    return body, TARGETS["em10ii"].load_addresses["main-code-01"]


def _ops(listing: str) -> list[str]:
    return re.findall(
        r"^\s*[0-9a-f]{8}:\t(?:[0-9a-f]{2} )+\s*\t(.*)$", listing, re.MULTILINE
    )


def _mock_bytes(section: str) -> bytes:
    mock = (SIM / "lvc1" / "fw.S").read_text()
    body = mock[mock.index(f".section .fw.{section}") :]
    body = body[: body.index(".section", 1)]
    lines = [line for line in body.splitlines() if line.strip().startswith(".byte")]
    return bytes(
        int(v, 16) for line in lines for v in re.findall(r"0x[0-9a-f]{2}\b", line)
    )


def _fw() -> dict[str, int]:
    data = fwapi.load(EM10II.dir / "firmware.toml")
    return {
        **{n: d.address for n, d in data.data.items()},
        **{f.name: f.address for f in data.functions},
    }


def test_pinned_leaf_is_the_assembled_source(tmp_path):
    obj, elf, binary = tmp_path / "leaf.o", tmp_path / "leaf.elf", tmp_path / "leaf.bin"
    _run([EM10II.tool("as"), "-o", str(obj), str(LIB / "lvc1" / "leaf.S")])
    _run(
        [
            EM10II.tool("ld"),
            "-T",
            str(LIB / "lvc1" / "leaf.ld"),
            "--orphan-handling=error",
            "-o",
            str(elf),
            str(obj),
        ]
    )
    _run([EM10II.tool("objcopy"), "-O", "binary", "-j", ".text", str(elf), str(binary)])
    assert _pinned() == binary.read_bytes()
    assert LEAF + len(_pinned()) <= BLOCK
    listing = _disassemble(_pinned(), LEAF, tmp_path)
    jumps = re.findall(r"\tjmp\t0x([0-9a-f]+)$", listing, re.MULTILINE)
    assert [int(j, 16) for j in jumps] == [TESTS, GETTER]
    # MDR carries the getter's return: no call, mul or div; A0 / A1 / A3 / MDR untouched
    assert not re.search(r"\t(call|calls|mul|mulu|div|divu)\t", listing)
    assert not re.search(r",(a0|a1|a3|mdr)$", listing, re.MULTILINE)
    # the control words through the uncached alias of the block, the gate byte as the getter reads it
    words = {int(a, 16) for a in re.findall(r"\(0x([0-9a-f]{8})\)", listing)}
    assert words == {0xA005C100, 0xA005C104, 0xA005C108, 0xA005C10C, 0xA1C2EEB0}


def test_call_words_and_addresses_are_the_stock_image_and_firmware_toml(tmp_path):
    code, base = _main_code()
    at = CALL - base
    assert code[at : at + 7] == STOCK_CALL
    assert _define("FLVC1_CALL_STOCK").to_bytes(4, "little") == STOCK_CALL[:4]
    disp = (LEAF - CALL) & 0xFFFFFFFF
    patched = bytes([0xDD]) + disp.to_bytes(4, "little") + STOCK_CALL[5:]
    # only the aligned first word differs: one store
    assert CALL % 4 == 0 and patched[4:] == STOCK_CALL[4:]
    assert _define("FLVC1_CALL_LEAF").to_bytes(4, "little") == patched[:4]
    listing = _disassemble(patched, CALL, tmp_path)
    assert re.search(rf"\tcall\t0x{LEAF:x},\[\],0$", listing, re.MULTILINE), listing
    for start, size in [(LEAF, 0x200)]:
        assert set(code[start - base : start - base + size]) == {0xFF}, hex(start)
    mock = (SIM / "lvc1" / "fw.S").read_text()
    body = mock[mock.index(".fw.gate_chk") : mock.index(".fw.gate_getter")]
    gate_chk = bytes(int(v, 16) for v in re.findall(r"0x[0-9a-f]{2}\b", body))
    assert gate_chk == code[GATE_CHK - base : GATE_CHK - base + GATE_CHK_SIZE]
    listing = _disassemble(gate_chk, GATE_CHK, tmp_path)
    assert (
        f"{TESTS:x}:\tf8 46 0e" in listing
    )  # the tests after the gate and peaking tests
    # the getter both calls stores the gate byte at (A0) and returns through MDR (the mock's
    # path for A0 != 0)
    getter = _ops(
        _disassemble(code[GETTER - base : GETTER - base + 25], GETTER, tmp_path)
    )
    assert "movbu\td1,(a0)" in getter and getter[-1] == "retf\t[],0"
    fw = _fw()
    assert fw["gate_chk_call"] == CALL and fw["lvc1_pad"] == LEAF
    assert fw["dsp_setup_e"] == 0x6045D8F8 and fw["mvr_disp_cb"] == 0x6051C30F
    # the MVR_DISP request builder stores mvr_disp_cb as the record's callback word
    builder = 0x6051C273
    assert code[builder - base : builder - base + 6] == bytes.fromhex("fccc0fc35160")


def _image_source(workdir: Path, mode: int) -> Path:
    item = _item_words()
    assert len(item) == ITEM_WORDS
    idle = item[3]
    path = workdir / "image.c"
    path.write_text(
        "#include <dsp.h>\n\n"
        f"const unsigned int t_mode = {mode};\n"
        f"const uint32_t t_item16[{ITEM_WORDS}][10] = {{\n{_rows(item)}\n}};\n"
        + _kernel("t_k_empty", [])
        + _kernel("t_k_good", [idle, idle, idle])
    )
    return path


def test_selector_call_and_contract_are_the_stock_image(tmp_path):
    code, base = _main_code()
    at = SEL_CALL - base
    assert code[at : at + 7] == SEL_STOCK_CALL
    assert SEL_CALL % 4 == 0 and _fw()["mvr_sel_call"] == SEL_CALL
    assert _define("FLVC1_SEL_STOCK").to_bytes(4, "little") == SEL_STOCK_CALL[:4]
    assert (GETTER - SEL_CALL).to_bytes(4, "little") == SEL_STOCK_CALL[1:5]
    ops = _ops(
        _disassemble(code[SELECTOR - base : SELECTOR_END - base], SELECTOR, tmp_path)
    )
    at_call = ops.index("call\t0x6052f984,[],0")
    # A0 = SP + 4, the gate byte, cleared before; A2 / A3 set before the call
    assert ops[0] == "clr\td0" and ops[1] == "movbu\td0,(4,sp)"
    assert ops[at_call - 4 : at_call - 2] == ["mov\tsp,a0", "inc4\ta0"]
    assert ops[at_call - 5] == "mov\ta0,a2" and ops[at_call - 1] == "mov\td0,a3"
    assert not any(re.search(r",a0$", op) for op in ops[at_call - 2 : at_call])
    ops = ops[at_call:]
    # after the call: A0 rewritten first, D0 loaded from it, D1 written before any read; A2 / A3
    # used (the leaf keeps them), A1 and MDR not
    assert ops[1] == "mov\t504,a0" and ops[3] == "mov\t(a0),d0"
    d1 = [op for op in ops[1:] if "d1" in op]
    assert d1[0] == "movbu\t(460,a2),d1"
    assert "movbu\td0,(603,a3)" in ops  # record +0x25B
    assert ops[-1] == "ret\t[a2,a3],16"
    assert not any(re.search(r"\b(a1|mdr)\b", op) for op in ops[1:])
    mock = _mock_bytes("selector")
    stock_head = code[SELECTOR - base : SEL_CALL + 7 - base]
    udf = UDF - SELECTOR
    assert len(mock) == len(stock_head)
    assert stock_head[udf : udf + 4] == bytes.fromhex("fb146002")
    assert mock[:udf] + mock[udf + 4 :] == stock_head[:udf] + stock_head[udf + 4 :]


def test_payload_calls_change_only_the_selector_word():
    # every payload address, .bss included, is a leaf whose displacement keeps byte 4 at 0 (the
    # build asserts the same)
    for leaf in (EM10II.load, EM10II.region_end - 1):
        assert (leaf - SEL_CALL) >> 24 == 0, hex(leaf)
    code, base = _main_code()
    assert code[SEL_CALL + 4 - base] == 0


def _check_flag_leaf(elf: Path) -> None:
    out = _run([EM10II.tool("nm"), str(elf)])
    sym = {
        m.group(2): int(m.group(1), 16)
        for m in re.finditer(r"^([0-9a-f]{8}) \w (\S+)$", out, re.MULTILINE)
    }
    leaf, end = sym["_flvc1_flag_leaf"], sym["_flvc1_flag_leaf_end"]
    listing = _run(
        [
            EM10II.tool("objdump"),
            "-d",
            f"--start-address=0x{leaf:x}",
            f"--stop-address=0x{end:x}",
            str(elf),
        ]
    )
    ops = re.findall(
        r"^\s*[0-9a-f]+:\t(?:[0-9a-f]{2} )+\s*\t(.*)$", listing, re.MULTILINE
    )
    assert re.match(rf"jmp\t{GETTER:x}\b", ops[-1]), ops[-1]
    assert ops.count("retf\t[],0") == 1 and "movbu\td0,(a0)" in ops
    # MDR carries the return: no call, mul or div; only D0 / D1 written
    assert not any(re.match(r"(call|calls|mul|mulu|div|divu)\t", op) for op in ops)
    assert not any(re.search(r",(a0|a1|a2|a3|sp|mdr)$", op) for op in ops)
    absolute = {int(a, 16) for op in ops for a in re.findall(r"\(([0-9a-f]{8})\b", op)}
    assert absolute == {0xA005C110, 0xA005C114, 0xA005C118, 0xA005C11C, 0xA1C2BE00}


@pytest.mark.parametrize("mode", [0, 1, 2, 3])
def test_lvc1_runs_in_the_simulator(mode, tmp_path):
    fw = _fw()
    result = run_in_simulator(
        tmp_path,
        f"lvc1sim_{mode}",
        [
            SIM / "lvc1" / "test_lvc1.c",
            _image_source(tmp_path, mode),
            SIM / "hooks_em10ii" / "sim_start.S",
            SIM / "lvc1" / "fw.S",
        ],
        # DRAM with its uncached alias (gate_chk, the padding, the payload, the setup table, the
        # MVR words), the program item's DRAM, DSP local memory and control registers, the KCB
        # pointers, the timer, the Qpkt and the mocks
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
        ldflags=[
            f"-Wl,--section-start=.fw.gate_chk=0x{GATE_CHK:x}",
            f"-Wl,--section-start=.fw.selector=0x{SELECTOR:x}",
            f"-Wl,--section-start=.fw.gate_getter=0x{GETTER:x}",
            f"-Wl,--section-start=.fw.dsp_setup_e=0x{fw['dsp_setup_e']:x}",
            f"-Wl,--section-start=.fw.dsp_setup_f=0x{fw['dsp_setup_f']:x}",
        ],
        target=EM10II,
        opted_in=["dsp"],
    )
    assert_exit(result, 0, "tests/sim/lvc1/test_lvc1.c")
    if mode == 0:
        _check_flag_leaf(next(tmp_path.rglob(f"lvc1sim_{mode}*.elf")))

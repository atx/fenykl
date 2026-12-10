"""The main plugin's look rows (sdk/projects/main/main_looks.c) in the simulator: at plugin start the
text of C:\\FENYKL.LKS (a mock file read, twice, in chunks) becomes one Picture Mode entry per kept look, added to the
pmode library (linked, its add wrapped), and every step is logged.

Each scenario is one run of tests/sim/main/test_main_looks.c, which prints the adds (entry fields
and the add's result) and every log record; with APPLY, test_main_looks_apply.c then checks the
looks' effects (sdk/projects/main/main_looks_apply.c, tests/test_main_looks_apply.py) on the stock
image's bytes."""

import json
from dataclasses import dataclass
from pathlib import Path

import pytest
from conftest import (
    SIM,
    assert_exit,
    needs_toolchain,
    region,
    run_in_simulator,
    stock_image,
)

from fenykl import looks, sdk
from fenykl.firmware import TARGETS, unpack_firmware

pytestmark = needs_toolchain

EM10II_DRAM = ("--memory-alias", "0x60000000,0x2000000,0xa0000000")
PATH = "C:\\FENYKL.LKS"

# test_main_looks.c's t_flags
NO_FILE, OFF, UNMOUNTED, CHANGES, GONE, REFUSE, READ_ERR = 1, 2, 4, 8, 16, 32, 64
APPLY, NO_HEAP, NO_BLOCK, WB_BAD = 128, 256, 512, 1024
WB_ENTRY, WB_GM, WB_NOCACHE, LV, LV_EPOST = 2048, 4096, 8192, 16384, 32768
# The effects' status lines (main_looks_apply.c, main_looks_wb.c), dropped from the rows' runs.
APPLY_STATUS = (
    "I looks: apply: ",
    "I looks:   sets ",
    "I looks:   lv ",
    "I looks:   set max ",
    "I looks:   tone ",
    "I looks:   wb ",
)
# The timer block (timer_now 0x98900074).
TIMER = region("0x98900000,0x100")
# .data1: run address, offset of its image in main-code-01
DATA1 = (0x615DC540, 0x1AEFE0)
# (address, bytes) of every stock region the effects check or write (body.h look_tables)
REGIONS = [
    (0x605E034E, 0x200),  # the seven Y tone tables
    (0x605DF74E, 0x200),
    (0x605DF34E, 0x200),
    (0x605DF54E, 0x200),
    (0x605E054E, 0x200),
    (0x605E114E, 0x200),
    (0x605E134E, 0x200),
    (0x615DFF78, 11 * 4),  # Cb/Cr gain pair pointers (.data1)
    (0x605ED1FE, 11 * 4),  # their pairs
    (0x605ED404, 11 * 2),  # sharpness gains
    (0x606018A4, 8),  # Natural's six-axis entry {2, fn}
    (0x604B7E32, 4),  # the six-axis fns' tail
    (0x605ECF5A, 24),  # Natural's sRGB six-axis arrays
    (0x600A64E0, 3 * 24),  # the colour-matrix bases' stock objects
    (0x615DCC8C, 4 * 13 * 2),  # the light matrices' prop ids (.data1)
    (0x603AA9E0, 0x404 * 4),  # the usrset table {prop, element}
]

# enum fenykl_pmode_icon
NATURAL, VIVID, MUTED, PORTRAIT, MONOTONE, CUSTOM = range(6)


@dataclass
class Run:
    adds: list[dict]
    log: list[str]
    opens: int
    reads: int
    blocks: int
    apply: str

    def rows(self) -> list[tuple[str, str, int, int]]:
        """(id, title, value, icon) of every add."""
        return [(a["id"], a["title"], a["value"], a["icon"]) for a in self.adds]


def lks(*looks: str, end: bool = True) -> bytes:
    text = "fenykl-looks 1\n\n" + "".join(f"[look]\n{body}\n" for body in looks)
    return (text + ("end\n" if end else "")).encode()


def look(i: str, name: str, extra: str = "") -> str:
    return f"id={i}\nname={name}\n{extra}"


def _image_source(workdir: Path, image: bool) -> Path:
    """sim_image[]: the stock bytes of REGIONS at their run addresses (none without `image`)."""
    arrays, entries = [], []
    if image:
        fw = unpack_firmware(stock_image("em10ii"))
        code = fw.blocks[fw.find_block("main-code-01")].body
        base = TARGETS["em10ii"].load_addresses["main-code-01"]
        for i, (address, size) in enumerate(REGIONS):
            at = address - base
            if address >= DATA1[0]:
                at = DATA1[1] + address - DATA1[0]
            chunk = code[at : at + size]
            arrays.append(
                f"static const uint8_t r{i}[] __attribute__((aligned(4))) = "
                f"{{{', '.join(map(str, chunk))}}};"
            )
            entries.append(f"\t{{0x{address:x}u, {size}u, r{i}}},")
    path = workdir / "image.c"
    path.write_text(
        "#include <stdint.h>\n\n"
        "struct sim_region {\n\tuint32_t addr, len;\n\tconst uint8_t *bytes;\n};\n\n"
        + "\n".join(arrays)
        + "\n\nconst struct sim_region sim_image[] = {\n"
        + "\n".join(entries)
        + f"\n\t{{0, 0, 0}},\n}};\nconst unsigned int sim_image_n = {len(entries)};\n"
    )
    return path


def run(tmp_path: Path, text: bytes, flags: int = 0) -> Run:
    """One scenario; with APPLY on the stock image's bytes (skipped without it), else without the
    effects' status lines."""
    data = tmp_path / "file.lks"
    data.write_bytes(text)
    scenario = tmp_path / "scenario.S"
    scenario.write_text(
        "\t.section .rodata\n\t.balign 4\n"
        "\t.global _t_flags, _t_len, _t_file\n"
        f"_t_flags:\t.long {flags}\n"
        "_t_len:\t.long 2f - 1f\n"
        "_t_file:\n"
        f'1:\t.incbin "{data.resolve()}"\n'
        "2:\n"
    )
    result = run_in_simulator(
        tmp_path,
        "mainlookssim",
        [
            SIM / "main" / "test_main_looks.c",
            SIM / "main" / "test_main_looks_apply.c",
            sdk.SDK / "projects" / "main" / "main_looks.c",
            sdk.SDK / "projects" / "main" / "main_looks_apply.c",
            sdk.SDK / "projects" / "main" / "main_looks_wb.c",
            sdk.SDK / "projects" / "main" / "main_looks_frag.S",
            sdk.SDK / "projects" / "main" / "main_cmx.c",
            sdk.SDK / "projects" / "main" / "main_cmx_base.c",
            scenario,
            _image_source(tmp_path, bool(flags & APPLY)),
            SIM / "main" / "looks_fw.S",
            SIM / "devmon" / "sim_write.S",
            SIM / "hooks_em10ii" / "sim_start.S",
        ],
        [EM10II_DRAM, region("0x6eb00000,0x10000"), TIMER],
        mocked=[
            "malloc",
            "psw_get",
            "irq_disable_all",
            "irq_mask_restore",
            "irq_lock",
            "irq_unlock",
            "dcache_flush_all",
            "ui_key_get_state",
            "fileif_get_media_status",
            "rpc_fopen",
            "rpc_fread",
            "rpc_fclose",
            "cpucall_post",
        ],
        ldflags=[
            "-Wl,--wrap=fenykl_log_rec",
            "-Wl,--wrap=fenykl_log_text",
            "-Wl,--wrap=fenykl_log_flush",
            "-Wl,--wrap=fenykl_pmode_add",
            "-Wl,--wrap=fenykl_pmode_get_stats",
        ],
        opted_in=["looks", "pmode", "still"],
    )
    assert_exit(result, 0, "tests/sim/main/test_main_looks.c")
    r = Run(**json.loads(result.stdout.decode("latin-1")))
    if not flags & APPLY:
        r.log = [line for line in r.log if not line.startswith(APPLY_STATUS)]
    return r


def test_looks_become_rows_in_file_order(tmp_path):
    text = lks(
        look("portra", "Portra 400", "icon=portrait\ntone.shadows=+3\n"),
        look("bw", "B&W #2", "icon=monotone\ncolour.mono=on\n"),
        look("plain", "Plain"),
        look("v", "Vivid-ish", "icon=vivid\n"),
        look("n", "N", "icon=natural\n"),
        look("m", "Muted 12 chr", "icon=muted\n"),
    )
    r = run(tmp_path, text, CHANGES)
    assert r.rows() == [
        ("look.portra", "Portra 400", 0x1C, PORTRAIT),
        ("look.bw", "B&W #2", 0x1D, MONOTONE),
        ("look.plain", "Plain", 0x1E, CUSTOM),
        ("look.v", "Vivid-ish", 0x1F, VIVID),
        ("look.n", "N", 0x20, NATURAL),
        ("look.m", "Muted 12 chr", 0x21, MUTED),
    ]
    # every look row borrows Natural's sub-settings, kept per look by the pmode library
    assert all(a["ret"] == 0 and a["on_change"] and a["subs"] for a in r.adds)
    # two passes of one chunk and the read that ends the file
    assert (r.opens, r.reads) == (2, 4)
    assert r.log == [
        f"I looks: {len(text)} bytes, 6 looks, 6 rows",
        "I looks: look portra on",
        "I looks: status: looks 6 rows 6, current 0",
        "I looks: look portra off",
        "I looks: look bw on",
        "I looks: status: looks 6 rows 6, current 1",
        "I looks: look bw off",
        "I looks: status: looks 6 rows 6, current -1",
    ]


def test_longest_id_fits_the_entry_id(tmp_path):
    r = run(tmp_path, lks(look("a" * 15, "x" * 12)))
    assert r.rows() == [("look." + "a" * 15, "x" * 12, 0x1C, CUSTOM)]


@pytest.mark.parametrize(
    ("flags", "text", "log"),
    [
        (NO_FILE, b"", [f"I looks: no {PATH}: no looks"]),
        (OFF, lks(look("a", "A")), ["I looks: custom looks off: no rows"]),
        (UNMOUNTED, lks(look("a", "A")), ["W looks: card gate closed: no looks"]),
    ],
    ids=["missing", "off", "unmounted"],
)
def test_no_rows_without_a_readable_file(tmp_path, flags, text, log):
    r = run(tmp_path, text, flags)
    assert r.adds == []
    assert r.log == [*log, "I looks: status: looks 0 rows 0, current -1"]
    assert r.opens == 0


@pytest.mark.parametrize(
    ("text", "code", "diag"),
    [
        (b"", "no-header", "E looks: line 1 look -1: no-header"),
        (lks(look("a", "A"), end=False), "no-end", "E looks: line 0 look -1: no-end"),
        (
            b"fenykl-looks 2\nend\n",
            "bad-version",
            "E looks: line 1 look -1: bad-version",
        ),
    ],
    ids=["empty", "truncated", "version"],
)
def test_a_rejected_file_adds_no_rows(tmp_path, text, code, diag):
    r = run(tmp_path, text)
    assert r.adds == []
    assert r.log[0] == diag
    assert f"E looks: {PATH} rejected ({code}): no looks" in r.log


def test_a_file_gone_before_the_second_pass(tmp_path):
    r = run(tmp_path, lks(look("a", "A")), GONE)
    assert r.adds == []
    assert r.log == [
        f"E looks: {PATH} gone at pass 2: no looks",
        "I looks: status: looks 0 rows 0, current -1",
    ]
    assert r.opens == 1


def test_a_read_error_in_the_second_pass_rejects_the_file(tmp_path):
    """The failed read looks like the end of the file: the second pass finds no end line, after the
    first chunk's diagnostics."""
    text = lks(look("a", "A", "icon=sepia\n" + "# padding\n" * 60), look("b", "B"))
    assert len(text) > 512
    r = run(tmp_path, text, READ_ERR)
    assert r.adds == []
    assert r.log == [
        "I looks: line 6 look 0: unknown-value",
        "I looks: icon=sepia",
        "E looks: line 0 look -1: no-end",
        f"E looks: {PATH} rejected (no-end): no looks",
        "I looks: status: looks 0 rows 0, current -1",
    ]
    # a whole first pass, then one chunk and the failed read
    assert (r.opens, r.reads) == (2, len(text) // 512 + 2 + 2)


def test_a_refused_looks_block_adds_no_rows(tmp_path):
    r = run(tmp_path, lks(look("a", "A"), look("b", "B")), NO_BLOCK)
    assert r.adds == []
    assert r.log == [
        "E looks: 2 looks: heap 198 B refused: no rows",
        "I looks: status: looks 0 rows 0, current -1",
    ]


def test_a_file_without_looks_takes_no_block(tmp_path):
    text = lks()
    r = run(tmp_path, text)
    assert (r.adds, r.blocks) == ([], 0)
    assert r.log[0] == f"I looks: {len(text)} bytes, 0 looks, 0 rows"


def test_more_looks_than_rows(tmp_path):
    r = run(tmp_path, lks(*(look(f"l{i}", f"Look {i}") for i in range(12))))
    assert [a["value"] for a in r.adds] == list(range(0x1C, 0x26))
    assert r.adds[-1]["id"] == "look.l9"
    too_many = [line for line in r.log if line.endswith("too-many")]
    assert too_many == [
        "W looks: line 43 look 10: too-many",
        "W looks: line 47 look 11: too-many",
    ]
    assert r.log[-2].endswith("10 looks, 10 rows")


def test_rejected_looks_leave_no_gap(tmp_path):
    """A look of an unknown mode and a repeated id are skipped; the rows after them move up."""
    r = run(
        tmp_path,
        lks(
            look("a", "A"),
            look("film", "Film", "mode=film\n"),
            look("a", "A again"),
            look("b", "B", "icon=sepia\n"),
        ),
    )
    assert r.rows() == [("look.a", "A", 0x1C, CUSTOM), ("look.b", "B", 0x1D, CUSTOM)]
    assert r.log[:-2] == [
        "W looks: line 10 look 1: unknown-mode",
        "W looks: mode=film",
        "W looks: line 13 look 2: dup-id",
        "W looks: id=a",
        "I looks: line 19 look 3: unknown-value",
        "I looks: icon=sepia",
    ]


def test_a_refused_row_keeps_the_others_values(tmp_path):
    r = run(tmp_path, lks(look("a", "A"), look("b", "B"), look("c", "C")), REFUSE)
    assert [(a["id"], a["value"], a["ret"]) for a in r.adds] == [
        ("look.a", 0x1C, 0),
        ("look.b", 0x1D, -1),
        ("look.c", 0x1E, 0),
    ]
    assert "E looks: look b: row refused" in r.log
    assert r.log[-2].endswith("3 looks, 2 rows")


def test_a_file_of_file_max_bytes_is_read(tmp_path):
    body = lks(look("a", "A"))
    text = body + b"#" * (looks.load().file_max - 1 - len(body)) + b"\n"
    r = run(tmp_path, text)
    assert r.rows() == [("look.a", "A", 0x1C, CUSTOM)]
    assert r.log[0] == f"I looks: {len(text)} bytes, 1 looks, 1 rows"


def test_too_big_stops_reading_past_file_max(tmp_path):
    """Read in 512-byte chunks up to the first byte over file_max, once: the rest is not read."""
    body = lks(look("a", "A"))
    # two chunks past file_max: a bigger file does not fit the simulator payload
    r = run(tmp_path, body + b"#" * (looks.load().file_max + 1024 - len(body)) + b"\n")
    assert r.adds == []
    assert r.log[:2] == [
        "E looks: line 0 look -1: too-big",
        f"E looks: {PATH} rejected (too-big): no looks",
    ]
    assert (r.opens, r.reads) == (1, looks.load().file_max // 512 + 1)


def test_diagnostics_past_the_cap_are_counted(tmp_path):
    keys = "".join(f"x.k{i}=1\n" for i in range(50))
    r = run(tmp_path, lks(look("a", "A", keys)))
    assert r.rows() == [("look.a", "A", 0x1C, CUSTOM)]
    assert sum(line.endswith("unknown-effect") for line in r.log) == 40
    assert "W looks: 50 diagnostics, 10 not logged" in r.log

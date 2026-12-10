"""The looks file (sdk/docs/looks.md): the generated schema files are current, and the C parser and
writer (sdk/lib/looks_parse.c) give the expected result for every vector in tests/data/looks/.

A vector is <name>.lks with the expected parse result in <name>.json: status ("ok" or the code that
rejected the file), the kept looks with their non-default parameters, and the diagnostics (line,
look index, code). The web page's parser reads the same vectors. The C parser also reads every
vector in chunks of several sizes, which must give the same result, and each diagnostic must carry
its line's text, trimmed and cut at line_max. Every accepted vector must also
round-trip: the canonical text written from its looks parses back to the same looks without
diagnostics, and a vector named canonical* is its own canonical text."""

import json
import shutil
from pathlib import Path

import pytest
from conftest import SIM, assert_exit, needs_toolchain, region, run_in_simulator

from fenykl import looks

VECTORS = Path(__file__).parent / "data" / "looks"
EM10II_DRAM = ("--memory-alias", "0x60000000,0x2000000,0xa0000000")


def test_generated_files_are_current():
    for path, text in looks.render(looks.load()).items():
        assert path.read_bytes() == text.encode(), (
            f"{path} is stale: run uv run python -m fenykl.looks gen"
        )


@pytest.mark.parametrize(
    ("file", "old", "new", "error"),
    [
        ("effects/tone.toml", '"contrast"]', "]", "takes"),
        ("effects/colour.toml", 'params = ["warmth", "tint"]', 'params = ["warmth", "mix.r.g"]', "more than one group"),
        ("effects/look.toml", 'unknown = "unknown-mode"', 'unknown = "dup-key-typo"', "unknown must be"),
        ("effects/look.toml", 'unknown = "unknown-mode"', 'unknown = "unknown-key"', "unknown must be"),
        ("effects/look.toml", 'unit = "step"', 'unit = "step"\nunknown = "unknown-mode"', "enum keys only"),
        ("format.toml", "line_max = 64", "line_max = 22", "longest legal line"),
        ("format.toml", 'end = "end"', f'end = "{"e" * 65}"', "longest legal line"),
        ("format.toml", "version = 1", "version = 0", "version must be"),
        ("format.toml", "version = 1", "version = 10000", "version must be"),
        ("format.toml", "id_max = 15", "id_max = 0", "id_max must be positive"),
        ("format.toml", "file_max = 32768", "file_max = -1", "file_max must be positive"),
        (
            "format.toml",
            "[[diag]]\n",
            "".join(f'[[diag]]\ncode = "d{i}"\nscope = "line"\ntext = "t"\n\n' for i in range(255))
            + "[[diag]]\n",
            "more than 255 diags",
        ),
        ("effects/look.toml", 'values = ["normal"]', "values = [1]", "bad enum values"),
    ],
)
def test_schema_checks(tmp_path, file, old, new, error):
    root = tmp_path / "looks"
    shutil.copytree(looks.SCHEMA, root)
    path = root / file
    text = path.read_text(encoding="utf-8")
    assert old in text
    path.write_text(text.replace(old, new, 1), encoding="utf-8")
    with pytest.raises(looks.SchemaError, match=error):
        looks.load(root)


def _vector_source(workdir: Path, extra: dict[str, Path]) -> Path:
    """t_vectors[]: name, data and length of every vector, the data assembled with .incbin."""
    files = {p.stem: p for p in sorted(VECTORS.glob("*.lks"))} | extra
    lines = ["\t.section .rodata", "\t.balign 4", "\t.global _t_vectors", "_t_vectors:"]
    lines += [f"\t.long n{i}, d{i}, e{i} - d{i}" for i in range(len(files))]
    lines.append("\t.long 0, 0, 0")
    for i, (name, path) in enumerate(files.items()):
        lines += [
            f'n{i}:\t.asciz "{name}"',
            f'd{i}:\t.incbin "{path.resolve()}"',
            f"e{i}:",
        ]
    source = workdir / "vectors.S"
    source.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return source


def _line_text(data: bytes, no: int, line_max: int) -> str:
    """The text of line `no` as a diagnostic carries it; empty for line 0 or past the end."""
    lines = data.removeprefix(b"\xef\xbb\xbf").split(b"\n")
    if no == 0 or no > len(lines):
        return ""
    return lines[no - 1].removesuffix(b"\r").strip(b" \t")[:line_max].decode("latin-1")


def _expected(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


@needs_toolchain
def test_parser_matches_the_vectors(tmp_path):
    schema = looks.load()
    # Too big for a committed vector: a valid file one byte over the limit.
    big = tmp_path / "too_big.lks"
    body = "fenykl-looks 1\n\nend\n"
    big.write_bytes((body + "#" * (schema.file_max + 1 - len(body))).encode())
    result = run_in_simulator(
        tmp_path,
        "lookssim",
        [
            SIM / "looks" / "test_looks.c",
            _vector_source(tmp_path, {"too_big": big}),
            SIM / "devmon" / "sim_write.S",
            SIM / "hooks_em10ii" / "sim_start.S",
        ],
        [EM10II_DRAM, region("0x6eb00000,0x10000")],
        opted_in=["looks"],
    )
    assert_exit(result, 0, "tests/sim/looks/test_looks.c")
    got = {}
    for line in result.stdout.decode("latin-1").splitlines():
        if line.startswith("{"):
            r = json.loads(line)
            got[r.pop("vector")] = r
    data = {p.stem: p.read_bytes() for p in VECTORS.glob("*.lks")} | {"too_big": big.read_bytes()}
    expected = {p.stem: _expected(p) for p in VECTORS.glob("*.json")}
    expected["too_big"] = {
        "status": "too-big",
        "looks": [],
        "diags": [{"line": 0, "look": -1, "code": "too-big"}],
    }
    assert sorted(got) == sorted(expected)
    for name, want in expected.items():
        r = got[name]
        assert r["chunks"] == [], f"{name}: the parse in chunks of {r['chunks']} bytes differs"
        texts = [d.pop("text") for d in r["diags"]]
        assert {k: r[k] for k in want} == want, name
        assert texts == [_line_text(data[name], d["line"], schema.line_max) for d in r["diags"]], name
        if want["status"] != "ok":
            continue
        assert r["reparse"], f"{name}: the canonical text does not parse back the same"
        if name.startswith("canonical"):
            assert (
                r["canon"].encode("latin-1") == (VECTORS / f"{name}.lks").read_bytes()
            )

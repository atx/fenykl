"""The look compiler (sdk/lib/looks_compile.c, sdk/docs/looks.md 8) in the GDB simulator.

tests/sim/looks/test_compile.c first checks the compiler's properties itself (exit status), then
prints the tables it compiles for every case of the vectors in tests/data/looks/compile/<kind>.json.
A case holds its inputs (non-default parameters by key, stock tables) and the expected outputs; the
web page's port must reproduce the outputs bit for bit. The outputs are the C code's own results:
after a deliberate change of the compiler, regenerate them with
FENYKL_LOOKS_REGEN=1 uv run pytest tests/test_looks_compile.py and review the diff."""

import json
import os
from dataclasses import dataclass
from pathlib import Path

from conftest import SIM, assert_exit, needs_toolchain, region, run_in_simulator

from fenykl import looks

VECTORS = Path(__file__).parent / "data" / "looks" / "compile"
EM10II_DRAM = ("--memory-alias", "0x60000000,0x2000000,0xa0000000")


@dataclass(frozen=True)
class Kind:
    index: int  # enum t_kind in test_compile.c
    inputs: tuple[str, ...]  # flattened in this order after the parameters
    outputs: tuple[str, ...]


KINDS = {
    "tone": Kind(0, (), ("map",)),
    "compose": Kind(1, ("ts",), ("out",)),
    "mix": Kind(2, (), ("matrix",)),
    "fit": Kind(3, ("swap", "l", "p"), ("t", "matrix", "out")),
    "cbcr": Kind(4, ("stock",), ("pair", "table")),
    "wb": Kind(5, ("user_ab", "user_gm"), ("ab", "gm")),
    "sixaxis": Kind(6, ("stock_a1", "stock_d0"), ("a1", "d0")),
    "sharp": Kind(7, ("stock",), ("table",)),
}


def _flat(value) -> list[int]:
    if isinstance(value, list):
        return [v for item in value for v in _flat(item)]
    return [int(value)]


def _inputs(kind: str, case: dict, keys: list[str]) -> list[int]:
    params = case.get("params", {})
    out = [len(params)]
    for key, value in params.items():
        out += [keys.index(key), int(value)]
    for name in KINDS[kind].inputs:
        if name == "p":
            out.append(len(case["p"]))
        out += _flat(case[name])
    return out


def _source(workdir: Path, vectors: dict[str, dict]) -> Path:
    keys = [p.key for p in looks.load().params]
    lines = [
        "#include <stdint.h>",
        "struct t_case { const char *name; uint32_t kind; const int32_t *in; };",
    ]
    table = []
    for kind, data in vectors.items():
        for case in data["cases"]:
            i = len(table)
            values = ", ".join(str(v) for v in _inputs(kind, case, keys))
            lines.append(f"static const int32_t in{i}[] = {{ {values} }};")
            table.append(
                f'\t{{ "{kind}/{case["name"]}", {KINDS[kind].index}, in{i} }},'
            )
    lines += ["const struct t_case t_cases[] = {", *table, "\t{ 0, 0, 0 },", "};"]
    source = workdir / "cases.c"
    source.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return source


def _outputs(kind: str, got: dict) -> dict:
    if kind == "cbcr":
        t = got["table"]
        got["table"] = [t[i : i + 2] for i in range(0, len(t), 2)]
    return {name: got[name] for name in KINDS[kind].outputs}


def _write(path: Path, data: dict) -> None:
    cases = ",\n".join("  " + json.dumps(c) for c in data["cases"])
    about = json.dumps(data["about"])
    path.write_text(
        f'{{\n "about": {about},\n "cases": [\n{cases}\n ]\n}}\n', encoding="utf-8"
    )


@needs_toolchain
def test_compiler_matches_the_vectors(tmp_path):
    vectors = {
        kind: json.loads((VECTORS / f"{kind}.json").read_text(encoding="utf-8"))
        for kind in KINDS
    }
    result = run_in_simulator(
        tmp_path,
        "lookscsim",
        [
            SIM / "looks" / "test_compile.c",
            _source(tmp_path, vectors),
            SIM / "devmon" / "sim_write.S",
            SIM / "hooks_em10ii" / "sim_start.S",
        ],
        [EM10II_DRAM, region("0x6eb00000,0x10000")],
        timeout=120,
        opted_in=["looks"],
    )
    assert_exit(result, 0, "tests/sim/looks/test_compile.c")
    got = {}
    for line in result.stdout.decode("latin-1").splitlines():
        if line.startswith("{"):
            r = json.loads(line)
            got[r.pop("case")] = r
    regen = os.environ.get("FENYKL_LOOKS_REGEN") == "1"
    for kind, data in vectors.items():
        for case in data["cases"]:
            name = f"{kind}/{case['name']}"
            want = _outputs(kind, got.pop(name))
            if regen:
                case.update(want)
                continue
            assert {k: case.get(k) for k in want} == want, name
        if regen:
            _write(VECTORS / f"{kind}.json", data)
    assert not got

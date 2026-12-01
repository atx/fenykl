"""`generate(outdir)`: the main plugin's packed kernel headers (plugin.toml [generate.pixelart]),
each a `struct fenykl_dsp_kernel` (docs/dsp.md 3)."""

from pathlib import Path

from fenykl import dsp_pack

from . import lv, still

FRAME_WORDS = dsp_pack.FRAME_WORDS
SDK_TAIL = dsp_pack.TAIL_WORDS
GENERATOR = "pixelart/gen.py (plugin.toml [generate.pixelart])"


def admission_errors(words: list) -> list[str]:
    """The SDK's admission rules (dsp_pack.admission_errors) on the body's words (origin 10)."""
    return dsp_pack.admission_errors(b"".join(w.to_bytes() for w in words))


def _pack(
    outdir: Path,
    name: str,
    words: list,
    table: bytes | None = None,
    magic: int | None = None,
) -> None:
    errors = admission_errors(words)
    if errors:
        raise ValueError(f"{name}: {'; '.join(errors)}")
    data = b"".join(w.to_bytes() for w in words)
    text = dsp_pack.kernel_header(
        dsp_pack.KernelBody(name, data, table, magic), GENERATOR, "pixelart"
    )
    (outdir / f"pixelart_{name}.h").write_text(text)


def generate(outdir: Path) -> None:
    for look in lv.LOOKS:
        _pack(outdir, look, list(lv.build_kernel(look).words))
    for k in still.kernels():
        _pack(outdir, k.name, list(k.program.words), k.table, k.magic)

"""The looks' constants the kernels build in (docs/pixelart.md), shared with the integer reference."""

from dataclasses import dataclass
from functools import cache

LOOK_IDS = {"crisp": 1, "arcade32": 2, "handheld4": 3}


@dataclass(frozen=True)
class LookConfig:
    s_curve_q8: int  # 0 disables the grade
    chroma_extra_q8: int  # chroma gain - 256
    ink_thresh: int
    ink_q8: int


LOOKS: dict[str, LookConfig] = {
    "crisp": LookConfig(
        s_curve_q8=56, chroma_extra_q8=302 - 256, ink_thresh=32, ink_q8=88
    ),
    "arcade32": LookConfig(
        s_curve_q8=52, chroma_extra_q8=302 - 256, ink_thresh=32, ink_q8=84
    ),
    "handheld4": LookConfig(s_curve_q8=0, chroma_extra_q8=0, ink_thresh=28, ink_q8=96),
}

BAYER_4X4 = ((0, 8, 2, 10), (12, 4, 14, 6), (3, 11, 1, 9), (15, 7, 13, 5))

# Dither offsets ((2 * bayer - 15) * amp) // 30 for amp 6 (Crisp) and 42 (Handheld-4), by bayer value.
DITHER_CRISP = tuple(((2 * b - 15) * 6) // 30 for b in range(16))
DITHER_HANDHELD = tuple(((2 * b - 15) * 42) // 30 for b in range(16))

# Handheld-4's fixed 4-tone palette (#0f380f, #306230, #8bac0f, #9bbc0f) as (Y, Cb, Cr).
PALETTE_HANDHELD = ((39, 114, 111), (77, 111, 107), (144, 55, 124), (158, 47, 126))

# The still's box widths in both axes: 4608 / 640 = 7.2, boxes 7, 7, 7, 7, 8 (36 px per 5).
STILL_PATTERN = (7, 7, 7, 7, 8)


@cache
def div_magic(area: int) -> tuple[int, int]:
    """(M, k) with M < 2^16 and (s * M) >> (16 + k) == s // area for every s in 0 .. 255 * area + area // 2."""
    top = 255 * area + area // 2
    for k in range(15, -1, -1):
        m = -(-(1 << (16 + k)) // area)
        if m < 65536 and all((s * m) >> (16 + k) == s // area for s in range(top + 1)):
            return m, k
    raise ValueError(f"no 16-bit reciprocal for area {area}")

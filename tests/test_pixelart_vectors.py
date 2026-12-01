"""The pixel-art test vectors (tests/data/pixelart/<case>/) against the integer reference
(tests/pixelart_ref.py). Each case is a look kernel's stats side output (stats.raw, `dsp_stats`
rows unpadded: Handheld-4 Y[gw], Arcade-32 planar Y, Cb, Cr [3 gw] per grid row) and the look block
the CPU builds from it (block.raw, bytes 0x00..0x7F of the parameter block, main_pixel_abi.h).
tests/test_pixelart.py runs main_pixel_cpu.c on every case in the simulator.

Provenance of the stats: syn_* are the reference's synthetic strips (`synthetic_rgb`, 128 x 16
pixels) through `dsp_stats`, checked here; lv_640x480_* and crop_128x32_split_* are `dsp_stats` of
a photo's 640 x 480 frame and of a 128 x 32 crop of it (the photo is not in the repository);
fit_* are hand-built Arcade-32 stats for the palette fit's corners (equal distances, few colours,
flat Y, random, under 32 samples). Every block is the reference's parameters for its stats,
checked here, so a block can be regenerated from its stats with `expected_block`.
"""

import struct
from pathlib import Path

import numpy as np
import pixelart_emu as emu
import pixelart_ref as ref
import pytest

DATA = Path(__file__).resolve().parent / "data" / "pixelart"
CASES = sorted(p.name for p in DATA.iterdir() if p.is_dir())
LOOKS = {2: "arcade32", 3: "handheld4"}


def expected_block(stats: bytes, look: str, gw: int, gh: int) -> bytes:
    """The look block of `stats` (a gw x gh grid) by the reference."""
    st = np.frombuffer(stats, np.uint8)
    if look == "arcade32":
        params = ref.cpu_params_arcade32(st.reshape(gh, 3, gw))
    else:
        params = ref.cpu_params_handheld4(st.reshape(gh, gw))
    return emu.pack_param_block(look, params, 0, gh, gh, gw)


@pytest.mark.parametrize("case", CASES)
def test_block_is_the_reference_for_its_stats(case):
    block = (DATA / case / "block.raw").read_bytes()
    look_id, gw, gh = struct.unpack_from("<3H", block)
    stats = (DATA / case / "stats.raw").read_bytes()
    assert expected_block(stats, LOOKS[look_id], gw, gh) == block


@pytest.mark.parametrize("case", [c for c in CASES if c.startswith("syn_")])
def test_synthetic_stats_are_the_reference(case):
    kind, look = case.removeprefix("syn_").rsplit("_128x16_", 1)
    yuyv = ref.rgb_to_yuyv(ref.synthetic_rgb(kind, 128, 16))
    assert (
        ref.dsp_stats(look, yuyv).tobytes() == (DATA / case / "stats.raw").read_bytes()
    )

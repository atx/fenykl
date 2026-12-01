"""The main plugin's pixel-art DSP kernels (sdk/projects/main/pixelart/), run strictly on the
`fenykl.dsp` emulator in the camera ABI, against the integer reference (tests/pixelart_ref.py):

- the look kernels (Crisp, Arcade-32, Handheld-4): output and statistics rows byte for byte on
  synthetic strips and noise, split into jobs, at the live view's and the still's pitch, verified,
  nothing written outside the job's rows; in place (source = destination, the Rec View's job)
  with the statistics at pitch 0 onto one row; in place on a live-view pool block as the job into
  another block;
- the still kernels: decimate and expand byte for byte, job by job, only their job's rows; one job
  of each at the plugin's size inside the job limit.

The emulation harness is tests/pixelart_emu.py.
"""

import struct
import warnings
from functools import cache
from pathlib import Path

import numpy as np
import pixelart_emu as emu
import pixelart_ref as ref
import pytest
from conftest import stock_image
from pixelart import gen, lv, still

from fenykl.dsp import NOP, OP, Boot, Confidence, R, assemble
from fenykl.dsp.program import HypothesisFieldWarning
from fenykl.dsp.stock.items import stock_programs

LV = (3840, 80)  # pitch, x byte offset of the image in each row
STILL = (1280, 0)
JOB_LIMIT_US = 6000.0
# Arcade-32's 32-colour palette of a 640x480 frame (bytes 0x20..0x7F of its look block: Y, Cb, Cr).
ARCADE32_BLOCK = (
    Path(__file__).resolve().parent
    / "data"
    / "pixelart"
    / "lv_640x480_arcade32"
    / "block.raw"
)


def _arcade32_palette() -> list[tuple[int, int, int]]:
    planes = ARCADE32_BLOCK.read_bytes()[0x20:0x80]
    return list(zip(planes[:32], planes[32:64], planes[64:], strict=True))


def _params(look: str, yuyv: np.ndarray):
    if look == "handheld4":
        return ref.cpu_params_handheld4(ref.dsp_stats(look, yuyv))
    return _arcade32_palette() if look == "arcade32" else None


@cache
def _program(look: str):
    return emu.program_image(lv.build_kernel(look))


def _check(look: str, yuyv: np.ndarray, jobs, geometry, prog=None) -> list[emu.LookRun]:
    """Every job against the reference (parameters from the whole strip)."""
    params = _params(look, yuyv)
    pitch, x_off = geometry
    runs = []
    for gy0, gy1 in jobs:
        r = emu.run_look_job(
            prog or _program(look),
            look,
            yuyv.tobytes(),
            params,
            gy0,
            gy1,
            pitch,
            pitch,
            x_off,
        )
        assert r.out == ref.dsp_stage(look, yuyv, params, gy0, gy1).tobytes()
        if look != "crisp":
            assert r.stats == ref.stats_rows(ref.dsp_stats(look, yuyv, gy0, gy1))
        assert r.tier is Confidence.VERIFIED and r.guards_ok
        assert r.us < JOB_LIMIT_US
        runs.append(r)
    return runs


def test_kernels_are_admissible_and_set_no_hypothesis_field():
    with warnings.catch_warnings():
        warnings.simplefilter("error", HypothesisFieldWarning)
        bodies = [list(lv.build_kernel(look).words) for look in lv.LOOKS]
        bodies += [list(k.program.words) for k in still.kernels()]
    assert [gen.admission_errors(words) for words in bodies] == [[]] * 5


def test_admission_finds_a_target_past_the_image():
    origin = gen.FRAME_WORDS
    ok = assemble([*[NOP] * origin, OP.jump(origin + 6, rr=R[0]), *[NOP] * 4])
    assert gen.admission_errors(list(ok.words[origin:])) == []
    bad = assemble([*[NOP] * origin, OP.jump(origin + 10, rr=R[0]), *[NOP] * 4])
    n = origin + 5 + gen.SDK_TAIL
    assert gen.admission_errors(list(bad.words[origin:])) == [
        f"word {origin}: control target {n} >= {n}"
    ]
    # The kernels' loop and branch targets are seen: cut a body short and they point past it.
    assert gen.admission_errors(list(lv.build_kernel("crisp").words)[:300])


@pytest.mark.parametrize("look", lv.LOOKS)
@pytest.mark.parametrize("kind", ["edges", "sat_bars", "white", "black"])
def test_look_strips_split_at_both_pitches(look, kind):
    yuyv = ref.rgb_to_yuyv(ref.synthetic_rgb(kind, 640, 16))
    _check(look, yuyv, [(0, 4)], STILL)
    _check(look, yuyv, [(0, 1), (1, 3), (3, 4)], LV)


@pytest.mark.parametrize("look", lv.LOOKS)
def test_look_noise(look):
    yuyv = np.random.default_rng(5).integers(0, 256, (16, lv.ROW_BYTES), dtype=np.uint8)
    _check(look, yuyv, [(0, 2), (2, 4)], LV)


@pytest.mark.parametrize("look", lv.LOOKS)
def test_look_in_place_with_stats_pitch_0(look):
    """The Rec View's job: one job over the whole grid, src == dst at the live view's layout, the
    statistics rows all onto one 512-byte row (the last one stays)."""
    pitch, x_off = LV
    yuyv = ref.rgb_to_yuyv(ref.synthetic_rgb("edges", 640, 32))
    yuyv[:, ::7] = np.random.default_rng(3).integers(
        0, 256, (32, (lv.ROW_BYTES + 6) // 7)
    )
    h, gh = yuyv.shape[0], yuyv.shape[0] // 4
    params = _params(look, yuyv)
    img = bytearray(
        np.random.default_rng(4).integers(0, 256, h * pitch, dtype=np.uint8).tobytes()
    )
    for r in range(h):
        img[r * pitch + x_off : r * pitch + x_off + lv.ROW_BYTES] = yuyv[r].tobytes()
    boot = Boot()
    boot.put(emu.SRC_ADDR, bytes(img), "view")
    boot.put(
        emu.STATS_ADDR, bytes([emu.GUARD]) * (2 * lv.STATS_ROW_BYTES), "stats guard"
    )
    a = emu.SRC_ADDR + x_off
    buf = emu.Buffers(a, a, pitch, pitch, emu.STATS_ADDR if look != "crisp" else 0, 0)
    boot.put(emu.PARAM_ADDR, emu.pack_job_block(look, params, 0, gh, buf, gh), "param")
    req = struct.pack("<3I", emu.PARAM_ADDR, emu.REPLY_ADDR, lv.PARAM_BLOCK_SIZE)
    boot.run(_program(look), request=[(0, req)], strict=True, limit=3_000_000)

    out = bytes(boot.read(emu.SRC_ADDR, h * pitch).data)
    want = ref.dsp_stage(look, yuyv, params, 0, gh).tobytes()
    image = b"".join(
        out[r * pitch + x_off : r * pitch + x_off + lv.ROW_BYTES] for r in range(h)
    )
    assert image == want and image != yuyv.tobytes()
    outside = bytearray(out)
    for r in range(h):
        outside[r * pitch + x_off : r * pitch + x_off + lv.ROW_BYTES] = img[
            r * pitch + x_off : r * pitch + x_off + lv.ROW_BYTES
        ]
    assert outside == img
    stats = bytes(boot.read(emu.STATS_ADDR, 2 * lv.STATS_ROW_BYTES).data)
    assert stats[lv.STATS_ROW_BYTES :] == bytes([emu.GUARD]) * lv.STATS_ROW_BYTES
    if look == "crisp":
        assert stats[: lv.STATS_ROW_BYTES] == bytes([emu.GUARD]) * lv.STATS_ROW_BYTES
    else:
        rows = ref.stats_rows(ref.dsp_stats(look, yuyv, 0, gh))
        assert stats[: lv.STATS_ROW_BYTES] == rows[-lv.STATS_ROW_BYTES :]


# A live-view pool block's rows and the side output's first row in it.
T_ROWS, T_STATS_ROW = 1080, 960


def _run_on_t(look: str, yuyv: np.ndarray, params, in_place: bool):
    """One job over the whole grid on a live-view frame T: a 1920 x 1080 x 2 block (pitch 3840),
    the image in rows 0..479 at x 40, the side output from row 960 of the destination block at
    the block's pitch. Out of place, the destination is a second block. Returns the image rows,
    the side-output rows, the run and whether every other byte of both blocks is unchanged."""
    pitch, x_off = LV
    h, gh = yuyv.shape[0], yuyv.shape[0] // 4
    rng = np.random.default_rng(11)
    t = bytearray(rng.integers(0, 256, T_ROWS * pitch, dtype=np.uint8).tobytes())
    for r in range(h):
        t[r * pitch + x_off : r * pitch + x_off + lv.ROW_BYTES] = yuyv[r].tobytes()
    other = rng.integers(0, 256, T_ROWS * pitch, dtype=np.uint8).tobytes()
    dst_addr = emu.SRC_ADDR if in_place else emu.DST_ADDR
    boot = Boot()
    boot.put(emu.SRC_ADDR, bytes(t), "T")
    if not in_place:
        boot.put(emu.DST_ADDR, other, "dst")
    stats_addr = dst_addr + T_STATS_ROW * pitch if look != "crisp" else 0
    buf = emu.Buffers(
        emu.SRC_ADDR + x_off, dst_addr + x_off, pitch, pitch, stats_addr, pitch
    )
    boot.put(emu.PARAM_ADDR, emu.pack_job_block(look, params, 0, gh, buf, gh), "param")
    req = struct.pack("<3I", emu.PARAM_ADDR, emu.REPLY_ADDR, lv.PARAM_BLOCK_SIZE)
    run = boot.run(_program(look), request=[(0, req)], strict=True, limit=6_000_000)

    block = boot.read(dst_addr, T_ROWS * pitch)
    assert all(block.known)
    out = bytearray(block.data)
    want_rest = bytearray(t if in_place else other)
    image_at = [r * pitch + x_off for r in range(h)]
    stats_at = [(T_STATS_ROW + r) * pitch for r in range(gh)] if stats_addr else []
    spans = [(a, lv.ROW_BYTES) for a in image_at] + [
        (a, lv.STATS_ROW_BYTES) for a in stats_at
    ]
    tier = min(boot.read(dst_addr + a, n).weakest() for a, n in spans)
    image = b"".join(out[a : a + lv.ROW_BYTES] for a in image_at)
    stats = b"".join(out[a : a + lv.STATS_ROW_BYTES] for a in stats_at)
    for a, n in spans:
        out[a : a + n] = want_rest[a : a + n]
    rest_ok = out == want_rest
    if not in_place:
        rest_ok &= bytes(boot.read(emu.SRC_ADDR, len(t)).data) == t
    return image, stats, run, tier, rest_ok


@pytest.mark.parametrize("look", lv.LOOKS)
def test_look_in_place_on_the_lv_frame(look):
    """The whole 640 x 480 frame as one job in place on T equals the job into another block and
    the reference; the side output in T's rows 960..1079; nothing else of T changes."""
    rgb = ref.synthetic_rgb("edges", 640, 480).astype(np.int32)
    rgb += np.random.default_rng(6).integers(-40, 41, rgb.shape)
    yuyv = ref.rgb_to_yuyv(np.clip(rgb, 0, 255).astype(np.uint8))
    params = _params(look, yuyv)
    image, stats, run, tier, rest_ok = _run_on_t(look, yuyv, params, in_place=True)
    image2, stats2, run2, tier2, rest_ok2 = _run_on_t(
        look, yuyv, params, in_place=False
    )
    assert image == image2 == ref.dsp_stage(look, yuyv, params, 0, 120).tobytes()
    if look != "crisp":
        assert stats == stats2 == ref.stats_rows(ref.dsp_stats(look, yuyv, 0, 120))
    assert tier is tier2 is Confidence.VERIFIED and rest_ok and rest_ok2
    assert len(run.flow.steps) == len(run2.flow.steps)
    assert run.estimate.us == run2.estimate.us < JOB_LIMIT_US


def test_the_stock_frame_runs_the_same_body():
    frame = stock_programs(stock_image("em10ii"))[16].words[: emu.FRAME_WORDS]
    yuyv = ref.rgb_to_yuyv(ref.synthetic_rgb("edges", 640, 16))
    prog = emu.program_image(lv.build_kernel("handheld4"), frame)
    _check("handheld4", yuyv, [(0, 4)], LV, prog)


def test_a_wrong_magic_ends_the_look_job_without_writes():
    yuyv = ref.rgb_to_yuyv(ref.synthetic_rgb("edges", 640, 16))
    params, prog = _params("handheld4", yuyv), _program("handheld4")
    r = emu.run_look_job(
        prog, "handheld4", yuyv.tobytes(), params, 0, 4, magic=lv.MAGIC ^ 1
    )
    assert set(r.out) == set(r.stats) == {emu.GUARD} and r.steps < 200


# ---- Still kernels ----

SENTINEL = 0xA5


def _photo_like(rows: int, seed: int) -> np.ndarray:
    """Synthetic edges and colour bars plus noise, as YUYV rows of the still's width."""
    rgb = ref.synthetic_rgb("edges", still.STILL_W, rows).astype(np.int32)
    rgb += np.random.default_rng(seed).integers(-40, 41, rgb.shape)
    return ref.rgb_to_yuyv(np.clip(rgb, 0, 255).astype(np.uint8))


@pytest.fixture(scope="module")
def stills() -> dict[str, np.ndarray]:
    rows = 2 * still.GROUP_ROWS
    return {
        "random": np.random.default_rng(7).integers(
            0, 256, (rows, still.STILL_PITCH), np.uint8
        ),
        "photo": _photo_like(rows, 3),
        "white": np.full((rows, still.STILL_PITCH), 255, np.uint8),
    }


def _image(data: bytes, rows: int, pitch: int) -> np.ndarray:
    return np.frombuffer(data, np.uint8).reshape(rows, pitch)


@pytest.mark.parametrize("name", ["random", "photo", "white"])
def test_decimate_is_bit_exact_and_verified(stills, name):
    """Two groups in two jobs: every pattern phase in both axes, a job boundary, a bank swap."""
    img = stills[name]
    run = emu.emulate_decimate(img.tobytes(), groups_per_job=1)
    assert run.out == ref.decimate_pattern(img, still.PATTERN).tobytes()
    assert run.tier is Confidence.VERIFIED
    assert len(run.jobs) == 2 and all(j.us < JOB_LIMIT_US for j in run.jobs)


def test_expand_overwrites_the_still_bit_exact_and_verified():
    groups = 2
    dec = np.random.default_rng(11).integers(
        0, 256, (groups * still.GROUP_DEC_ROWS, still.DEC_PITCH), np.uint8
    )
    over = bytes([0x5A]) * (groups * still.GROUP_ROWS * still.STILL_PITCH)
    run = emu.emulate_expand(dec.tobytes(), groups_per_job=1, over=over)
    assert run.out == ref.expand_pattern(dec, still.PATTERN).tobytes()
    assert run.tier is Confidence.VERIFIED
    assert len(run.jobs) == 2 and all(j.us < JOB_LIMIT_US for j in run.jobs)


def test_still_jobs_of_the_plugins_size_fit_the_limit():
    """One decimate job and one expand job of the plugin's size (main_pixel_abi.h), exact and
    inside the job limit."""
    groups = emu.DECIMATE_JOB_GROUPS
    img = _photo_like(groups * still.GROUP_ROWS, 9)
    run = emu.emulate_decimate(img.tobytes())
    assert run.out == ref.decimate_pattern(img, still.PATTERN).tobytes()
    assert len(run.jobs) == 1 and run.jobs[0].us < JOB_LIMIT_US
    groups = emu.EXPAND_JOB_GROUPS
    dec = np.random.default_rng(12).integers(
        0, 256, (groups * still.GROUP_DEC_ROWS, still.DEC_PITCH), np.uint8
    )
    run = emu.emulate_expand(dec.tobytes())
    assert run.out == ref.expand_pattern(dec, still.PATTERN).tobytes()
    assert len(run.jobs) == 1 and run.jobs[0].us < JOB_LIMIT_US


def test_decimate_then_expand_is_the_reference_pipeline(stills):
    img = stills["photo"][: still.GROUP_ROWS]
    dec = emu.emulate_decimate(img.tobytes()).out
    out = emu.emulate_expand(dec, over=img.tobytes()).out
    assert (
        out
        == ref.expand_pattern(
            ref.decimate_pattern(img, still.PATTERN), still.PATTERN
        ).tobytes()
    )


def _job(
    boot: Boot,
    prog,
    magic: int,
    src: int,
    dst: int,
    src_pitch: int,
    dst_pitch: int,
    groups: int,
    last: int = 0,
):
    params = emu.pack_still_params(
        magic, src, dst, src_pitch, dst_pitch, groups, emu.TBL_ADDR, last
    )
    boot.put(emu.PARAM_ADDR, params, "params")
    request = struct.pack("<3I", emu.PARAM_ADDR, emu.REPLY_ADDR, still.PARAM_BYTES)
    return boot.run(prog, request=[(0, request)], strict=True, limit=5_000_000)


def _rows(boot: Boot, addr: int, rows: int, pitch: int) -> np.ndarray:
    data = boot.read(addr, rows * pitch)
    assert all(data.known)
    return _image(bytes(data.data), rows, pitch)


def test_a_wrong_magic_ends_the_still_job_without_writing():
    boot = Boot()
    boot.put(emu.YC_BASE, bytes(still.STILL_PITCH * still.GROUP_ROWS), "still")
    src = emu.YC_BASE + emu.DEC_OFFSET
    prog = emu.program_image(still.build_expand())
    run = _job(
        boot,
        prog,
        still.DECIMATE_MAGIC,
        src,
        emu.YC_BASE,
        still.DEC_PITCH,
        still.STILL_PITCH,
        1,
        src,
    )
    assert len(run.flow.steps) < 200
    assert not any(boot.read(emu.YC_BASE, still.STILL_PITCH * still.GROUP_ROWS).data)


def test_decimate_writes_only_its_job_rows():
    """Group 1 of 3 alone: the 4x-image rows of groups 0 and 2 keep the sentinel, the still is untouched."""
    img = np.random.default_rng(21).integers(
        0, 256, (3 * still.GROUP_ROWS, still.STILL_PITCH), np.uint8
    )
    src0, dst0 = emu.YC_BASE, emu.YC_BASE + emu.DEC_OFFSET
    n_dec = 3 * still.GROUP_DEC_ROWS
    boot = Boot()
    boot.put(src0, img.tobytes(), "still")
    boot.put(dst0, bytes([SENTINEL]) * (n_dec * still.DEC_PITCH), "sentinel")
    boot.put(emu.TBL_ADDR, still.decimate_table(), "table")
    _job(
        boot,
        emu.program_image(still.build_decimate()),
        still.DECIMATE_MAGIC,
        src0 + still.GROUP_ROWS * still.STILL_PITCH,
        dst0 + still.GROUP_DEC_ROWS * still.DEC_PITCH,
        still.STILL_PITCH,
        still.DEC_PITCH,
        1,
    )
    out = _rows(boot, dst0, n_dec, still.DEC_PITCH)
    job = slice(still.GROUP_DEC_ROWS, 2 * still.GROUP_DEC_ROWS)
    want = ref.decimate_pattern(
        img[still.GROUP_ROWS : 2 * still.GROUP_ROWS], still.PATTERN
    )
    assert np.array_equal(out[job], want)
    assert (out[: job.start] == SENTINEL).all() and (out[job.stop :] == SENTINEL).all()
    assert np.array_equal(
        _rows(boot, src0, 3 * still.GROUP_ROWS, still.STILL_PITCH), img
    )


def _expand_group1(dec_rows_put: int):
    """Expand of group 1 of 3 over a sentinel still; the 4x image put up to `dec_rows_put` rows."""
    dec = np.random.default_rng(22).integers(
        0, 256, (3 * still.GROUP_DEC_ROWS, still.DEC_PITCH), np.uint8
    )
    src0, dst0 = emu.YC_BASE + emu.DEC_OFFSET, emu.YC_BASE
    boot = Boot()
    boot.put(
        dst0, bytes([SENTINEL]) * (3 * still.GROUP_ROWS * still.STILL_PITCH), "sentinel"
    )
    boot.put(src0, dec[:dec_rows_put].tobytes(), "dec")
    boot.put(emu.TBL_ADDR, still.expand_table(), "table")
    src = src0 + still.GROUP_DEC_ROWS * still.DEC_PITCH
    last = src + (still.GROUP_DEC_ROWS - 1) * still.DEC_PITCH
    dst = dst0 + still.GROUP_ROWS * still.STILL_PITCH
    prog = emu.program_image(still.build_expand())
    run = _job(
        boot,
        prog,
        still.EXPAND_MAGIC,
        src,
        dst,
        still.DEC_PITCH,
        still.STILL_PITCH,
        1,
        last,
    )
    return boot, run, dec


def test_expand_writes_only_its_job_rows():
    boot, _, dec = _expand_group1(3 * still.GROUP_DEC_ROWS)
    out = _rows(boot, emu.YC_BASE, 3 * still.GROUP_ROWS, still.STILL_PITCH)
    job = slice(still.GROUP_ROWS, 2 * still.GROUP_ROWS)
    want = ref.expand_pattern(
        dec[still.GROUP_DEC_ROWS : 2 * still.GROUP_DEC_ROWS], still.PATTERN
    )
    assert np.array_equal(out[job], want)
    assert (out[: job.start] == SENTINEL).all() and (out[job.stop :] == SENTINEL).all()
    assert np.array_equal(
        _rows(boot, emu.YC_BASE + emu.DEC_OFFSET, len(dec), still.DEC_PITCH), dec
    )


def test_expand_never_reads_past_src_last():
    """The 4x image ends at the job's last row (DRAM after it unknown): the prefetch clamp keeps
    both row banks known, and the output is exact and verified."""
    boot, run, dec = _expand_group1(2 * still.GROUP_DEC_ROWS)
    for bank in (still.EXP_DEC0, still.EXP_DEC1):
        for v in range(still.DEC_PITCH // 32):
            vec = run.machine.memory[bank + v]
            assert None not in vec.lanes and vec.tier is Confidence.VERIFIED
    data = boot.read(
        emu.YC_BASE + still.GROUP_ROWS * still.STILL_PITCH,
        still.GROUP_ROWS * still.STILL_PITCH,
    )
    assert all(data.known) and data.weakest() is Confidence.VERIFIED
    want = ref.expand_pattern(
        dec[still.GROUP_DEC_ROWS : 2 * still.GROUP_DEC_ROWS], still.PATTERN
    )
    assert bytes(data.data) == want.tobytes()

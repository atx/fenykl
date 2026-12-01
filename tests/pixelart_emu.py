"""The pixel-art kernels (sdk/projects/main/pixelart/) on the `fenykl.dsp` emulator in the camera
ABI (docs/dsp.md 2.1), for tests/test_pixelart_kernels.py: the program image, the parameter blocks
the plugin builds in C (main_pixel_abi.h), and one job or a whole still stage run strictly on a
fresh `Boot`, the request words in local memory and the block in DRAM.
"""

import random
import re
import struct
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

from pixelart import lv, still
from pixelart.looks import LOOK_IDS, PALETTE_HANDHELD
from pixelart_ref import HandheldParams

from fenykl.dsp import NOP, OP, Boot, Confidence, Program, R, assemble
from fenykl.dsp.word import Word

# An Arcade-32 palette: 32 (Y, Cb, Cr).
LookParams = HandheldParams | Sequence[tuple[int, int, int]] | None

FRAME_WORDS = lv.ORIGIN
PARAM_ADDR, REPLY_ADDR = 0xA3000000, 0xA3001000
# Look jobs: the image, its output and the side output.
SRC_ADDR, DST_ADDR, STATS_ADDR = 0xA0000000, 0xA1000000, 0xA2000000
GUARD = 0xA5
# Still jobs: the kernel's table; the still at the YC block's base, the 4x image right after it.
TBL_ADDR = 0xA0101000
YC_BASE = 0xA4000000
DEC_OFFSET = 0x1E60000


def _abi_groups(name: str) -> int:
    """A still job size of the plugin (main_pixel_abi.h)."""
    abi = Path(lv.__file__).resolve().parents[1] / "main_pixel_abi.h"
    m = re.search(rf"^#define {name} (\d+)u", abi.read_text(), re.MULTILINE)
    assert m, name
    return int(m[1])


DECIMATE_JOB_GROUPS = _abi_groups("MPX_DEC_JOB_GROUPS")
EXPAND_JOB_GROUPS = _abi_groups("MPX_EXP_JOB_GROUPS")


def stand_in_frame() -> tuple[Word, ...]:
    """In place of the stock frame words 0..9: a jump to word 10, a halt at word 5, idle words."""
    slots = [NOP] * 4
    return assemble([OP.jump(FRAME_WORDS, rr=R[0]), *slots, OP.halt(), *slots]).words


def program_image(body: Program, frame: tuple[Word, ...] | None = None) -> Program:
    """Frame words 0..9 (the stand-in by default), the body, then the SDK tail: frame word 5 (halt)
    and four of word 3 (idle)."""
    frame = frame or stand_in_frame()
    return Program((*frame, *body.words, frame[5], *[frame[3]] * 4), b"")


# ---- Look kernels ----


@dataclass(frozen=True)
class Buffers:
    """DRAM addresses and pitches the CPU puts in the block."""

    src: int
    dst: int
    src_pitch: int
    dst_pitch: int
    stats: int = 0
    stats_pitch: int = lv.STATS_ROW_BYTES


LOOK_PARAM_BYTES = 128  # bytes 0x00..0x7F: the look's part of the block


def pack_param_block(
    look: str,
    params: LookParams,
    gy0: int,
    gy1: int,
    grid_h: int = 120,
    grid_w: int = lv.GRID_W,
) -> bytes:
    """Bytes 0x00..0x7F of a job's block: look id, grid size, job rows, then Handheld-4's lo, gain and
    fixed palette (planar Y, Cb, Cr) or Arcade-32's palette `params` (planar)."""
    blk = bytearray(LOOK_PARAM_BYTES)
    struct.pack_into("<5H", blk, 0, LOOK_IDS[look], grid_w, grid_h, gy0, gy1)
    if look == "handheld4":
        assert isinstance(params, HandheldParams)
        struct.pack_into("<2H", blk, 0x10, params.lo, params.gain)
        blk[0x14:0x20] = bytes(c[i] for i in range(3) for c in PALETTE_HANDHELD)
    elif look == "arcade32":
        assert params is not None and not isinstance(params, HandheldParams)
        assert len(params) == 32
        blk[0x20:0x80] = bytes(c[i] for i in range(3) for c in params)
    return bytes(blk)


def pack_job_block(
    look: str,
    params: LookParams,
    gy0: int,
    gy1: int,
    buf: Buffers,
    grid_h: int = 120,
    magic: int = lv.MAGIC,
) -> bytes:
    """The 1 KiB block: `pack_param_block` (0x00..0x7F) plus the buffer fields at 0x80."""
    blk = bytearray(pack_param_block(look, params, gy0, gy1, grid_h)).ljust(
        lv.PARAM_BLOCK_SIZE, b"\0"
    )
    struct.pack_into(
        "<7I",
        blk,
        lv.OFF_MAGIC,
        magic,
        buf.src,
        buf.dst,
        buf.src_pitch,
        buf.dst_pitch,
        buf.stats,
        buf.stats_pitch,
    )
    return bytes(blk)


@dataclass(frozen=True)
class LookRun:
    out: bytes  # 4 * (gy1 - gy0) output rows of ROW_BYTES
    stats: bytes | None  # gy1 - gy0 side-output rows of STATS_ROW_BYTES
    us: float
    tier: Confidence  # weakest tier of the output and stats bytes
    steps: int
    guards_ok: bool  # dst / stats bytes outside the job's rows and src unchanged


def _rows(data: bytes, pitch: int, rows: range, x_off: int, n: int) -> bytes:
    return b"".join(data[r * pitch + x_off : r * pitch + x_off + n] for r in rows)


def run_look_job(
    prog: Program,
    look: str,
    yuyv: bytes,
    params: LookParams,
    gy0: int,
    gy1: int,
    src_pitch: int = lv.ROW_BYTES,
    dst_pitch: int = lv.ROW_BYTES,
    x_off: int = 0,
    limit: int = 3_000_000,
    magic: int = lv.MAGIC,
) -> LookRun:
    """One job over the image `yuyv` (rows of ROW_BYTES, placed at x_off in rows of src_pitch
    random bytes), dst and stats over guard bytes."""
    row_bytes = lv.ROW_BYTES
    stats_row = lv.STATS_ROW_BYTES
    h = len(yuyv) // row_bytes
    assert len(yuyv) == h * row_bytes and h % 4 == 0
    gh = h // 4
    src = bytearray(random.Random(h * 7 + gy0).randbytes(h * src_pitch))
    for r in range(h):
        src[r * src_pitch + x_off : r * src_pitch + x_off + row_bytes] = yuyv[
            r * row_bytes : (r + 1) * row_bytes
        ]
    boot = Boot()
    boot.put(SRC_ADDR, bytes(src), "src")
    boot.put(DST_ADDR, bytes([GUARD]) * (h * dst_pitch), "dst guard")
    boot.put(STATS_ADDR, bytes([GUARD]) * (gh * stats_row), "stats guard")
    buf = Buffers(
        SRC_ADDR + x_off, DST_ADDR + x_off, src_pitch, dst_pitch, STATS_ADDR, stats_row
    )
    block = pack_job_block(look, params, gy0, gy1, buf, gh, magic)
    boot.put(PARAM_ADDR, block, "param")
    req = struct.pack("<3I", PARAM_ADDR, REPLY_ADDR, lv.PARAM_BLOCK_SIZE)
    run = boot.run(prog, request=[(0, req)], strict=True, limit=limit)
    assert run.estimate.us is not None, run.estimate.unknown

    weakest = Confidence.VERIFIED
    dst = boot.read(DST_ADDR, h * dst_pitch)
    assert all(dst.known)
    job = range(4 * gy0, 4 * gy1)
    for r in job:
        weakest = min(
            weakest, boot.read(DST_ADDR + r * dst_pitch + x_off, row_bytes).weakest()
        )
    dst_data = bytes(dst.data)
    out = _rows(dst_data, dst_pitch, job, x_off, row_bytes)
    guard = bytearray(dst_data)
    for r in job:
        guard[r * dst_pitch + x_off : r * dst_pitch + x_off + row_bytes] = (
            bytes([GUARD]) * row_bytes
        )
    guards_ok = guard == bytes([GUARD]) * len(guard)
    st = bytearray(boot.read(STATS_ADDR, gh * stats_row).data)
    stats = None
    if look != "crisp":
        for r in range(gy0, gy1):
            weakest = min(
                weakest, boot.read(STATS_ADDR + r * stats_row, stats_row).weakest()
            )
        stats = bytes(st[gy0 * stats_row : gy1 * stats_row])
        del st[gy0 * stats_row : gy1 * stats_row]
    guards_ok &= st == bytes([GUARD]) * len(st)
    guards_ok &= bytes(boot.read(SRC_ADDR, len(src)).data) == src
    return LookRun(out, stats, run.estimate.us, weakest, len(run.flow.steps), guards_ok)


# ---- Still kernels ----


def pack_still_params(
    magic: int,
    src: int,
    dst: int,
    src_pitch: int,
    dst_pitch: int,
    groups: int,
    tbl: int,
    src_last: int = 0,
) -> bytes:
    blk = bytearray(still.PARAM_BYTES)
    struct.pack_into(
        "<8I", blk, 0, magic, src, dst, src_pitch, dst_pitch, groups, tbl, src_last
    )
    return bytes(blk)


@dataclass(frozen=True)
class StillRun:
    us: float
    tier: Confidence
    steps: int


def run_still_job(
    boot: Boot, prog: Program, params: bytes, step_limit: int = 5_000_000
) -> StillRun:
    """One job on `boot` as the SDK posts it."""
    boot.put(PARAM_ADDR, params, "params")
    request = struct.pack("<3I", PARAM_ADDR, REPLY_ADDR, still.PARAM_BYTES)
    r = boot.run(prog, request=[(0, request)], strict=True, limit=step_limit)
    assert r.estimate.us is not None, r.estimate.unknown
    return StillRun(r.estimate.us, r.estimate.tier, len(r.flow.steps))


@dataclass(frozen=True)
class StageRun:
    out: bytes
    jobs: list[StillRun]
    tier: Confidence


def _job_groups(groups: int, per_job: int) -> list[tuple[int, int]]:
    """(first group, group count) per job."""
    return [(g, min(per_job, groups - g)) for g in range(0, groups, per_job)]


def _read(boot: Boot, addr: int, n: int) -> tuple[bytes, Confidence]:
    data = boot.read(addr, n)
    assert all(data.known), "unknown output bytes"
    return bytes(data.data), data.weakest()


def emulate_expand(
    dec: bytes, groups_per_job: int = EXPAND_JOB_GROUPS, over: bytes | None = None
) -> StageRun:
    """Expand over `dec` (5 g rows of 1280 bytes) into the still rows it covers, job by job: the
    still (`over`, else zeros) and `dec` at their YC-block offsets."""
    groups = len(dec) // (still.GROUP_DEC_ROWS * still.DEC_PITCH)
    assert len(dec) == groups * still.GROUP_DEC_ROWS * still.DEC_PITCH
    prog = program_image(still.build_expand())
    boot = Boot()
    src0, dst0 = YC_BASE + DEC_OFFSET, YC_BASE
    rows = groups * still.GROUP_ROWS
    assert dst0 + rows * still.STILL_PITCH <= src0, "expand would write over its source"
    boot.put(dst0, bytes(rows * still.STILL_PITCH) if over is None else over, "still")
    boot.put(src0, dec, "dec")
    boot.put(TBL_ADDR, still.expand_table(), "expand table")
    jobs = []
    for g0, n in _job_groups(groups, groups_per_job):
        src = src0 + g0 * still.GROUP_DEC_ROWS * still.DEC_PITCH
        dst = dst0 + g0 * still.GROUP_ROWS * still.STILL_PITCH
        last = src + (n * still.GROUP_DEC_ROWS - 1) * still.DEC_PITCH
        p = pack_still_params(
            still.EXPAND_MAGIC,
            src,
            dst,
            still.DEC_PITCH,
            still.STILL_PITCH,
            n,
            TBL_ADDR,
            last,
        )
        jobs.append(run_still_job(boot, prog, p))
    out, tier = _read(boot, dst0, rows * still.STILL_PITCH)
    return StageRun(out, jobs, tier)


def emulate_decimate(img: bytes, groups_per_job: int = DECIMATE_JOB_GROUPS) -> StageRun:
    """Decimate over the still `img` (36 g rows of 9216 bytes) into the 4x image, job by job, the
    buffers at their YC-block offsets."""
    groups = len(img) // (still.GROUP_ROWS * still.STILL_PITCH)
    assert len(img) == groups * still.GROUP_ROWS * still.STILL_PITCH
    prog = program_image(still.build_decimate())
    boot = Boot()
    src0, dst0 = YC_BASE, YC_BASE + DEC_OFFSET
    boot.put(src0, img, "still")
    boot.put(TBL_ADDR, still.decimate_table(), "decimate table")
    jobs = []
    for g0, n in _job_groups(groups, groups_per_job):
        src = src0 + g0 * still.GROUP_ROWS * still.STILL_PITCH
        dst = dst0 + g0 * still.GROUP_DEC_ROWS * still.DEC_PITCH
        p = pack_still_params(
            still.DECIMATE_MAGIC,
            src,
            dst,
            still.STILL_PITCH,
            still.DEC_PITCH,
            n,
            TBL_ADDR,
        )
        jobs.append(run_still_job(boot, prog, p))
    out, tier = _read(boot, dst0, groups * still.GROUP_DEC_ROWS * still.DEC_PITCH)
    return StageRun(out, jobs, tier)

"""The integer reference of the pixel-art looks (docs/pixelart.md) that the DSP kernels of
sdk/projects/main/pixelart/ compute byte for byte, split the way the camera runs it:

- `dsp_stage`: what one look job computes, YUYV grid strips in -> YUYV 4x4-block strips out;
- `dsp_stats`: the job's small per-cell side output (the CPU statistics input);
- `cpu_params_handheld4` / `cpu_params_arcade32`: the parameters the CPU computes from it
  (main_pixel_cpu.c);
- `decimate_pattern` / `expand_pattern`: the still's pre-decimation and final block expansion.

Every intermediate the DSP holds in 16-bit lanes is range-checked (`_u16` / `_s16`).
"""

from dataclasses import dataclass

import numpy as np
from pixelart.looks import (
    BAYER_4X4,
    DITHER_CRISP,
    DITHER_HANDHELD,
    LOOKS,
    PALETTE_HANDHELD,
    LookConfig,
)


@dataclass(frozen=True)
class HandheldParams:
    """Handheld-4's per-frame parameters (the CPU's auto-contrast)."""

    lo: int  # black point
    gain: int  # (255 << 10) // max(hi - lo, 64)


BAYER = np.array(BAYER_4X4, np.int32)
DITHER_CRISP_A = np.array(DITHER_CRISP, np.int32)
DITHER_HANDHELD_A = np.array(DITHER_HANDHELD, np.int32)
PALETTE_HANDHELD_A = np.array(PALETTE_HANDHELD, np.int32)
STATS_ROW_BYTES = 512

# floor(round(x / step) * step) for the 24-level RGB quantizer, step = 255 / 23.
LEVELS24 = np.array(
    [
        0,
        11,
        22,
        33,
        44,
        55,
        66,
        77,
        88,
        99,
        110,
        121,
        133,
        144,
        155,
        166,
        177,
        188,
        199,
        210,
        221,
        232,
        243,
        255,
    ],
    dtype=np.int32,
)


def _u16(a: np.ndarray) -> np.ndarray:
    assert a.min(initial=0) >= 0 and a.max(initial=0) <= 0xFFFF, "u16 lane overflow"
    return a


def _s16(a: np.ndarray) -> np.ndarray:
    assert a.min(initial=0) >= -0x8000 and a.max(initial=0) <= 0x7FFF, (
        "s16 lane overflow"
    )
    return a


def _mulhi(a: np.ndarray, b: int | np.ndarray) -> np.ndarray:
    """High half (bits 16..31) of a 16x16 multiply, floor for signed operands."""
    return (a * b) >> 16


# ---------------------------------------------------------------------------------------------------------
# YUYV packing
# ---------------------------------------------------------------------------------------------------------


def unpack_yuyv(yuyv: np.ndarray) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """YUYV [H, 2W] -> Y [H, W], Cb [H, W/2], Cr [H, W/2] as int32."""
    yuyv = yuyv.astype(np.int32)
    y = np.empty((yuyv.shape[0], yuyv.shape[1] // 2), dtype=np.int32)
    y[:, 0::2] = yuyv[:, 0::4]
    y[:, 1::2] = yuyv[:, 2::4]
    return y, yuyv[:, 1::4], yuyv[:, 3::4]


def pack_yuyv(y: np.ndarray, u: np.ndarray, v: np.ndarray) -> np.ndarray:
    """Y [H, W], Cb/Cr [H, W/2] -> YUYV uint8 [H, 2W]."""
    out = np.empty((y.shape[0], y.shape[1] * 2), dtype=np.uint8)
    out[:, 0::4] = y[:, 0::2]
    out[:, 2::4] = y[:, 1::2]
    out[:, 1::4] = u
    out[:, 3::4] = v
    return out


def pack_grid_blocks(
    y: np.ndarray, u: np.ndarray, v: np.ndarray, block: int = 4
) -> np.ndarray:
    """Grid planes [gh, gw] -> YUYV with constant `block x block` cells (chroma clamped 1..254)."""
    y = np.repeat(np.repeat(y, block, axis=0), block, axis=1)
    u = np.repeat(np.repeat(np.clip(u, 1, 254), block, axis=0), block // 2, axis=1)
    v = np.repeat(np.repeat(np.clip(v, 1, 254), block, axis=0), block // 2, axis=1)
    return pack_yuyv(y, u, v)


def _box_starts(n_out: int, pattern: tuple[int, ...]) -> np.ndarray:
    widths = np.resize(np.array(pattern), n_out)
    return np.concatenate([[0], np.cumsum(widths)[:-1]])


def decimate_pattern(yuyv: np.ndarray, pattern: tuple[int, ...]) -> np.ndarray:
    """Box-average YUYV by repeating box widths `pattern` in both axes (still stage 1).

    Y: mean over the box. Chroma of an output pair: mean over both boxes of the pair, each source
    pixel carrying its own pair's chroma. Means round half up: (sum + area // 2) // area, which the
    DSP computes as mulhi(sum + area // 2, M) >> k with (M, k) = div_magic(area).
    """
    if pattern == (1,):
        return yuyv
    h, w = yuyv.shape[0], yuyv.shape[1] // 2
    period, n = sum(pattern), len(pattern)
    assert w % period == 0 and h % period == 0, f"{w}x{h} not a multiple of {period}"
    ow, oh = w // period * n, h // period * n
    assert ow % 2 == 0
    y, u, v = unpack_yuyv(yuyv)
    u = np.repeat(u, 2, axis=1)
    v = np.repeat(v, 2, axis=1)
    rows = _box_starts(oh, pattern)
    cols = _box_starts(ow, pattern)
    rh = np.diff(np.append(rows, h))
    cw = np.diff(np.append(cols, w))

    def box_mean(
        plane: np.ndarray, col_starts: np.ndarray, col_w: np.ndarray
    ) -> np.ndarray:
        s = np.add.reduceat(np.add.reduceat(plane, rows, axis=0), col_starts, axis=1)
        area = rh[:, None] * col_w[None, :]
        return (_u16(s) + area // 2) // area

    pair_w = cw[0::2] + cw[1::2]
    y_o = box_mean(y, cols, cw)
    u_o = box_mean(u, cols[0::2], pair_w)
    v_o = box_mean(v, cols[0::2], pair_w)
    return pack_yuyv(y_o, u_o, v_o)


def expand_pattern(yuyv_dec: np.ndarray, pattern: tuple[int, ...]) -> np.ndarray:
    """Nearest-neighbour inverse of `decimate_pattern` (still stage 3).

    Output pair (2k, 2k+1) takes decimated pixel box(2k) for Y and chroma, so cell edges fall on pair
    boundaries (horizontal still cells are 28 or 30 px) and no pair mixes two cells.
    """
    if pattern == (1,):
        return yuyv_dec
    oh, ow = yuyv_dec.shape[0], yuyv_dec.shape[1] // 2
    widths_x = np.resize(np.array(pattern), ow)
    widths_y = np.resize(np.array(pattern), oh)
    src_x = np.repeat(np.repeat(np.arange(ow), widths_x)[0::2], 2)
    src_y = np.repeat(np.arange(oh), widths_y)
    y, u, v = unpack_yuyv(yuyv_dec)
    y_e = y[src_y][:, src_x]
    pair = src_x[0::2] >> 1
    return pack_yuyv(y_e, u[src_y][:, pair], v[src_y][:, pair])


# ---------------------------------------------------------------------------------------------------------
# DSP stages on the 4x grid
# ---------------------------------------------------------------------------------------------------------


def cad_yc(yuyv: np.ndarray) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Contrast-aware 4x4 YUYV -> grid downscale (blend 184, thresh 24/6).

    Quadrant chroma is the mean of the quadrant's two chroma pairs (one per row).
    """
    y, u, v = unpack_yuyv(yuyv)
    h, w = y.shape
    gh, gw = h // 4, w // 4
    # [gh, gw, quadrant, sample]
    yq = y.reshape(gh, 2, 2, gw, 2, 2).transpose(0, 3, 1, 4, 2, 5).reshape(gh, gw, 4, 4)
    uq = u.reshape(gh, 2, 2, gw, 2).transpose(0, 3, 1, 4, 2).reshape(gh, gw, 4, 2)
    vq = v.reshape(gh, 2, 2, gw, 2).transpose(0, 3, 1, 4, 2).reshape(gh, gw, 4, 2)

    y_min_q = yq.min(-1)
    y_max_q = yq.max(-1)
    y_sum_q = yq.sum(-1)
    y_med_q = (y_sum_q - y_min_q - y_max_q + 1) >> 1
    u_q = (uq.sum(-1) + 1) >> 1
    v_q = (vq.sum(-1) + 1) >> 1

    y_min = y_min_q.min(-1)
    y_max = y_max_q.max(-1)
    y_mean = (_u16(y_sum_q.sum(-1)) + 8) >> 4
    y_med = (y_med_q.sum(-1) - y_med_q.min(-1) - y_med_q.max(-1) + 1) >> 1

    contrast = y_max - y_min
    span = np.maximum(contrast >> 2, 6)
    hi = contrast >= 24
    is_dark = hi & (y_mean <= y_max - span)
    is_bright = hi & ~is_dark & (y_mean >= y_min + span)
    y_dark = y_mean - ((_u16((y_mean - y_min) * 184) + 128) >> 8)
    y_bright = y_mean + ((_u16((y_max - y_mean) * 92) + 128) >> 8)
    y_out = np.where(is_dark, y_dark, np.where(is_bright, y_bright, y_med))

    u_med = (u_q.sum(-1) - u_q.min(-1) - u_q.max(-1) + 1) >> 1
    v_med = (v_q.sum(-1) - v_q.min(-1) - v_q.max(-1) + 1) >> 1
    # First winning quadrant on ties (strict compares in quadrant order).
    q_dark = np.argmin(y_min_q, axis=-1)[..., None]
    q_bright = np.argmax(y_max_q, axis=-1)[..., None]
    u_dark = np.take_along_axis(u_q, q_dark, -1)[..., 0]
    v_dark = np.take_along_axis(v_q, q_dark, -1)[..., 0]
    u_bright = np.take_along_axis(u_q, q_bright, -1)[..., 0]
    v_bright = np.take_along_axis(v_q, q_bright, -1)[..., 0]
    u_out = np.where(is_dark, u_dark, np.where(is_bright, u_bright, u_med))
    v_out = np.where(is_dark, v_dark, np.where(is_bright, v_bright, v_med))
    return y_out, u_out, v_out


def grade(
    y: np.ndarray, u: np.ndarray, v: np.ndarray, cfg: LookConfig
) -> tuple[np.ndarray, ...]:
    """S-curve on Y as a cubic, chroma gain 1 + extra/256 .

    m = mulhi_s(Y * (255 - Y), 2Y - 255);  Y' = clamp(Y + ((m * s_q8 + 128) >> 8), 0, 255)
    C' = clamp(C + (((C - 128) * extra + 128) >> 8), 1, 254)
    """
    if cfg.s_curve_q8 == 0:
        return y, u, v
    m = _mulhi(_u16(y * (255 - y)), _s16(2 * y - 255))
    y_g = np.clip(y + ((_s16(m * cfg.s_curve_q8) + 128) >> 8), 0, 255)
    u_g = np.clip(u + ((_s16((u - 128) * cfg.chroma_extra_q8) + 128) >> 8), 1, 254)
    v_g = np.clip(v + ((_s16((v - 128) * cfg.chroma_extra_q8) + 128) >> 8), 1, 254)
    return y_g, u_g, v_g


def ink(y_ext: np.ndarray, cfg: LookConfig) -> np.ndarray:
    """Selective outline darkening on grid rows with one context row above and below.

    `y_ext` is [n + 2, gw]; returns the n middle rows. Left/right edges replicate.
    jump = max(up, down, left, right) - Y;  Y' = max(Y - ((max(jump - thresh, 0) * q8) >> 8), 0)
    """
    y = y_ext[1:-1]
    lf = np.concatenate([y[:, :1], y[:, :-1]], axis=1)
    rt = np.concatenate([y[:, 1:], y[:, -1:]], axis=1)
    nbr = np.maximum(lf, rt)
    nbr = np.maximum(nbr, np.maximum(y_ext[:-2], y_ext[2:]))
    excess = np.maximum(nbr - y - cfg.ink_thresh, 0)
    return np.maximum(y - ((_u16(excess * cfg.ink_q8)) >> 8), 0)


def _front(
    yuyv: np.ndarray, cfg: LookConfig, gy0: int, gy1: int
) -> tuple[np.ndarray, ...]:
    """CAD-YC + grade + ink for grid rows [gy0, gy1), reading strips gy0-1 .. gy1 only.

    Returns (inked Y, Cb, Cr, graded Y before ink).
    """
    gh = yuyv.shape[0] // 4
    r0, r1 = max(gy0 - 1, 0), min(gy1 + 1, gh)
    y, u, v = grade(*cad_yc(yuyv[4 * r0 : 4 * r1]), cfg)
    top = y[:1] if r0 == gy0 else np.empty((0, y.shape[1]), y.dtype)
    bot = y[-1:] if r1 == gy1 else np.empty((0, y.shape[1]), y.dtype)
    y_ext = np.concatenate([top, y, bot])
    rows = slice(gy0 - r0, gy1 - r0)
    return ink(y_ext, cfg), u[rows], v[rows], y[rows]


def _bayer(gy0: int, n: int, gw: int) -> np.ndarray:
    rows = (np.arange(gy0, gy0 + n) & 3)[:, None]
    cols = (np.arange(gw) & 3)[None, :]
    return BAYER[rows, cols]


def _job_rows(yuyv: np.ndarray, gy0: int, gy1: int | None) -> tuple[int, int]:
    gh = yuyv.shape[0] // 4
    gy1 = gh if gy1 is None else gy1
    assert 0 <= gy0 < gy1 <= gh and yuyv.shape[0] % 4 == 0 and yuyv.shape[1] % 8 == 0
    return gy0, gy1


def ycc_to_rgb_q7(
    y: np.ndarray, u: np.ndarray, v: np.ndarray
) -> tuple[np.ndarray, ...]:
    """16-bit BT.601 full-range YCbCr -> RGB with Q7 coefficients (clamped 0..255)."""
    du, dv = u - 128, v - 128
    r = y + dv + ((_s16(51 * dv) + 64) >> 7)
    g = y - ((_s16(44 * du + 91 * dv) + 64) >> 7)
    b = y + du + ((_s16(99 * du) + 64) >> 7)
    return tuple(np.clip(c, 0, 255) for c in (r, g, b))


def rgb_to_ycc_q8(
    r: np.ndarray, g: np.ndarray, b: np.ndarray
) -> tuple[np.ndarray, ...]:
    """16-bit RGB -> BT.601 full-range YCbCr with Q8 coefficients (each row sums to 256 / 0)."""
    y = (_u16(77 * r + 150 * g + 29 * b) + 128) >> 8
    u = ((_s16(-43 * r - 85 * g + 128 * b) + 128) >> 8) + 128
    v = ((_s16(128 * r - 107 * g - 21 * b) + 128) >> 8) + 128
    return y, np.clip(u, 1, 254), np.clip(v, 1, 254)


def posterize_index(x: np.ndarray) -> np.ndarray:
    """round(23 x / 255) for x in 0..255 without division."""
    a = 23 * x + 127
    return (a + 1 + (a >> 8)) >> 8


def bayer_gate(d1: np.ndarray, d2: np.ndarray, b: np.ndarray) -> np.ndarray:
    """u16 form of the dither gate 2464 d1 > 128 (2b + 3)(d1 + d2), for d1 <= d2."""
    t = np.minimum(4 * (2 * b + 3), 40)
    return _u16(np.minimum(d1, 1008) * (77 - t)) > _u16(np.minimum(d2, 1008) * t)


def dsp_stage_crisp(
    yuyv: np.ndarray,
    gy0: int = 0,
    gy1: int | None = None,
    cfg: LookConfig = LOOKS["crisp"],
) -> np.ndarray:
    """Pixel-Art Crisp job: front end + 24-level RGB posterize with +-3 Bayer dither, back to YCbCr.

    x' = clamp(x + DITHER_CRISP[bayer], 0, 255);  a = 23 x' + 127;  k = (a + 1 + (a >> 8)) >> 8
    (exactly round(x' * 23 / 255));  x'' = LEVELS24[k].
    """
    gy0, gy1 = _job_rows(yuyv, gy0, gy1)
    y, u, v, _ = _front(yuyv, cfg, gy0, gy1)
    dith = DITHER_CRISP_A[_bayer(gy0, gy1 - gy0, y.shape[1])]
    out = [
        LEVELS24[posterize_index(np.clip(c + dith, 0, 255))]
        for c in ycc_to_rgb_q7(y, u, v)
    ]
    return pack_grid_blocks(*rgb_to_ycc_q8(*out))


def pair_bayer_select(
    y: np.ndarray, u: np.ndarray, v: np.ndarray, palette: np.ndarray, gy0: int
) -> np.ndarray:
    """Pair-distance Bayer quantizer (dither amount 0.60, 4x4) -> palette index per cell.

    d_c = 3|dY| + 2(|dCb| + |dCr|); (d1, i1), (d2, i2) by a sequential strict-< scan over c = 0..K-1.
    c2 is used iff
      hue: |dCb| + |dCr| <= 46 and |dY| <= 96 between c1 and c2;
      bracket: d(p, (c1 + c2 + 1) >> 1) < d1;
      bayer: min(d1, 1008) * (77 - t) > min(d2, 1008) * t, t = min(4 * (2 * bayer + 3), 40)
      (2464 d1 > 128 (2 bayer + 3)(d1 + d2), never true for bayer >= 4 since d1 <= d2;
      the clamps keep the products in u16).
    """
    pal = palette.astype(np.int32)
    py, pu, pv = pal[:, 0], pal[:, 1], pal[:, 2]
    big = 0x1FFF
    d1 = np.full(y.shape, big, dtype=np.int32)
    d2 = d1.copy()
    i1 = np.zeros(y.shape, dtype=np.int32)
    i2 = i1.copy()
    for c in range(len(pal)):
        d = _u16(3 * np.abs(y - py[c]) + 2 * (np.abs(u - pu[c]) + np.abs(v - pv[c])))
        beat1 = d < d1
        beat2 = ~beat1 & (d < d2)
        d2 = np.where(beat1, d1, np.where(beat2, d, d2))
        i2 = np.where(beat1, i1, np.where(beat2, c, i2))
        d1 = np.where(beat1, d, d1)
        i1 = np.where(beat1, c, i1)
    c1, c2 = pal[i1], pal[i2]
    hue = (np.abs(c1[..., 1] - c2[..., 1]) + np.abs(c1[..., 2] - c2[..., 2]) <= 46) & (
        np.abs(c1[..., 0] - c2[..., 0]) <= 96
    )
    mid = (c1 + c2 + 1) >> 1
    d_mid = 3 * np.abs(y - mid[..., 0]) + 2 * (
        np.abs(u - mid[..., 1]) + np.abs(v - mid[..., 2])
    )
    bracket = d_mid < d1
    use2 = hue & bracket & bayer_gate(d1, d2, _bayer(gy0, y.shape[0], y.shape[1]))
    return np.where(use2, i2, i1)


def dsp_stage_arcade32(
    yuyv: np.ndarray,
    palette: np.ndarray,
    gy0: int = 0,
    gy1: int | None = None,
    cfg: LookConfig = LOOKS["arcade32"],
) -> np.ndarray:
    """Arcade-32 job: front end + 32-colour pair-distance Bayer quantizer on the CPU palette."""
    gy0, gy1 = _job_rows(yuyv, gy0, gy1)
    assert palette.shape == (32, 3)
    y, u, v, _ = _front(yuyv, cfg, gy0, gy1)
    out = palette.astype(np.int32)[pair_bayer_select(y, u, v, palette, gy0)]
    return pack_grid_blocks(out[..., 0], out[..., 1], out[..., 2])


def dsp_stage_handheld4(
    yuyv: np.ndarray,
    params: HandheldParams,
    gy0: int = 0,
    gy1: int | None = None,
    cfg: LookConfig = LOOKS["handheld4"],
) -> np.ndarray:
    """Handheld-4 job: CAD-YC + ink (no grade) + auto-contrast + 4-tone Bayer.

    Y' = min(mulhi((Y -sat lo) << 6, gain), 255);  idx = clamp(Y' + DITHER_HANDHELD[bayer], 0, 255) >> 6
    """
    gy0, gy1 = _job_rows(yuyv, gy0, gy1)
    y = _front(yuyv, cfg, gy0, gy1)[0]
    t = _u16(np.maximum(y - params.lo, 0) << 6)
    y_s = np.minimum(_mulhi(t, params.gain), 255)
    idx = (
        np.clip(y_s + DITHER_HANDHELD_A[_bayer(gy0, y.shape[0], y.shape[1])], 0, 255)
        >> 6
    )
    out = PALETTE_HANDHELD_A[idx]
    return pack_grid_blocks(out[..., 0], out[..., 1], out[..., 2])


# ---------------------------------------------------------------------------------------------------------
# CPU parameters (C-portable: integer, deterministic, stable orderings)
# ---------------------------------------------------------------------------------------------------------


def dsp_stats(
    look: str, yuyv: np.ndarray, gy0: int = 0, gy1: int | None = None
) -> np.ndarray | None:
    """Side output a job stores next to its pixels, one row per grid row: the CPU statistics input.

    handheld4: inked Y [n, gw]. arcade32: graded, un-inked planar rows [n, 3, gw] (Y, Cb, Cr). crisp: none.
    """
    if look == "crisp":
        return None
    gy0, gy1 = _job_rows(yuyv, gy0, gy1)
    y, u, v, y_pre = _front(yuyv, LOOKS[look], gy0, gy1)
    if look == "handheld4":
        return y.astype(np.uint8)
    return np.stack([y_pre, u, v], axis=1).astype(np.uint8)


def stats_rows(stats: np.ndarray) -> bytes:
    """`dsp_stats` rows as the kernel stores them: one zero-padded 512-byte row per grid row."""
    flat = stats.reshape(stats.shape[0], -1).astype(np.uint8)
    out = np.zeros((stats.shape[0], STATS_ROW_BYTES), np.uint8)
    out[:, : flat.shape[1]] = flat
    return out.tobytes()


def cpu_params_handheld4(stats_y: np.ndarray) -> HandheldParams:
    """Auto-contrast from the inked grid Y: lo = 3rd, hi = 97th percentile (nearest lower rank),
    lo at most 255 - 64."""
    ys = np.sort(stats_y.ravel().astype(np.int32))
    lo, hi = (
        min(int(ys[len(ys) * 30 // 1000]), 255 - 64),
        int(ys[len(ys) * 970 // 1000]),
    )
    return HandheldParams(lo=lo, gain=(255 << 10) // max(hi - lo, 64))


def _rank(sorted_vals: np.ndarray, permille: int) -> int:
    return int(sorted_vals[(len(sorted_vals) * permille) // 1000])


def cell_means(stats_ycc: np.ndarray, k: int = 4) -> np.ndarray:
    """Mean of every k x k block of grid cells ([gh, 3, gw] planar rows), rounded half up ->
    uint8 [N, 3]."""
    stats_ycc = stats_ycc.transpose(0, 2, 1)
    gh, gw, _ = stats_ycc.shape
    blocks = (
        stats_ycc[: gh // k * k, : gw // k * k]
        .astype(np.int32)
        .reshape(gh // k, k, gw // k, k, 3)
    )
    means = (blocks.sum(axis=(1, 3)) + k * k // 2) // (k * k)
    return means.reshape(-1, 3).astype(np.uint8)


def icbrt(n: int) -> int:
    """Integer cube root, floor."""
    r = 0
    while (r + 1) ** 3 <= n:
        r += 1
    return r


def _stable_order(keys: np.ndarray) -> np.ndarray:
    return np.argsort(keys, kind="stable")


def _mean(p: np.ndarray) -> np.ndarray:
    """Unweighted mean, rounded half up."""
    return (p.sum(axis=0) + len(p) // 2) // len(p)


def extract_palette32(
    samples: np.ndarray, n_colors: int = 32, iters: int = 5
) -> np.ndarray:
    """Integer median cut + weighted Lloyd palette, chroma boost 1.10.

    weight = 40 + |Cb-128| + |Cr-128|. Median cut: split the box with the largest
    span_axis * icbrt(count << 12) (spans scaled 20:27:27 for Y:Cb:Cr, first max wins), at
    count // 2 of a stable sort along that axis; halves are appended. Centroid = weighted mean,
    rounded half up; empty slots take sample (k * N) // n_colors. Lloyd: label = first argmin of
    400 dY^2 + 729 (dCb^2 + dCr^2); empty clusters keep their centroid. Boost
    C = 128 + (((C-128) * 282 + 128) >> 8). Sort by (Y, Cb), stable. Anchors: if the 99.3 % sample
    Y exceeds the top Y by > 18 the top entry becomes the mean of samples with Y >= it (0.7 % /
    bottom likewise). Re-sort, clamp 1..254.
    """
    pts = samples.astype(np.int64)
    n = len(pts)
    w = 40 + np.abs(pts[:, 1] - 128) + np.abs(pts[:, 2] - 128)
    axis_scale = np.array([20, 27, 27])

    def wmean(idx: np.ndarray) -> np.ndarray:
        ww = w[idx]
        tot = int(ww.sum())
        return ((pts[idx] * ww[:, None]).sum(axis=0) + tot // 2) // tot

    boxes: list[np.ndarray] = [np.arange(n)]
    while len(boxes) < n_colors:
        best_i, best_score, best_axis = 0, -1, 0
        for i, idx in enumerate(boxes):
            if len(idx) < 2:
                continue
            sub = pts[idx]
            spans = (sub.max(axis=0) - sub.min(axis=0)) * axis_scale
            axis = int(np.argmax(spans))
            score = int(spans[axis]) * icbrt(len(idx) << 12)
            if score > best_score:
                best_i, best_score, best_axis = i, score, axis
        if best_score <= 0:
            break
        idx = boxes.pop(best_i)
        order = _stable_order(pts[idx, best_axis])
        mid = len(idx) // 2
        boxes.append(idx[order[:mid]])
        boxes.append(idx[order[mid:]])

    cent = np.array(
        [
            wmean(boxes[k]) if k < len(boxes) else pts[(k * n) // n_colors]
            for k in range(n_colors)
        ],
        dtype=np.int64,
    )
    dist_scale = np.array([400, 729, 729])
    for _ in range(iters):
        d = (((pts[:, None, :] - cent[None, :, :]) ** 2) * dist_scale).sum(axis=-1)
        labels = np.argmin(d, axis=-1)
        for k in range(n_colors):
            members = np.flatnonzero(labels == k)
            if len(members):
                cent[k] = wmean(members)

    cent[:, 1:] = 128 + (((cent[:, 1:] - 128) * 282 + 128) >> 8)

    def by_y_cb(c: np.ndarray) -> np.ndarray:
        return c[_stable_order(c[:, 0] * 1024 + c[:, 1])]

    cent = by_y_cb(cent)
    ys = np.sort(pts[:, 0])
    hi_thr = _rank(ys, 993)
    if hi_thr > cent[-1, 0] + 18:
        cent[-1] = _mean(pts[pts[:, 0] >= hi_thr])
    lo_thr = _rank(ys, 7)
    if lo_thr < cent[0, 0] - 18:
        cent[0] = _mean(pts[pts[:, 0] <= lo_thr])
    return np.clip(by_y_cb(cent), 1, 254).astype(np.uint8)


def cpu_params_arcade32(stats_ycc: np.ndarray) -> list[tuple[int, int, int]]:
    """The 32-colour palette (Y, Cb, Cr) from the 4 x 4-cell means of the graded grid
    ([gh, 3, gw], `dsp_stats`)."""
    return [
        (int(y), int(cb), int(cr))
        for y, cb, cr in extract_palette32(cell_means(stats_ycc))
    ]


def dsp_stage(
    look: str, yuyv: np.ndarray, params, gy0: int = 0, gy1: int | None = None
) -> np.ndarray:
    if look == "crisp":
        return dsp_stage_crisp(yuyv, gy0, gy1)
    if look == "arcade32":
        return dsp_stage_arcade32(yuyv, np.array(params), gy0, gy1)
    return dsp_stage_handheld4(yuyv, params, gy0, gy1)


# ---------------------------------------------------------------------------------------------------------
# Test images
# ---------------------------------------------------------------------------------------------------------


def rgb_to_yuyv(rgb: np.ndarray) -> np.ndarray:
    """uint8 RGB [H, W, 3] -> YUYV [H, 2W]: Q16 BT.601 full range, each pair's chroma averaged."""
    r, g, b = (rgb[..., i].astype(np.int32) for i in range(3))
    y = np.clip((19595 * r + 38470 * g + 7471 * b + 32768) >> 16, 0, 255)
    u = np.clip(((-11058 * r - 21710 * g + 32768 * b + 32768) >> 16) + 128, 0, 255)
    v = np.clip(((32768 * r - 27439 * g - 5329 * b + 32768) >> 16) + 128, 0, 255)
    return pack_yuyv(
        y, (u[:, 0::2] + u[:, 1::2] + 1) >> 1, (v[:, 0::2] + v[:, 1::2] + 1) >> 1
    )


def synthetic_rgb(kind: str, w: int, h: int) -> np.ndarray:
    """Deterministic test images: edges (gradient + 1-px lines + colour bars), black, white, sat_bars."""
    if kind == "black":
        return np.zeros((h, w, 3), np.uint8)
    if kind == "white":
        return np.full((h, w, 3), 255, np.uint8)
    bars = np.array(
        [
            [255, 0, 0],
            [0, 255, 0],
            [0, 0, 255],
            [0, 255, 255],
            [255, 0, 255],
            [255, 255, 0],
            [255, 255, 255],
            [0, 0, 0],
        ],
        np.uint8,
    )
    rgb = bars[(np.arange(w) * len(bars)) // w][None].repeat(h, axis=0)
    if kind == "sat_bars":
        return rgb
    assert kind == "edges"
    x = np.arange(w)[None, :, None]
    y = np.arange(h)[:, None, None]
    grad = ((x * 255) // (w - 1) + 0 * y).astype(np.int32)
    rgb = np.where(
        y < h // 2,
        np.concatenate([grad, 255 - grad, (grad + 64 * (y % 4)) % 256], -1),
        rgb,
    ).astype(np.uint8)
    rgb[3::7, :] = 10
    rgb[:, 5::11] = 240
    return rgb

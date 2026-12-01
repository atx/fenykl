"""The look kernels (Crisp, Arcade-32, Handheld-4) of the pixel-art Picture Modes.

Each kernel is the body of a plugin DSP program (docs/dsp.md 2-3): assembled at origin 10 behind
the stock cmd 0xF frame words 0..9, followed by the SDK's halt and four idle words. It sets every
register it uses, reads the parameter block address from local memory 0x000 (the request word the
stock setup writes), streams the block's first 256 bytes into local memory and the whole 1 KiB block
into the lane memory, and takes the image addresses, pitches, job rows, palettes and the side-output
address from it (docs/pixelart.md). It computes the integer reference's stage and statistics byte
for byte.

Per strip loop (one 4-row source strip s per iteration, rows `max(gy0 - 1, 0) .. gy1`):
- phase A: CAD-YC (+ grade) of strip s into a lane-memory ring slot of grid row s; while it runs, the
  4 row loads of strip s + 1 are in flight into the other input bank. At s == grid height (bottom edge)
  the slot is zeroed instead: a zero neighbour inks exactly like a replicated one, since
  max(jump - thresh, 0) only grows with the neighbour and Y - Y - thresh < 0.
- phase B (not in the first iteration): grid row s - 1 with its up / down rows from the ring: ink,
  quantize, 4x horizontal expansion, 4 row stores and the side-output row store.

Strip s is read once, by its loads; its output rows are stored one iteration later, after the loads
of strip s + 1 landed, and waited for before the next loads: one job over the whole grid may run in
place (dst == src, docs/pixelart.md 2.2).
"""

from collections.abc import Sequence

from fenykl.dsp import (
    F0,
    F3,
    L0,
    L1,
    L2,
    L3,
    LOAD,
    NOP,
    OP,
    S0,
    S1,
    S2,
    S3,
    X0,
    X1,
    A,
    B,
    Bundle,
    G,
    Label,
    M,
    O,
    Part,
    Program,
    R,
    Reg,
    U,
    assemble,
    b_add,
    hand,
    lane_block,
    li,
    stream_load,
    to,
    wait,
)
from fenykl.dsp.asm import S2_HI
from fenykl.dsp.fields import (
    STREAM_BLOCK,
    STREAM_CHANNEL_SHIFT,
    STREAM_LOAD,
    STREAM_LOCAL_MEMORY,
)

from .blocks import pipe1, reduce_rowpair_quadrants, upscale_4x_yuyv_store
from .looks import (
    BAYER_4X4,
    DITHER_CRISP,
    DITHER_HANDHELD,
    LOOK_IDS,
    LookConfig,
)
from .looks import LOOKS as CONFIGS

Words = list[Bundle | Part]

ORIGIN = 10
GRID_W = 160
ROW_BYTES = 4 * GRID_W * 2  # 1280: 640 px YUYV
ROW_VECS = ROW_BYTES // 32  # 40
GROUPS = GRID_W // 32  # 5 vectors of 32 cells per grid row

# Parameter block (docs/pixelart.md).
PARAM_BLOCK_SIZE = 1024
PARAM_HEADER_BYTES = 256  # the part streamed to local memory
MAGIC = 0x31415850  # "PXA1"
(
    OFF_MAGIC,
    OFF_SRC,
    OFF_DST,
    OFF_SRC_PITCH,
    OFF_DST_PITCH,
    OFF_STATS,
    OFF_STATS_PITCH,
) = range(0x80, 0x9C, 4)
STATS_ROW_BYTES = (
    512  # a side-output row: 160 (Handheld-4) or 480 (Arcade-32) bytes, zero padded
)

# Local memory: 0x000..0x00B request words, the header at 0x100.
LOCAL_HEADER = 0x100

# Lane memory (vectors).
BANK0, BANK1 = 0x000, 0x0A0  # 4 rows x 40 vectors each
OUT_ROW = 0x140  # 40 vectors
STATS_BUF = 0x170  # 16 vectors
SLOTS = (0x180, 0x1A0, 0x1C0)  # [0] Y0..Y4 [0] U0..U4 V0..V4
SLOT_Y, SLOT_U, SLOT_V = 1, 7, 12
PARAM_VECS = 0x1E0  # the 1 KiB block, one byte per lane
TABLE1, TABLE2 = 0x220, 0x224  # per Bayer row phase p = gy & 3
ZERO_VEC = 0x228
HH_TABLE = 0x229  # Handheld-4: lanes 16..31 of PARAM_VECS + 0 in both halves (lo, gain, Y[4], Cb[4], Cr[4])
HH_LO, HH_GAIN = 0x22A, 0x22B
PAL_HALVES = 0x230  # Arcade-32: Y lo, Y hi, Cb lo, Cb hi, Cr lo, Cr hi (blk16 copies)
SPLATS = 0x240  # Arcade-32: 96 Y, 64 Cb, 64 Cr per entry, 32 vectors each

LOOKS = tuple(LOOK_IDS)

B_DST, B_SRC, B_SRC_PITCH, B_DST_PITCH, B_PARAM, B_STATS, B_STATS_PITCH = (
    B[2],
    B[3],
    B[4],
    B[5],
    B[6],
    B[7],
    B[8],
)
B_BANK_OFF, B_BANK_XOR, B_TMP = B[9], B[10], B[11]
G_ROW, G_ALEFT, G_ITER, G_INNER, G_BFLAG, G_PRE = G[5], G[6], G[7], G[8], G[9], G[10]
A_CUR, A_OTHER, A_NEW, A_ROW, A_PREV, A_TMP = A[6], A[7], A[8], A[9], A[10], A[14]

SLOTS4 = [NOP] * 4


def op(instr: Part | Bundle, *ports: Part) -> Words:
    """A lag-1 head and its port(s) in the next word."""
    p = ports[0]
    for q in ports[1:]:
        p = p | q
    return [instr, p]


def op0(instr: Part | Bundle, *ports: Part) -> Words:
    """A lag-0 head with its port(s) in its own word."""
    b = instr
    for q in ports:
        b = b | q
    return [b]


def cmp_mask(cmp: Part, f0: Reg) -> Words:
    """An S0 compare and its 32-bit lane mask into F0 one word later."""
    return [cmp, M(S0) | to(f0, X0)]


def const(dst: Reg, value: int) -> Words:
    """A constant in every lane (S3.mov_imm takes 14 signed bits)."""
    return [S3.mov_imm(value) | to(dst, S3)]


def overlay(patterns: list[tuple[int, list[tuple[int, Part | Bundle]]]]) -> Words:
    """Merge per-iteration word patterns, each (start, [(t, part)]), into one straight-line sequence."""
    words: dict[int, Part | Bundle] = {}
    for start, pattern in patterns:
        for t, part in pattern:
            at = start + t
            words[at] = part if at not in words else words[at] | part
    return [words.get(i, NOP) for i in range(max(words) + 1)]


# ---------------------------------------------------------------------------------------------------------
# Prologue: ABI, parameter block, job geometry
# ---------------------------------------------------------------------------------------------------------


def _local_block(channel: int, nbytes: int) -> list[int]:
    """Channel registers for one row of `nbytes` DRAM bytes as 32-bit words into local memory."""
    return [
        STREAM_BLOCK | channel << STREAM_CHANNEL_SHIFT,
        STREAM_LOCAL_MEMORY,
        0,
        1,
        nbytes // 4,
        0,
        4,
        nbytes // 16,
        1,
    ]


def _ldw(base: Reg, word_off: int, *dsts: Reg) -> Words:
    """Local word load at base + 4 * word_off into `dsts` (3 words later)."""
    return [
        OP.ldw(base, word_off, rr=R[0]),
        NOP,
        NOP,
        op0(to(dsts[0], OP), *(to(d, OP) for d in dsts[1:]))[0],
    ]


def _ldhu(base: Reg, half_off: int, dst: Reg) -> Words:
    return [OP.ldhu(base, half_off, rr=R[0]), NOP, NOP, to(dst, OP)]


def _prologue() -> Words:
    w: Words = [li(G[4], 0)]
    w += _ldw(G[4], 0, G[11])
    w += [OP.mov(G[11]) | to(B_PARAM, OP)]
    # Header -> local 0x100 (32-bit words), the whole block -> lane memory (bytes, one per lane).
    w += hand(*_local_block(2, PARAM_HEADER_BYTES), *lane_block(3, PARAM_BLOCK_SIZE))
    w += hand(2 << STREAM_CHANNEL_SHIFT | STREAM_LOAD, B_PARAM, LOCAL_HEADER)
    w += hand(*stream_load(3, B_PARAM, PARAM_VECS))
    w += [wait(), wait()]
    w += [li(G[4], LOCAL_HEADER)]
    w += _ldw(G[4], OFF_MAGIC // 4, G[12])
    w += [li(G[13], MAGIC & 0xFFFF)]
    w += [OP.orhi(G[13], MAGIC >> 16) | to(G[13], OP)]
    w += [OP.xor(G[12], G[13]) | to(G[12], OP)]
    w += [OP.bnz(G[12], "end", rr=R[0]), *SLOTS4]
    w += _ldw(G[4], OFF_SRC // 4, G[14])
    w += _ldw(G[4], OFF_DST // 4, G[15])
    w += _ldw(G[4], OFF_SRC_PITCH // 4, G[16], B_SRC_PITCH)
    w += _ldw(G[4], OFF_DST_PITCH // 4, G[17], B_DST_PITCH)
    w += _ldw(G[4], OFF_STATS // 4, G[18])
    w += _ldw(G[4], OFF_STATS_PITCH // 4, G[19], B_STATS_PITCH)
    w += _ldhu(G[4], 0x04 // 2, G[20])  # grid height
    w += _ldhu(G[4], 0x06 // 2, G_ROW)  # gy0
    w += _ldhu(G[4], 0x08 // 2, G[21])  # gy1
    # rs = max(gy0 - 1, 0); iterations = gy1 - rs + 1; strips to compute = min(gy1, gh - 1) - rs + 1
    w += [OP.sub_imm(G_ROW, 1) | to(G[22], OP)]
    w += [OP.max_imm(G[22], 0) | to(G[22], OP)]
    w += [
        OP.sub(G[21], G[22]) | to(G_ITER, OP)
    ]  # iterations - 1 (the loop runs count + 1 times)
    w += [OP.sub_imm(G[20], 1) | to(G[23], OP)]
    w += [OP.min(G[21], G[23]) | to(G[23], OP)]
    w += [OP.sub(G[23], G[22]) | to(G_ALEFT, OP)]
    w += [OP.add_imm(G_ALEFT, 1) | to(G_ALEFT, OP)]
    # src += rs * 4 * src_pitch; dst += gy0 * 4 * dst_pitch; stats += gy0 * stats_pitch
    w += [OP.mul(G[22], G[16]), to(G[24], OP)]
    w += [OP.shl_imm(G[24], 2) | to(G[24], OP)]
    w += [OP.add(G[14], G[24]) | to(B_SRC, OP)]
    w += [OP.mul(G_ROW, G[17]), to(G[24], OP)]
    w += [OP.shl_imm(G[24], 2) | to(G[24], OP)]
    w += [OP.add(G[15], G[24]) | to(B_DST, OP)]
    w += [OP.mul(G_ROW, G[19]), to(G[24], OP)]
    w += [OP.add(G[18], G[24]) | to(B_STATS, OP)]
    # Strip loop state: phase B waits for rows gy0 - 1 .. gy0 + 1, so it skips gy0 - rs + 1 iterations.
    w += [OP.sub(G_ROW, G[22]) | to(G_BFLAG, OP)]
    w += [
        OP.add_imm(G_BFLAG, 1) | to(G_BFLAG, OP),
        li(A_CUR, BANK0),
        li(A_OTHER, BANK1),
    ]
    w += [li(G[24], BANK1 * 64), OP.mov(G[24]) | to(B_BANK_OFF, OP)]
    w += [li(G[24], (BANK0 ^ BANK1) * 64), OP.mov(G[24]) | to(B_BANK_XOR, OP)]
    w += [li(A_PREV, SLOTS[0]), li(A_ROW, SLOTS[1]), li(A_NEW, SLOTS[2])]
    # Zero vector, slots' Y rows (pads included) and the side-output row buffer.
    w += [li(A_TMP, 0)]
    w += op0(S3.mov_imm(0), to(O[0], S3))
    zero_at = [
        ZERO_VEC,
        *(s + k for s in SLOTS for k in range(7)),
        *(STATS_BUF + k for k in range(16)),
    ]
    w += [X0.store(A_TMP, k=v, o=O[0]) for v in zero_at]
    return w


def _row_phase_tables(base: int, table: list[int]) -> Words:
    """Vectors base + p (p = 0..3): lane k = table[BAYER_4X4[p][k & 3]]."""
    w: Words = [li(A_TMP, 0)]
    w += op(S3.zero(), to(L3[0], S3))
    for p in range(4):
        for c in range(4):
            w += [X0.mov_imm(k=table[BAYER_4X4[p][c]] & 0x7FF) | to(F3[0], X0)]
            w += [S3.ins(L3[0], F3[0], lane=4 * p + c) | to(L3[0], S3)]
    w += const(L3[1], 0)  # blk16 selector: half 0 into both halves
    w += op(S3.blk16(L3[1], L3[0]), to(L3[0], S3))
    w += op0(S3.lane(), to(L1[0], S3))
    w += op0(S1.and_imm(L1[0], 3), to(L1[0], S1))
    for p in range(4):
        w += op(S1.add_imm_us(L1[0], 4 * p), to(L3[2], S1))
        w += op(S3.perm(L3[2], L3[0]), to(O[0], S3))
        w += [X0.store(A_TMP, k=base + p, o=O[0])]
    return w


def _hh_tables() -> Words:
    """Handheld-4: the palette table, lo and gain in every lane."""
    w: Words = [
        li(A_TMP, 0),
        X0.load(A_TMP, k=PARAM_VECS),
        NOP,
        NOP,
        NOP,
        to(L3[0], LOAD),
    ]
    w += const(L3[1], 1)
    w += op(S3.blk16(L3[1], L3[0]), to(L3[0], S3), to(O[0], S3))
    w += [X0.store(A_TMP, k=HH_TABLE, o=O[0])]
    for lane_lo, dst in ((0, L1[0]), (2, L1[1]), (3, L1[2])):
        w += const(L3[2], lane_lo)
        w += op(S3.perm(L3[2], L3[0]), to(dst, S3))
    w += op(S1.shl_imm(L1[2], 8), to(L1[2], S1))
    w += op0(S1.or_(L1[1], L1[2]), to(O[1], S1))
    w += op0(S1.mov(L1[0]), to(O[0], S1))
    w += [X0.store(A_TMP, k=HH_LO, o=O[0]), X0.store(A_TMP, k=HH_GAIN, o=O[1])]
    return w


def _arcade_tables() -> Words:
    """Arcade-32: blk16 halves of the palette planes and the scaled per-entry splats."""
    w: Words = [li(A_TMP, 0)]
    w += const(L3[4], 0)
    w += const(L3[5], 1)
    for comp in range(3):
        w += [X0.load(A_TMP, k=PARAM_VECS + 1 + comp), NOP, NOP, NOP, to(L3[0], LOAD)]
        w += op(S3.blk16(L3[4], L3[0]), to(L3[2 * comp + 6], S3), to(O[0], S3))
        w += op(S3.blk16(L3[5], L3[0]), to(L3[2 * comp + 7], S3), to(O[1], S3))
        w += [
            X0.store(A_TMP, k=PAL_HALVES + 2 * comp, o=O[0]),
            X0.store(A_TMP, k=PAL_HALVES + 2 * comp + 1, o=O[1]),
        ]
    # Splat c: perm(c & 15, half c >> 4), scaled 96 (Y) or 64 (Cb, Cr).
    w += const(L2[0], 96)
    w += [li(A_TMP, SPLATS)]
    for half in range(2):
        w += const(L3[0], 0)
        w += [li(G_INNER, 15)]
        w += [Label(f"splat{half}") | NOP]
        w += op(S3.perm(L3[0], L3[6 + half]), to(L2[1], S3))
        w += op(S3.perm(L3[0], L3[8 + half]), to(L1[1], S3))
        w += op(S3.perm(L3[0], L3[10 + half]), to(L1[2], S3))
        w += op(S2.mul_u(L2[1], L2[0]), to(O[0], S2))
        w += op(S1.shl_imm(L1[1], 6), to(O[1], S1))
        w += op(S1.shl_imm(L1[2], 6), to(O[2], S1))
        w += [
            X0.store(A_TMP, k=0, o=O[0]),
            X0.store(A_TMP, k=32, o=O[1]),
            X0.store(A_TMP, k=64, o=O[2]),
        ]
        w += [S3.mov(L3[0]) | to(L1[0], S3)]
        w += op(S1.add_imm_us(L1[0], 1), to(L3[0], S1))
        w += [X0.add_imm(A_TMP, 1) | to(A_TMP, X0)]
        w += [OP.loop(G_INNER, f"splat{half}", rr=R[0]) | to(G_INNER, OP), *SLOTS4]
    return w


# ---------------------------------------------------------------------------------------------------------
# Phase A: CAD-YC (medians) + grade, 32 cells from A[1..4] -> slot vectors at A[5] + 0 / 6 / 11
# ---------------------------------------------------------------------------------------------------------


def _trimmed(regs: Sequence[Reg], scratch: Sequence[Reg]) -> Words:
    """(sum - min - max + 1) >> 1 of four L1 vectors into scratch[0] (L1); scratch: 4 L1 registers."""
    s, t, u, v = scratch
    a, b, c, d = regs
    w: Words = pipe1(
        [
            (S1.add(a, b), [to(s, S1)]),
            (S1.add(c, d), [to(t, S1)]),
            (S1.min_u(a, b), [to(u, S1)]),
            (S1.min_u(c, d), [to(v, S1)]),
        ]
    )
    w += pipe1(
        [
            (S1.add(s, t), [to(s, S1)]),
            (S1.min_u(u, v), [to(u, S1)]),
            (S1.max_u(a, b), [to(t, S1)]),
            (S1.max_u(c, d), [to(v, S1)]),
        ]
    )
    w += op(S1.max_u(t, v), to(t, S1))
    w += op(S1.sub_us(s, u), to(s, S1))
    w += op(S1.sub_us(s, t), to(s, S1))
    w += op(S1.add_imm_us(s, 1), to(s, S1))
    w += op(S1.shr_imm(s, 1), to(s, S1))
    return w


def _front_end(look: str) -> Words:
    """One group: CAD-YC (+ grade) -> O[0..2] = Y, Cb, Cr, stored to the slot at A[5]."""
    w: Words = reduce_rowpair_quadrants(
        A[1], A[2], L0[0], L0[1], L0[2], L0[3], L0[4], L0[5], L2[0], L2[1], L2[4], L2[5]
    )
    w += [S0.mov(L0[4]) | to(L2[8], S0), S0.mov(L0[5]) | to(L2[9], S0)]
    w += reduce_rowpair_quadrants(
        A[3], A[4], L0[4], L0[5], L0[6], L0[7], L0[8], L0[9], L2[2], L2[3], L2[6], L2[7]
    )
    ymin = (L0[0], L0[1], L0[4], L0[5])
    ymax = (L0[2], L0[3], L0[6], L0[7])
    w += [S2.mov(L2[8]) | to(L0[10], S2), S2.mov(L2[9]) | to(L0[11], S2)]
    ysum = (L0[10], L0[11], L0[8], L0[9])
    # ymed_q = (ysum - ymin - ymax + 1) >> 1 -> L1[4..7]
    w += pipe1([(S0.sub_us(ysum[q], ymin[q]), [to(L0[12 + q], S0)]) for q in range(4)])
    w += pipe1(
        [(S0.sub_us(L0[12 + q], ymax[q]), [to(L0[12 + q], S0)]) for q in range(4)]
    )
    w += pipe1([(S0.add_imm_us(L0[12 + q], 1), [to(L1[4 + q], S0)]) for q in range(4)])
    w += pipe1([(S1.shr_imm(L1[4 + q], 1), [to(L1[4 + q], S1)]) for q in range(4)])
    # y_mean = (sum ysum + 8) >> 4 -> L1[0], L0[8]
    w += pipe1(
        [
            (S0.add(L0[10], L0[11]), [to(L0[12], S0)]),
            (S0.add(L0[8], L0[9]), [to(L0[13], S0)]),
        ]
    )
    w += op(S0.add(L0[12], L0[13]), to(L0[12], S0))
    w += op(S0.add_imm_us(L0[12], 8), to(L1[0], S0))
    w += op(S1.shr_imm(L1[0], 4), to(L1[0], S1), to(L0[8], S1))
    # y_med -> L1[1], L0[9]
    w += _trimmed((L1[4], L1[5], L1[6], L1[7]), (L1[8], L1[9], L1[10], L1[11]))
    w += op0(S1.mov(L1[8]), to(L1[1], S1), to(L0[9], S1))
    # u_med -> L1[2], v_med -> L1[3]
    for qs, dst in (
        ((L2[0], L2[1], L2[2], L2[3]), L1[2]),
        ((L2[4], L2[5], L2[6], L2[7]), L1[3]),
    ):
        w += [S2.mov(qs[q]) | to(L1[4 + q], S2) for q in range(4)]
        w += _trimmed((L1[4], L1[5], L1[6], L1[7]), (L1[8], L1[9], L1[10], L1[11]))
        w += op0(S1.mov(L1[8]), to(dst, S1))
    # Dark scan (first minimal ymin_q): y_min L0[11], u_dark L0[12], v_dark L0[13].
    w += [
        S0.mov(ymin[0]) | to(L0[11], S0),
        S2.mov(L2[0]) | to(L0[12], S2),
        S2.mov(L2[4]) | to(L0[13], S2),
    ]
    for q in range(1, 4):
        w += cmp_mask(S0.cmplt_u(ymin[q], L0[11]), F0[0])
        w += [
            S0.sel(ymin[q], L0[11], F0[0]) | to(L0[11], S0),
            S2.mov(L2[q]) | to(L0[15], S2),
            S0.sel(L0[15], L0[12], F0[0]) | to(L0[12], S0),
            S2.mov(L2[4 + q]) | to(L0[15], S2),
            S0.sel(L0[15], L0[13], F0[0]) | to(L0[13], S0),
        ]
    # Bright scan (first maximal ymax_q): y_max L0[14], u_bright L0[0], v_bright L0[1].
    w += [
        S0.mov(ymax[0]) | to(L0[14], S0),
        S2.mov(L2[0]) | to(L0[0], S2),
        S2.mov(L2[4]) | to(L0[1], S2),
    ]
    for q in range(1, 4):
        w += cmp_mask(S0.cmplt_u(L0[14], ymax[q]), F0[0])
        w += [
            S0.sel(ymax[q], L0[14], F0[0]) | to(L0[14], S0),
            S2.mov(L2[q]) | to(L0[15], S2),
            S0.sel(L0[15], L0[0], F0[0]) | to(L0[0], S0),
            S2.mov(L2[4 + q]) | to(L0[15], S2),
            S0.sel(L0[15], L0[1], F0[0]) | to(L0[1], S0),
        ]
    # contrast -> L0[2], L1[5]; span -> L0[3]; thr_dark -> L0[4]; thr_bright -> L0[5]
    w += op(S0.sub_us(L0[14], L0[11]), to(L0[2], S0), to(L1[5], S0))
    w += op(S1.shr_imm(L1[5], 2), to(L0[3], S1))
    w += op(S0.max_imm_u(L0[3], 6), to(L0[3], S0))
    w += pipe1(
        [
            (S0.sub_us(L0[14], L0[3]), [to(L0[4], S0)]),
            (S0.add_us(L0[11], L0[3]), [to(L0[5], S0)]),
        ]
    )
    # y_dark = y_mean - (((y_mean - y_min) * 184 + 128) >> 8) -> L0[6]
    w += const(L2[10], 184)
    w += const(L2[11], 92)
    w += op(S0.sub_us(L0[8], L0[11]), to(L2[12], S0))
    w += op(S2.mul_u(L2[12], L2[10]), to(L0[15], S2))
    w += op(S0.add_imm_us(L0[15], 128), to(L1[6], S0))
    w += op(S1.shr_imm(L1[6], 8), to(L1[6], S1))
    w += op(S1.sub_us(L1[0], L1[6]), to(L0[6], S1))
    # y_bright = y_mean + (((y_max - y_mean) * 92 + 128) >> 8) -> L0[7]
    w += op(S0.sub_us(L0[14], L0[8]), to(L2[12], S0))
    w += op(S2.mul_u(L2[12], L2[11]), to(L0[15], S2))
    w += op(S0.add_imm_us(L0[15], 128), to(L1[7], S0))
    w += op(S1.shr_imm(L1[7], 8), to(L1[7], S1))
    w += op(S1.add(L1[0], L1[7]), to(L0[7], S1))
    # F0[0] = contrast >= 24, F0[1] = y_mean <= thr_dark, F0[2] = y_mean >= thr_bright
    w += cmp_mask(S0.cmpgt_imm_u(L0[2], 23), F0[0])
    w += cmp_mask(S0.cmpge_u(L0[4], L0[8]), F0[1])
    w += cmp_mask(S0.cmpge_u(L0[8], L0[5]), F0[2])
    w += [S1.mov(L1[2]) | to(L0[10], S1), S1.mov(L1[3]) | to(L0[2], S1)]
    graded = CONFIGS[look].s_curve_q8 != 0
    outs = (L1[0], L1[1], L1[2]) if graded else (O[0], O[1], O[2])
    sel3 = [
        (L0[7], L0[6], L0[9], outs[0]),  # Y: bright, dark, median
        (L0[0], L0[12], L0[10], outs[1]),  # U
        (L0[1], L0[13], L0[2], outs[2]),  # V
    ]
    for bright, dark, med, out in sel3:
        w += [
            S0.sel(bright, med, F0[2]) | to(L0[15], S0),
            S0.sel(dark, L0[15], F0[1]) | to(L0[15], S0),
            S0.sel(L0[15], med, F0[0])
            | to(out, S0)
            | (to(L2[0], S0) if out == L1[0] else NOP),
        ]
    if graded:
        w += _grade(CONFIGS[look])
    w += [
        X0.store(A[5], k=0, o=O[0]),
        X0.store(A[5], k=SLOT_U - SLOT_Y, o=O[1]),
        X0.store(A[5], k=SLOT_V - SLOT_Y, o=O[2]),
    ]
    return w


def _grade(cfg: LookConfig) -> Words:
    """Cubic S-curve on Y (L1[0], L2[0]) and the chroma gain on L1[1], L1[2] -> O[0..2]."""
    w: Words = const(L1[15], 255) + const(L1[14], 128)
    w += op(S1.sub_ss(L1[15], L1[0]), to(L2[3], S1))  # 255 - Y
    w += op(S1.shl_imm(L1[0], 1), to(L1[3], S1))
    w += op(S2.mul_u(L2[0], L2[3]), to(L2[4], S2))  # Y (255 - Y) <= 16256
    w += op(S1.sub_ss(L1[3], L1[15]), to(L2[5], S1))  # 2Y - 255
    w += op(S2.mul(L2[4], L2[5]), to(L0[12], S2_HI))  # m = mulhi
    w += [S0.mov(L0[12]) | to(L2[6], S0)]
    w += op(S2.mul_imm(L2[6], cfg.s_curve_q8), to(L0[3], S2))
    w += op(S0.add_imm_ss(L0[3], 128), to(L1[4], S0))
    w += op(S1.sar_imm(L1[4], 8), to(L1[4], S1))
    w += op(S1.add_ss(L1[0], L1[4]), to(L0[3], S1))
    w += op(S0.clamp0_imm(L0[3], 255), to(O[0], S0))
    for c, out in ((L1[1], O[1]), (L1[2], O[2])):
        w += op(S1.sub_ss(c, L1[14]), to(L2[7], S1))
        w += op(S2.mul_imm(L2[7], cfg.chroma_extra_q8), to(L0[4], S2))
        w += op(S0.add_imm_ss(L0[4], 128), to(L1[5], S0))
        w += op(S1.sar_imm(L1[5], 8), to(L1[5], S1))
        w += op(S1.add_ss(c, L1[5]), to(L0[5], S1))
        w += op(S0.clamp0_imm(L0[5], 254), to(L0[5], S0))
        w += op(S0.max_imm(L0[5], 1), to(out, S0))
    return w


# ---------------------------------------------------------------------------------------------------------
# Phase B: one vector j of grid row n. A[1] = row slot + j, A[2] = prev slot + j, A[3] = new slot + j,
# A[4] = output row + 8 j, A[5] = side-output buffer + j, A[12] = row-phase tables.
# ---------------------------------------------------------------------------------------------------------


def _ink(cfg: LookConfig) -> Words:
    """Inked Y -> L1[0], L0[0] (and L3[13]); un-inked Y in L3[0]; U, V -> L1[1], L1[2], L0[1], L0[2]."""
    w: Words = [
        X0.load(A[1], k=SLOT_Y),
        X0.load(A[1], k=SLOT_Y - 1),
        X0.load(A[1], k=SLOT_Y + 1),
        X0.load(A[2], k=SLOT_Y),
        X0.load(A[3], k=SLOT_Y) | to(L3[0], LOAD),
        X0.load(A[1], k=SLOT_U) | to(L3[1], LOAD),
        X0.load(A[1], k=SLOT_V) | to(L3[2], LOAD),
        to(L0[1], LOAD),
        to(L0[2], LOAD),
        to(L1[1], LOAD),
        to(L1[2], LOAD),
    ]
    w += [
        S3.save_hi(L3[1]) | to(U[0], S3),
        S3.shift(L3[0], U[0], idx=15) | to(L0[3], S3),
    ]
    w += [
        S3.save_lo(L3[2]) | to(U[1], S3),
        S3.shift(L3[0], U[1], idx=1) | to(L0[4], S3),
    ]
    w += [S3.mov(L3[0]) | to(L0[5], S3) | to(L1[0], S3)]
    w += pipe1(
        [
            (S0.max_u(L0[1], L0[2]), [to(L0[1], S0)]),
            (S0.max_u(L0[3], L0[4]), [to(L0[3], S0)]),
        ]
    )
    w += op(S0.max_u(L0[1], L0[3]), to(L0[1], S0))
    w += op(S0.sub_us(L0[1], L0[5]), to(L0[1], S0))
    w += op(S0.sub_imm_us(L0[1], cfg.ink_thresh), to(L2[0], S0))
    w += const(L2[1], cfg.ink_q8)
    w += op(S2.mul_u(L2[0], L2[1]), to(L1[3], S2))
    w += op(S1.shr_imm(L1[3], 8), to(L1[3], S1))
    w += op(S1.sub_us(L1[0], L1[3]), to(L1[0], S1), to(L0[0], S1), to(L3[13], S1))
    w += [S1.mov(L1[1]) | to(L0[1], S1), S1.mov(L1[2]) | to(L0[2], S1)]
    return w


def _quant_handheld() -> Words:
    """Inked Y (L1[0]) -> palette Y, Cb, Cr in L3[0..2]; the inked Y to the side output."""
    w: Words = [
        S3.mov(L3[13]) | to(O[3], S3),
        X0.load(A[12], k=0),
        X0.load(A[15], k=HH_LO),
        X0.load(A[15], k=HH_GAIN),
        X0.load(A[15], k=HH_TABLE),
        X0.store(A[5], k=0, o=O[3]) | to(L0[6], LOAD),  # dither
        to(L1[4], LOAD),  # lo
        to(L2[2], LOAD),  # gain
        to(L3[4], LOAD),  # palette table
    ]
    w += op(S1.sub_us(L1[0], L1[4]), to(L1[5], S1))
    w += op(S1.shl_imm(L1[5], 6), to(L2[3], S1))
    w += op(S2.mul_u(L2[3], L2[2]), to(L0[5], S2_HI))
    w += op(S0.min_imm_u(L0[5], 255), to(L0[5], S0))
    w += op(S0.add_ss(L0[5], L0[6]), to(L0[5], S0))
    w += op(S0.clamp0_imm(L0[5], 255), to(L1[5], S0))
    w += op(S1.shr_imm(L1[5], 6), to(L1[5], S1))
    w += pipe1(
        [(S1.add_imm_us(L1[5], 4 * (k + 1)), [to(L3[5 + k], S1)]) for k in range(3)]
    )
    w += pipe1([(S3.perm(L3[5 + k], L3[4]), [to(L3[k], S3)]) for k in range(3)])
    return w


def _posterize(x: Reg, out: Reg) -> Words:
    """LEVELS24[round(23 x' / 255)] of x' = clamp(clamp(x, 0, 255) + dither, 0, 255); x in L0, dither L0[6]."""
    w: Words = op(S0.clamp0_imm(x, 255), to(x, S0))
    w += op(S0.add_ss(x, L0[6]), to(x, S0))
    w += op(S0.clamp0_imm(x, 255), to(L2[0], S0))
    w += op(S2.mul_imm(L2[0], 23), to(L0[15], S2))
    w += op(S0.add_imm_us(L0[15], 127), to(L1[13], S0))
    w += op(S1.shr_imm(L1[13], 8), to(L1[14], S1))
    w += op(S1.add(L1[13], L1[14]), to(L1[13], S1))
    w += op(S1.add_imm_us(L1[13], 1), to(L1[13], S1))
    w += op(S1.shr_imm(L1[13], 8), to(L1[13], S1))  # k = 0..23
    w += op(S1.shl_imm(L1[13], 8), to(L1[14], S1))
    w += op(S1.sub_ss(L1[14], L1[13]), to(L2[1], S1))  # 255 k
    w += op(
        S2.mul_u(L2[1], L2[12]), to(out[1], S2_HI), to(L0[13], S2_HI)
    )  # (255 k) // 23 == LEVELS24[k]
    w += [S0.mov(L0[13]) | to(out[0], S0)]
    return w


def _quant_crisp() -> Words:
    """Inked Y, U, V (L1[0..2]) -> RGB, dithered 24-level posterize, back to YCbCr in L3[0..2]."""
    w: Words = [X0.load(A[12], k=0), NOP, NOP, NOP, to(L0[6], LOAD)]
    w += (
        const(L1[14], 128) + const(L2[10], 91) + const(L2[11], 99) + const(L2[12], 2850)
    )
    w += (
        const(L2[13], 77) + const(L2[14], 150) + const(L2[15], -85) + const(L2[9], -107)
    )
    w += op(S1.sub_ss(L1[1], L1[14]), to(L2[0], S1), to(L1[4], S1))  # du
    w += op(S1.sub_ss(L1[2], L1[14]), to(L2[1], S1), to(L1[3], S1))  # dv
    w += op(S2.mul_imm(L2[1], 51), to(L0[3], S2))
    w += op(S2.mul_imm(L2[0], 44), to(L1[5], S2))
    w += op(S2.mul(L2[1], L2[10]), to(L1[6], S2))
    w += op(S2.mul(L2[0], L2[11]), to(L0[4], S2))
    # R = Y + dv + ((51 dv + 64) >> 7)
    w += op(S0.add_imm_ss(L0[3], 64), to(L1[7], S0))
    w += op(S1.sar_imm(L1[7], 7), to(L1[7], S1))
    w += op(S1.add_ss(L1[0], L1[3]), to(L1[8], S1))
    w += op(S1.add_ss(L1[8], L1[7]), to(L0[5], S1))
    # G = Y - ((44 du + 91 dv + 64) >> 7)
    w += op(S1.add(L1[5], L1[6]), to(L0[7], S1))
    w += op(S0.add_imm_ss(L0[7], 64), to(L1[9], S0))
    w += op(S1.sar_imm(L1[9], 7), to(L1[9], S1))
    w += op(S1.sub_ss(L1[0], L1[9]), to(L0[8], S1))
    # B = Y + du + ((99 du + 64) >> 7)
    w += op(S0.add_imm_ss(L0[4], 64), to(L1[10], S0))
    w += op(S1.sar_imm(L1[10], 7), to(L1[10], S1))
    w += op(S1.add_ss(L1[0], L1[4]), to(L1[11], S1))
    w += op(S1.add_ss(L1[11], L1[10]), to(L0[9], S1))
    # Posterized R, G, B -> L2[3..5] and L1[3..5]
    for x, k in ((L0[5], 0), (L0[8], 1), (L0[9], 2)):
        w += _posterize(x, (L2[3 + k], L1[3 + k]))
    r2, g2, b2 = L2[3], L2[4], L2[5]
    r1, b1 = L1[3], L1[5]
    # Y = (77 R + 150 G + 29 B + 128) >> 8 (u16)
    w += op(S2.mul_u(r2, L2[13]), to(L1[6], S2))
    w += op(S2.mul_u(g2, L2[14]), to(L1[7], S2))
    w += op(S2.mul_imm(b2, 29), to(L1[8], S2))
    w += op(S1.add(L1[6], L1[7]), to(L1[6], S1))
    w += op(S1.add(L1[6], L1[8]), to(L0[10], S1))
    w += op(S0.add_imm_us(L0[10], 128), to(L1[6], S0))
    w += op(S1.shr_imm(L1[6], 8), to(L3[0], S1))
    # Cb = ((-43 R - 85 G + 128 B) >> 1 + 64) >> 7 + 128, Cr likewise; (x + 128) >> 8 without the s16 overflow
    w += op(S2.mul_imm(r2, -43), to(L1[6], S2))
    w += op(S2.mul(g2, L2[15]), to(L1[7], S2))
    w += op(S1.shl_imm(b1, 7), to(L1[8], S1))
    w += op(S2.mul(g2, L2[9]), to(L1[9], S2))
    w += op(S2.mul_imm(b2, -21), to(L1[10], S2))
    w += op(S1.shl_imm(r1, 7), to(L1[11], S1))
    for terms, out in (
        ((L1[6], L1[7], L1[8]), L3[1]),
        ((L1[11], L1[9], L1[10]), L3[2]),
    ):
        a, b, c = terms
        w += op(S1.add(a, b), to(a, S1))
        w += op(S1.add(a, c), to(a, S1))
        w += op(S1.sar_imm(a, 1), to(L0[11], S1))
        w += op(S0.add_imm_ss(L0[11], 64), to(L1[12], S0))
        w += op(S1.sar_imm(L1[12], 7), to(L0[11], S1))
        w += op(S0.add_imm_ss(L0[11], 128), to(L0[11], S0))
        w += op(S0.clamp0_imm(L0[11], 254), to(L0[11], S0))
        w += op(S0.max_imm(L0[11], 1), to(out, S0))
    return w


def _search_pattern(c: int) -> list[tuple[int, Part | Bundle]]:
    """Packed-key scan step c: key = 96|dY| + 64(|dCb| + |dCr|) + c; K1 = min(K1, key), K2 = min(K2, max(K1, key)).

    The key orders by the pair distance d = key >> 5 and then by index, so the two minima are exactly the
    reference's strict-< scan (lowest index on ties). Period 6 words, every unit at distinct residues; the
    loads two words apart, as the verified load chain (2,) * 31.
    """
    return [
        (0, X0.load(A[15], k=SPLATS + c)),
        (2, X0.load(A[15], k=SPLATS + 32 + c)),
        (4, X0.load(A[15], k=SPLATS + 64 + c) | to(L0[10], LOAD)),
        (5, S0.abd_ss(L0[3], L0[10])),
        (6, to(L0[11], LOAD) | to(L1[13], S0)),
        (7, S0.abd_ss(L0[4], L0[11])),
        (8, to(L0[12], LOAD) | to(L1[14], S0)),
        (9, S0.abd_ss(L0[5], L0[12]) | S1.add(L1[13], L1[14])),
        (10, to(L1[15], S0) | to(L1[10], S1)),
        (11, S1.add(L1[10], L1[15])),
        (12, to(L1[10], S1)),
        (13, S1.add_imm_us(L1[10], c)),
        (14, to(L1[11], S1)),
        (16, S1.max_u(L1[3], L1[11])),
        (17, to(L1[12], S1)),
        (18, S1.min_u(L1[3], L1[11])),
        (19, to(L1[3], S1)),
        (20, S1.min_u(L1[4], L1[12])),
        (21, to(L1[4], S1)),
    ]


def _search_start(c: int) -> int:
    """Blocks of 10 steps, one idle period between blocks: a load chain stays within 30 loads."""
    return SEARCH_PERIOD * (c + c // 10)


SEARCH_PERIOD = 6


def _lookup32(idx: Reg, idx_m16: Reg, lo: Reg, hi: Reg, outs: Sequence[Reg]) -> Words:
    """32-entry table lookup: perm(idx, lo half) | perm(idx - 16, hi half) -> outs (L0 / L1 registers)."""
    w: Words = pipe1(
        [(S3.perm(idx, lo), [to(L1[13], S3)]), (S3.perm(idx_m16, hi), [to(L1[14], S3)])]
    )
    w += op0(S1.or_(L1[13], L1[14]), *(to(o, S1) for o in outs))
    return w


def _quant_arcade() -> Words:
    """Inked Y, U, V -> the pair-distance Bayer palette entry in L3[0..2]; un-inked Y, U, V to the side output."""
    w: Words = [
        S3.mov(L3[0]) | to(O[3], S3),
        S1.mov(L1[1]) | to(O[4], S1),
        S1.mov(L1[2]) | to(O[5], S1),
    ]
    w += [
        X0.store(A[5], k=0, o=O[3]),
        X0.store(A[5], k=GROUPS, o=O[4]),
        X0.store(A[5], k=2 * GROUPS, o=O[5]),
    ]
    w += const(L2[0], 96)
    w += [S1.mov(L1[0]) | to(L2[1], S1)]
    w += op(S2.mul_u(L2[1], L2[0]), to(L0[3], S2))
    w += pipe1(
        [
            (S1.shl_imm(L1[1], 6), [to(L0[4], S1)]),
            (S1.shl_imm(L1[2], 6), [to(L0[5], S1)]),
        ]
    )
    w += const(L1[3], -1) + const(L1[4], -1)
    w += overlay([(_search_start(c), _search_pattern(c)) for c in range(32)])
    # i1, i2 (L1[5], L1[6], L3[3], L3[4]), i - 16 (L3[5], L3[6]), d1, d2 (L0[6], L1[0]; L0[7], L1[1])
    w += [
        S1.and_imm(L1[3], 31) | to(L1[5], S1) | to(L3[3], S1),
        S1.and_imm(L1[4], 31) | to(L1[6], S1) | to(L3[4], S1),
    ]
    w += pipe1(
        [
            (S1.shr_imm(L1[3], 5), [to(L0[6], S1), to(L1[0], S1)]),
            (S1.shr_imm(L1[4], 5), [to(L0[7], S1), to(L1[1], S1)]),
            (S1.sub_imm_ss(L1[5], 16), [to(L3[5], S1)]),
            (S1.sub_imm_ss(L1[6], 16), [to(L3[6], S1)]),
        ]
    )
    w += overlay(
        [
            (k, [(0, X0.load(A[15], k=PAL_HALVES + k)), (4, to(L3[7 + k], LOAD))])
            for k in range(6)
        ]
    )
    c1 = (L0[8], L0[9], L0[10]), (L1[7], L1[8], L1[9])
    c2 = (L0[11], L0[12], L0[13]), (L1[10], L1[11], L1[12])
    for comp in range(3):
        lo, hi = L3[7 + 2 * comp], L3[8 + 2 * comp]
        w += _lookup32(L3[3], L3[5], lo, hi, (c1[0][comp], c1[1][comp]))
        w += _lookup32(L3[4], L3[6], lo, hi, (c2[0][comp], c2[1][comp]))
    # hue: |dCb| + |dCr| <= 46 and |dY| <= 96 between c1 and c2 -> lane mask L1[15]
    w += pipe1(
        [
            (S0.abd_ss(c1[0][1], c2[0][1]), [to(L1[13], S0)]),
            (S0.abd_ss(c1[0][2], c2[0][2]), [to(L1[14], S0)]),
            (S0.abd_ss(c1[0][0], c2[0][0]), [to(L0[15], S0)]),
        ]
    )
    w += op(S1.add(L1[13], L1[14]), to(L0[14], S1))
    w += pipe1(
        [
            (S0.sub_imm_ss(L0[14], 47), [to(L2[2], S0)]),
            (S0.sub_imm_ss(L0[15], 97), [to(L2[3], S0)]),
        ]
    )
    w += [S2.ltz(L2[2]) | to(L1[13], S2), S2.ltz(L2[3]) | to(L1[14], S2)]
    w += op0(S1.and_(L1[13], L1[14]), to(L1[15], S1))
    # mid = (c1 + c2 + 1) >> 1 -> L0[3..5]; bracket: d(p, mid) < d1
    for comp in range(3):
        w += op(S1.add(c1[1][comp], c2[1][comp]), to(L1[13], S1))
        w += op(S1.add_imm_us(L1[13], 1), to(L1[13], S1))
        w += op(S1.shr_imm(L1[13], 1), to(L0[3 + comp], S1))
    w += pipe1(
        [
            (S0.abd_ss(L0[0], L0[3]), [to(L1[13], S0)]),
            (S0.abd_ss(L0[1], L0[4]), [to(L1[14], S0)]),
            (S0.abd_ss(L0[2], L0[5]), [to(L1[5], S0)]),
        ]
    )
    w += pipe1(
        [
            (S1.add(L1[14], L1[5]), [to(L1[14], S1)]),
            (S1.shl_imm(L1[13], 1), [to(L1[6], S1)]),
        ]
    )
    w += pipe1(
        [
            (S1.shl_imm(L1[14], 1), [to(L1[14], S1)]),
            (S1.add(L1[13], L1[6]), [to(L1[13], S1)]),
        ]
    )
    w += op(S1.add(L1[13], L1[14]), to(L1[13], S1))
    w += op(S1.sub_ss(L1[13], L1[0]), to(L2[4], S1))
    w += op0(S2.ltz(L2[4]), to(L1[14], S2))
    w += op0(S1.and_(L1[15], L1[14]), to(L1[15], S1))
    # bayer: min(d1, 1008) (77 - t) > min(d2, 1008) t, masked by hue & bracket
    w += [
        X0.load(A[12], k=0),
        X0.load(A[12], k=TABLE2 - TABLE1),
        NOP,
        NOP,
        to(L2[7], LOAD),
        to(L2[8], LOAD),
    ]
    w += pipe1(
        [
            (S0.min_imm_u(L0[6], 1008), [to(L2[5], S0)]),
            (S0.min_imm_u(L0[7], 1008), [to(L2[6], S0)]),
        ]
    )
    w += pipe1(
        [
            (S2.mul_u(L2[5], L2[8]), [to(L1[13], S2)]),
            (S2.mul_u(L2[6], L2[7]), [to(L0[14], S2)]),
        ]
    )
    w += op0(S1.and_(L1[13], L1[15]), to(L0[15], S1))
    w += cmp_mask(S0.cmplt_u(L0[14], L0[15]), F0[0])
    w += [S0.sel(c2[0][k], c1[0][k], F0[0]) | to(L3[k], S0) for k in range(3)]
    return w


QUANTIZERS = {
    "handheld4": _quant_handheld,
    "crisp": _quant_crisp,
    "arcade32": _quant_arcade,
}


def _phase_b(look: str) -> Words:
    cfg = CONFIGS[look]
    w: Words = [
        OP.and_imm(G_ROW, 3) | to(G[24], OP),
        OP.add_imm(G[24], TABLE1) | to(A[12], OP),
        li(A[15], 0),
        X0.add_imm(A_ROW, 0) | to(A[1], X0),
        X0.add_imm(A_PREV, 0) | to(A[2], X0),
        X0.add_imm(A_NEW, 0) | to(A[3], X0),
        li(A[4], OUT_ROW),
        li(A[5], STATS_BUF),
        li(G_INNER, GROUPS - 1),
        Label("b_top") | NOP,
    ]
    w += _ink(cfg)
    w += QUANTIZERS[look]()
    w += upscale_4x_yuyv_store(A[4])
    w += [
        X0.add_imm(r, n) | to(r, X0)
        for r, n in ((A[1], 1), (A[2], 1), (A[3], 1), (A[4], 8), (A[5], 1))
    ]
    w += [OP.loop(G_INNER, "b_top", rr=R[0]) | to(G_INNER, OP), *SLOTS4]
    return w


# ---------------------------------------------------------------------------------------------------------
# The kernel
# ---------------------------------------------------------------------------------------------------------


def _tables(look: str) -> Words:
    if look == "handheld4":
        return _row_phase_tables(TABLE1, list(DITHER_HANDHELD)) + _hh_tables()
    if look == "crisp":
        return _row_phase_tables(TABLE1, list(DITHER_CRISP))
    t = [min(4 * (2 * b + 3), 40) for b in range(16)]
    return (
        _row_phase_tables(TABLE1, t)
        + _row_phase_tables(TABLE2, [77 - x for x in t])
        + _arcade_tables()
    )


def kernel_body(look: str) -> Words:
    """The kernel body (assembled at origin 10)."""
    stats = look != "crisp"
    w: Words = _prologue() + _tables(look)
    w += hand(*lane_block(0, ROW_BYTES), *lane_block(1, ROW_BYTES))
    if stats:
        w += hand(*lane_block(2, STATS_ROW_BYTES))
    # The first strip's rows into bank 0.
    w += [li(G[24], BANK0 * 64), OP.mov(G[24]) | to(B_TMP, OP)]
    for _ in range(4):
        w += hand(STREAM_LOAD, B_SRC, B_TMP)
        w += [
            X1.add(B_SRC, B_SRC_PITCH) | to(B_SRC, X1),
            b_add(B_TMP, B_TMP, ROW_VECS * 64),
        ]
    w += [wait()] * 4

    w += [Label("iter") | NOP]
    # Phase A: strip s, or a zero row past the frame's bottom.
    w += [OP.bz(G_ALEFT, "zero_row", rr=R[0]), *SLOTS4]
    w += [OP.sub_imm(G_ALEFT, 1) | to(G_ALEFT, OP), li(G_PRE, 0)]
    w += [OP.bz(G_ALEFT, "no_prefetch", rr=R[0]), *SLOTS4]
    w += [li(G_PRE, 1), b_add(B_TMP, B_BANK_OFF, 0)]
    for _ in range(4):
        w += hand(STREAM_LOAD, B_SRC, B_TMP)
        w += [
            X1.add(B_SRC, B_SRC_PITCH) | to(B_SRC, X1),
            b_add(B_TMP, B_TMP, ROW_VECS * 64),
        ]
    w += [Label("no_prefetch") | NOP]
    w += [X0.add_imm(A_CUR, r * ROW_VECS) | to(A[1 + r], X0) for r in range(4)]
    w += [X0.add_imm(A_NEW, SLOT_Y) | to(A[5], X0), li(G_INNER, GROUPS - 1)]
    w += [Label("a_top") | NOP]
    w += _front_end(look)
    w += [X0.add_imm(r, 8) | to(r, X0) for r in (A[1], A[2], A[3], A[4])]
    w += [X0.add_imm(A[5], 1) | to(A[5], X0)]
    w += [OP.loop(G_INNER, "a_top", rr=R[0]) | to(G_INNER, OP), *SLOTS4]
    w += [OP.bz(G_PRE, "a_done", rr=R[0]), *SLOTS4]
    w += [wait()] * 4
    w += [
        Label("a_done") | X0.mov(A_CUR) | to(A_TMP, X0),
        X0.mov(A_OTHER) | to(A_CUR, X0),
    ]
    w += [
        X0.mov(A_TMP) | to(A_OTHER, X0),
        X1.xor(B_BANK_OFF, B_BANK_XOR) | to(B_BANK_OFF, X1),
    ]
    w += [OP.jump("phase_b", rr=R[0]), *SLOTS4]
    w += [
        Label("zero_row") | li(A_TMP, 0),
        X0.load(A_TMP, k=ZERO_VEC),
        NOP,
        NOP,
        NOP,
        to(O[0], LOAD),
    ]
    w += [X0.store(A_NEW, k=SLOT_Y + k, o=O[0]) for k in range(GROUPS)]

    # Phase B: grid row s - 1 (not in the first iteration).
    w += [Label("phase_b") | NOP, OP.bnz(G_BFLAG, "skip_b", rr=R[0]), *SLOTS4]
    w += _phase_b(look)
    w += [li(G[24], OUT_ROW * 64), OP.mov(G[24]) | to(B_TMP, OP)]
    for _ in range(4):
        w += hand(1 << STREAM_CHANNEL_SHIFT | 6, B_TMP, B_DST)
        w += [X1.add(B_DST, B_DST_PITCH) | to(B_DST, X1)]
    if stats:
        w += [li(G[24], STATS_BUF * 64), OP.mov(G[24]) | to(B_TMP, OP)]
        w += hand(2 << STREAM_CHANNEL_SHIFT | 6, B_TMP, B_STATS)
        w += [X1.add(B_STATS, B_STATS_PITCH) | to(B_STATS, X1)]
    w += [wait()] * (5 if stats else 4)
    w += [OP.add_imm(G_ROW, 1) | to(G_ROW, OP), OP.jump("rotate", rr=R[0]), *SLOTS4]
    w += [Label("skip_b") | OP.sub_imm(G_BFLAG, 1) | to(G_BFLAG, OP)]
    w += [Label("rotate") | NOP]
    w += [X0.mov(A_PREV) | to(A_TMP, X0), X0.mov(A_ROW) | to(A_PREV, X0)]
    w += [X0.mov(A_NEW) | to(A_ROW, X0), X0.mov(A_TMP) | to(A_NEW, X0)]
    w += [OP.loop(G_ITER, "iter", rr=R[0]) | to(G_ITER, OP), *SLOTS4]
    w += [Label("end") | NOP]
    return w


def build_kernel(look: str) -> Program:
    """The body at origin 10 (words 10..), without the frame and the SDK's tail."""
    return assemble(kernel_body(look), origin=ORIGIN)

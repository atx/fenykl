"""The still-capture kernels of the pixel-art Picture Modes, checked bit-exact on the strict emulator
against the integer reference's pre-decimation and expansion:

- `decimate`: the developed 4608x3456 YUYV still (pitch 9216) box-averaged by widths 7,7,7,7,8
  in both axes to the 640x480 YUYV 4x image (pitch 1280);
- `expand`: the look's 640x480 output back to 4608x3456, written over the still.

Camera ABI (plugin DSP runtime, docs/dsp.md 2-3): the body is assembled at word 10 behind the
firmware's ten frame words and followed by the SDK's halt and four idle words. At start local
memory word 0x000 holds the parameter block's DRAM address. The kernel streams the 256-byte block
(`PARAM_BYTES`) to local 0x100 and reads it with `ldw`:

| offset | field |
|---|---|
| 0x00 | magic (`DECIMATE_MAGIC` / `EXPAND_MAGIC`); the kernel halts at once on a mismatch |
| 0x04 | src: DRAM address of the job's first source row |
| 0x08 | dst: DRAM address of the job's first destination row |
| 0x0C | src row pitch, bytes |
| 0x10 | dst row pitch, bytes |
| 0x14 | groups: 36 still rows <-> 5 rows of the 4x image per group |
| 0x18 | tbl: DRAM address of the kernel's constant table (`*_table()`, packed beside the words) |
| 0x1C | src_last: DRAM address of the job's last source row (expand's prefetch clamp; 0 for decimate) |
| 0x20..0xFF | 0 |

A job covers whole groups, so every job starts at pattern phase 0.
"""

import struct
from collections.abc import Callable, Sequence
from dataclasses import dataclass
from itertools import accumulate, pairwise

from fenykl.dsp import (
    F0,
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
    S2_HI,
    S3,
    X0,
    X1,
    A,
    B,
    Bundle,
    G,
    Label,
    O,
    Part,
    Program,
    R,
    Reg,
    U,
    assemble,
    hand,
    lane_block,
    li,
    to,
    wait,
)
from fenykl.dsp.fields import VECTOR_BYTES
from fenykl.dsp.sched import op, schedule

from .looks import STILL_PATTERN, div_magic
from .lv import ORIGIN

PATTERN = STILL_PATTERN
STILL_W, STILL_H = 4608, 3456
DEC_W, DEC_H = 640, 480
STILL_PITCH, DEC_PITCH = STILL_W * 2, DEC_W * 2
GROUP_ROWS = sum(PATTERN)  # 36 still rows per group
GROUP_DEC_ROWS = len(PATTERN)  # 5 4x-image rows per group
GROUPS = DEC_H // GROUP_DEC_ROWS  # 96

PARAM_BYTES = 256
PARAM_LOCAL = 0x100
DECIMATE_MAGIC = 0x31445850  # "PXD1"
EXPAND_MAGIC = 0x31455850  # "PXE1"

# Stream channels
CH_IN, CH_OUT, CH_TBL, CH_PARAM = 0, 1, 2, 3
KEY_LOAD, KEY_STORE = 0, 6

# Registers shared by both kernels
G_ZERO = G[1]
G_ROWS = G[2]
G_SRC = G[10]
G_SRC_LAST = G[11]
G_SRC_PITCH = G[12]
G_T = G[13]
G_MAGIC = G[14]
G_K = G[15]
B_PARAM = B[1]
B_DST = B[4]
B_DST_PITCH = B[5]
B_TBL = B[10]
B_KEY_IN = B[12]
B_KEY_OUT = B[11]
B_PREFETCH = B[3]


def _ldw(dst: Reg, offset: int) -> list[Bundle | Part]:
    """dst := local word at `offset` (op 0x1a; its datum on the ALU bus three words on)."""
    return [OP.ldw(G_ZERO, offset // 4), NOP, NOP, to(dst, OP)]


def _li32(dst: Reg, value: int) -> list[Bundle | Part]:
    """A 32-bit constant into any scalar register: built in G_T (li, and the high half by orhi
    where it is not the sign extension), then moved."""
    if -0x8000 <= value < 0x8000:
        return [li(dst, value)]
    lo, hi = value & 0xFFFF, value >> 16 & 0xFFFF
    words: list[Bundle | Part] = [li(G_T, lo - 0x10000 if lo & 0x8000 else lo)]
    if lo & 0x8000:
        words.append(OP.shl_imm(G_T, 16) | to(G_T, OP))
        words.append(OP.shr_imm(G_T, 16) | to(G_T, OP))
    if hi:
        words.append(OP.orhi(G_T, hi) | to(G_T, OP))
    words.append(OP.mov(G_T) | to(dst, OP))
    return words


def _block16(channel: int, nvec: int) -> list[int]:
    """Channel registers for one row of `nvec` vectors of 16-bit elements (r5 0x08)."""
    return [0x20 | channel << 6, 1, 0, 0x20, nvec, 0, 0x08, nvec * 4, 1]


def _local_block(channel: int, nbytes: int) -> list[int]:
    """Channel registers for one row of `nbytes` bytes into local memory, four per word."""
    return [0x20 | channel << 6, 2, 0, 4, nbytes // 4, 0, 0x10, nbytes // 16, 1]


def _prologue(magic: int, end: str) -> list[Bundle | Part]:
    """Read the request and the parameter block, check the magic; registers per the table above."""
    w: list[Bundle | Part] = [li(G_ZERO, 0)]
    w += _ldw(B_PARAM, 0x000)
    w += hand(
        *_local_block(CH_PARAM, PARAM_BYTES),
        CH_PARAM << 6 | KEY_LOAD,
        B_PARAM,
        PARAM_LOCAL,
    )
    w.append(wait())
    for dst, off in (
        (G_MAGIC, 0x00),
        (G_SRC, 0x04),
        (B_DST, 0x08),
        (G_SRC_PITCH, 0x0C),
        (B_DST_PITCH, 0x10),
        (G_ROWS, 0x14),
        (B_TBL, 0x18),
        (G_SRC_LAST, 0x1C),
    ):
        w += _ldw(dst, PARAM_LOCAL + off)
    w += _li32(G_K, magic)
    w += [
        OP.cmpne(G_MAGIC, G_K) | to(G_T, OP),
        OP.bnz(G_T, end, rr=R[0]),
        *[NOP] * 4,
        li(B_KEY_IN, CH_IN << 6 | KEY_LOAD),
        li(B_KEY_OUT, CH_OUT << 6 | KEY_STORE),
    ]
    return w


def _loop(counter: Reg, label: str) -> list[Bundle | Part]:
    """The loop end: back to `label` while counter > 0 before its decrement."""
    return [OP.loop(counter, label, rr=R[0]) | to(counter, OP), *[NOP] * 4]


def _wait_loop(counter: Reg, label: str) -> list[Bundle | Part]:
    """counter + 1 waits."""
    return [Label(label) | wait(), *_loop(counter, label)]


# ---------------------------------------------------------------------------------------------------------
# Expand
# ---------------------------------------------------------------------------------------------------------

EXP_PERIOD_OUT = 36  # output vectors per period (576 px)
EXP_PERIOD_DEC = 5  # 4x-image vectors per period (80 px)
EXP_PERIODS = STILL_PITCH // 32 // EXP_PERIOD_OUT  # 8 per row
EXP_TBL, EXP_DEC0, EXP_DEC1, EXP_OUT0, EXP_OUT1 = 0x000, 0x080, 0x0A8, 0x0D0, 0x1F0
"""Lane-memory vectors: the table, two 4x-image rows, two still rows."""


@dataclass(frozen=True)
class Gather:
    """One perm of a gather: source vector `src` of the period (halves swapped or not), indices
    at table vector `table`."""

    src: int
    swapped: bool
    table: int


def _widths(n: int) -> list[int]:
    """The box widths of n boxes (`PATTERN`, repeating)."""
    return [PATTERN[i % len(PATTERN)] for i in range(n)]


def _expand_sources(ow: int = STILL_W) -> list[int]:
    """For each output byte of one row: the 4x-image byte it copies (`expand_pattern`)."""
    n_dec = ow * len(PATTERN) // sum(PATTERN)
    box = [
        b for b, w in enumerate(_widths(n_dec)) for _ in range(w)
    ]  # box of each output px
    src = []
    for j in box[0::2]:  # per output pair
        src += [2 * j, 4 * (j >> 1) + 1, 2 * j, 4 * (j >> 1) + 3]
    return src


def _gathers(
    src_bytes: list[int], period_out: int, period_src: int
) -> tuple[list[list[Gather]], list[list[int]]]:
    """Group each output vector's lanes of one period by (source vector, halves swapped) into perms.

    Returns per output vector its gathers and the table vectors (16: lane takes 0)."""
    tables: list[list[int]] = []
    per_out: list[list[Gather]] = []
    for o in range(period_out):
        groups: dict[tuple[int, bool], list[int]] = {}
        for lane in range(32):
            sv, sl = divmod(src_bytes[32 * o + lane], 32)
            assert 0 <= sv < period_src
            idx = groups.setdefault((sv, (sl >> 4) != (lane >> 4)), [16] * 32)
            idx[lane] = sl & 15
        gs = []
        for (sv, sw), idx in sorted(groups.items()):
            gs.append(Gather(sv, sw, len(tables)))
            tables.append(idx)
        per_out.append(gs)
    return per_out, tables


SWAP = [1] + [0] * 31
"""The halves-swap selector, vector 0 of both tables."""


def _u16(table: list[list[int]]) -> bytes:
    assert all(0 <= v < 0x10000 for vec in table for v in vec)
    return b"".join(struct.pack("<32H", *vec) for vec in table)


def expand_plan() -> tuple[list[list[Gather]], list[list[int]]]:
    """Gathers of one 36-vector period and the 16-bit table: vector 0 the halves-swap selector."""
    src = _expand_sources()[: EXP_PERIOD_OUT * 32]
    per_out, tables = _gathers(src, EXP_PERIOD_OUT, EXP_PERIOD_DEC)
    per_out = [[Gather(g.src, g.swapped, g.table + 1) for g in gs] for gs in per_out]
    return per_out, [SWAP, *tables]


def expand_table() -> bytes:
    return _u16(expand_plan()[1])


A_DEC, A_OUT, A_TBL, A_OUT_SUM, A_DEC_SUM, A_OUT_BASE, A_DEC_BASE = (
    A[1],
    A[2],
    A[3],
    A[4],
    A[5],
    A[6],
    A[7],
)
B_OUT_OFF, B_OUT_SUM, B_DEC_OFF, B_DEC_SUM = B[6], B[7], B[8], B[9]
G_PHASE, G_N2, G_N1, G_N, G_W, G_S, G_M = G[3], G[4], G[5], G[6], G[7], G[8], G[9]


def _expand_period(per_out: list[list[Gather]]) -> list:
    """Ops of one period: 5 4x-image vectors in, 36 still vectors out, then the bases advance."""
    items: list = []
    swap = L3[15]
    for s in range(EXP_PERIOD_DEC):
        items.append(op(X0.load(A_DEC, k=s), (L3[s], LOAD), region="dec"))
    for s in range(EXP_PERIOD_DEC):
        items.append(op(S3.blk16(swap, L3[s]), (L3[5 + s], S3)))
    idx_regs = [L3[10], L3[11], L3[12], L3[13], L3[14]]
    acc_regs = [L0[i] for i in range(16)]
    n_idx = n_acc = 0
    for o, gs in enumerate(per_out):
        outs = []
        for g in gs:
            idx = idx_regs[n_idx % len(idx_regs)]
            n_idx += 1
            items.append(op(X0.load(A_TBL, k=g.table), (idx, LOAD), region="tbl"))
            src = L3[5 + g.src] if g.swapped else L3[g.src]
            if len(gs) == 1:
                dst = O[o % 8]
            else:
                dst = acc_regs[n_acc % 16]
                n_acc += 1
            items.append(op(S3.perm(idx, src), (dst, S3)))
            outs.append(dst)
        while len(outs) > 1:
            a, b = outs.pop(0), outs.pop(0)
            if outs:
                dst = acc_regs[n_acc % 16]
                n_acc += 1
            else:
                dst = O[o % 8]
            items.append(op(S0.add(a, b), (dst, S0)))
            outs.append(dst)
        items.append(op(X0.store(A_OUT, k=o, o=outs[0]), region="out"))
    items.append(op(X0.add_imm(A_DEC, EXP_PERIOD_DEC), (A_DEC, X0)))
    items.append(op(X0.add_imm(A_OUT, EXP_PERIOD_OUT), (A_OUT, X0)))
    return items


def build_expand_body() -> list[Bundle | Part]:
    per_out, table = expand_plan()
    n_tbl = len(table)
    assert EXP_TBL + n_tbl <= EXP_DEC0
    vb = VECTOR_BYTES
    w = _prologue(EXPAND_MAGIC, "end")
    w += hand(*_block16(CH_TBL, n_tbl), CH_TBL << 6 | KEY_LOAD, B_TBL, EXP_TBL * vb)
    w += hand(*lane_block(CH_IN, DEC_PITCH), *lane_block(CH_OUT, STILL_PITCH))
    w += [OP.mov(G_SRC) | to(B_PREFETCH, OP)]
    w += hand(B_KEY_IN, B_PREFETCH, EXP_DEC0 * vb)
    w += [
        OP.add(G_SRC, G_SRC_PITCH) | to(G_SRC, OP),
        wait(),  # the table; row 0 is waited in the loop
        li(A_TBL, EXP_TBL),
        li(A_DEC_BASE, EXP_DEC0),
        li(A_OUT_BASE, EXP_OUT0),
        li(A_OUT_SUM, EXP_OUT0 + EXP_OUT1),
        li(A_DEC_SUM, EXP_DEC0 + EXP_DEC1),
        *_li32(B_OUT_OFF, EXP_OUT0 * vb),
        *_li32(B_OUT_SUM, (EXP_OUT0 + EXP_OUT1) * vb),
        *_li32(B_DEC_OFF, EXP_DEC1 * vb),
        *_li32(B_DEC_SUM, (EXP_DEC0 + EXP_DEC1) * vb),
        li(G_PHASE, 0),
        li(G_N2, 0),
        li(G_N1, 0),
        li(G_K, GROUP_DEC_ROWS),
        OP.mul(G_ROWS, G_K),
        to(G_ROWS, OP),
        OP.sub_imm(G_ROWS, 1) | to(G_ROWS, OP),
    ]
    w += [X0.load(A_TBL, k=0), NOP, NOP, NOP, to(L3[15], LOAD)]
    # One 4x-image row per pass: wait for its load and for the stores two rows back, prefetch
    # the next row, build the still row, hand its 7 or 8 stores.
    w += [
        Label("row") | OP.cmpeq_imm(G_PHASE, len(PATTERN) - 1) | to(G_T, OP),
        OP.add_imm(G_T, PATTERN[0]) | to(G_N, OP),
        OP.mov(G_N2) | to(G_W, OP),
    ]
    w += _wait_loop(G_W, "w_in")
    w += [
        OP.min_u(G_SRC, G_SRC_LAST) | to(B_PREFETCH, OP),
        OP.add(G_SRC, G_SRC_PITCH) | to(G_SRC, OP),
    ]
    w += hand(B_KEY_IN, B_PREFETCH, B_DEC_OFF)
    w += [
        li(G_M, EXP_PERIODS - 1),
        X0.add_imm(A_DEC_BASE, 0) | to(A_DEC, X0),
        X0.add_imm(A_OUT_BASE, 0) | to(A_OUT, X0),
    ]
    body = schedule(_expand_period(per_out))
    w += [Label("period") | body[0], *body[1:]]
    w += _loop(G_M, "period")
    w += [OP.sub_imm(G_N, 1) | to(G_S, OP)]
    w += [
        Label("st") | X1.hand(B_KEY_OUT),
        X1.hand(B_OUT_OFF),
        X1.hand(B_DST),
        X1.add(B_DST, B_DST_PITCH) | to(B_DST, X1),
        *_loop(G_S, "st"),
    ]
    w += [
        X0.sub(A_OUT_SUM, A_OUT_BASE) | to(A_OUT_BASE, X0),
        X1.sub(B_OUT_SUM, B_OUT_OFF) | to(B_OUT_OFF, X1),
        X0.sub(A_DEC_SUM, A_DEC_BASE) | to(A_DEC_BASE, X0),
        X1.sub(B_DEC_SUM, B_DEC_OFF) | to(B_DEC_OFF, X1),
    ]
    w += [
        OP.mov(G_N1) | to(G_N2, OP),
        OP.mov(G_N) | to(G_N1, OP),
        OP.cmpne_imm(G_PHASE, len(PATTERN) - 1) | to(G_T, OP),
        OP.neg(G_T) | to(G_T, OP),
        OP.add_imm(G_PHASE, 1) | to(G_PHASE, OP),
        OP.and_(G_PHASE, G_T) | to(G_PHASE, OP),
        *_loop(G_ROWS, "row"),
    ]
    # Outstanding: the stores of the last two rows and the last prefetch.
    w += [OP.add(G_N2, G_N1) | to(G_W, OP)]
    w += _wait_loop(G_W, "w_end")
    w += [Label("end") | NOP]
    return w


# ---------------------------------------------------------------------------------------------------------
# Decimate
# ---------------------------------------------------------------------------------------------------------

CHUNK_VECS = 36
"""Input vectors per row of one chunk: 1152 bytes, 576 px, one horizontal period of the boxes."""
CHUNK_BYTES = CHUNK_VECS * 32
CHUNK_PX = CHUNK_BYTES // 2
CHUNK_OUT = 5  # output vectors per chunk: 80 px
CHUNKS = STILL_PITCH // CHUNK_BYTES  # 8 per row
MAX_WY = max(PATTERN)
Y_VECS, C_VECS = (
    CHUNK_PX // 32,
    CHUNK_PX // 64,
)  # 18 Y-plane, 9 U- and 9 V-plane vectors
DEC_TBL, DEC_IN0, DEC_IN1, DEC_PL, DEC_ZERO, DEC_OUT0, DEC_OUT1 = (
    0x000,
    0x080,
    0x1A0,
    0x2C0,
    0x2E8,
    0x310,
    0x338,
)
"""Lane-memory vectors: the table, two banks of 8 chunk rows, the planes (Y, U, V), a zero row (the
eighth row of a 7-row box) and two output rows."""
PL_Y, PL_U, PL_V = 0, Y_VECS, Y_VECS + C_VECS
MASK_LOCAL = 0x200
"""Local byte offset of the select masks (`decimate_masks`)."""
MASK_Y, MASK_28, MASK_14, MASK_2128 = 0, Y_VECS, Y_VECS + C_VECS, Y_VECS + 2 * C_VECS
Y_LANES = 0x55555555


def _starts(n: int) -> list[int]:
    """Start of each of n boxes from 0 and the end of the last (box widths `PATTERN`, repeating)."""
    return [0, *accumulate(_widths(n))]


def decimate_sources() -> list[tuple[str, int]]:
    """For each output byte of one chunk: the plane ('Z', 'FU' or 'FV') and element its box sum
    sits at. Z holds a Y box sum at the box's first px, FU / FV a pair box's chroma sum (each px
    counting its pair's chroma) at the box's first pair."""
    s = _starts(2 * CHUNK_OUT * 16)
    out = []
    for b in range(CHUNK_OUT * 32):
        if b % 2 == 0:
            out.append(("Z", s[b // 2]))
        else:
            out.append(("FU" if b % 4 == 1 else "FV", s[2 * (b // 4)] // 2))
    return out


def decimate_masks() -> list[int]:
    """Select masks, one u32 per plane vector: Y (box of 8 starts), then per U/V vector the pairs
    at 28, at 14, and at 21 or 28 of each 36-pair period."""
    s = _starts(2 * CHUNK_OUT * 16)
    y8 = {a for a, b in pairwise(s) if b - a == 8}

    def mask(vec: int, hit: Callable[[int], bool]) -> int:
        return sum(1 << lane for lane in range(32) if hit(32 * vec + lane))

    words = [mask(i, lambda p: p in y8) for i in range(Y_VECS)]
    for rem in ((28,), (14,), (21, 28)):
        words += [mask(j, lambda q, rem=rem: q % 36 in rem) for j in range(C_VECS)]
    return words


def _division(wy: int) -> tuple[list[list[int]], list[list[int]]]:
    """Per output lane of a chunk's 5 vectors: the rounding bias area // 2 and the multiplier M
    of `div_magic` (k 5 for Y lanes, 6 for chroma lanes)."""
    s = _starts(2 * CHUNK_OUT * 16)
    bias, mult = [], []
    for b in range(CHUNK_OUT * 32):
        j = b // 2 if b % 2 == 0 else 2 * (b // 4)
        wx = s[j + 1] - s[j] if b % 2 == 0 else s[j + 2] - s[j]
        area = wx * wy
        m, k = div_magic(area)
        assert k == (5 if b % 2 == 0 else 6)
        bias.append(area // 2)
        mult.append(m)
    return [bias[32 * o : 32 * o + 32] for o in range(CHUNK_OUT)], [
        mult[32 * o : 32 * o + 32] for o in range(CHUNK_OUT)
    ]


@dataclass(frozen=True)
class DecimatePlan:
    gathers: list[list[tuple[str, Gather]]]
    lane_table: list[list[int]]
    div: dict[int, int]
    """Table vector of the division tables by box height: bias at +o, M at +5 + o."""


def decimate_plan() -> DecimatePlan:
    """The gathers of one chunk (per output vector: (plane, Gather)), the lane table (vector 0
    the halves-swap selector) and where the division tables sit in it."""
    planes = {"Z": PL_Y, "FU": PL_U, "FV": PL_V}
    srcs = decimate_sources()
    tables = [SWAP]
    gathers = []
    for o in range(CHUNK_OUT):
        groups: dict[tuple[str, int, bool], list[int]] = {}
        for lane in range(32):
            plane, el = srcs[32 * o + lane]
            sv, sl = divmod(el, 32)
            idx = groups.setdefault((plane, sv, (sl >> 4) != (lane >> 4)), [16] * 32)
            idx[lane] = sl & 15
        gs = []
        for (plane, sv, sw), idx in sorted(groups.items()):
            gs.append((plane, Gather(planes[plane] + sv, sw, len(tables))))
            tables.append(idx)
        gathers.append(gs)
    div = {}
    for wy in sorted(set(PATTERN)):
        div[wy] = len(tables)
        bias, mult = _division(wy)
        tables += [*bias, *mult]
    assert DEC_TBL + len(tables) <= DEC_IN0
    return DecimatePlan(gathers, tables, div)


def decimate_table() -> bytes:
    """The DRAM table: the 16-bit lane table, then the masks (256 bytes, for local memory)."""
    masks = decimate_masks()
    masks += [0] * (PARAM_BYTES // 4 - len(masks))
    return _u16(decimate_plan().lane_table) + struct.pack(f"<{len(masks)}I", *masks)


A_R = [A[8 + r] for r in range(MAX_WY)]
A_PL, A_DOUT, A_DIV, A_ZERO = A[16], A[17], A[18], A[23]
G_PEND, G_CP, G_CC, G_LP, G_LC, G_DW, G_LR, G_TLEFT, G_WY, G_LWY = (
    G[4],
    G[3],
    G[5],
    G[6],
    G[7],
    G[8],
    G[9],
    G[16],
    G[17],
    G[18],
)
G_INB, G_INB_SUM, G_OUTB, G_OUTB_SUM, G_DIV7, G_DIV8, G_X = (
    G[19],
    G[20],
    G[21],
    G[22],
    G[23],
    G[24],
    G[25],
)
(
    B_LROW0,
    B_LCOL,
    B_LA,
    B_LO,
    B_LBANK,
    B_LBANK_SUM,
    B_OUTOFF,
    B_OUTOFF_SUM,
    B_PITCH,
    B_T,
) = (B[16], B[17], B[18], B[19], B[20], B[21], B[22], B[23], B[24], B[25])
F_YLANES = F0[15]


class _Pool:
    """Registers handed out in rotation."""

    def __init__(self, regs: Sequence[Reg]) -> None:
        self.regs, self.n = list(regs), 0

    def __call__(self):
        r = self.regs[self.n % len(self.regs)]
        self.n += 1
        return r


def _vertical(items: list) -> None:
    """Sum the 8 rows of each of the chunk's 36 columns, unzip to the Y, U and V planes."""
    l1 = _Pool(L1[i] for i in range(12))
    part = _Pool(L1[i] for i in range(12, 16))
    l3 = _Pool(L3[i] for i in range(4))
    c3 = _Pool(L3[i] for i in range(4, 8))
    outs = _Pool(O[i] for i in range(8))
    c_prev = None
    for i in range(Y_VECS):
        sums = []
        for col in (2 * i, 2 * i + 1):
            vals = []
            for r in range(MAX_WY):
                reg = l1()
                items.append(op(X0.load(A_R[r], k=col), (reg, LOAD), region="in"))
                vals.append(reg)
            while len(vals) > 2:
                a, b = vals.pop(0), vals.pop(0)
                dst = part()
                items.append(op(S1.add(a, b), (dst, S1)))
                vals.append(dst)
            dst = l3()
            items.append(op(S1.add(vals[0], vals[1]), (dst, S1)))
            sums.append(dst)
        even, odd = sums
        o = outs()
        items.append(op(S3.unzip_even(odd, even), (o, S3)))
        items.append(op(X0.store(A_PL, k=PL_Y + i, o=o), region="pl"))
        c = c3()
        items.append(op(S3.unzip_odd(odd, even), (c, S3)))
        if i % 2:
            for unzip, base in ((S3.unzip_even, PL_U), (S3.unzip_odd, PL_V)):
                o = outs()
                items.append(op(unzip(c, c_prev), (o, S3)))
                items.append(op(X0.store(A_PL, k=base + i // 2, o=o), region="pl"))
        c_prev = c


def _chain(
    items: list, base: int, n: int, carries: Sequence[Reg], chroma: bool
) -> None:
    """Box sums in place on a plane of n vectors, top vector first; U registers `carries` take
    each vector's low lanes for the shifts of the vector below.

    Y (chroma False): Z = Y8 where a box of 8 starts, else Y7 (sums of 8 / 7 px from each px).
    Chroma: A7, A8 the sums of 7 / 8 pairs from each pair, S = A7 one pair on;
    F = (A8 at 28 else A7) + (A8 at 14, S at 21 and 28, else A7) per 36-pair period."""
    zero = L3[14]
    items.append(op(S3.mov_imm(0), (zero, S3)))
    for c in carries:
        if c is not None:
            items.append(op(S3.save_lo(zero), (c, S3)))
    c_x, c_2, c_4, c_7 = carries
    l3 = _Pool(L3[i] for i in range(8, 14))
    l1 = _Pool(L1[i] for i in range(16))
    l0 = _Pool(L0[i] for i in range(12))
    fs = _Pool(F0[i] for i in range(12))
    outs = _Pool(O[i] for i in range(8))
    for v in reversed(range(n)):
        x3, x1 = l3(), l1()
        items.append(op(X0.load(A_PL, k=base + v), (x3, LOAD), (x1, LOAD), region="pl"))
        masks = []
        for m in (MASK_28, MASK_14, MASK_2128) if chroma else (MASK_Y,):
            f = fs()
            items.append(op(OP.ldw(G_ZERO, MASK_LOCAL // 4 + m + v), (f, OP)))
            masks.append(f)
        s1, s3x = l1(), l1()
        items.append(op(S3.shift(x3, c_x, 1), (s1, S3)))
        items.append(op(S3.shift_save_lo(x3, c_x, 3), (s3x, S3), (c_x, S3)))
        a2_3, a2_1, s2 = l3(), l1(), l1()
        items.append(op(S1.add(x1, s1), (a2_3, S1), (a2_1, S1)))
        items.append(op(S3.shift_save_lo(a2_3, c_2, 2), (s2, S3), (c_2, S3)))
        a4_3, a4_1, s4, s3a = l3(), l1(), l1(), l1()
        items.append(op(S1.add(a2_1, s2), (a4_3, S1), (a4_1, S1)))
        items.append(op(S3.shift(a4_3, c_4, 4), (s4, S3)))
        items.append(op(S3.shift_save_lo(a4_3, c_4, 3), (s3a, S3), (c_4, S3)))
        a8, t, a7 = l0(), l1(), l0()
        items.append(op(S1.add(a4_1, s4), (a8, S1)))
        items.append(op(S1.add(a4_1, s3a), (t, S1)))
        o = outs()
        if not chroma:
            items.append(op(S1.sub_us(t, s3x), (a7, S1)))
            items.append(op(S0.sel(a8, a7, masks[0]), (o, S0)))
        else:
            a7_3, sh = l3(), l0()
            items.append(op(S1.sub_us(t, s3x), (a7, S1), (a7_3, S1)))
            items.append(op(S3.shift_save_lo(a7_3, c_7, 1), (sh, S3), (c_7, S3)))
            g, h1, h = l1(), l0(), l1()
            items.append(op(S0.sel(a8, a7, masks[0]), (g, S0)))
            items.append(op(S0.sel(sh, a7, masks[2]), (h1, S0)))
            items.append(op(S0.sel(a8, h1, masks[1]), (h, S0)))
            items.append(op(S1.add(g, h), (o, S1)))
        items.append(op(X0.store(A_PL, k=base + v, o=o), region="pl"))


def _gather(items: list, plan: DecimatePlan) -> None:
    """Per output vector: its box sums gathered by perms, plus the bias, times M (high half),
    shifted by 5 (Y lanes) or 6 (chroma lanes)."""
    swap = L3[15]
    srcs = _Pool(L3[i] for i in range(6))
    idxs = _Pool(L3[i] for i in range(6, 12))
    l1 = _Pool(L1[i] for i in range(16))
    l0 = _Pool(L0[i] for i in range(12))
    outs = _Pool(O[i] for i in range(8))
    for o, gs in enumerate(plan.gathers):
        vals = []
        for _, g in gs:
            src = srcs()
            items.append(op(X0.load(A_PL, k=g.src), (src, LOAD), region="pl"))
            if g.swapped:
                sw = srcs()
                items.append(op(S3.blk16(swap, src), (sw, S3)))
                src = sw
            idx = idxs()
            items.append(op(X0.load(A_TBL, k=g.table), (idx, LOAD), region="tbl"))
            dst = l1()
            items.append(op(S3.perm(idx, src), (dst, S3)))
            vals.append(dst)
            if len(vals) == 4:  # keep few sums live: the pool rotates
                a, b = vals.pop(0), vals.pop(0)
                acc = l1()
                items.append(op(S1.add(a, b), (acc, S1)))
                vals.append(acc)
        bias = l1()
        items.append(op(X0.load(A_DIV, k=o), (bias, LOAD), region="tbl"))
        vals.append(bias)
        mult = L2[o % 2]
        items.append(op(X0.load(A_DIV, k=CHUNK_OUT + o), (mult, LOAD), region="tbl"))
        while len(vals) > 2:
            a, b = vals.pop(0), vals.pop(0)
            dst = l1()
            items.append(op(S1.add(a, b), (dst, S1)))
            vals.append(dst)
        total = L2[2 + o % 2]
        items.append(op(S1.add(vals[0], vals[1]), (total, S1)))
        q = l1()
        items.append(op(S2.mul_u(total, mult), (q, S2_HI)))
        y5, y6 = l0(), l0()
        items.append(op(S1.shr_imm(q, 5), (y5, S1)))
        items.append(op(S1.shr_imm(q, 6), (y6, S1)))
        out = outs()
        items.append(op(S0.sel(y5, y6, F_YLANES), (out, S0)))
        items.append(op(X0.store(A_DOUT, k=o, o=out), region="out"))


def _decimate_chunk(plan: DecimatePlan) -> list[Bundle | Part]:
    items: list = []
    _vertical(items)
    _chain(items, PL_Y, Y_VECS, [U[0], U[1], U[2], None], chroma=False)
    _chain(items, PL_U, C_VECS, [U[3], U[4], U[5], U[6]], chroma=True)
    _chain(items, PL_V, C_VECS, [U[7], U[8], U[9], U[10]], chroma=True)
    _gather(items, plan)
    return schedule(items)


def _bz(reg: Reg, label: str) -> list[Bundle | Part]:
    return [OP.bz(reg, label, rr=R[0]), *[NOP] * 4]


def _hand_loads(sfx: str) -> list[Bundle | Part]:
    """Hand the next chunk's rows (7 or 8 by its box's phase) into the load bank, advance the load
    cursor; G_PEND := the rows handed."""
    vb = VECTOR_BYTES
    w: list[Bundle | Part] = [
        OP.cmpeq_imm(G_LP, len(PATTERN) - 1) | to(G_T, OP),
        OP.add_imm(G_T, PATTERN[0]) | to(G_LWY, OP),
        OP.sub_imm(G_LWY, 1) | to(G_LR, OP),
        OP.mov(G_LWY) | to(G_PEND, OP),
        X1.add_imm(B_LCOL, 0) | to(B_LA, X1),
        X1.add_imm(B_LBANK, 0) | to(B_LO, X1),
        Label(f"hl{sfx}") | X1.hand(B_KEY_IN),
        X1.hand(B_LA),
        X1.hand(B_LO),
        X1.add(B_LA, B_PITCH) | to(B_LA, X1),
        X1.add_imm(B_LO, CHUNK_VECS * vb) | to(B_LO, X1),
        *_loop(G_LR, f"hl{sfx}"),
        X1.sub(B_LBANK_SUM, B_LBANK) | to(B_LBANK, X1),
        OP.cmpeq_imm(G_LC, CHUNKS - 1) | to(G_T, OP),
        OP.bnz(G_T, f"nb{sfx}", rr=R[0]),
        *[NOP] * 4,
        X1.add_imm(B_LCOL, CHUNK_BYTES) | to(B_LCOL, X1),
        OP.add_imm(G_LC, 1) | to(G_LC, OP),
        OP.jump(f"hd{sfx}", rr=R[0]),
        *[NOP] * 4,
        Label(f"nb{sfx}") | OP.mul(G_LWY, G_SRC_PITCH),
        to(G_X, OP),
        OP.mov(G_X) | to(B_T, OP),
        X1.add(B_LROW0, B_T) | to(B_LROW0, X1),
        X1.add_imm(B_LROW0, 0) | to(B_LCOL, X1),
        li(G_LC, 0),
        *_phase_step(G_LP),
        Label(f"hd{sfx}") | NOP,
    ]
    return w


def _phase_step(reg: Reg) -> list[Bundle | Part]:
    """reg := (reg + 1) mod 5."""
    return [
        OP.cmpne_imm(reg, len(PATTERN) - 1) | to(G_T, OP),
        OP.neg(G_T) | to(G_T, OP),
        OP.add_imm(reg, 1) | to(reg, OP),
        OP.and_(reg, G_T) | to(reg, OP),
    ]


def build_decimate_body() -> list[Bundle | Part]:
    plan = decimate_plan()
    n_tbl = len(plan.lane_table)
    vb = VECTOR_BYTES
    w = _prologue(DECIMATE_MAGIC, "end")
    w += hand(*_block16(CH_TBL, n_tbl), CH_TBL << 6 | KEY_LOAD, B_TBL, DEC_TBL * vb)
    w += [X1.add_imm(B_TBL, n_tbl * vb) | to(B_T, X1)]
    w += hand(
        *_local_block(CH_PARAM, PARAM_BYTES), CH_PARAM << 6 | KEY_LOAD, B_T, MASK_LOCAL
    )
    w += hand(*lane_block(CH_IN, CHUNK_BYTES), *lane_block(CH_OUT, DEC_PITCH))
    w += [wait(), wait()]
    w += [
        li(A_TBL, DEC_TBL),
        li(A_PL, DEC_PL),
        li(A_ZERO, DEC_ZERO),
        *_li32(F_YLANES, Y_LANES),
        X0.load(A_TBL, k=0),
        NOP,
        NOP,
        NOP,
        to(L3[15], LOAD),
    ]
    w += schedule(
        [
            op(S3.mov_imm(0), (O[0], S3)),
            *(
                op(X0.store(A_ZERO, k=i, o=O[0]), region="zero")
                for i in range(CHUNK_VECS)
            ),
        ]
    )
    w += [
        OP.mov(G_SRC_PITCH) | to(B_PITCH, OP),
        OP.mov(G_SRC) | to(B_LROW0, OP),
        OP.mov(G_SRC) | to(B_LCOL, OP),
        *_li32(B_LBANK, DEC_IN0 * vb),
        *_li32(B_LBANK_SUM, (DEC_IN0 + DEC_IN1) * vb),
        *_li32(B_OUTOFF, DEC_OUT0 * vb),
        *_li32(B_OUTOFF_SUM, (DEC_OUT0 + DEC_OUT1) * vb),
        li(G_INB, DEC_IN0),
        li(G_INB_SUM, DEC_IN0 + DEC_IN1),
        li(G_OUTB, DEC_OUT0),
        li(G_OUTB_SUM, DEC_OUT0 + DEC_OUT1),
        li(G_DIV7, DEC_TBL + plan.div[7]),
        li(G_DIV8, DEC_TBL + plan.div[8]),
        li(G_LP, 0),
        li(G_LC, 0),
        li(G_CP, 0),
        li(G_CC, 0),
        li(G_K, GROUP_DEC_ROWS * CHUNKS),
        OP.mul(G_ROWS, G_K),
        to(G_TLEFT, OP),
        OP.sub_imm(G_TLEFT, 1) | to(G_TLEFT, OP),
        li(A_DOUT, DEC_OUT0),
    ]
    w += _hand_loads("0")
    # One chunk per pass: wait for its rows (and the last output row's store), prefetch the next
    # chunk's rows, sum, reduce, divide; after the eighth chunk of a box, store its output row.
    w += [Label("chunk") | OP.sub_imm(G_PEND, 1) | to(G_DW, OP)]
    w += _wait_loop(G_DW, "cw")
    w += [li(G_PEND, 0)]
    w += _bz(G_TLEFT, "nopre")
    w += _hand_loads("1")
    w += [Label("nopre") | OP.cmpeq_imm(G_CP, len(PATTERN) - 1) | to(R[3], OP)]
    w += [OP.sel(G_DIV7, G_DIV8, rr=R[3]) | to(A_DIV, OP)]
    w += [OP.add_imm(G_INB, CHUNK_VECS * r) | to(A_R[r], OP) for r in range(MAX_WY)]
    w += [
        li(G_X, DEC_ZERO),
        OP.add_imm(G_INB, CHUNK_VECS * (MAX_WY - 1)) | to(G_T, OP),
        OP.sel(G_X, G_T, rr=R[3]) | to(A_R[MAX_WY - 1], OP),
    ]
    w += _decimate_chunk(plan)
    w += [
        OP.sub(G_INB_SUM, G_INB) | to(G_INB, OP),
        X0.add_imm(A_DOUT, CHUNK_OUT) | to(A_DOUT, X0),
        OP.add_imm(G_CC, 1) | to(G_CC, OP),
        OP.cmpeq_imm(G_CC, CHUNKS) | to(G_T, OP),
    ]
    w += _bz(G_T, "nostore")
    w += hand(B_KEY_OUT, B_OUTOFF, B_DST)
    w += [
        X1.add(B_DST, B_DST_PITCH) | to(B_DST, X1),
        OP.add_imm(G_PEND, 1) | to(G_PEND, OP),
        X1.sub(B_OUTOFF_SUM, B_OUTOFF) | to(B_OUTOFF, X1),
        OP.sub(G_OUTB_SUM, G_OUTB) | to(G_OUTB, OP),
        OP.mov(G_OUTB) | to(A_DOUT, OP),
        li(G_CC, 0),
        *_phase_step(G_CP),
    ]
    w += [Label("nostore") | NOP]
    w += _loop(G_TLEFT, "chunk")
    w += [OP.sub_imm(G_PEND, 1) | to(G_DW, OP)]
    w += _wait_loop(G_DW, "w_end")
    w += [Label("end") | NOP]
    return w


def build_decimate() -> Program:
    """The decimate body at origin 10, without the frame and the SDK's tail."""
    return assemble(build_decimate_body(), origin=ORIGIN)


def build_expand() -> Program:
    """The expand body at origin 10, without the frame and the SDK's tail."""
    return assemble(build_expand_body(), origin=ORIGIN)


@dataclass(frozen=True)
class Kernel:
    name: str
    program: Program
    table: bytes
    magic: int


def kernels() -> list[Kernel]:
    return [
        Kernel("still_decimate", build_decimate(), decimate_table(), DECIMATE_MAGIC),
        Kernel("still_expand", build_expand(), expand_table(), EXPAND_MAGIC),
    ]

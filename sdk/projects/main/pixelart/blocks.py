"""Building blocks shared by the look kernels: lag-1 pipelining, the CAD-YC row-pair reduction and
the 4x horizontal YUYV expansion."""

from fenykl.dsp import L0, L1, L3, LOAD, S0, S1, S3, X0, Bundle, O, Part, Reg, to


def pipe1(steps: list[tuple[Part | Bundle, list[Part]]]) -> list[Bundle | Part]:
    """Software-pipeline a sequence of lag-1 SIMD instructions (1 word per op + 1 tail word).

     Caller guarantees step[i]'s instruction does not read step[i-1]'s destination (since step[i-1]'s
    port writes at the end of word i, readable from word i+1 onward).
    """
    if not steps:
        return []
    words: list[Bundle | Part] = [steps[0][0]]
    for i in range(1, len(steps)):
        prev_ports = steps[i - 1][1]
        cur_op = steps[i][0]
        b: Bundle | Part = cur_op
        for p in prev_ports:
            b = b | p
        words.append(b)
    last_ports = steps[-1][1]
    tail: Bundle | Part = last_ports[0]
    for p in last_ports[1:]:
        tail = tail | p
    words.append(tail)
    return words


def load8_to_l3(addr_reg: Reg) -> list[Bundle | Part]:
    """Load 8 consecutive vectors (`A[addr_reg] + 0..7`) into `L3[0..7]` (`LOAD_CHAINS` (1,) * 15: verified)."""
    return [
        X0.load(addr_reg, k=0),
        X0.load(addr_reg, k=1),
        X0.load(addr_reg, k=2),
        X0.load(addr_reg, k=3),
        X0.load(addr_reg, k=4) | to(L3[0], LOAD),
        X0.load(addr_reg, k=5) | to(L3[1], LOAD),
        X0.load(addr_reg, k=6) | to(L3[2], LOAD),
        X0.load(addr_reg, k=7) | to(L3[3], LOAD),
        to(L3[4], LOAD),
        to(L3[5], LOAD),
        to(L3[6], LOAD),
        to(L3[7], LOAD),
    ]


def reduce_rowpair_quadrants(
    a_r0: Reg,
    a_r1: Reg,
    out_ymin_even: Reg,  # L0 reg for left-quadrant min (q0 or q2)
    out_ymin_odd: Reg,  # L0 reg for right-quadrant min (q1 or q3)
    out_ymax_even: Reg,  # L0 reg for left-quadrant max
    out_ymax_odd: Reg,  # L0 reg for right-quadrant max
    out_ysum_even: Reg,  # L0 reg for left-quadrant sum
    out_ysum_odd: Reg,  # L0 reg for right-quadrant sum
    out_u_even: Reg,  # L2 reg for left-quadrant U
    out_u_odd: Reg,  # L2 reg for right-quadrant U
    out_v_even: Reg,  # L2 reg for left-quadrant V
    out_v_odd: Reg,  # L2 reg for right-quadrant V
) -> list[Bundle | Part]:
    """Load two YUYV rows (`a_r0`, `a_r1`, 8 vectors = 128 px each) and reduce to two 2x2 quadrants across 32 blocks.

    Uses temporary registers:
    - `L3[0..15]` (scratch), `L0[10..15]` (scratch), `L1[12..15]` (scratch).
    """
    w: list[Bundle | Part] = []

    # --- Row 0: load L3[0..7], unpack Y -> L3[8..11], UV -> L3[12..15] ---
    w += load8_to_l3(a_r0)
    w += pipe1(
        [
            (S3.unzip_even(L3[1], L3[0]), [to(L3[8], S3)]),
            (S3.unzip_even(L3[3], L3[2]), [to(L3[9], S3)]),
            (S3.unzip_even(L3[5], L3[4]), [to(L3[10], S3)]),
            (S3.unzip_even(L3[7], L3[6]), [to(L3[11], S3)]),
            (S3.unzip_odd(L3[1], L3[0]), [to(L3[12], S3)]),
            (S3.unzip_odd(L3[3], L3[2]), [to(L3[13], S3)]),
            (S3.unzip_odd(L3[5], L3[4]), [to(L3[14], S3)]),
            (S3.unzip_odd(L3[7], L3[6]), [to(L3[15], S3)]),
        ]
    )
    # Split Y into horizontal evens (x0, x2) -> L0[10..11] and odds (x1, x3) -> L0[12..13]
    # Also stash Row 0 UV chunks L3[12..15] -> L1[12..15]
    w += pipe1(
        [
            (S3.unzip_even(L3[9], L3[8]), [to(L0[10], S3)]),
            (S3.unzip_even(L3[11], L3[10]), [to(L0[11], S3)]),
            (S3.unzip_odd(L3[9], L3[8]), [to(L0[12], S3)]),
            (S3.unzip_odd(L3[11], L3[10]), [to(L0[13], S3)]),
        ]
    )
    for i in range(4):
        w.append(S3.mov(L3[12 + i]) | to(L1[12 + i], S3))

    # Row 0 horizontal pair min -> L0[14..15], max -> L1[8..9], sum -> L1[10..11]
    w += pipe1(
        [
            (S0.min_u(L0[10], L0[12]), [to(L0[14], S0)]),
            (S0.min_u(L0[11], L0[13]), [to(L0[15], S0)]),
            (S0.max_u(L0[10], L0[12]), [to(L1[8], S0)]),
            (S0.max_u(L0[11], L0[13]), [to(L1[9], S0)]),
            (S0.add(L0[10], L0[12]), [to(L1[10], S0)]),
            (S0.add(L0[11], L0[13]), [to(L1[11], S0)]),
        ]
    )

    # --- Row 1: load L3[0..7], unpack Y -> L3[8..11], UV -> L3[12..15] ---
    w += load8_to_l3(a_r1)
    w += pipe1(
        [
            (S3.unzip_even(L3[1], L3[0]), [to(L3[8], S3)]),
            (S3.unzip_even(L3[3], L3[2]), [to(L3[9], S3)]),
            (S3.unzip_even(L3[5], L3[4]), [to(L3[10], S3)]),
            (S3.unzip_even(L3[7], L3[6]), [to(L3[11], S3)]),
            (S3.unzip_odd(L3[1], L3[0]), [to(L3[12], S3)]),
            (S3.unzip_odd(L3[3], L3[2]), [to(L3[13], S3)]),
            (S3.unzip_odd(L3[5], L3[4]), [to(L3[14], S3)]),
            (S3.unzip_odd(L3[7], L3[6]), [to(L3[15], S3)]),
        ]
    )
    w += pipe1(
        [
            (S3.unzip_even(L3[9], L3[8]), [to(L0[10], S3)]),
            (S3.unzip_even(L3[11], L3[10]), [to(L0[11], S3)]),
            (S3.unzip_odd(L3[9], L3[8]), [to(L0[12], S3)]),
            (S3.unzip_odd(L3[11], L3[10]), [to(L0[13], S3)]),
        ]
    )

    # Combine row 1's pair stats with row 0's.
    # Row 1 min -> L0[10..11], then min with L0[14..15] -> L3[0..1]
    w += pipe1(
        [
            (S0.min_u(L0[10], L0[12]), [to(L3[0], S0)]),
            (S0.min_u(L0[11], L0[13]), [to(L3[1], S0)]),
            (S0.max_u(L0[10], L0[12]), [to(L3[2], S0)]),
            (S0.max_u(L0[11], L0[13]), [to(L3[3], S0)]),
            (S0.add(L0[10], L0[12]), [to(L3[4], S0)]),
            (S0.add(L0[11], L0[13]), [to(L3[5], S0)]),
        ]
    )
    # Move Row 0 max/sum from L1[8..11] -> L0[10..13] and Row 1 stats L3[0..5] -> L0 / combine:
    for i in range(4):
        w.append(S1.mov(L1[8 + i]) | to(L0[10 + i], S1))
    # Min, max and sum two at a time through L0[14..15] and L3 (L0[10..15] only: L0[0..7] are the caller's).
    w += [
        S3.mov(L3[0]) | to(L0[10], S3),
        S3.mov(L3[1]) | to(L0[11], S3),
    ]
    w += pipe1(
        [
            (S0.min_u(L0[14], L0[10]), [to(L3[0], S0)]),
            (S0.min_u(L0[15], L0[11]), [to(L3[1], S0)]),
        ]
    )
    # Max: L1[8..9] and L3[2..3]
    w += [
        S1.mov(L1[8]) | to(L0[14], S1),
        S3.mov(L3[2]) | to(L0[10], S3),
        S1.mov(L1[9]) | to(L0[15], S1),
        S3.mov(L3[3]) | to(L0[11], S3),
    ]
    w += pipe1(
        [
            (S0.max_u(L0[14], L0[10]), [to(L3[2], S0)]),
            (S0.max_u(L0[15], L0[11]), [to(L3[3], S0)]),
        ]
    )
    # Sum: L1[10..11] and L3[4..5]
    w += [
        S1.mov(L1[10]) | to(L0[14], S1),
        S3.mov(L3[4]) | to(L0[10], S3),
        S1.mov(L1[11]) | to(L0[15], S1),
        S3.mov(L3[5]) | to(L0[11], S3),
    ]
    w += pipe1(
        [
            (S0.add(L0[14], L0[10]), [to(L3[4], S0)]),
            (S0.add(L0[15], L0[11]), [to(L3[5], S0)]),
        ]
    )

    # Unzip L3[0..5] into left quadrant (even) and right quadrant (odd) in L0.
    w += pipe1(
        [
            (S3.unzip_even(L3[1], L3[0]), [to(out_ymin_even, S3)]),
            (S3.unzip_odd(L3[1], L3[0]), [to(out_ymin_odd, S3)]),
            (S3.unzip_even(L3[3], L3[2]), [to(out_ymax_even, S3)]),
            (S3.unzip_odd(L3[3], L3[2]), [to(out_ymax_odd, S3)]),
            (S3.unzip_even(L3[5], L3[4]), [to(out_ysum_even, S3)]),
            (S3.unzip_odd(L3[5], L3[4]), [to(out_ysum_odd, S3)]),
        ]
    )

    # Chroma: average Row 0 UV (`L1[12..15]`) and Row 1 UV (`L3[12..15]`): `(uv0 + uv1 + 1) >> 1`
    for i in range(4):
        w.append(S3.mov(L3[12 + i]) | to(L1[8 + i], S3))
    w += pipe1(
        [
            (S1.add(L1[12], L1[8]), [to(L1[12], S1)]),
            (S1.add(L1[13], L1[9]), [to(L1[13], S1)]),
            (S1.add(L1[14], L1[10]), [to(L1[14], S1)]),
            (S1.add(L1[15], L1[11]), [to(L1[15], S1)]),
        ]
    )
    w += pipe1(
        [
            (S1.add_imm_us(L1[12], 1), [to(L1[12], S1)]),
            (S1.add_imm_us(L1[13], 1), [to(L1[13], S1)]),
            (S1.add_imm_us(L1[14], 1), [to(L1[14], S1)]),
            (S1.add_imm_us(L1[15], 1), [to(L1[15], S1)]),
        ]
    )
    w += pipe1(
        [
            (S1.shr_imm(L1[12], 1), [to(L3[8], S1)]),
            (S1.shr_imm(L1[13], 1), [to(L3[9], S1)]),
            (S1.shr_imm(L1[14], 1), [to(L3[10], S1)]),
            (S1.shr_imm(L1[15], 1), [to(L3[11], S1)]),
        ]
    )
    # L3[8..11] has `[U0, V0, U1, V1, ...]` (64 UV pairs = 32 blocks x 2 horizontal halves):
    # Unzip U (evens) -> L3[12..13], V (odds) -> L3[14..15], then split left/right halves -> L2.
    w += pipe1(
        [
            (S3.unzip_even(L3[9], L3[8]), [to(L3[12], S3)]),
            (S3.unzip_even(L3[11], L3[10]), [to(L3[13], S3)]),
            (S3.unzip_odd(L3[9], L3[8]), [to(L3[14], S3)]),
            (S3.unzip_odd(L3[11], L3[10]), [to(L3[15], S3)]),
        ]
    )
    w += pipe1(
        [
            (S3.unzip_even(L3[13], L3[12]), [to(out_u_even, S3)]),
            (S3.unzip_odd(L3[13], L3[12]), [to(out_u_odd, S3)]),
            (S3.unzip_even(L3[15], L3[14]), [to(out_v_even, S3)]),
            (S3.unzip_odd(L3[15], L3[14]), [to(out_v_odd, S3)]),
        ]
    )
    return w


def upscale_4x_yuyv_store(a_out: Reg) -> list[Bundle | Part]:
    """Expand 32 virtual pixels `(Y=L3[0], U=L3[1], V=L3[2])` 4x horizontally into 8 YUYV vectors at `A[a_out]`.

    Clobbers `L3[3..15]`, `O[0..7]`.
    """
    w: list[Bundle | Part] = []
    # 1. Duplicate Y 2x -> L3[3..4], U 2x -> L3[5..6], V 2x -> L3[7..8]
    w += pipe1(
        [
            (S3.zip_lo(L3[0], L3[0]), [to(L3[3], S3)]),
            (S3.zip_hi(L3[0], L3[0]), [to(L3[4], S3)]),
            (S3.zip_lo(L3[1], L3[1]), [to(L3[5], S3)]),
            (S3.zip_hi(L3[1], L3[1]), [to(L3[6], S3)]),
            (S3.zip_lo(L3[2], L3[2]), [to(L3[7], S3)]),
            (S3.zip_hi(L3[2], L3[2]), [to(L3[8], S3)]),
        ]
    )
    # 2. Duplicate Y to 4x -> L3[9..12], and interleave U_2x + V_2x -> C0..C3 in L3[13..15] & L3[0]
    w += pipe1(
        [
            (S3.zip_lo(L3[3], L3[3]), [to(L3[9], S3)]),
            (S3.zip_hi(L3[3], L3[3]), [to(L3[10], S3)]),
            (S3.zip_lo(L3[4], L3[4]), [to(L3[11], S3)]),
            (S3.zip_hi(L3[4], L3[4]), [to(L3[12], S3)]),
            (S3.zip_lo(L3[7], L3[5]), [to(L3[13], S3)]),
            (S3.zip_hi(L3[7], L3[5]), [to(L3[14], S3)]),
            (S3.zip_lo(L3[8], L3[6]), [to(L3[15], S3)]),
            (S3.zip_hi(L3[8], L3[6]), [to(L3[0], S3)]),
        ]
    )
    # 3. Interleave Y_4x (even bytes) + C (odd bytes) -> O[0..7], then store to A[a_out] + 0..7.
    w += pipe1(
        [
            (S3.zip_lo(L3[13], L3[9]), [to(O[0], S3)]),
            (S3.zip_hi(L3[13], L3[9]), [to(O[1], S3)]),
            (S3.zip_lo(L3[14], L3[10]), [to(O[2], S3)]),
            (S3.zip_hi(L3[14], L3[10]), [to(O[3], S3)]),
            (S3.zip_lo(L3[15], L3[11]), [to(O[4], S3)]),
            (S3.zip_hi(L3[15], L3[11]), [to(O[5], S3)]),
            (S3.zip_lo(L3[0], L3[12]), [to(O[6], S3)]),
            (S3.zip_hi(L3[0], L3[12]), [to(O[7], S3)]),
        ]
    )
    for i in range(8):
        w.append(X0.store(a_out, k=i, o=O[i]))
    return w

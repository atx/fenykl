"""The list scheduler (fenykl.dsp.sched) on the strict emulator."""

from itertools import pairwise

from fenykl.dsp import L1, LOAD, NOP, OP, S1, S3, X0, A, Boot, Confidence, O, assemble
from fenykl.dsp.rules import LOAD_CHAINS
from fenykl.dsp.sched import op, schedule


def test_the_scheduler_keeps_load_chains_measured_and_values_in_order():
    """30 vectors loaded, moved through S1 and stored elsewhere, with 4 rotating registers: the
    loads run in measured chains and every vector arrives intact and verified."""
    fill = []
    for i in range(30):
        fill += [
            op(S3.mov_imm(i), (O[0], S3)),
            op(X0.store(A[1], k=i, o=O[0]), region="in"),
        ]
    items = []
    for i in range(30):
        reg, out = L1[i % 4], O[i % 8]
        items += [
            op(X0.load(A[1], k=i), (reg, LOAD), region="in"),
            op(S1.mov(reg), (out, S1)),
            op(X0.store(A[2], k=i, o=out), region="out"),
        ]
    words = schedule(items)
    loads = [t for t, w in enumerate(words) if "X0.load" in repr(w)]
    chain = [loads[0]]
    for t in loads[1:]:
        chain = [*chain, t] if t <= chain[-1] + 4 else [t]
        gaps = tuple(b - a for a, b in pairwise(chain))
        assert any(c[: len(gaps)] == gaps for c in LOAD_CHAINS)
    boot = Boot()
    boot.run(assemble([*schedule(fill), OP.halt(), *[NOP] * 4]), regs={"A": {1: 0x10}})
    r = boot.run(
        assemble([*words, OP.halt(), *[NOP] * 4]), regs={"A": {1: 0x10, 2: 0x80}}
    )
    assert len(words) < 3 * 30
    for i in range(30):
        v = r.machine.memory[0x80 + i]
        assert v.lanes == (i,) * 32 and v.tier is Confidence.VERIFIED

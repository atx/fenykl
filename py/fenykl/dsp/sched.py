"""A small list scheduler that packs `fenykl.dsp` instructions into words.

Each `Op` is one unit head with the ports that take its result. The scheduler places ops in
program order, each at the earliest word where its unit and its ports are free and its register
reads and writes keep their program-order meaning:
- a register is read in word t as it stood before t; a port write lands at the end of its word;
- a head's result is on its unit's bus exactly `lag` words after the head (`fields.LANE_LAG`,
  `fields.LANE_LOAD_LAG`, the op slot's local load lag), so its ports sit in that word;
- an S unit's bus carries one result per word (a lag-1 and a lag-0 result in one word are OR-ed);
- lane-memory accesses (X0 loads and stores) keep their order inside one `region`;
- X0 lane loads in flight together follow a measured chain (`rules.LOAD_CHAINS`): up to 16 in
  consecutive words or up to 32 two words apart, a new chain once the last load has landed, so
  every load lands at verified.
"""

from __future__ import annotations

from collections import defaultdict
from collections.abc import Iterable
from dataclasses import dataclass, field
from itertools import pairwise

from .asm import LOAD, NOP, Bundle, Instr, Part, Reg, Source, to
from .fields import LANE_LAG, LANE_LOAD_LAG
from .rules import LOAD_CHAINS
from .semantics import LOCAL_LOAD_LAG

X0_LOADS = {0x1C, 0x1D, 0x20, 0x21}
X0_STORES = {0x1A, 0x1B, 0x1E, 0x1F}
OP_LOCAL_LOADS = {0x0E, 0x0F, 0x10, 0x11, 0x14, 0x15, 0x16, 0x17, 0x1A, 0x1B}
OP_MULTIPLY = {0x48, 0x49}


def head_lag(instr: Instr, src: Source, dst: Reg | None = None) -> int:
    """Words from `instr` to the word whose port takes its result from `src` into `dst`."""
    unit = instr.unit.unit
    if dst is not None and dst.file.name == "U":
        return 0  # U's port beside the S3 head that saves (`fields.LANE_THIRD_FILE`)
    if src is LOAD:
        if unit != "x0" or instr.code not in X0_LOADS:
            raise ValueError(f"{instr} does not load lane memory")
        return LANE_LOAD_LAG
    if unit in LANE_LAG:
        return LANE_LAG[unit][instr.code][0]
    if unit == "op" and instr.code in OP_LOCAL_LOADS:
        return LOCAL_LOAD_LAG
    if unit == "op" and instr.code in OP_MULTIPLY:
        return 1
    return 0


@dataclass
class Op:
    head: Instr
    dsts: tuple[tuple[Reg, Source], ...] = ()
    region: str | None = None
    """Lane-memory region an X0 load or store touches (None: any)."""

    def reads(self) -> list[Reg]:
        return [v for _, v in self.head.args if isinstance(v, Reg)]

    def load(self) -> bool:
        return self.head.unit.unit == "x0" and self.head.code in X0_LOADS

    def memory(self) -> bool:
        return self.head.unit.unit == "x0" and self.head.code in X0_LOADS | X0_STORES


def op(head: Instr, *dsts: tuple[Reg, Source], region: str | None = None) -> Op:
    return Op(head, tuple(dsts), region)


@dataclass
class _Word:
    parts: list[Part] = field(default_factory=list)
    units: set[str] = field(default_factory=set)
    ports: set[int] = field(default_factory=set)


class Block:
    """Ops scheduled into words; `words()` returns them in order."""

    def __init__(self) -> None:
        self.slots: list[_Word] = []
        self.end = 0
        self.last_write: dict[Reg, int] = {}
        self.last_read: dict[Reg, int] = defaultdict(lambda: -1)
        self.last_mem: dict[str | None, int] = defaultdict(lambda: -1)
        self.chain: list[int] = []
        """Words of the X0 loads of the current chain."""

    def _slot(self, t: int) -> _Word:
        while len(self.slots) <= t:
            self.slots.append(_Word())
        return self.slots[t]

    def extend(self, ops: Iterable[Op]) -> None:
        for o in ops:
            self._op(o)

    def _op(self, o: Op) -> None:
        unit = o.head.unit.unit
        ports = [
            (reg, src, head_lag(o.head, src, reg), to(reg, src)) for reg, src in o.dsts
        ]
        t = 0
        for r in o.reads():
            t = max(t, self.last_write.get(r, -1) + 1)
        for reg, _, lag, _ in ports:
            t = max(
                t, self.last_write.get(reg, -1) + 1 - lag, self.last_read[reg] - lag
            )
        if o.memory():
            mem = max(
                (
                    v
                    for k, v in self.last_mem.items()
                    if o.region is None or k in (None, o.region)
                ),
                default=-1,
            )
            t = max(t, mem + 1)
        # An S unit's results of two heads landing in one word are OR-ed on its bus.
        bus_lags = {
            lag for reg, _, lag, _ in ports if unit in LANE_LAG and reg.file.name != "U"
        }
        if o.load() and self.chain:
            t = max(t, self.chain[-1] + 1)
        while True:
            w = self._slot(t)
            ok = unit not in w.units and "fence" not in w.units
            ok = ok and (not o.load() or self._chains(t))
            for reg, _, lag, port in ports:
                pw = self._slot(t + lag)
                ok = ok and id(port.spec) not in pw.ports and "fence" not in pw.units
            for lag in bus_lags:
                ok = ok and f"{unit} bus" not in self._slot(t + lag).units
            if ok:
                break
            t += 1
        w = self._slot(t)
        w.units.add(unit)
        w.parts.append(o.head)
        for lag in bus_lags:
            self._slot(t + lag).units.add(f"{unit} bus")
        for r in o.reads():
            self.last_read[r] = max(self.last_read[r], t)
        for reg, _, lag, port in ports:
            pw = self._slot(t + lag)
            pw.ports.add(id(port.spec))
            pw.parts.append(port)
            self.last_write[reg] = t + lag
            self.end = max(self.end, t + lag + 1)
        if o.memory():
            self.last_mem[o.region] = t
        if o.load():
            self.chain = (
                [*self.chain, t]
                if self.chain and t <= self.chain[-1] + LANE_LOAD_LAG
                else [t]
            )
        self.end = max(self.end, t + 1)

    def _chains(self, t: int) -> bool:
        """A load at t starts a chain or continues the current one as a measured chain does."""
        if not self.chain or t > self.chain[-1] + LANE_LOAD_LAG:
            return True
        words = [*self.chain, t]
        gaps = tuple(b - a for a, b in pairwise(words))
        return any(c[: len(gaps)] == gaps for c in LOAD_CHAINS)

    def words(self) -> list[Bundle | Part]:
        out: list[Bundle | Part] = []
        for w in self.slots[: self.end]:
            if not w.parts:
                out.append(NOP)
                continue
            b = w.parts[0]
            for p in w.parts[1:]:
                b = b | p
            out.append(b)
        return out


def schedule(ops: Iterable[Op]) -> list[Bundle | Part]:
    blk = Block()
    blk.extend(ops)
    return blk.words()

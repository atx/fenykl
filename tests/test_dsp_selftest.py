"""The DSP ABI test kernel (docs/dsp.md 2.2) on the strict emulator, from its packed header
(dsp_pack.kernel_header): it takes its arguments the way every kernel does and copies the parameter
block, each byte ^ 0x20, into the reply block.

- `ldw` of the three request words at local 0x000 (param), 0x004 (reply) and 0x008 (len);
- len / 64 passes, each a stream load of 64 bytes from param into lane-memory vectors 0 and 1, the
  XOR of both (S1 0x04, as the worked example in tests/test_dsp_kernel_example.py), and a stream
  store of the two vectors to reply; param and reply step by 64 per pass.

Checked: reply = param ^ 0x20 at 64, 192 and 4096 bytes, verified bytes, nothing past len.
"""

import re
import struct

import pytest

from fenykl import dsp_pack
from fenykl.dsp import (
    F1,
    L1,
    LOAD,
    NOP,
    OP,
    S1,
    X0,
    A,
    B,
    Boot,
    Bundle,
    Confidence,
    G,
    Label,
    O,
    Part,
    Program,
    R,
    assemble,
    b_add,
    hand,
    lane_block,
    stream_load,
    stream_store,
    to,
    wait,
)
from fenykl.dsp.emu import Stop
from fenykl.dsp.fields import DELAY_SLOTS
from fenykl.dsp.word import Word

ORIGIN = 10
CHUNK = 64
B_LOAD, B_STORE = B[3], B[2]
G_PARAM, G_REPLY, G_LEN, G_PASS, G_ZERO = G[11], G[12], G[13], G[8], G[4]
PARAM, REPLY = 0xA3000000, 0xA3001000


def _ldw(word: int, dst) -> list[Bundle | Part]:
    """Request word `word` (local byte address 4 * word) into dst, three words later."""
    return [OP.ldw(G_ZERO, word, rr=R[0]), NOP, NOP, to(dst, OP)]


def _passes() -> list[Bundle | Part]:
    """G_PASS + 1 passes of CHUNK bytes from B_LOAD (param) ^ 0x20 to B_STORE (reply)."""
    xor = [
        S1.xor_imm(L1[j], imm=0x20, a=L1[j], r=F1[4]) | to(O[j - 3], S1) for j in (4, 5)
    ]
    words: list[Bundle | Part] = [OP.li(0) | to(A[1], OP)]
    words += hand(*lane_block(0, CHUNK), *lane_block(1, CHUNK))
    words += [Label("pass") | NOP]
    words += hand(*stream_load(0, B_LOAD, 0))
    words += [
        wait(),
        X0.load(A[1], k=0),
        X0.load(A[1], k=1),
        NOP,
        NOP,
        to(L1[4], LOAD),
        to(L1[5], LOAD) | xor[0],
        xor[1] | X0.store(A[1], k=0, o=O[1]),
        X0.store(A[1], k=1, o=O[2]),
    ]
    words += hand(*stream_store(1, 0, B_STORE))
    words += [
        wait(),
        b_add(B_LOAD, B_LOAD, CHUNK),
        b_add(B_STORE, B_STORE, CHUNK),
        OP.loop(G_PASS, "pass", rr=R[0]) | to(G_PASS, OP),
        *[NOP] * DELAY_SLOTS,
    ]
    return words


def _abi_body() -> list[Bundle | Part]:
    """The kernel body; the frame's word 0 calls word 10, its end halts at frame word 5."""
    words: list[Bundle | Part] = [OP.li(0) | to(G_ZERO, OP)]
    words += _ldw(0, G_PARAM) + _ldw(1, G_REPLY) + _ldw(2, G_LEN)
    words += [
        OP.mov(G_PARAM) | to(B_LOAD, OP),
        OP.mov(G_REPLY) | to(B_STORE, OP),
        OP.shr_imm(G_LEN, 6) | to(G_PASS, OP),
        OP.sub_imm(G_PASS, 1) | to(G_PASS, OP),  # the loop runs count + 1 times
    ]
    return words + _passes()


def _packed_body() -> list[Word]:
    """The body assembled at origin 10, through the packed header and back."""
    words = b"".join(w.to_bytes() for w in assemble(_abi_body(), origin=ORIGIN).words)
    text = dsp_pack.kernel_header(
        dsp_pack.KernelBody("dsptest_abi", words), "tests/test_dsp_selftest.py", "t"
    )
    lz = re.search(r"_lz\[\d+\] = \{(.*?)\};", text, re.DOTALL).group(1)
    slots = dsp_pack.decompress(
        bytes(int(v, 16) for v in re.findall(r"0x[0-9a-f]+", lz))
    )
    return [
        Word.from_bytes(slots[i : i + 40])
        for i in range(0, len(slots), dsp_pack.SLOT_BYTES)
    ]


def _packed_program() -> Program:
    """The packed body behind a stand-in frame (a call of word 10, the halt at word 5) and the
    SDK's tail, as fenykl_dsp_load builds the image."""
    frame = assemble([OP.jump(10, rr=R[0]), *[NOP] * 4, OP.halt(), *[NOP] * 4]).words
    return Program((*frame, *_packed_body(), frame[5], *[frame[3]] * 4))


@pytest.mark.parametrize("n", [64, 192, 4096])
def test_abi_kernel_copies_param_xor_0x20_to_reply(n):
    boot = Boot()
    data = bytes((i * 13 + i // 251 + 5) & 0xFF for i in range(n))
    boot.put(PARAM, data, "param")
    boot.put(REPLY, bytes([0xA5]) * (n + 64), "reply")
    run = boot.run(
        _packed_program(),
        request=[(0, struct.pack("<3I", PARAM, REPLY, n))],
        strict=True,
    )
    got, past = boot.read(REPLY, n), boot.read(REPLY + n, 64)
    assert run.flow.stop is Stop.HALT and not run.lapses
    assert all(got.known) and got.weakest() is Confidence.VERIFIED
    assert bytes(got.data) == bytes(b ^ 0x20 for b in data)
    assert bytes(past.data) == bytes([0xA5]) * 64

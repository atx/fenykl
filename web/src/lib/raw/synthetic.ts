// Test-only: synthetic ORF files and an encoder for the Olympus lossless codec, so the decoder can
// be tested without camera files. Not imported by the page.
import { predict } from "./olympus";

type IntType = 1 | 3 | 4 | 7 | 8 | 9;
export type TagValue = { type: IntType | 2; values: number[] } | { ifd: Entries };
export type Entries = Record<number, TagValue>;

const SIZE: Record<number, number> = { 1: 1, 2: 1, 3: 2, 4: 4, 7: 1, 8: 2, 9: 4 };

// A TIFF writer; IFD value offsets are relative to the start of this writer's bytes.
class Writer {
  bytes: number[] = [];

  constructor(readonly big = false) {}

  put(size: number, v: number, at = this.bytes.length) {
    for (let k = 0; k < size; k++) this.bytes[at + k] = (v >>> (8 * (this.big ? size - 1 - k : k))) & 0xff;
  }

  ifd(entries: Entries): number {
    const at = this.bytes.length;
    const tags = Object.keys(entries)
      .map(Number)
      .sort((a, b) => a - b);
    this.put(2, tags.length);
    const slots: [number, TagValue][] = [];
    for (const tag of tags) {
      const e = entries[tag];
      this.put(2, tag);
      this.put(2, "ifd" in e ? 13 : e.type);
      this.put(4, "ifd" in e ? 1 : e.values.length);
      slots.push([this.bytes.length, e]);
      this.put(4, 0);
    }
    this.put(4, 0);
    for (const [slot, e] of slots) {
      if ("ifd" in e) {
        this.put(4, this.ifd(e.ifd), slot);
        continue;
      }
      const size = SIZE[e.type];
      if (size * e.values.length <= 4) {
        e.values.forEach((v, i) => this.put(size, v, slot + size * i));
        continue;
      }
      this.put(4, this.bytes.length, slot);
      for (const v of e.values) this.put(size, v);
    }
    return at;
  }
}

const ascii = (s: string): TagValue => ({ type: 2, values: [...s].map((c) => c.charCodeAt(0)).concat(0) });

export interface OrfSpec {
  width: number;
  height: number;
  // The raw strip as stored (encoded, or 16-bit in the file's byte order).
  data: Uint8Array;
  bigEndian?: boolean;
  orientation?: number;
  // ImageProcessing tags to add or replace (null removes one).
  ip?: Record<number, TagValue | null>;
}

export const DEFAULT_IP: Entries = {
  0x0100: { type: 3, values: [512, 384, 256, 256] },
  0x010a: { type: 3, values: [480, 400, 256, 256] },
  0x0200: { type: 8, values: [456, -164, -36, -74, 400, -70, 14, -144, 386] },
  0x0600: { type: 3, values: [256, 250, 252, 254] },
  0x0611: { type: 3, values: [12, 0] },
};

// A minimal E-M10 II-style ORF: IFD0 (Make, Model, size, one strip), Exif IFD (CFA RGGB) and the
// Olympus maker note with its ImageProcessing IFD.
export function buildOrf(spec: OrfSpec): Uint8Array {
  const ip: Entries = { ...DEFAULT_IP };
  for (const [tag, v] of Object.entries(spec.ip ?? {})) {
    if (v === null) delete ip[+tag];
    else ip[+tag] = v;
  }
  const big = spec.bigEndian ?? false;
  const mn = new Writer(big);
  for (const ch of `OLYMPUS\0${big ? "MM" : "II"}`) mn.bytes.push(ch.charCodeAt(0));
  mn.put(2, 3);
  mn.ifd({ 0x2040: { ifd: ip } });

  const ifd0 = (stripAt: number): Entries => ({
    0x100: { type: 4, values: [spec.width] },
    0x101: { type: 4, values: [spec.height] },
    0x102: { type: 3, values: [16] },
    0x103: { type: 3, values: [1] },
    0x106: { type: 3, values: [1] },
    0x10f: ascii("OLYMPUS CORPORATION"),
    0x110: ascii("E-M10MarkII"),
    0x111: { type: 4, values: [stripAt] },
    0x112: { type: 3, values: [spec.orientation ?? 1] },
    0x115: { type: 3, values: [1] },
    0x116: { type: 4, values: [spec.height] },
    0x117: { type: 4, values: [spec.data.length] },
    0x8769: {
      ifd: {
        0xa302: { type: 7, values: big ? [0, 2, 0, 2, 0, 1, 1, 2] : [2, 0, 2, 0, 0, 1, 1, 2] },
        0x927c: { type: 7, values: mn.bytes },
      },
    },
  });
  // Two passes: the strip goes after the IFDs, whose size does not depend on its offset.
  const header = big ? [0x4d, 0x4d, 0x4f, 0x52, 0, 0, 0, 8] : [0x49, 0x49, 0x52, 0x4f, 8, 0, 0, 0];
  const probe = new Writer(big);
  probe.bytes.push(...header);
  probe.ifd(ifd0(0));
  const stripAt = (probe.bytes.length + 3) & ~3;
  const out = new Writer(big);
  out.bytes.push(...header);
  out.ifd(ifd0(stripAt));
  const file = new Uint8Array(stripAt + spec.data.length);
  file.set(out.bytes);
  file.set(spec.data, stripAt);
  return file;
}

export function u16(px: ArrayLike<number>, big = false): Uint8Array {
  const out = new Uint8Array(2 * px.length);
  for (let i = 0; i < px.length; i++) {
    out[2 * i + (big ? 1 : 0)] = px[i] & 0xff;
    out[2 * i + (big ? 0 : 1)] = px[i] >> 8;
  }
  return out;
}

class BitWriter {
  bytes: number[] = [0, 0, 0, 0, 0, 0, 0]; // 7 header bytes
  #acc = 0;
  #n = 0;

  put(v: number, bits: number) {
    for (let i = bits - 1; i >= 0; i--) {
      this.#acc = (this.#acc << 1) | ((v >> i) & 1);
      if (++this.#n === 8) {
        this.bytes.push(this.#acc);
        this.#acc = 0;
        this.#n = 0;
      }
    }
  }

  finish(): Uint8Array {
    if (this.#n) this.put(0, 8 - this.#n);
    return Uint8Array.from(this.bytes);
  }
}

// Encodes 12-bit pixels with the Olympus lossless codec: the inverse of decompressOlympus.
export function encodeOlympus(px: Uint16Array, width: number, height: number): Uint8Array {
  const out = new BitWriter();
  for (let row = 0; row < height; row++) {
    // Per column parity: last magnitude, smoothed difference, small-magnitude run.
    const st = [
      [0, 0, 0],
      [0, 0, 0],
    ];
    for (let col = 0; col < width; col++) {
      const [m, s, c] = st[col & 1];
      const residual = px[row * width + col] - predict(px, width, row, col);
      const low = residual & 3;
      const d = (residual - low) / 4;
      const x = d - s;
      const negative = x < 0 ? 1 : 0;
      const mag = negative ? -x - 1 : x;
      const b = c < 3 ? 2 : 0;
      const nbits = Math.max(2 + b, 32 - Math.clz32(m) - b);
      const high = mag >> nbits;
      out.put((negative << 2) | low, 3);
      if (high < 12) {
        out.put(1, high + 1);
      } else {
        out.put(0, 12);
        out.put(high << 1, 16 - nbits);
      }
      out.put(mag & ((1 << nbits) - 1), nbits);
      st[col & 1] = [mag, (3 * d + s) >> 5, mag > 16 ? 0 : c + 1];
    }
  }
  return out.finish();
}

// Deterministic pseudo-random 0..1 (mulberry32).
export function rng(seed: number): () => number {
  let a = seed;
  return () => {
    a = (a + 0x6d2b79f5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 2 ** 32;
  };
}

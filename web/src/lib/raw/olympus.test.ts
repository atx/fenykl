import { describe, expect, it } from "vitest";
import { decompressOlympus, predict } from "./olympus";
import { encodeOlympus as encode, rng } from "./synthetic";

type Pattern = (w: number, h: number, r: () => number) => Uint16Array;

const clamp12 = (v: number) => Math.max(0, Math.min(0xfff, Math.round(v)));

// A pattern from a pixel function.
function field(f: (x: number, y: number, r: () => number) => number): Pattern {
  return (w, h, r) => Uint16Array.from({ length: w * h }, (_, i) => clamp12(f(i % w, Math.floor(i / w), r)));
}

// Pixels built one by one so each residual from the codec's own prediction is the next of `deltas`:
// drives every magnitude bit length, both signs and every low-bit value through the coder.
function residuals(deltas: (i: number, r: () => number) => number): Pattern {
  return (w, h, r) => {
    const px = new Uint16Array(w * h);
    for (let i = 0; i < w * h; i++) {
      const pred = predict(px, w, Math.floor(i / w), i % w);
      const d = deltas(i, r);
      // Reflect at the ends instead of clamping, so large deltas stay large.
      px[i] = pred + d < 0 || pred + d > 0xfff ? clamp12(pred - d) : pred + d;
    }
    return px;
  };
}

const PATTERNS: Record<string, Pattern> = {
  flat0: field(() => 0),
  flatMax: field(() => 0xfff),
  noise: field((_x, _y, r) => r() * 4096),
  smallNoise: field((_x, _y, r) => 2000 + Math.floor(r() * 9) - 4),
  gradientX: field((x) => (x * 37) & 0xfff),
  gradientY: field((_x, y) => y * 129),
  diagSmall: field((x, y) => 300 + 3 * x + 5 * y),
  diagLarge: field((x, y) => 100 + 45 * x + 60 * y),
  antiDiag: field((x, y) => 2048 + 50 * x - 70 * y),
  checker: field((x, y) => (((x >> 1) + (y >> 1)) & 1 ? 0xfff : 0)),
  // Flat runs (zero residuals, long small-magnitude runs) broken by jumps of every size.
  steps: field((x, y, r) => (((x >> 3) * 7 + (y >> 2) * 13) % 17) * 240 + (r() < 0.05 ? r() * 4095 : 0)),
  // Every power-of-two magnitude 1..2048 in both signs, with each low-bit value.
  magnitudes: residuals((i) => {
    const k = Math.floor(i / 4) % 24;
    const mag = 2 ** (k >> 1);
    return (k & 1 ? -mag : mag) + (i & 3) - 1;
  }),
  // Long zero-residual runs, then a single large delta.
  runs: residuals((i, r) => (i % 23 === 22 ? Math.floor((r() - 0.5) * 6000) : 0)),
  // Random magnitudes with a random bit length each.
  bitLengths: residuals((_i, r) => {
    const v = Math.floor(r() * 2 ** Math.floor(r() * 13));
    return r() < 0.5 ? -v : v;
  }),
  // Planes over the same-colour lattice: nw lies between w and n at distances a and b, so the
  // predictor's 32 threshold picks the average (32) or the plane (33).
  plane32: field((x, y) => 2000 + 32 * (x >> 1) - 5 * (y >> 1)),
  plane33: field((x, y) => 2000 + 33 * (x >> 1) - 5 * (y >> 1)),
  planeN32: field((x, y) => 2000 - 7 * (x >> 1) + 32 * (y >> 1)),
  planeN33: field((x, y) => 2000 - 7 * (x >> 1) + 33 * (y >> 1)),
};

// Sizes covering the row 0/1 and column 0/1 predictor cases alone and together.
const SIZES = [
  [2, 1],
  [2, 9],
  [12, 2],
  [8, 6],
  [34, 17],
  [64, 40],
];

describe("Olympus codec round trip (synthetic)", () => {
  for (const [name, f] of Object.entries(PATTERNS)) {
    for (const [w, h] of SIZES) {
      it(`${name} ${w}x${h}`, () => {
        const px = f(w, h, rng(w * 1000 + h));
        expect(decompressOlympus(encode(px, w, h), w, h)).toEqual(px);
      });
    }
  }

  it("rejects a strip that ends before the last row", () => {
    const w = 64;
    const h = 40;
    const r = rng(7);
    const px = Uint16Array.from({ length: w * h }, () => Math.floor(r() * 4096));
    const data = encode(px, w, h);
    // Long enough for the size check, short of the data the rows consume.
    expect(() => decompressOlympus(data.subarray(0, data.length - 200), w, h)).toThrow(/truncated at row/);
    expect(() => decompressOlympus(data.subarray(0, 20), w, h)).toThrow(/truncated: 20 bytes/);
  });

  it("rejects absurd sizes before allocating", () => {
    const t0 = performance.now();
    expect(() => decompressOlympus(new Uint8Array(64), 65534, 65535)).toThrow(/out of range/);
    expect(() => decompressOlympus(new Uint8Array(64), 16384, 16384)).toThrow(/truncated/);
    expect(performance.now() - t0).toBeLessThan(100);
  });

  it("rejects an odd width", () => {
    expect(() => decompressOlympus(new Uint8Array(16), 3, 1)).toThrow(/odd/);
  });
});

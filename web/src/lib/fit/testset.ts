// The test colours the fitter scores a look on, as display RGB of the stock rendering: a neutral
// ramp, skin tones, primaries and secondaries, a hue ring at a few chroma and lightness levels and
// a fixed spread of gamut points. Groups let the import report say where a fit falls short.
import type { Vec3 } from "../preview/stock";

export interface TestColour {
  rgb: Vec3;
  group: string;
}

// Skin tones from light to dark, sRGB 0..255 (typical values, close to the ColorChecker skin patches).
const SKIN: Vec3[] = [
  [242, 205, 180],
  [224, 172, 140],
  [194, 150, 130],
  [176, 124, 96],
  [141, 93, 68],
  [115, 82, 68],
  [86, 58, 44],
];

const PRIMARIES: Vec3[] = [
  [1, 0, 0],
  [0, 1, 0],
  [0, 0, 1],
  [1, 1, 0],
  [0, 1, 1],
  [1, 0, 1],
];

// HSV to RGB, hue in degrees.
function hsv(h: number, s: number, v: number): Vec3 {
  const k = (n: number) => (n + h / 60) % 6;
  const c = (n: number) => v - v * s * Math.max(0, Math.min(k(n), 4 - k(n), 1));
  return [c(5), c(3), c(1)];
}

// Element i of the Halton sequence in base b: a fixed, evenly spread sample.
function halton(i: number, b: number): number {
  let r = 0;
  let f = 1 / b;
  for (let n = i; n > 0; n = Math.floor(n / b), f /= b) r += f * (n % b);
  return r;
}

const RAMP_N = 11;
const HUES = 12;
const RING_SAT = [0.35, 0.7];
const RING_VAL = [0.35, 0.6, 0.85];
const GAMUT_N = 48;

export function testColours(): TestColour[] {
  const out: TestColour[] = [];
  for (let i = 0; i < RAMP_N; i++) {
    const v = 0.02 + (0.96 * i) / (RAMP_N - 1);
    out.push({ rgb: [v, v, v], group: "greys" });
  }
  for (const s of SKIN) out.push({ rgb: [s[0] / 255, s[1] / 255, s[2] / 255], group: "skin" });
  for (const p of PRIMARIES) {
    out.push({ rgb: p, group: "primaries" });
    out.push({ rgb: [p[0] * 0.55, p[1] * 0.55, p[2] * 0.55], group: "primaries" });
  }
  for (let h = 0; h < HUES; h++)
    for (const s of RING_SAT) for (const v of RING_VAL) out.push({ rgb: hsv((360 * h) / HUES, s, v), group: "hue ring" });
  for (let i = 1; i <= GAMUT_N; i++) out.push({ rgb: [halton(i, 2), halton(i, 3), halton(i, 5)], group: "gamut" });
  return out;
}

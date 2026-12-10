// Look compiler (sdk/docs/looks.md 8), the port of sdk/lib/looks_compile.c: a look's parameters to
// the camera's tables. Integer arithmetic with the C code's 32-bit bounds asserted, so that every
// result equals the camera's; tests/data/looks/compile holds the C results.

export const TONE_N = 256;
export const TONE_MAX = 0x3ff;
export const TONE_MAP_N = 257; // A at levels 4 j, j = 0..256
// Tone slider steps (looks_compile.h): a knot moves PLUS per step of a positive value, MINUS per
// step of a negative one; half a stock Contrast step (about 22-26 per step on the + side, 17-19 on
// the - side, at both the 256 and the 768 knot).
export const TONE_STEP_PLUS = 12;
export const TONE_STEP_MINUS = 9;
export const TONE_END_STEP = 8; // blacks > 0 lift black, whites < 0 lower white
export const TONE_CLIP_STEP = 3; // blacks < 0, whites > 0: clip point, in samples (4 levels)

export const MAT_ONE = 0x80;
export const MAT_LIMIT = 470;
export const EINVAL = -2;

export const CBCR_N = 11;
export const CBCR_ONE = 282;
const CB_MAX = 1820;
const CR_MAX = 1439;
export const WB_MAX = 7;
// Six-axis steps (looks_compile.h): A1 moves SAT_STEP per sat step, D0 HUE_STEP per hue step.
const SIXAXIS_SAT_STEP = 4;
const SIXAXIS_HUE_STEP = -2;
// The camera's six-axis sectors by array index (camera: entries R, G, B, Y, C, M by fitted hue),
// named by the look keys.
export const SECTORS = ["r", "g", "b", "y", "c", "m"] as const;
export type SectorKey = (typeof SECTORS)[number];

// Parameter values by key, as in Look.values.
export type Values = Readonly<Record<string, number>>;
export type Matrix = number[]; // 9, row-major

const INT32_MIN = -0x80000000;
const INT32_MAX = 0x7fffffff;

// v, checked to be an integer the C code's int32_t holds.
function i32(v: number): number {
  if (!Number.isInteger(v) || v < INT32_MIN || v > INT32_MAX) throw new RangeError(`${v} leaves int32`);
  return v;
}

// v, checked to lie in lo..hi (a C cast that must not wrap).
function fits(v: number, lo: number, hi: number): number {
  if (!Number.isInteger(v) || v < lo || v > hi) throw new RangeError(`${v} leaves ${lo}..${hi}`);
  return v;
}

const u16 = (v: number) => fits(v, 0, 0xffff);

// n / d rounded half away from zero, d > 0, with C's truncating division.
export function div(n: number, d: number): number {
  i32(n);
  if (i32(d) <= 0) throw new RangeError(`divisor ${d}`);
  const h = Math.trunc(d / 2);
  if (n < 0) return 0 - Math.trunc(i32(-n + h) / d); // 0 - x: never -0, as in C
  return Math.trunc(i32(n + h) / d);
}

export const clamp = (v: number, lo: number, hi: number) => (v < lo ? lo : v > hi ? hi : v);

// Tone knots: x in samples (4 levels), y in output levels; both rise strictly for any parameters.
interface Spline {
  x: number[];
  y: number[];
  // Tangent times segment width at the left (d0) and right (d1) end of each segment, x4.
  d0: number[];
  d1: number[];
}

// The knot move of a tone slider at value v (shadows/midtones/highlights: their knot at
// 256/512/768; contrast: 768 up and 256 down by it).
export function toneStep(v: number): number {
  return v * (v > 0 ? TONE_STEP_PLUS : TONE_STEP_MINUS);
}

function knots(v: Values): Spline {
  const top = TONE_MAP_N - 1;
  const b = v["tone.blacks"];
  const w = v["tone.whites"];
  const c = toneStep(v["tone.contrast"]);
  return {
    x: [b < 0 ? -b * TONE_CLIP_STEP : 0, 64, 128, 192, top - (w > 0 ? w * TONE_CLIP_STEP : 0)],
    y: [
      b > 0 ? b * TONE_END_STEP : 0,
      256 + toneStep(v["tone.shadows"]) - c,
      512 + toneStep(v["tone.midtones"]),
      768 + toneStep(v["tone.highlights"]) + c,
      4 * top + (w < 0 ? w * TONE_END_STEP : 0),
    ],
    d0: [0, 0, 0, 0],
    d1: [0, 0, 0, 0],
  };
}

// Fritsch-Butland tangents: the harmonic mean of the neighbouring slopes inside, the three-point
// end condition (3 slope - inner tangent) / 2 at the ends. Both keep the cubic monotone.
function tangents(s: Spline) {
  const last = s.x.length - 1;
  for (let k = 1; k < last; k++) {
    const ha = s.x[k] - s.x[k - 1];
    const hb = s.x[k + 1] - s.x[k];
    const da = s.y[k] - s.y[k - 1];
    const db = s.y[k + 1] - s.y[k];
    const den = i32(da * hb + db * ha);
    s.d1[k - 1] = div(i32(8 * da * db * ha), den);
    s.d0[k] = div(i32(8 * da * db * hb), den);
  }
  s.d0[0] = div(12 * (s.y[1] - s.y[0]) - s.d1[0], 2);
  const k = last - 1;
  s.d1[k] = div(12 * (s.y[k + 1] - s.y[k]) - s.d0[k], 2);
}

// Cubic Hermite on segment k at sample x: y = y_k + (4 dy A + d0 B - d1 C) / (4 h^3).
function hermite(s: Spline, k: number, x: number): number {
  const h = s.x[k + 1] - s.x[k];
  const u = x - s.x[k];
  const v = h - u;
  const a = u * u * (3 * h - 2 * u);
  const b = u * v * v;
  const c = u * u * v;
  const n = i32(i32(4 * (s.y[k + 1] - s.y[k]) * a) + i32(s.d0[k] * b) - i32(s.d1[k] * c));
  return s.y[k] + div(n, 4 * h * h * h);
}

// The look's tone map A (8.1): a[j] = A(4 j), 0..1024; all-zero tone gives a[j] = 4 j.
export function toneMap(v: Values): number[] {
  const s = knots(v);
  tangents(s);
  const last = s.x.length - 1;
  const a: number[] = [];
  let k = 0;
  for (let j = 0; j < TONE_MAP_N; j++) {
    if (j <= s.x[0]) a.push(u16(s.y[0]));
    else if (j >= s.x[last]) a.push(u16(s.y[last]));
    else {
      while (j >= s.x[k + 1]) k++;
      a.push(u16(hermite(s, k, j)));
    }
  }
  return a;
}

// out[i] = A(ts[i]) (8.2): A linear between its samples, ts above 0x3FF taken as 0x3FF.
export function toneCompose(a: readonly number[], ts: readonly number[]): number[] {
  return ts.map((t) => {
    const y = clamp(u16(t), 0, TONE_MAX);
    const j = Math.trunc(y / 4);
    return clamp(a[j] + div((a[j + 1] - a[j]) * (y % 4), 4), 0, TONE_MAX);
  });
}

// L_t = I + t (L - I) / 0x80 on the off-diagonals, each diagonal 0x80 minus its row's off-diagonals.
export function matrixBlend(l: readonly number[], t: number): Matrix {
  const out = new Array<number>(9).fill(0);
  for (let r = 0; r < 3; r++) {
    let sum = 0;
    for (let c = 0; c < 3; c++) {
      if (c === r) continue;
      const v = div(t * l[3 * r + c], MAT_ONE);
      out[3 * r + c] = fits(v, -0x8000, 0x7fff);
      sum += v;
    }
    out[4 * r] = fits(MAT_ONE - sum, -0x8000, 0x7fff);
  }
  return out;
}

// The look matrix L from colour.mix: percent p at row X, column Y; every row sums to 0x80.
export function mixMatrix(v: Values): Matrix {
  const pct = [
    0, v["colour.mix.r.g"], v["colour.mix.r.b"],
    v["colour.mix.g.r"], 0, v["colour.mix.g.b"],
    v["colour.mix.b.r"], v["colour.mix.b.g"], 0,
  ];
  return matrixBlend(pct.map((p) => div(p * MAT_ONE, 100)), MAT_ONE);
}

// S x L x b in b's scale, S the R/B swap (rows 0 and 2 exchanged), not yet truncated.
function mul(l: readonly number[], b: readonly number[], swap: boolean): number[] {
  const out = new Array<number>(9).fill(0);
  for (let r = 0; r < 3; r++) {
    const row = swap && r !== 1 ? 2 - r : r;
    for (let c = 0; c < 3; c++) {
      let sum = 0;
      for (let j = 0; j < 3; j++) sum = i32(sum + l[3 * r + j] * b[3 * j + c]);
      out[3 * row + c] = div(sum, MAT_ONE);
    }
  }
  return out;
}

// out = S x L x b, each value truncated to s16 as the C code does.
export function matrixMul(l: readonly number[], b: readonly number[], swap: boolean): Matrix {
  return mul(l, b, swap).map((v) => (v << 16) >> 16);
}

const over = (v: number) => v > MAT_LIMIT || v < -MAT_LIMIT;

// S x L x p within the limit in the live-view form and in the stills form.
function fitsLimit(l: readonly number[], p: readonly number[], swap: boolean): boolean {
  const m = mul(l, p, swap);
  for (let r = 0; r < 3; r++) {
    const [a, b, c] = m.slice(3 * r, 3 * r + 3);
    const still = MAT_ONE - (a + b + c - m[4 * r]);
    if (over(a) || over(b) || over(c) || over(still)) return false;
  }
  return true;
}

// The largest t in 0..0x80 for which L_t fits every product p, and L_t; t = EINVAL and the
// identity when none does.
export function matrixFit(l: readonly number[], p: readonly (readonly number[])[], swap: boolean): { t: number; matrix: Matrix } {
  for (let t = MAT_ONE; t >= 0; t--) {
    const m = matrixBlend(l, t);
    if (p.every((q) => fitsLimit(m, q, swap))) return { t, matrix: m };
  }
  return { t: EINVAL, matrix: matrixBlend(l, 0) };
}

// The look's Cb/Cr gain pair, CBCR_ONE = 1.0; {0, 0} for mono.
export function cbcrPair(v: Values): [number, number] {
  if (v["colour.mono"]) return [0, 0];
  const sat = 10 + v["colour.saturation"];
  return [
    u16(div(CBCR_ONE * sat * (10 + v["colour.cb"]), 100)),
    u16(div(CBCR_ONE * sat * (10 + v["colour.cr"]), 100)),
  ];
}

// out[i] = pair x stock[i] / CBCR_ONE, clamped to the largest gains that still act.
export function cbcrTable(v: Values, stock: readonly (readonly number[])[]): [number, number][] {
  const pair = cbcrPair(v);
  const max = [CB_MAX, CR_MAX];
  return stock.map((s) => [0, 1].map((j) => clamp(div(i32(pair[j] * u16(s[j])), CBCR_ONE), 0, max[j])) as [number, number]);
}

// The WB fine-tune while the look is current: the user's steps plus warmth (toward A) and tint
// (toward M), one camera step per look step, clamped to -WB_MAX..WB_MAX.
export function wb(v: Values, userAb: number, userGm: number): { ab: number; gm: number } {
  return {
    ab: clamp(userAb + v["colour.warmth"], -WB_MAX, WB_MAX),
    gm: clamp(userGm - v["colour.tint"], -WB_MAX, WB_MAX),
  };
}

// The six-axis arrays in the camera's sector order: stock plus the look's steps, clamped to s16.
export function sixaxis(v: Values, stockA1: readonly number[], stockD0: readonly number[]): { a1: number[]; d0: number[] } {
  return {
    a1: SECTORS.map((s, i) => clamp(stockA1[i] + v[`sixaxis.${s}.sat`] * SIXAXIS_SAT_STEP, -0x8000, 0x7fff)),
    d0: SECTORS.map((s, i) => clamp(stockD0[i] + v[`sixaxis.${s}.hue`] * SIXAXIS_HUE_STEP, -0x8000, 0x7fff)),
  };
}

// One step = one stock Sharpness step, measured on the camera, at 0x100 = 1.0.
const SHARP_GAIN = [160, 208, 256, 288, 326];

// The sharpness gain table: stock x the step's gain, in u16.
export function sharpTable(sharpness: number, stock: readonly number[]): number[] {
  const g = SHARP_GAIN[clamp(sharpness, -2, 2) + 2];
  return stock.map((s) => clamp(div(u16(s) * g, 256), 0, 0xffff));
}

// The preview's model of the camera's development stages, in camera order. This CPU version is the
// reference the WebGL shader (gl.ts) mirrors line by line; tests run against it.
import { SECTORS, type SectorKey } from "../compile/compile";
import {
  BASE_MATRIX,
  CBCR_ONE,
  EXPOSURE,
  IDENTITY3,
  LEVEL_MAX,
  SIX_A1_K_MINUS,
  SIX_A1_K_PLUS,
  SIX_D0_K,
  STOCK_CBCR,
  STOCK_GAMMA,
  STOCK_SIX_A1,
  STOCK_SIX_D0,
  STOCK_TONE,
  TONE_N,
  type Vec3,
  wbFineGains,
} from "./stock";

// Look matrix scale: 0x80 = 1.0, as the camera's colour matrices.
export const MAT_ONE = 0x80;
export const IDENTITY_LOOK = [MAT_ONE, 0, 0, 0, MAT_ONE, 0, 0, 0, MAT_ONE];

// Where the image comes from: fixed for a picture, the same on both sides of the divider.
export interface SourceParams {
  // WB gains (R, G, B) as shot or from a preset.
  wb: Vec3;
  exposure: number;
  // Camera RGB to linear RGB, row-major.
  base: ArrayLike<number>;
}

// What a look sets, in the shapes and units the look compiler produces.
export interface LookParams {
  // WB fine-tune steps -7..+7 (A-B positive toward amber, G-M positive toward green).
  wbFine: { ab: number; gm: number };
  // s16[9], row-major, 0x80 = 1.0.
  matrix: ArrayLike<number>;
  // Six-axis arrays s16[6] in the camera's sector order (SECTORS).
  sixA1: ArrayLike<number>;
  sixD0: ArrayLike<number>;
  // Cb/Cr gain pair, 282 = 1.0.
  cbcr: [number, number];
  // Y tone table u16[256], output levels 0..0x3FF.
  tone: ArrayLike<number>;
}

export interface StageParams extends SourceParams, LookParams {
  // RGB gamma u16[4096] from 12-bit linear to output levels.
  gamma: ArrayLike<number>;
}

// The stock Natural look: what the "before" side shows.
export function stockLook(): LookParams {
  return {
    wbFine: { ab: 0, gm: 0 },
    matrix: IDENTITY_LOOK,
    sixA1: STOCK_SIX_A1,
    sixD0: STOCK_SIX_D0,
    cbcr: STOCK_CBCR,
    tone: STOCK_TONE,
  };
}

export function rawSource(wb: Vec3, base: ArrayLike<number> | null): SourceParams {
  return { wb, exposure: EXPOSURE, base: base ?? BASE_MATRIX };
}

// A source already in linear RGB (the JPEG path): no WB, no exposure, no base matrix.
export const LINEAR_SOURCE: SourceParams = { wb: [1, 1, 1], exposure: 1, base: IDENTITY3 };

export function stageParams(source: SourceParams, look: LookParams): StageParams {
  return { ...source, ...look, gamma: STOCK_GAMMA };
}

// BT.601 full-range Y/Cb/Cr, as JPEG.
export const KR = 0.299;
export const KB = 0.114;
const KG = 1 - KR - KB;
const CB_SCALE = 0.5 / (1 - KB);
const CR_SCALE = 0.5 / (1 - KR);

export function toYcc(r: number, g: number, b: number): Vec3 {
  const y = KR * r + KG * g + KB * b;
  return [y, (b - y) * CB_SCALE, (r - y) * CR_SCALE];
}

export function fromYcc(y: number, cb: number, cr: number): Vec3 {
  const r = y + cr / CR_SCALE;
  const b = y + cb / CB_SCALE;
  return [r, (y - KR * r - KB * b) / KG, b];
}

// The colour at the centre of each six-axis sector: the primaries and secondaries.
const SECTOR_RGB: Record<SectorKey, Vec3> = {
  r: [1, 0, 0],
  y: [1, 1, 0],
  g: [0, 1, 0],
  c: [0, 1, 1],
  b: [0, 0, 1],
  m: [1, 0, 1],
};
// Hue angle atan2(Cr, Cb) of each sector centre, by array index.
export const SECTOR_ANGLES: number[] = SECTORS.map((k) => {
  const [, cb, cr] = toYcc(...SECTOR_RGB[k]);
  return Math.atan2(cr, cb);
});

const TAU = 2 * Math.PI;

function wrap(a: number): number {
  return a - TAU * Math.floor(a / TAU);
}

// The index of each sector's neighbour counter-clockwise in hue: the camera's order is not by
// angle.
const BY_ANGLE = SECTOR_ANGLES.map((_, k) => k).sort((p, q) => wrap(SECTOR_ANGLES[p]) - wrap(SECTOR_ANGLES[q]));
export const SECTOR_NEXT: number[] = SECTOR_ANGLES.map((_, k) => BY_ANGLE[(BY_ANGLE.indexOf(k) + 1) % 6]);

// Interpolates per-sector values linearly in hue between the two neighbouring sector centres.
export function sectorWeights(hue: number): { i: number; j: number; t: number } {
  for (let k = 0; k < 6; k++) {
    const a = SECTOR_ANGLES[k];
    const n = SECTOR_NEXT[k];
    const span = wrap(SECTOR_ANGLES[n] - a);
    const d = wrap(hue - a);
    if (d <= span) return { i: k, j: n, t: d / span };
  }
  return { i: 0, j: SECTOR_NEXT[0], t: 0 };
}

// The six-axis response at one hue: chroma gain and rotation in radians.
export function sixAxisAt(hue: number, a1: ArrayLike<number>, d0: ArrayLike<number>): { gain: number; rot: number } {
  const { i, j, t } = sectorWeights(hue);
  const a = a1[i] + (a1[j] - a1[i]) * t;
  const d = d0[i] + (d0[j] - d0[i]) * t;
  return {
    gain: Math.max(0, 1 + a / (a > 0 ? SIX_A1_K_PLUS : SIX_A1_K_MINUS)),
    rot: Math.atan(-d / SIX_D0_K),
  };
}

function rotate(cb: number, cr: number, gain: number, rot: number): [number, number] {
  const cos = Math.cos(rot);
  const sin = Math.sin(rot);
  return [gain * (cb * cos - cr * sin), gain * (cb * sin + cr * cos)];
}

export function sixAxis(cb: number, cr: number, a1: ArrayLike<number>, d0: ArrayLike<number>): [number, number] {
  const { gain, rot } = sixAxisAt(Math.atan2(cr, cb), a1, d0);
  return rotate(cb, cr, gain, rot);
}

function clamp01(x: number): number {
  return x < 0 ? 0 : x > 1 ? 1 : x;
}

// Linear interpolation in a table over 0..1.
export function lut(table: ArrayLike<number>, x: number): number {
  const f = clamp01(x) * (table.length - 1);
  const i = Math.min(Math.floor(f), table.length - 2);
  return (table[i] + (table[i + 1] - table[i]) * (f - i)) / LEVEL_MAX;
}

// Y tone input: entry i sits at level 4 i, so 0..1 spans indices 0..1023/4.
function toneLookup(tone: ArrayLike<number>, y: number): number {
  const f = Math.min((clamp01(y) * LEVEL_MAX) / 4, TONE_N - 1);
  const i = Math.min(Math.floor(f), TONE_N - 2);
  return (tone[i] + (tone[i + 1] - tone[i]) * (f - i)) / LEVEL_MAX;
}

function mul3(m: ArrayLike<number>, s: number, v: Vec3): Vec3 {
  return [
    (m[0] * v[0] + m[1] * v[1] + m[2] * v[2]) * s,
    (m[3] * v[0] + m[4] * v[1] + m[5] * v[2]) * s,
    (m[6] * v[0] + m[7] * v[1] + m[8] * v[2]) * s,
  ];
}

// One pixel through every stage: camera RGB (black subtracted, raw white = 1) to display RGB 0..1.
export function develop(cam: Vec3, p: StageParams): Vec3 {
  const fine = wbFineGains(p.wbFine.ab, p.wbFine.gm);
  const wb: Vec3 = [
    clamp01(cam[0] * p.wb[0] * fine[0]),
    clamp01(cam[1] * p.wb[1] * fine[1]),
    clamp01(cam[2] * p.wb[2] * fine[2]),
  ];
  const lin = mul3(p.matrix, 1 / MAT_ONE, mul3(p.base, p.exposure, wb));
  const [y, cb0, cr0] = toYcc(lut(p.gamma, lin[0]), lut(p.gamma, lin[1]), lut(p.gamma, lin[2]));
  const [cb1, cr1] = sixAxis(cb0, cr0, p.sixA1, p.sixD0);
  const out = fromYcc(toneLookup(p.tone, y), (cb1 * p.cbcr[0]) / CBCR_ONE, (cr1 * p.cbcr[1]) / CBCR_ONE);
  return [clamp01(out[0]), clamp01(out[1]), clamp01(out[2])];
}

// Numeric inverse of a monotone table over 0..1, sampled at n points.
export function invertTable(table: ArrayLike<number>, at: (t: ArrayLike<number>, x: number) => number, n: number): Float32Array {
  const fwd = Float32Array.from({ length: n }, (_, i) => at(table, i / (n - 1)));
  const inv = new Float32Array(n);
  let k = 0;
  for (let i = 0; i < n; i++) {
    const v = i / (n - 1);
    while (k < n - 2 && fwd[k + 1] < v) k++;
    const lo = fwd[k];
    const hi = fwd[k + 1];
    const t = hi > lo ? clamp01((v - lo) / (hi - lo)) : 0;
    inv[i] = (k + t) / (n - 1);
  }
  return inv;
}

function invLookup(inv: Float32Array, x: number): number {
  const f = clamp01(x) * (inv.length - 1);
  const i = Math.min(Math.floor(f), inv.length - 2);
  return inv[i] + (inv[i + 1] - inv[i]) * (f - i);
}

const INV_N = 4096;

// Approximate inverse of the stock stages for a display-referred (JPEG) pixel: the linear RGB that
// develop() with LINEAR_SOURCE and the stock look maps back to about the same pixel. The six-axis
// stage is undone with the negated rotation and reciprocal gain at the output hue.
export class StockInverse {
  readonly tone = invertTable(STOCK_TONE, toneLookup, INV_N);
  readonly gamma = invertTable(STOCK_GAMMA, lut, INV_N);

  pixel(rgb: Vec3): Vec3 {
    const [y, cb0, cr0] = toYcc(rgb[0], rgb[1], rgb[2]);
    const cb1 = (cb0 * CBCR_ONE) / STOCK_CBCR[0];
    const cr1 = (cr0 * CBCR_ONE) / STOCK_CBCR[1];
    const { gain, rot } = sixAxisAt(Math.atan2(cr1, cb1), STOCK_SIX_A1, STOCK_SIX_D0);
    const [cb2, cr2] = rotate(cb1, cr1, 1 / Math.max(gain, 1e-3), -rot);
    const g = fromYcc(invLookup(this.tone, y), cb2, cr2);
    return [invLookup(this.gamma, g[0]), invLookup(this.gamma, g[1]), invLookup(this.gamma, g[2])];
  }
}

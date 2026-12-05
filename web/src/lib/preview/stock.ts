// PLACEHOLDER stock model, to be replaced by the bench-fitted model.
//
// The preview needs the camera's stock stages (Natural gamma and Y tone, base matrix, six-axis
// response, WB fine-tune step) to show what a look does. Until they are fitted from our own
// RAW+JPEG pairs, this module stands in with analytic curves and round numbers. Nothing here is
// firmware data. Every stock value the preview uses comes from this one module, except the base
// matrix of an ORF that carries its own (maker note ColorMatrix); BASE_MATRIX is the fallback.

import { linearToSrgb } from "../fit/colour";

export type Vec3 = [number, number, number];
// Row-major 3x3, out = M x in.
export type Mat3 = [number, number, number, number, number, number, number, number, number];

export const IDENTITY3: Mat3 = [1, 0, 0, 0, 1, 0, 0, 0, 1];

// Output level range of the gamma and tone stages (10 bits), as on the camera.
export const LEVEL_MAX = 0x3ff;
// Gamma LUT length: one entry per 12-bit linear level.
export const GAMMA_N = 4096;
// Stock tone tables: u16[256] of output levels, entry i at Y level 4 i.
export const TONE_N = 256;

// Linear gain from raw to the gamma input; raw white (after WB) maps to 1.0 times this.
export const EXPOSURE = 2.0;

// Camera RGB to linear RGB when the ORF does not carry its own matrix: a mild saturation boost.
export const BASE_MATRIX: Mat3 = [1.5, -0.4, -0.1, -0.2, 1.4, -0.2, 0.0, -0.4, 1.4];

// The sRGB transfer curve, linear 0..1 to output levels.
export const STOCK_GAMMA: Uint16Array = Uint16Array.from({ length: GAMMA_N }, (_, i) =>
  Math.round(linearToSrgb(i / (GAMMA_N - 1)) * LEVEL_MAX),
);

// Natural Y tone: a gentle S-curve y = t - k sin(2 pi t) / (2 pi), monotone for k < 1.
const TONE_S = 0.2;
export const STOCK_TONE: Uint16Array = Uint16Array.from({ length: TONE_N }, (_, i) => {
  const t = Math.min(1, (4 * i) / LEVEL_MAX);
  return Math.round((t - (TONE_S * Math.sin(2 * Math.PI * t)) / (2 * Math.PI)) * LEVEL_MAX);
});

// Cb/Cr gain table: 11 pairs in the camera's units (282 = 1.0), indexed by the user's saturation
// step + 5; 10 % per step. The preview shows step 0.
export const CBCR_ONE = 282;
export const CBCR_STEP0 = 5;
export const STOCK_CBCR_TABLE: [number, number][] = Array.from({ length: 11 }, (_, i) => {
  const g = Math.round(CBCR_ONE * (1 + 0.1 * (i - CBCR_STEP0)));
  return [g, g];
});
export const STOCK_CBCR = STOCK_CBCR_TABLE[CBCR_STEP0];

// Six-axis arrays by sector R, Y, G, C, B, M: chroma (A1) and hue (D0). The model takes 0 as neutral.
export const STOCK_SIX_A1 = [0, 0, 0, 0, 0, 0];
export const STOCK_SIX_D0 = [0, 0, 0, 0, 0, 0];
// A1 +127 measured about x1.4 chroma; D0 +127 about -60..-75 degrees of hue.
export const SIX_A1_GAIN_PER_UNIT = 0.4 / 127;
export const SIX_D0_DEG_PER_UNIT = -67.5 / 127;

// WB fine-tune: gain change per camera step (A-B toward amber, G-M toward green), in stops.
export const WB_AB_STOPS_PER_STEP = 0.04;
export const WB_GM_STOPS_PER_STEP = 0.03;

export function wbFineGains(ab: number, gm: number): Vec3 {
  return [2 ** (WB_AB_STOPS_PER_STEP * ab), 2 ** (WB_GM_STOPS_PER_STEP * gm), 2 ** (-WB_AB_STOPS_PER_STEP * ab)];
}

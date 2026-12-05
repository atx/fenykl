// Fast sampled luminance and RGB histogram of a linear image through the preview stage model.
// Samples at most ~4096 pixels so it updates interactively behind the tone curve without GPU stalls.
import type { LinearImage } from "../raw/bin";
import { KB, KR, type StageParams, develop } from "./stages";

export const HIST_BINS = 64;
const KG = 1 - KR - KB;
const TARGET_SAMPLES = 4096;

export interface Histogram {
  luma: Float32Array; // 0..1 normalized per bin
  r: Float32Array;
  g: Float32Array;
  b: Float32Array;
  clipLow: number; // fraction of pixels at black
  clipHigh: number; // fraction of pixels at white
}

export function computeHistogram(image: LinearImage, params: StageParams): Histogram {
  const luma = new Float32Array(HIST_BINS);
  const r = new Float32Array(HIST_BINS);
  const g = new Float32Array(HIST_BINS);
  const b = new Float32Array(HIST_BINS);
  const { width, height, rgb } = image;
  const total = width * height;
  if (total === 0) return { luma, r, g, b, clipLow: 0, clipHigh: 0 };

  const stride = Math.max(1, Math.floor(Math.sqrt(total / TARGET_SAMPLES)));
  let count = 0;
  let low = 0;
  let high = 0;
  const last = HIST_BINS - 1;

  for (let y = 0; y < height; y += stride) {
    const row = y * width;
    for (let x = 0; x < width; x += stride) {
      const o = (row + x) * 3;
      const out = develop([rgb[o], rgb[o + 1], rgb[o + 2]], params);
      const yv = KR * out[0] + KG * out[1] + KB * out[2];
      luma[Math.min(last, Math.floor(yv * HIST_BINS))]++;
      r[Math.min(last, Math.floor(out[0] * HIST_BINS))]++;
      g[Math.min(last, Math.floor(out[1] * HIST_BINS))]++;
      b[Math.min(last, Math.floor(out[2] * HIST_BINS))]++;
      if (yv <= 0.01) low++;
      if (yv >= 0.99) high++;
      count++;
    }
  }

  // Normalize against the 97th-percentile bin so one solid patch does not flatten the curve.
  const sorted = Float32Array.from(luma).sort();
  const peak = Math.max(1, sorted[Math.floor(HIST_BINS * 0.96)], sorted[last] * 0.45);
  for (let i = 0; i < HIST_BINS; i++) {
    luma[i] = Math.min(1, luma[i] / peak);
    r[i] = Math.min(1, r[i] / peak);
    g[i] = Math.min(1, g[i] / peak);
    b[i] = Math.min(1, b[i] / peak);
  }
  return { luma, r, g, b, clipLow: count ? low / count : 0, clipHigh: count ? high / count : 0 };
}

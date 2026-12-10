// Half-size preview image from a Bayer mosaic: each 2x2 CFA block becomes one RGB pixel.
import type { Cfa, Crop } from "./orf";

export interface LinearImage {
  width: number;
  height: number;
  // Interleaved RGB, black subtracted, raw white = 1.0 (no WB).
  rgb: Float32Array;
}

// Display position of source pixel (x, y) of a w x h image for TIFF orientations 1, 3, 6 and 8; the
// mirrored ones (2, 4, 5, 7) are shown unmirrored.
function orient(orientation: number, w: number, h: number): { ow: number; oh: number; at: (x: number, y: number) => number } {
  switch (orientation) {
    case 3:
      return { ow: w, oh: h, at: (x, y) => (h - 1 - y) * w + (w - 1 - x) };
    case 6:
      return { ow: h, oh: w, at: (x, y) => x * h + (h - 1 - y) };
    case 8:
      return { ow: h, oh: w, at: (x, y) => (w - 1 - x) * h + y };
    default:
      return { ow: w, oh: h, at: (x, y) => y * w + x };
  }
}

export function binHalf(
  raw: Uint16Array,
  rawWidth: number,
  crop: Crop,
  cfa: Cfa,
  black: [number, number, number, number],
  white: number,
  orientation: number,
): LinearImage {
  const w = crop.width >> 1;
  const h = crop.height >> 1;
  const { ow, oh, at } = orient(orientation, w, h);
  const rgb = new Float32Array(w * h * 3);
  // Per block position k (0..3, row-major), the CFA site of the crop's own phase.
  const site = [0, 1, 2, 3].map((k) => (((crop.top + (k >> 1)) & 1) << 1) | ((crop.left + (k & 1)) & 1));
  const scale = site.map((s) => 1 / (white - black[s]));
  // Weight of each block position in R, G, B: the two greens are averaged.
  const chan = site.map((s) => cfa[s]);
  if (chan.filter((c) => c === 1).length !== 2) throw new Error(`unsupported CFA ${cfa.join(",")}`);
  const weight = chan.map((c) => (c === 1 ? 0.5 : 1));
  for (let y = 0; y < h; y++) {
    const r0 = (crop.top + 2 * y) * rawWidth + crop.left;
    const r1 = r0 + rawWidth;
    for (let x = 0; x < w; x++) {
      const o = at(x, y) * 3;
      for (let k = 0; k < 4; k++) {
        const v = (raw[(k < 2 ? r0 : r1) + 2 * x + (k & 1)] - black[site[k]]) * scale[k];
        rgb[o + chan[k]] += (v > 0 ? v : 0) * weight[k];
      }
    }
  }
  return { width: ow, height: oh, rgb };
}

// The next mipmap level: each pixel the mean of a 2x2 block (an odd last row or column is averaged
// with itself), size halved and rounded down, at least 1.
export function halve(img: LinearImage): LinearImage {
  const w = Math.max(1, img.width >> 1);
  const h = Math.max(1, img.height >> 1);
  const rgb = new Float32Array(w * h * 3);
  const src = img.rgb;
  for (let y = 0; y < h; y++) {
    const y0 = Math.min(2 * y, img.height - 1);
    const y1 = Math.min(2 * y + 1, img.height - 1);
    for (let x = 0; x < w; x++) {
      const x0 = Math.min(2 * x, img.width - 1);
      const x1 = Math.min(2 * x + 1, img.width - 1);
      const a = (y0 * img.width + x0) * 3;
      const b = (y0 * img.width + x1) * 3;
      const c = (y1 * img.width + x0) * 3;
      const d = (y1 * img.width + x1) * 3;
      const o = (y * w + x) * 3;
      for (let k = 0; k < 3; k++) rgb[o + k] = (src[a + k] + src[b + k] + src[c + k] + src[d + k]) / 4;
    }
  }
  return { width: w, height: h, rgb };
}

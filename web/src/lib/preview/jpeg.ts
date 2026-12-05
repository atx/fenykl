// JPEG fallback: an sRGB picture taken back through an approximate inverse of the stock stages, so
// "before" shows about the JPEG itself. Approximate: the JPEG already carries the camera's stock
// processing, clipping and 8-bit rounding, which no inverse undoes exactly.
import type { LinearImage } from "../raw/bin";
import { StockInverse } from "./stages";

export const PREVIEW_LONG_SIDE = 2048;

// Linear RGB of 8-bit RGBA pixels under the stock-model inverse.
export function jpegToLinear(rgba: Uint8ClampedArray, width: number, height: number): LinearImage {
  const inv = new StockInverse();
  const rgb = new Float32Array(width * height * 3);
  for (let i = 0, o = 0; i < rgba.length; i += 4, o += 3) {
    const p = inv.pixel([rgba[i] / 255, rgba[i + 1] / 255, rgba[i + 2] / 255]);
    rgb[o] = p[0];
    rgb[o + 1] = p[1];
    rgb[o + 2] = p[2];
  }
  return { width, height, rgb };
}

export async function decodeJpeg(blob: Blob): Promise<LinearImage> {
  const probe = await createImageBitmap(blob);
  const k = Math.min(1, PREVIEW_LONG_SIDE / Math.max(probe.width, probe.height));
  const w = Math.max(1, Math.round(probe.width * k));
  const h = Math.max(1, Math.round(probe.height * k));
  const canvas = new OffscreenCanvas(w, h);
  const ctx = canvas.getContext("2d");
  if (!ctx) throw new Error("no 2D canvas for decoding the JPEG");
  ctx.drawImage(probe, 0, 0, w, h);
  probe.close();
  return jpegToLinear(ctx.getImageData(0, 0, w, h).data, w, h);
}

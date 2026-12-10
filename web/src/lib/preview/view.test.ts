import { existsSync, readFileSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { decodeOrf } from "../raw/decode";
import { parseOrf } from "../raw/orf";
import { computeViewUv } from "./gl";
import { HIST_BINS, computeHistogram } from "./histogram";
import { SAMPLE_SCENES } from "./samples";
import { LINEAR_SOURCE, stageParams, stockLook } from "./stages";

describe("computeViewUv", () => {
  it("matches cover and contain scaling and clamps pan to image bounds", () => {
    // 1000x500 canvas, 400x300 (4:3) image
    const cover = computeViewUv(1000, 500, 400, 300, { fit: "cover", zoom: 1, panX: 0, panY: 0 });
    // Cover fills width: visible height is 2/3 of image, so maxPanY > 0 and maxPanX == 0.
    expect(cover.maxPanX).toBeCloseTo(0, 6);
    expect(cover.maxPanY).toBeGreaterThan(0.1);

    const contain = computeViewUv(1000, 500, 400, 300, { fit: "contain", zoom: 1, panX: 0.5, panY: 0.5 });
    // Contain at zoom 1 fits the whole image inside the canvas: no pan possible.
    expect(contain.maxPanX).toBe(0);
    expect(contain.maxPanY).toBe(0);

    const zoomed = computeViewUv(1000, 500, 400, 300, { fit: "contain", zoom: 2, panX: 10, panY: -10 });
    expect(zoomed.maxPanX).toBeGreaterThan(0);
    expect(zoomed.maxPanY).toBeGreaterThan(0);
    // Extreme pan is clamped cleanly.
    expect(zoomed.ox).toBeCloseTo(0.5 - (1000 / 2) * zoomed.sx + zoomed.maxPanX, 6);
  });
});

describe("computeHistogram", () => {
  it("produces normalized bins and clipping fractions for a linear ramp", () => {
    const w = 32;
    const h = 32;
    const rgb = new Float32Array(w * h * 3);
    for (let i = 0; i < w * h; i++) {
      const v = i / (w * h - 1);
      rgb[i * 3] = v;
      rgb[i * 3 + 1] = v;
      rgb[i * 3 + 2] = v;
    }
    const hist = computeHistogram({ width: w, height: h, rgb }, stageParams(LINEAR_SOURCE, stockLook()));
    expect(hist.luma.length).toBe(HIST_BINS);
    expect(Math.max(...hist.luma)).toBe(1);
    expect(hist.clipLow).toBeGreaterThan(0);
    expect(hist.clipHigh).toBeGreaterThan(0);
  });
});

describe("SAMPLE_SCENES", () => {
  it("points only to bundled sample files and thumbnails present in public/samples", () => {
    expect(SAMPLE_SCENES.length).toBeGreaterThanOrEqual(10);
    for (const s of SAMPLE_SCENES) {
      const full = new URL(`../../../public/samples/${s.file}`, import.meta.url);
      const thumb = new URL(`../../../public/samples/thumbs/${s.thumbFile}`, import.meta.url);
      expect(existsSync(full), `missing ${s.file}`).toBe(true);
      expect(existsSync(thumb), `missing thumb ${s.thumbFile}`).toBe(true);
    }
  });

  it("parses bundled ir-park.orf with upright 90 deg CCW orientation", () => {
    const bytes = new Uint8Array(readFileSync(new URL("../../../public/samples/ir-park.orf", import.meta.url)));
    const info = parseOrf(bytes);
    expect(info.orientation).toBe(8);
    expect(info.crop.width).toBeGreaterThan(0);
    expect(info.crop.height).toBeGreaterThan(0);
  });

  it("decodes bundled glass.orf (E-M10 II) to a finite landscape image", () => {
    const bytes = new Uint8Array(readFileSync(new URL("../../../public/samples/glass.orf", import.meta.url)));
    const { image } = decodeOrf(bytes);
    expect(image.width).toBeGreaterThan(image.height);
    expect(image.rgb.length).toBe(image.width * image.height * 3);
    expect(image.rgb.every(Number.isFinite)).toBe(true);
  });

  it("decodes bundled ir-park.orf to a finite, upright image", () => {
    const bytes = new Uint8Array(readFileSync(new URL("../../../public/samples/ir-park.orf", import.meta.url)));
    const { image } = decodeOrf(bytes);
    expect(image.height).toBeGreaterThan(image.width);
    expect(image.rgb.length).toBe(image.width * image.height * 3);
    expect(image.rgb.every(Number.isFinite)).toBe(true);
  });
});

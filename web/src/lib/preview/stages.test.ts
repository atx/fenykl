import { describe, expect, it } from "vitest";
import {
  LINEAR_SOURCE,
  type LookParams,
  MAT_ONE,
  SECTOR_ANGLES,
  StockInverse,
  develop,
  sectorWeights,
  sixAxis,
  stageParams,
  stockLook,
  toYcc,
} from "./stages";
import { BASE_MATRIX, IDENTITY3, LEVEL_MAX, STOCK_TONE, type Vec3 } from "./stock";

function grid(steps: number): Vec3[] {
  const out: Vec3[] = [];
  for (let r = 0; r <= steps; r++)
    for (let g = 0; g <= steps; g++) for (let b = 0; b <= steps; b++) out.push([r / steps, g / steps, b / steps]);
  return out;
}

function chroma(rgb: Vec3): number {
  const [, cb, cr] = toYcc(...rgb);
  return Math.hypot(cb, cr);
}

describe("six-axis sectors", () => {
  it("finds a sector for every hue and puts each centre at weight 0", () => {
    for (let a = -Math.PI; a < Math.PI; a += 0.01) {
      const { i, j, t } = sectorWeights(a);
      expect(j).toBe((i + 1) % 6);
      expect(t).toBeGreaterThanOrEqual(0);
      expect(t).toBeLessThanOrEqual(1);
    }
    SECTOR_ANGLES.forEach((a, k) => {
      const w = sectorWeights(a);
      expect(w.t === 0 ? w.i : w.t === 1 ? w.j : -1).toBe(k);
    });
  });

  it("acts on the chosen sector only and blends across the M-R wrap", () => {
    const a1 = [127, 0, 0, 0, 0, 0];
    const red = toYcc(1, 0, 0);
    const [cb, cr] = sixAxis(red[1], red[2], a1, [0, 0, 0, 0, 0, 0]);
    expect(Math.hypot(cb, cr) / Math.hypot(red[1], red[2])).toBeCloseTo(1.4, 6);
    const cyan = toYcc(0, 1, 1);
    expect(sixAxis(cyan[1], cyan[2], a1, [0, 0, 0, 0, 0, 0])).toEqual([cyan[1], cyan[2]]);
    // Halfway between magenta (5) and red (0) in hue: half the red gain.
    const mid = (SECTOR_ANGLES[5] + SECTOR_ANGLES[0]) / 2;
    const [hb, hr] = sixAxis(Math.cos(mid), Math.sin(mid), a1, [0, 0, 0, 0, 0, 0]);
    expect(Math.hypot(hb, hr)).toBeCloseTo(1.2, 6);
  });

  it("turns hue by the D0 model", () => {
    const red = toYcc(1, 0, 0);
    const [cb, cr] = sixAxis(red[1], red[2], [0, 0, 0, 0, 0, 0], [127, 0, 0, 0, 0, 0]);
    const turned = ((Math.atan2(cr, cb) - Math.atan2(red[2], red[1])) * 180) / Math.PI;
    expect(turned).toBeCloseTo(-67.5, 6);
  });
});

describe("develop", () => {
  const stock = stageParams({ wb: [1.6, 1, 2.1], exposure: 1.3, base: BASE_MATRIX }, stockLook());

  it("keeps neutrals neutral under any white-preserving look", () => {
    const look: LookParams = {
      ...stockLook(),
      matrix: [MAT_ONE + 40, -30, -10, 20, MAT_ONE - 50, 30, -60, 10, MAT_ONE + 50],
      sixA1: [80, -40, 20, 127, -127, 10],
      sixD0: [-50, 30, 127, 0, -10, 60],
      cbcr: [400, 150],
    };
    const p = stageParams(stock, look);
    for (const v of [0, 0.05, 0.2, 0.5, 0.9]) {
      // Camera values that become grey after WB.
      const out = develop([v / 1.6, v, v / 2.1], p);
      expect(out[0]).toBeCloseTo(out[1], 5);
      expect(out[2]).toBeCloseTo(out[1], 5);
    }
  });

  it("monochrome Cb/Cr gains give grey for every colour", () => {
    const p = stageParams(stock, { ...stockLook(), cbcr: [0, 0] });
    for (const c of grid(4)) {
      const out = develop(c, p);
      expect(chroma(out)).toBeLessThan(1e-9);
    }
  });

  it("a brighter tone table only raises luma", () => {
    const tone = STOCK_TONE.map((v) => Math.min(LEVEL_MAX, v + 100));
    const brighter = stageParams(stock, { ...stockLook(), tone });
    for (const c of grid(3)) {
      const a = toYcc(...develop(c, stock));
      const b = toYcc(...develop(c, brighter));
      expect(b[0]).toBeGreaterThanOrEqual(a[0] - 1e-9);
    }
  });

  it("applies the look matrix after the base matrix", () => {
    // A look that swaps R and G, on a base that is not symmetric in R and G; the identity tone
    // table keeps the luma change from bending the result.
    const swap = [0, MAT_ONE, 0, MAT_ONE, 0, 0, 0, 0, MAT_ONE];
    const tone = Array.from({ length: 256 }, (_, i) => 4 * i);
    const src = { wb: [1, 1, 1] as Vec3, exposure: 1, base: [0.8, 0.2, 0, 0, 1, 0, 0, 0, 1] as typeof IDENTITY3 };
    const swapped = develop([0.3, 0.1, 0.2], stageParams(src, { ...stockLook(), tone, matrix: swap }));
    const plain = develop([0.3, 0.1, 0.2], stageParams(src, { ...stockLook(), tone }));
    expect(swapped[0]).toBeCloseTo(plain[1], 9);
    expect(swapped[1]).toBeCloseTo(plain[0], 9);
  });
});

describe("JPEG stock inverse", () => {
  it("round-trips display pixels through the stock stages", () => {
    const inv = new StockInverse();
    const p = stageParams(LINEAR_SOURCE, stockLook());
    let worst = 0;
    let worstInner = 0;
    for (const c of grid(10)) {
      const back = develop(inv.pixel(c), p);
      const err = Math.max(...back.map((v, i) => Math.abs(v - c[i])));
      worst = Math.max(worst, err);
      if (c.every((v) => v >= 0.1 && v <= 0.9)) worstInner = Math.max(worstInner, err);
    }
    expect(worstInner).toBeLessThan(0.005);
    // Saturated colours whose luma the tone curve moves leave the RGB cube and clip.
    expect(worst).toBeLessThan(0.05);
  });
});

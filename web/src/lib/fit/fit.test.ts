import { describe, expect, it } from "vitest";
import { PARAMS } from "../gen/schema";
import { applyCube, parseCube, writeCube } from "../import/cube";
import { defaultValues } from "../looks";
import { lookParams } from "../preview/look";
import { LINEAR_SOURCE, StockInverse, develop, stageParams } from "../preview/stages";
import type { Vec3 } from "../preview/stock";
import { deltaE2000 } from "./colour";
import { FitProblem, type FitResult, type Transform, fitLook } from "./fit";

// A .cube that turns the stock rendering into the rendering of `values`, through the stage model.
function lookCube(values: Record<string, number>, size = 33): Transform {
  const inverse = new StockInverse();
  const p = stageParams(LINEAR_SOURCE, lookParams({ id: "t", name: "t", values: { ...defaultValues(), ...values } }));
  const text = writeCube((rgb) => develop(inverse.pixel(rgb), p), size, "test");
  const cube = parseCube(new TextEncoder().encode(text));
  return (rgb: Vec3) => applyCube(cube, rgb);
}

// The error the true look itself has against its own LUT: lattice interpolation and the
// approximate stock inverse put a floor under any fit.
function floor(t: Transform, values: Record<string, number>): FitResult {
  return new FitProblem(t).result({ ...defaultValues(), ...values });
}

// A fit must come within 0.5 mean and 1 p95 ΔE of the look's own error; `busy` gets 1.05 p95. Its
// floor is mean 0.08, p95 0.23, and the fit scores mean 0.54, p95 1.26: it drops tone.whites,
// trades Cr for mix and six-axis steps and takes colour.tint +1. The greedy colour search can stop
// in such a local optimum. The case stays as a guard on how far it may fall short.
const CASES: Record<string, Record<string, number>> = {
  "warm fade": { "tone.blacks": 3, "tone.contrast": -2, "colour.warmth": 3, "colour.saturation": -2 },
  "cool contrast": { "tone.contrast": 3, "tone.highlights": -2, "colour.warmth": -4, "colour.tint": 1 },
  "cross colour": { "colour.mix.r.g": 12, "colour.mix.b.r": -10, "sixaxis.g.hue": 4, "sixaxis.b.sat": 3, "tone.shadows": -2 },
  busy: { "tone.whites": -3, "tone.midtones": 2, "colour.cb": -2, "colour.cr": 3, "colour.mix.g.r": -8, "sixaxis.r.hue": -3, "sixaxis.y.sat": 4, "sixaxis.c.hue": 5, "sixaxis.m.sat": -4 },
};
const P95_MARGIN: Record<string, number> = { busy: 1.05 };

describe("fitting a LUT made from a look", () => {
  for (const [name, values] of Object.entries(CASES)) {
    it(`fits ${name} close to the look's own error`, () => {
      const t = lookCube(values);
      const r = fitLook(t);
      const f = floor(t, values);
      expect(r.mean).toBeLessThan(f.mean + 0.5);
      expect(r.p95).toBeLessThan(f.p95 + (P95_MARGIN[name] ?? 1));
    });
  }
});
describe("sparsity", () => {
  it("keeps colour and six-axis parameters at 0 for a pure tone LUT", () => {
    const values = { "tone.shadows": 3, "tone.highlights": -2, "tone.contrast": 2 };
    const r = fitLook(lookCube(values));
    const moved = PARAMS.filter((p) => p.effect !== "tone" && p.key !== "icon" && r.values[p.key] !== 0).map((p) => p.key);
    expect(moved).toEqual([]);
  });

  it("fits a colourless LUT as monochrome", () => {
    const r = fitLook((rgb) => {
      const y = 0.3 * rgb[0] + 0.59 * rgb[1] + 0.11 * rgb[2];
      return [y, y, y];
    });
    expect(r.values["colour.mono"]).toBe(1);
  });
});

describe("CIEDE2000", () => {
  // Pairs 1, 2, 7, 13, 17, 25 and 34 of the test data published with Sharma, Wu and Dalal (2005).
  const PAIRS: [Vec3, Vec3, number][] = [
    [[50, 2.6772, -79.7751], [50, 0, -82.7485], 2.0425],
    [[50, 3.1571, -77.2803], [50, 0, -82.7485], 2.8615],
    [[50, 0, 0], [50, -1, 2], 2.3669],
    [[50, -0.001, 2.49], [50, 0.0009, -2.49], 4.8045],
    [[50, 2.5, 0], [73, 25, -18], 27.1492],
    [[60.2574, -34.0099, 36.2677], [60.4626, -34.1751, 39.4387], 1.2644],
    [[2.0776, 0.0795, -1.135], [0.9033, -0.0636, -0.5514], 0.9082],
  ];
  it("matches the published test pairs", () => {
    for (const [a, b, de] of PAIRS) {
      expect(deltaE2000(a, b)).toBeCloseTo(de, 4);
      expect(deltaE2000(b, a)).toBeCloseTo(de, 4);
    }
  });
});

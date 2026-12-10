import { describe, expect, it } from "vitest";
import { PARAMS } from "./gen/schema";
import { toneKnot, toneValue, wheelValues, wheelVertex } from "./instruments";

const range = (key: string) => {
  const p = PARAMS.find((q) => q.key === key);
  if (!p) throw new Error(key);
  return Array.from({ length: p.max - p.min + 1 }, (_, i) => p.min + i);
};

describe("tone curve knots", () => {
  it("give back their value when grabbed without moving, at any contrast", () => {
    const keys = ["tone.blacks", "tone.shadows", "tone.midtones", "tone.highlights", "tone.whites"];
    for (const c of range("tone.contrast")) {
      keys.forEach((key, k) => {
        for (const v of range(key)) expect(toneValue(k, toneKnot(k, v, c), c), `${key}=${v} contrast ${c}`).toBe(v);
      });
    }
  });

  it("move by the motion", () => {
    const p = toneKnot(2, 1, 0);
    expect(toneValue(2, { x: p.x, y: p.y + 24 }, 0)).toBe(3);
  });
});

describe("six-axis wheel vertices", () => {
  it("give back their values when grabbed without moving, in every sector", () => {
    for (let s = 0; s < 6; s++) {
      for (const hue of range("sixaxis.r.hue")) {
        for (const sat of range("sixaxis.r.sat")) {
          expect(wheelValues(s * 60, wheelVertex(s * 60, hue, sat, 10), 10), `sector ${s} ${hue}/${sat}`).toEqual({ hue, sat });
        }
      }
    }
  });
});

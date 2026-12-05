// The compiler against the C code's results in tests/data/looks/compile, bit for bit.
import { readFileSync, readdirSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { PARAMS } from "../gen/schema";
import { defaultValues } from "../looks";
import { cbcrTable, cbcrPair, div, matrixBlend, matrixFit, matrixMul, mixMatrix, sharpTable, sixaxis, toneCompose, toneMap, wb } from "./compile";

const DIR = new URL("../../../../tests/data/looks/compile/", import.meta.url);

type Case = Record<string, any>;

function cases(kind: string): [string, Case][] {
  const data = JSON.parse(readFileSync(new URL(`${kind}.json`, DIR), "utf8"));
  return data.cases.map((c: Case) => [c.name, c]);
}

// Defaults with the case's non-default parameters (bools as true/false).
function values(c: Case): Record<string, number> {
  const v = defaultValues();
  for (const [k, x] of Object.entries(c.params ?? {})) {
    if (!(k in v)) throw new Error(`unknown key ${k}`);
    v[k] = Number(x);
  }
  return v;
}

const KINDS: Record<string, (c: Case) => void> = {
  tone: (c) => expect(toneMap(values(c))).toEqual(c.map),
  compose: (c) => expect(toneCompose(toneMap(values(c)), c.ts)).toEqual(c.out),
  mix: (c) => expect(mixMatrix(values(c))).toEqual(c.matrix),
  fit: (c) => {
    const r = matrixFit(c.l, c.p, c.swap);
    expect(r.t).toBe(c.t);
    expect(r.matrix).toEqual(c.matrix);
    expect(c.p.map((p: number[]) => matrixMul(r.matrix, p, c.swap))).toEqual(c.out);
  },
  cbcr: (c) => {
    expect(cbcrPair(values(c))).toEqual(c.pair);
    expect(cbcrTable(values(c), c.stock)).toEqual(c.table);
  },
  wb: (c) => expect(wb(values(c), c.user_ab, c.user_gm)).toEqual({ ab: c.ab, gm: c.gm }),
  sixaxis: (c) => expect(sixaxis(values(c), c.stock_a1, c.stock_d0)).toEqual({ a1: c.a1, d0: c.d0 }),
  sharp: (c) => expect(sharpTable(values(c).sharpness, c.stock)).toEqual(c.table),
};

describe("compile vectors", () => {
  it("covers every vector file", () => {
    const files = readdirSync(DIR).filter((f) => f.endsWith(".json")).map((f) => f.slice(0, -5));
    expect(files.sort()).toEqual(Object.keys(KINDS).sort());
  });

  for (const [kind, check] of Object.entries(KINDS)) {
    const all = cases(kind);
    it(`${kind} has cases`, () => expect(all.length).toBeGreaterThan(0));
    it.each(all)(`${kind} %s`, (_, c) => check(c));
  }
});

describe("bounds", () => {
  // The int32 checks inside the compiler throw if any intermediate could leave the C code's range.
  it("keeps every tone corner within int32 and monotone", () => {
    const keys = ["tone.blacks", "tone.shadows", "tone.midtones", "tone.highlights", "tone.whites", "tone.contrast"];
    const ranges = keys.map((k) => PARAMS.find((p) => p.key === k)!).map((p) => [p.min, 0, p.max]);
    for (let n = 0; n < 3 ** keys.length; n++) {
      const v = defaultValues();
      keys.forEach((k, i) => (v[k] = ranges[i][Math.trunc(n / 3 ** i) % 3]));
      const a = toneMap(v);
      for (let j = 1; j < a.length; j++) expect(a[j]).toBeGreaterThanOrEqual(a[j - 1]);
      expect(a.every((x) => x >= 0 && x <= 1024)).toBe(true);
    }
  });
});

describe("no negative zero", () => {
  // toEqual treats -0 and 0 alike; Object.is does not, and a -0 would leak into JSON-free maths.
  it("rounds small negative quotients to +0", () => {
    expect(Object.is(div(-1, 128), 0)).toBe(true);
    const m = matrixBlend([128, -1, 0, 0, 128, 0, 0, 0, 128], 1);
    expect(m.every((v) => !Object.is(v, -0))).toBe(true);
    expect(m).toEqual([128, 0, 0, 0, 128, 0, 0, 0, 128]);
  });
});

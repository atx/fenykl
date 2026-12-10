// Fits look parameters to a colour transform of the stock rendering (an imported LUT or preset).
// The target of test colour x is transform(stock(x)); the fit searches the look parameters so that
// the look's rendering of x matches it, scored in CIEDE2000. It reaches the camera model only
// through the preview's stage functions, so it follows any change of the stock stages.
import { PARAMS, type Param } from "../gen/schema";
import { defaultValues } from "../looks";
import { lookParams } from "../preview/look";
import { LINEAR_SOURCE, type StageParams, StockInverse, develop, stageParams, stockLook } from "../preview/stages";
import type { Vec3 } from "../preview/stock";
import { clamp01, deltaE2000, rgbToLab } from "./colour";
import { testColours } from "./testset";

// Display RGB of the stock rendering to the wanted display RGB, both 0..1.
export type Transform = (rgb: Vec3) => Vec3;

// Sparsity penalty, in units of mean ΔE: a parameter must earn L0 for leaving 0, and pays L1 per
// full range of travel, so parameters the transform does not need stay at 0.
const L0 = 0.03;
const L1 = 0.05;
// Targets with no colour (max CIELAB chroma below this) are fitted as monochrome.
const MONO_CHROMA = 4;
const MAX_SWEEPS = 8;
// A parameter with a wider range is scanned on a coarse grid first, then around its best value.
const SCAN_POINTS = 21;

export type Metric = "de2000" | "greys";

// Fitted in stages, each adding its effect's parameters to those of the stages before. Tone is
// fitted on the lightness of the greys alone first, so that colour errors do not pull it off.
export const STAGES: readonly { label: string; effect: string; metric: Metric }[] = [
  { label: "tone", effect: "tone", metric: "greys" },
  { label: "colour", effect: "colour", metric: "de2000" },
  { label: "six-axis", effect: "sixaxis", metric: "de2000" },
];

const FITTED = PARAMS.filter((p) => p.type === "int" && STAGES.some((s) => s.effect === p.effect));

export interface GroupScore {
  group: string;
  mean: number;
  p95: number;
}

export interface FitResult {
  values: Record<string, number>;
  mean: number; // mean ΔE2000 over the test colours
  p95: number;
  groups: GroupScore[];
}

export interface FitProgress {
  stage: string;
  done: number; // 0..1
  mean: number; // mean ΔE2000 of the best values so far
}

function percentile(xs: readonly number[], q: number): number {
  const s = [...xs].sort((a, b) => a - b);
  return s[Math.min(s.length - 1, Math.max(0, Math.ceil(q * s.length) - 1))];
}

function mean(xs: readonly number[]): number {
  return xs.reduce((a, b) => a + b, 0) / xs.length;
}

export function penalty(values: Readonly<Record<string, number>>): number {
  let s = 0;
  for (const p of FITTED) {
    const v = values[p.key];
    if (v !== 0) s += L0 + (L1 * Math.abs(v)) / Math.max(Math.abs(p.min), p.max);
  }
  return s;
}

// The test colours, their inputs to the stage model and their targets.
export class FitProblem {
  readonly inputs: Vec3[];
  readonly groups: string[];
  readonly targets: Vec3[]; // CIELAB
  readonly mono: boolean;
  readonly greys: number[]; // indices of the neutral ramp

  constructor(transform: Transform) {
    const inverse = new StockInverse();
    const stock = stageParams(LINEAR_SOURCE, stockLook());
    const colours = testColours();
    this.groups = colours.map((c) => c.group);
    this.greys = colours.flatMap((c, i) => (c.group === "greys" ? [i] : []));
    // The inverse is approximate: the stock side is the stock rendering of the input, not the colour.
    this.inputs = colours.map((c) => inverse.pixel(c.rgb));
    this.targets = this.inputs.map((x) => {
      const t = transform(develop(x, stock));
      if (!t.every(Number.isFinite)) throw new Error(`the imported file maps a test colour to ${t.join(", ")}, not to a colour`);
      return rgbToLab([clamp01(t[0]), clamp01(t[1]), clamp01(t[2])]);
    });
    this.mono = this.targets.every(([, a, b]) => Math.hypot(a, b) < MONO_CHROMA);
  }

  rendering(values: Readonly<Record<string, number>>): StageParams {
    return stageParams(LINEAR_SOURCE, lookParams({ id: "fit", name: "fit", values }));
  }

  // ΔE2000 of each test colour between the look's rendering and the target.
  errors(values: Readonly<Record<string, number>>): number[] {
    const p = this.rendering(values);
    return this.inputs.map((x, i) => deltaE2000(rgbToLab(develop(x, p)), this.targets[i]));
  }

  // CIELAB lightness difference of each grey.
  greyErrors(values: Readonly<Record<string, number>>): number[] {
    const p = this.rendering(values);
    return this.greys.map((i) => Math.abs(rgbToLab(develop(this.inputs[i], p))[0] - this.targets[i][0]));
  }

  score(values: Readonly<Record<string, number>>, metric: Metric = "de2000"): number {
    return mean(metric === "de2000" ? this.errors(values) : this.greyErrors(values)) + penalty(values);
  }

  result(values: Record<string, number>): FitResult {
    const e = this.errors(values);
    const names = [...new Set(this.groups)];
    return {
      values,
      mean: mean(e),
      p95: percentile(e, 0.95),
      groups: names.map((group) => {
        const g = e.filter((_, i) => this.groups[i] === group);
        return { group, mean: mean(g), p95: percentile(g, 0.95) };
      }),
    };
  }
}

// The best value of one parameter with the others fixed: a full scan of its range, or a coarse
// scan and a fine one around the coarse best for wide ranges. Ties keep the current value.
function scanParam(score: (v: Record<string, number>) => number, values: Record<string, number>, p: Param, best: number): number {
  const stride = Math.max(1, Math.ceil((p.max - p.min) / (SCAN_POINTS - 1)));
  let bestV = values[p.key];
  const tryValue = (v: number) => {
    if (v < p.min || v > p.max || v === bestV) return;
    const s = score({ ...values, [p.key]: v });
    if (s < best - 1e-9) {
      best = s;
      bestV = v;
    }
  };
  for (let v = p.min; v <= p.max; v += stride) tryValue(v);
  tryValue(p.max);
  if (stride > 1) {
    const centre = bestV;
    for (let v = centre - stride + 1; v < centre + stride; v++) tryValue(v);
  }
  values[p.key] = bestV;
  return best;
}

type Score = (values: Record<string, number>) => number;

// Coordinate descent over `params` until a sweep changes nothing.
function descend(score: Score, values: Record<string, number>, params: readonly Param[], best: number): number {
  for (let sweep = 0; sweep < MAX_SWEEPS; sweep++) {
    const before = best;
    for (const p of params) best = scanParam(score, values, p, best);
    if (best >= before - 1e-9) break;
  }
  return best;
}

// Stepwise selection over `pool`: add the parameter that helps most on its own and re-descend
// over the active ones, until no parameter helps; then drop each active parameter that the others
// can stand in for. Parameters that the model makes (nearly) redundant (contrast against shadows
// and highlights) thereby end up in the fewest keys.
function select(score: Score, values: Record<string, number>, pool: readonly Param[], report: (done: number, best: number) => void): number {
  const active = pool.filter((p) => values[p.key] !== 0);
  let best = descend(score, values, active, score(values));
  for (;;) {
    let pick: { p: Param; v: number; s: number } | null = null;
    for (const p of pool) {
      if (active.includes(p)) continue;
      const trial = { ...values };
      const s = scanParam(score, trial, p, pick?.s ?? best);
      if (trial[p.key] !== values[p.key]) pick = { p, v: trial[p.key], s };
    }
    if (!pick) break;
    values[pick.p.key] = pick.v;
    active.push(pick.p);
    best = descend(score, values, active, pick.s);
    report(active.length / pool.length, best);
  }
  for (const p of [...active]) {
    const trial = { ...values, [p.key]: 0 };
    const rest = active.filter((q) => q !== p);
    const s = descend(score, trial, rest, score(trial));
    if (s < best - 1e-9) {
      Object.assign(values, trial);
      active.splice(active.indexOf(p), 1);
      best = s;
    }
  }
  return best;
}

// Stepwise selection and coordinate descent over the integer parameter steps, staged tone,
// colour, six-axis. Deterministic: the same transform always gives the same look.
export function fitLook(transform: Transform, onProgress?: (p: FitProgress) => void): FitResult {
  const problem = new FitProblem(transform);
  const values = defaultValues();
  if (problem.mono) values["colour.mono"] = 1;
  STAGES.forEach((stage, k) => {
    const score = (v: Record<string, number>) => problem.score(v, stage.metric);
    const pool = FITTED.filter((p) => STAGES.slice(0, k + 1).some((s) => s.effect === p.effect));
    select(score, values, pool, (done) =>
      onProgress?.({ stage: stage.label, done: (k + done) / STAGES.length, mean: mean(problem.errors(values)) }),
    );
  });
  if (values["colour.mono"]) values.icon = PARAMS.find((p) => p.key === "icon")!.values.indexOf("monotone");
  return problem.result(values);
}

// A word for the fit: mean ΔE2000 below 2 is hard to tell apart side by side, above 5 clearly off.
export function grade(meanDe: number): "close" | "fair" | "rough" {
  return meanDe < 2 ? "close" : meanDe < 5 ? "fair" : "rough";
}

// Groups of test colours the look matches clearly worse than the transform: what the fit could
// not carry, for the import report.
const SHORTFALL_DE = 3;

export function shortfalls(r: FitResult): string[] {
  return r.groups
    .filter((g) => g.mean > SHORTFALL_DE)
    .map((g) => `${g.group}: mean ΔE ${g.mean.toFixed(1)}, p95 ${g.p95.toFixed(1)}`);
}

// Capture One styles (.costyle): <SL> with one <E K="key" V="value"/> per setting. The format is
// not published; the keys read here are the ones whose values are plain (curves, white balance
// multipliers, exposure, contrast, saturation). Every other setting that is not neutral is listed
// in the report.
import type { Curve, Sliders } from "./sliders";
import { type Preset, PresetError } from "./xmp";
import { parseXml } from "./xml";

const QUIET = new Set(["Name", "UUID", "StyleSource", "Description", "ClarityMethod", "UsmRadius", "UsmThreshold", "FilmGrainType"]);
const CURVES = ["GradationCurveRed", "GradationCurveGreen", "GradationCurveBlue"];
const NUMBER_RE = /^[+-]?(\d+\.?\d*|\.\d+)$/;

// "x,y;x,y;..." on 0..1; the identity gives null.
function curve(key: string, v: string): Curve | null {
  const pts = v
    .split(";")
    .filter((p) => p.trim())
    .map((p) => {
      const m = /^\s*(\d+\.?\d*|\.\d+)\s*,\s*(\d+\.?\d*|\.\d+)\s*$/.exec(p);
      if (!m) throw new PresetError(`${key}: bad point "${p}"`);
      return [Number(m[1]), Number(m[2])] as [number, number];
    });
  if (pts.length < 2 || pts.some((p, i) => p[0] > 1 || p[1] > 1 || (i > 0 && p[0] <= pts[i - 1][0])))
    throw new PresetError(`${key}: needs 2 or more points in 0..1 with rising x`);
  return pts.every(([x, y]) => Math.abs(x - y) < 1e-6) ? null : pts;
}

function number(key: string, v: string): number {
  if (!NUMBER_RE.test(v.trim())) throw new PresetError(`${key}: "${v}" is not a number`);
  return Number(v);
}

function ranged(key: string, v: string, lo: number, hi: number): number {
  const x = number(key, v);
  if (!(x >= lo && x <= hi)) throw new PresetError(`${key}: ${v} is outside ${lo}..${hi}`);
  return x;
}

// A setting that does nothing: empty, a zero, a list of zeros or of ones (multipliers), or a
// curve of points with x = y.
function neutral(v: string): boolean {
  const items = v.split(";").map((p) => p.trim()).filter((p) => p !== "");
  if (items.length === 0) return true;
  const parts = items.map((p) => p.split(",").map((x) => x.trim()));
  if (parts.some((p) => p.some((x) => !NUMBER_RE.test(x)))) return false;
  const nums = parts.map((p) => p.map(Number));
  if (nums.every((p) => p.length === 2)) return nums.every(([x, y]) => x === y);
  if (!nums.every((p) => p.length === 1)) return false;
  const xs = nums.map((p) => p[0]);
  return xs.every((x) => x === 0) || (xs.length > 1 && xs.every((x) => x === 1));
}

export function parseCostyle(text: string, fallbackName: string): Preset {
  const root = parseXml(text);
  if (root.name !== "SL" && root.name !== "DL") throw new PresetError(`not a Capture One style (root <${root.name}>)`);
  const s = new Map<string, string>();
  for (const e of root.children) if (e.name === "E" && e.attrs.K !== undefined) s.set(e.attrs.K, e.attrs.V ?? "");
  const used = new Set<string>();
  const get = (k: string) => {
    used.add(k);
    return s.get(k);
  };
  const sliders: Sliders = {};
  const notes: string[] = [];

  const exposure = get("Exposure");
  if (exposure !== undefined && ranged("Exposure", exposure, -5, 5) !== 0) {
    sliders.exposure = number("Exposure", exposure);
    notes.push("Exposure: read as EV (approximate)");
  }
  for (const k of ["Contrast", "Saturation"] as const) {
    const v = get(k);
    if (v === undefined || ranged(k, v, -100, 100) === 0) continue;
    sliders[k === "Contrast" ? "contrast" : "saturation"] = number(k, v);
    notes.push(`${k}: Capture One's scale is not published, read as -100..100 (approximate)`);
  }
  const wb = get("WhiteBalance");
  if (wb !== undefined) {
    const g = wb.split(";").map((p) => number("WhiteBalance", p));
    if (g.length !== 3) throw new PresetError(`WhiteBalance: "${wb}" is not r;g;b`);
    if (!g.every((x) => Number.isFinite(x) && x > 0)) throw new PresetError(`WhiteBalance: "${wb}" needs multipliers above 0`);
    if (g.some((x) => x !== 1)) sliders.wbGains = [g[0], g[1], g[2]];
  }
  const master = get("GradationCurve");
  if (master !== undefined) sliders.curve = curve("GradationCurve", master) ?? undefined;
  const rgb = CURVES.map((k) => {
    const v = get(k);
    return v === undefined ? null : curve(k, v);
  });
  if (rgb.some((c) => c)) sliders.channelCurves = rgb as [Curve | null, Curve | null, Curve | null];
  const luma = get("GradationCurveY");
  if (luma !== undefined) sliders.lumaCurve = curve("GradationCurveY", luma) ?? undefined;
  if (sliders.curve || sliders.channelCurves || sliders.lumaCurve)
    notes.push("Curves: read as display values; Capture One may apply them in its own working space");

  for (const [k, v] of s) {
    if (used.has(k) || QUIET.has(k) || neutral(v)) continue;
    notes.push(`${k} ${v.length > 40 ? `${v.slice(0, 40)}...` : v}: not modelled`);
  }
  return { name: s.get("Name") || fallbackName, sliders, notes };
}

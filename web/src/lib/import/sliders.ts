// What the global sliders of a Lightroom/Camera Raw .xmp preset or a Capture One .costyle style
// do to a colour: display sRGB in, display sRGB out, through linear RGB and OKLab. The derivation,
// and why every strength is an estimate, is in sdk/docs/looks.md.
import { clamp01, linearToOklab, linearToSrgb, oklabToLinear, srgbToLinear } from "../fit/colour";
import type { Transform } from "../fit/fit";
import type { Vec3 } from "../preview/stock";

export type Curve = [number, number][]; // points, both coordinates 0..1, x rising

// Slider values on the -100..100 scale unless noted; absent means neutral.
export interface Sliders {
  exposure?: number; // EV
  wbGains?: Vec3; // linear RGB multipliers
  temperature?: number; // relative: + warmer
  tint?: number; // relative: + magenta
  contrast?: number;
  highlights?: number;
  shadows?: number;
  whites?: number;
  blacks?: number;
  parametric?: { values: [number, number, number, number]; splits: [number, number, number] }; // shadows, darks, lights, highlights; splits 0..1
  curve?: Curve; // master, on every channel
  channelCurves?: [Curve | null, Curve | null, Curve | null];
  lumaCurve?: Curve; // on lightness only
  saturation?: number;
  vibrance?: number;
  // Per band (BAND_HUES): hue turn, saturation and luminance.
  hsl?: { hue: number[]; sat: number[]; lum: number[] };
  grayscale?: boolean;
}

// Every strength below is a guess, as the editors do not publish their processing.
const TEMPERATURE_STOPS = 0.35; // temperature 100: R up and B down by this many stops
const TINT_STOPS = 0.3; // tint 100: G down by this many stops
const CONTRAST_STOPS = 0.6; // contrast 100: midtone slope 2^0.6
const PARAMETRIC_LIFT = 0.25; // parametric 100: peak shift as a fraction of the region's width
const BAND_TURN_DEG = 25; // band hue 100
const BAND_LUM = 0.3; // band luminance 100: L x e^0.3
const SAT_UP = 0.6; // saturation +100: chroma x 1.6 (-100 is grey)
const VIBRANCE = 0.7; // vibrance 100: chroma gain of a dull colour away from skin
const VIBRANCE_CHROMA = 0.12; // chroma at which vibrance acts at half strength
const SKIN_GUARD = 0.7; // share of vibrance held back at the skin hue

const DEG = Math.PI / 180;
const MID_GREY_L = Math.cbrt(0.18); // OKLab L of 18 % grey
const CHROMA_GATE = 0.02; // below about this OKLab chroma a colour's hue is noise
const SKIN_HUE = 50;
const SKIN_HALF_DEG = 20;

// OKLCh band centres: red, orange, yellow, green, aqua, blue, purple, magenta (sdk/docs/looks.md).
export const BAND_HUES = [25, 50, 100, 140, 195, 255, 300, 340];

type Map1 = (x: number) => number;
type Step = (rgb: Vec3) => Vec3;

// Concentration of a von Mises window exp(k (cos(h - c) - 1)) that is 1/2 at `halfDeg` from c.
const vonMisesK = (halfDeg: number) => Math.LN2 / (1 - Math.cos(halfDeg * DEG));

// Each band's window is half its height at half the mean distance to its two neighbours.
const BAND_K = BAND_HUES.map((c, i) => {
  const below = (c - BAND_HUES[(i + 7) % 8] + 360) % 360;
  const above = (BAND_HUES[(i + 1) % 8] - c + 360) % 360;
  return vonMisesK((below + above) / 4);
});
const SKIN_K = vonMisesK(SKIN_HALF_DEG);

function displayToLab(rgb: Vec3): Vec3 {
  return linearToOklab([srgbToLinear(rgb[0]), srgbToLinear(rgb[1]), srgbToLinear(rgb[2])]);
}

// Back to display sRGB, clipping linear RGB to 0..1 per channel as a display does.
function labToDisplay(lab: Vec3): Vec3 {
  const lin = oklabToLinear(lab);
  return [linearToSrgb(clamp01(lin[0])), linearToSrgb(clamp01(lin[1])), linearToSrgb(clamp01(lin[2]))];
}

// The colour at OKLab lightness l: the whole OKLab vector scaled, which is a gain on linear RGB, so
// hue and saturation stay.
function atLightness(lab: Vec3, l: number): Vec3 {
  const k = lab[0] > 1e-6 ? l / lab[0] : 0;
  return k ? [l, lab[1] * k, lab[2] * k] : [l, 0, 0];
}

// Chroma factor of a saturation value: -100 is grey.
function chromaGain(v: number): number {
  return v < 0 ? 1 + v / 100 : 1 + (SAT_UP * v) / 100;
}

// t^a (1 - t)^b over lo..hi, scaled to peak 1; 0 outside.
function betaWindow(lo: number, hi: number, a: number, b: number): Map1 {
  const tp = a / (a + b);
  const peak = tp ** a * (1 - tp) ** b;
  return (x) => {
    const t = (x - lo) / (hi - lo);
    return t <= 0 || t >= 1 ? 0 : (t ** a * (1 - t) ** b) / peak;
  };
}

// Tone regions on OKLab L, in the order they apply. `lift` (at 100) keeps each map's slope above 0.4.
const REGIONS = [
  { key: "blacks", window: betaWindow(0, 0.6, 2, 4), lift: 0.07 },
  { key: "shadows", window: betaWindow(0, 0.85, 2, 3), lift: 0.1 },
  { key: "highlights", window: betaWindow(0.25, 1, 3, 2), lift: 0.1 },
  { key: "whites", window: betaWindow(0.4, 1, 4, 2), lift: 0.07 },
] as const;

// An S-curve through 0, mid grey and 1: slope g at mid grey, 1/g at black and white.
function contrastMap(c: number): Map1 {
  const g = 2 ** ((CONTRAST_STOPS * c) / 100);
  const f = (u: number) => u / (u + g * (1 - u));
  const p = MID_GREY_L;
  return (L) => (L <= p ? p * f(L / p) : 1 - (1 - p) * f((1 - L) / (1 - p)));
}

// Each region between the splits moves by a bump that is 0 at its edges; a region of width 0 does nothing.
function parametricMap(p: NonNullable<Sliders["parametric"]>): Map1 {
  const edges = [0, ...p.splits, 1];
  return (x) => {
    for (let i = 0; i < 4; i++) {
      const x0 = edges[i];
      const w = edges[i + 1] - x0;
      if (x <= x0 || x >= x0 + w) continue;
      const t = (x - x0) / w;
      return x + PARAMETRIC_LIFT * w * (p.values[i] / 100) * 16 * t * t * (1 - t) * (1 - t);
    }
    return x;
  };
}

// Steffen's monotone cubic through the points (Steffen 1990), the end values held outside them.
function curveMap(pts: Curve): Map1 {
  const n = pts.length;
  const h: number[] = [];
  const d: number[] = [];
  for (let k = 0; k < n - 1; k++) {
    h.push(pts[k + 1][0] - pts[k][0]);
    d.push((pts[k + 1][1] - pts[k][1]) / h[k]);
  }
  const m = pts.map((_, i) => {
    if (i === 0) return d[0];
    if (i === n - 1) return d[n - 2];
    const p = (d[i - 1] * h[i] + d[i] * h[i - 1]) / (h[i - 1] + h[i]);
    return (Math.sign(d[i - 1]) + Math.sign(d[i])) * Math.min(Math.abs(d[i - 1]), Math.abs(d[i]), Math.abs(p) / 2);
  });
  return (x) => {
    if (x <= pts[0][0]) return pts[0][1];
    if (x >= pts[n - 1][0]) return pts[n - 1][1];
    let k = 0;
    while (x > pts[k + 1][0]) k++;
    const t = (x - pts[k][0]) / h[k];
    const t2 = t * t;
    const t3 = t2 * t;
    return (
      (2 * t3 - 3 * t2 + 1) * pts[k][1] +
      (t3 - 2 * t2 + t) * h[k] * m[k] +
      (3 * t2 - 2 * t3) * pts[k + 1][1] +
      (t3 - t2) * h[k] * m[k + 1]
    );
  };
}

// White balance and exposure as gains on linear RGB; white balance keeps white's luminance.
function gainStep(s: Sliders): Step | null {
  const t = s.temperature ?? 0;
  const m = s.tint ?? 0;
  const ev = s.exposure ?? 0;
  const wb = s.wbGains ?? [1, 1, 1];
  if (!t && !m && !ev && wb.every((g) => g === 1)) return null;
  const g: Vec3 = [
    wb[0] * 2 ** ((TEMPERATURE_STOPS * t) / 100),
    wb[1] * 2 ** ((-TINT_STOPS * m) / 100),
    wb[2] * 2 ** ((-TEMPERATURE_STOPS * t) / 100),
  ];
  const k = 2 ** ev / (0.2126 * g[0] + 0.7152 * g[1] + 0.0722 * g[2]);
  return (rgb) => rgb.map((v, c) => linearToSrgb(clamp01(srgbToLinear(v) * g[c] * k))) as Vec3;
}

// Contrast and the region sliders: composed monotone maps of OKLab L.
function toneStep(s: Sliders): Step | null {
  const maps: Map1[] = [];
  if (s.contrast) maps.push(contrastMap(s.contrast));
  for (const r of REGIONS) {
    const v = s[r.key];
    if (v) maps.push((L) => L + r.lift * (v / 100) * r.window(L));
  }
  if (!maps.length) return null;
  return (rgb) => {
    const lab = displayToLab(rgb);
    return labToDisplay(atLightness(lab, maps.reduce((x, f) => f(x), clamp01(lab[0]))));
  };
}

// On display values, per channel: the parametric curve, the master curve, the channel's curve.
function curveStep(s: Sliders): Step | null {
  const shared: Map1[] = [];
  if (s.parametric?.values.some((v) => v)) shared.push(parametricMap(s.parametric));
  if (s.curve) shared.push(curveMap(s.curve));
  const own = (s.channelCurves ?? [null, null, null]).map((c) => (c ? curveMap(c) : null));
  if (!shared.length && own.every((f) => !f)) return null;
  return (rgb) =>
    rgb.map((v, c) => {
      const x = shared.reduce((y, f) => f(y), v);
      const f = own[c];
      return clamp01(f ? f(x) : x);
    }) as Vec3;
}

function lumaStep(s: Sliders): Step | null {
  if (!s.lumaCurve) return null;
  const f = curveMap(s.lumaCurve);
  return (rgb) => {
    const lab = displayToLab(rgb);
    return labToDisplay(atLightness(lab, f(lab[0])));
  };
}

// Each band's share of OKLCh hue h; the shares sum to 1.
function bandShares(h: number): number[] {
  const w = BAND_HUES.map((c, i) => Math.exp(BAND_K[i] * (Math.cos((h - c) * DEG) - 1)));
  const sum = w.reduce((x, y) => x + y, 0);
  return w.map((x) => x / sum);
}

// The HSL bands, then saturation and vibrance, in OKLCh.
function colourStep(s: Sliders): Step | null {
  const hsl = s.hsl && [...s.hsl.hue, ...s.hsl.sat, ...s.hsl.lum].some((v) => v) ? s.hsl : null;
  const sat = s.saturation ?? 0;
  const vib = s.vibrance ?? 0;
  if (!hsl && !sat && !vib) return null;
  return (rgb) => {
    let [L, a, b] = displayToLab(rgb);
    let c = Math.hypot(a, b);
    let h = Math.atan2(b, a) / DEG;
    if (hsl) {
      const gate = (c * c) / (c * c + CHROMA_GATE * CHROMA_GATE);
      const w = bandShares(h);
      let turn = 0;
      let gain = 1;
      let lum = 0;
      for (let i = 0; i < w.length; i++) {
        const wi = w[i] * gate;
        turn += wi * hsl.hue[i];
        gain += wi * (chromaGain(hsl.sat[i]) - 1);
        lum += wi * hsl.lum[i];
      }
      h += (BAND_TURN_DEG * turn) / 100;
      c *= gain;
      const k = Math.exp((BAND_LUM * lum) / 100);
      L *= k;
      c *= k;
    }
    c *= chromaGain(sat);
    if (vib) {
      const dull = 1 / (1 + (c / VIBRANCE_CHROMA) ** 2);
      const skin = Math.exp(SKIN_K * (Math.cos((h - SKIN_HUE) * DEG) - 1));
      c *= 1 + VIBRANCE * (vib / 100) * dull * (1 - SKIN_GUARD * skin);
    }
    [a, b] = [c * Math.cos(h * DEG), c * Math.sin(h * DEG)];
    return labToDisplay([L, a, b]);
  };
}

// The grey of the colour's OKLab L.
const greyStep: Step = (rgb) => {
  const y = linearToSrgb(clamp01(displayToLab(rgb)[0] ** 3));
  return [y, y, y];
};

export function slidersTransform(s: Sliders): Transform {
  const steps = [gainStep(s), toneStep(s), curveStep(s), lumaStep(s), colourStep(s), s.grayscale ? greyStep : null].filter(
    (f): f is Step => f !== null,
  );
  return (rgb) => steps.reduce((c, f) => f(c), rgb);
}

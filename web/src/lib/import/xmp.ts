// Lightroom / Camera Raw presets (.xmp): the crs: settings that the slider model covers, and a
// note for every other setting that is not neutral.
import { BAND_HUES, type Curve, type Sliders } from "./sliders";
import { type XmlElement, parseXml, walk } from "./xml";

export interface Preset {
  name: string;
  sliders: Sliders;
  notes: string[];
}

export class PresetError extends Error {}

const CRS = "crs:";
const BAND_NAMES = ["Red", "Orange", "Yellow", "Green", "Aqua", "Blue", "Purple", "Magenta"];

// Settings that describe the preset or depend on another one's amount: never reported.
const QUIET = new Set([
  "Version", "ProcessVersion", "CompatibleVersion", "PresetType", "Cluster", "UUID", "Name", "ShortName", "SortName",
  "Group", "Description", "Copyright", "ContactInfo", "HasSettings", "HasCrop", "AlreadyApplied", "CameraModelRestriction",
  "SupportsAmount", "SupportsAmount2", "SupportsColor", "SupportsMonochrome", "SupportsHighDynamicRange",
  "SupportsNormalDynamicRange", "SupportsSceneReferred", "SupportsOutputReferred", "RequiresRGBTables", "ToneCurveName",
  "ToneCurveName2012", "WhiteBalance", "GrainSize", "GrainFrequency", "SharpenRadius", "SharpenDetail", "SharpenEdgeMasking",
  "PostCropVignetteMidpoint", "PostCropVignetteFeather", "PostCropVignetteRoundness", "PostCropVignetteStyle",
  "PostCropVignetteHighlightContrast", "LuminanceNoiseReductionDetail", "LuminanceNoiseReductionContrast",
  "ColorNoiseReductionDetail", "ColorNoiseReductionSmoothness", "SplitToningBalance", "ColorGradeBlending",
  "ParametricShadowSplit", "ParametricMidtoneSplit", "ParametricHighlightSplit", "OverrideLookVignette",
]);

// Settings whose effect depends on the photo: they cannot be part of a fixed look.
const PHOTO = new Set(["Temperature", "Tint", "CameraProfile", "AutoTone", "AutoExposure", "AutoContrast"]);

const RDF_LISTS = new Set(["rdf:Seq", "rdf:Alt", "rdf:Bag"]);

// The settings of the first rdf:Description that has any: its crs: attributes and crs: children
// (a list's items, or a nested description's crs:Name, as for a profile look). Nested
// descriptions (masks, looks) are not searched, so their keys never stand in for global ones.
function settings(root: XmlElement): Map<string, string | string[]> {
  const out = new Map<string, string | string[]>();
  const isCrs = (k: string) => k.startsWith(CRS);
  const desc = [...walk(root)].find((el) => Object.keys(el.attrs).some(isCrs) || el.children.some((c) => isCrs(c.name)));
  if (!desc) return out;
  for (const [k, v] of Object.entries(desc.attrs)) if (isCrs(k)) out.set(k.slice(CRS.length), v);
  for (const child of desc.children) {
    if (!isCrs(child.name)) continue;
    const inner = child.children[0];
    let value: string | string[] = child.text;
    if (inner && RDF_LISTS.has(inner.name)) value = inner.children.filter((li) => li.name === "rdf:li").map((li) => li.text);
    else if (inner) value = inner.attrs["crs:Name"] ?? "(settings)";
    out.set(child.name.slice(CRS.length), value);
  }
  return out;
}

// 0, "+0", "0.00", "False", "" and an empty list are neutral.
function neutral(v: string | string[]): boolean {
  if (Array.isArray(v)) return v.length === 0;
  const s = v.trim();
  return s === "" || s === "False" || (/^[+-]?[\d.]+$/.test(s) && Number(s) === 0);
}

function number(key: string, v: string | string[] | undefined): number | undefined {
  if (v === undefined) return undefined;
  if (Array.isArray(v) || !/^[+-]?(\d+\.?\d*|\.\d+)$/.test(v.trim())) throw new PresetError(`crs:${key}: "${v}" is not a number`);
  return Number(v);
}

// An rdf:Seq of "x, y" points on 0..255; the identity curve gives null.
function curve(key: string, v: string | string[] | undefined): Curve | null {
  if (v === undefined) return null;
  if (!Array.isArray(v)) throw new PresetError(`crs:${key} is not a list of points`);
  const pts = v.map((p) => {
    const m = /^\s*(\d+\.?\d*|\.\d+)\s*,\s*(\d+\.?\d*|\.\d+)\s*$/.exec(p);
    if (!m) throw new PresetError(`crs:${key}: bad point "${p}"`);
    return [Number(m[1]) / 255, Number(m[2]) / 255] as [number, number];
  });
  if (pts.length < 2 || pts.some((p, i) => p[0] > 1 || p[1] > 1 || (i > 0 && p[0] <= pts[i - 1][0])))
    throw new PresetError(`crs:${key}: needs 2 or more points in 0..255 with rising x`);
  return pts.every(([x, y]) => Math.abs(x - y) < 1e-6) ? null : pts;
}

export function parseXmp(text: string, fallbackName: string): Preset {
  const s = settings(parseXml(text));
  if (s.size === 0) throw new PresetError("no Camera Raw settings (crs:) in the file");
  const used = new Set<string>();
  const get = (k: string) => {
    used.add(k);
    return s.get(k);
  };
  const sliders: Sliders = {};
  const notes: string[] = [];
  // A slider within lo..hi, or undefined when absent.
  const num = (k: string, lo = -100, hi = 100) => {
    const x = number(k, get(k));
    if (x !== undefined && !(x >= lo && x <= hi)) throw new PresetError(`crs:${k}: ${x} is outside ${lo}..${hi}`);
    return x;
  };

  sliders.exposure = num("Exposure2012", -5, 5);
  sliders.contrast = num("Contrast2012");
  sliders.highlights = num("Highlights2012");
  sliders.shadows = num("Shadows2012");
  sliders.whites = num("Whites2012");
  sliders.blacks = num("Blacks2012");
  sliders.saturation = num("Saturation");
  sliders.vibrance = num("Vibrance");
  sliders.temperature = num("IncrementalTemperature");
  sliders.tint = num("IncrementalTint");
  const adaptive = ["Highlights2012", "Shadows2012", "Whites2012", "Blacks2012"].filter((k) => num(k));
  if (adaptive.length) notes.push(`${adaptive.join(", ")}: adaptive in Lightroom, modelled as fixed curves (approximate)`);

  const par = ["Shadows", "Darks", "Lights", "Highlights"].map((k) => num(`Parametric${k}`) ?? 0);
  const split = (k: string, d: number) => num(`Parametric${k}Split`, 0, 100) ?? d;
  const splits = [split("Shadow", 25), split("Midtone", 50), split("Highlight", 75)];
  if (!(splits[0] < splits[1] && splits[1] < splits[2])) throw new PresetError(`the parametric splits ${splits.join(", ")} do not rise`);
  if (par.some((v) => v))
    sliders.parametric = { values: par as [number, number, number, number], splits: splits.map((x) => x / 100) as [number, number, number] };
  sliders.curve = curve("ToneCurvePV2012", get("ToneCurvePV2012")) ?? undefined;
  const rgb = ["Red", "Green", "Blue"].map((c) => curve(`ToneCurvePV2012${c}`, get(`ToneCurvePV2012${c}`)));
  if (rgb.some((c) => c)) sliders.channelCurves = rgb as [Curve | null, Curve | null, Curve | null];

  const band = (kind: string) => BAND_NAMES.map((b) => num(`${kind}Adjustment${b}`) ?? 0);
  const hsl = { hue: band("Hue"), sat: band("Saturation"), lum: band("Luminance") };
  if ([...hsl.hue, ...hsl.sat, ...hsl.lum].some((v) => v)) {
    sliders.hsl = hsl;
    notes.push(`HSL: Lightroom's bands are not published, modelled in OKLCh at ${BAND_HUES.join(", ")} degrees`);
  }
  sliders.grayscale = get("ConvertToGrayscale") === "True";

  for (const [k, v] of s) {
    if (used.has(k) || QUIET.has(k) || neutral(v)) continue;
    const shown = Array.isArray(v) ? `(${v.length} entries)` : v;
    notes.push(PHOTO.has(k) ? `${k} ${shown}: depends on the photo, not matched` : `${k} ${shown}: not modelled`);
  }
  const nameEl = s.get("Name");
  const name = Array.isArray(nameEl) ? nameEl[0] : nameEl;
  return { name: name || fallbackName, sliders, notes };
}

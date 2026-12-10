import { describe, expect, it } from "vitest";
import { deltaE2000, rgbToLab } from "../fit/colour";
import { FitProblem } from "../fit/fit";
import { defaultValues, nameProblem } from "../looks";
import type { Vec3 } from "../preview/stock";
import { parseCostyle } from "./costyle";
import { PRESET_NOTE, lookName, readImport } from "./importer";
import { type Sliders, slidersTransform } from "./sliders";
import { XmlError, parseXml } from "./xml";
import { PresetError, parseXmp } from "./xmp";

// Hand-written, in the shape Lightroom writes: scalars as attributes, curves and the name as
// child elements, a profile look and a mask as nested descriptions.
const XMP = `<?xml version="1.0" encoding="UTF-8"?>
<x:xmpmeta xmlns:x="adobe:ns:meta/">
 <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
  <rdf:Description rdf:about="" xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
   crs:Version="15.0" crs:ProcessVersion="11.0"
   crs:Contrast2012="+25" crs:Highlights2012="-40" crs:Shadows2012="0" crs:Saturation="-10" crs:Vibrance="+15"
   crs:IncrementalTemperature="+12" crs:IncrementalTint="-5" crs:Temperature="5600"
   crs:HueAdjustmentOrange="-8" crs:SaturationAdjustmentBlue="-30" crs:LuminanceAdjustmentGreen="0"
   crs:ParametricDarks="+10" crs:ParametricShadowSplit="30"
   crs:Clarity2012="+20" crs:Dehaze="0" crs:ConvertToGrayscale="False" crs:GrainSize="25">
   <crs:Name><rdf:Alt><rdf:li xml:lang="x-default">Warm &amp; Soft</rdf:li></rdf:Alt></crs:Name>
   <crs:Look><rdf:Description crs:Name="Adobe Color" crs:Amount="1"/></crs:Look>
   <crs:ToneCurvePV2012><rdf:Seq><rdf:li>0, 20</rdf:li><rdf:li>128, 132</rdf:li><rdf:li>255, 245</rdf:li></rdf:Seq></crs:ToneCurvePV2012>
   <crs:ToneCurvePV2012Red><rdf:Seq><rdf:li>0, 0</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq></crs:ToneCurvePV2012Red>
   <crs:MaskGroupBasedCorrections><rdf:Seq><rdf:li><rdf:Description crs:LocalExposure2012="1" crs:Contrast2012="-100"/></rdf:li></rdf:Seq></crs:MaskGroupBasedCorrections>
  </rdf:Description>
 </rdf:RDF>
</x:xmpmeta>`;

describe(".xmp presets", () => {
  const p = parseXmp(XMP, "file");

  it("reads the global sliders, curves, bands and name", () => {
    expect(p.name).toBe("Warm & Soft");
    const s = p.sliders;
    expect([s.contrast, s.highlights, s.shadows, s.saturation, s.vibrance]).toEqual([25, -40, 0, -10, 15]);
    expect([s.temperature, s.tint]).toEqual([12, -5]);
    expect(s.curve).toEqual([
      [0, 20 / 255],
      [128 / 255, 132 / 255],
      [1, 245 / 255],
    ]);
    expect(s.channelCurves).toBeUndefined(); // the red curve is the identity
    expect(s.hsl?.hue[1]).toBe(-8);
    expect(s.hsl?.sat[5]).toBe(-30);
    expect(s.parametric).toEqual({ values: [0, 10, 0, 0], splits: [0.3, 0.5, 0.75] });
    expect(s.grayscale).toBe(false);
  });

  it("reports what it cannot match and keeps masks out of the global settings", () => {
    const text = p.notes.join("\n");
    expect(text).toMatch(/Temperature 5600: depends on the photo/);
    expect(text).toMatch(/Clarity2012 \+20: not modelled/);
    expect(text).toMatch(/Look Adobe Color: not modelled/);
    expect(text).toMatch(/MaskGroupBasedCorrections .*not modelled/);
    expect(text).toMatch(/Highlights2012: adaptive/);
    expect(text).not.toMatch(/Dehaze|GrainSize|Version/);
    expect(p.sliders.contrast).toBe(25); // not the mask's -100
  });

  it("rejects a file without Camera Raw settings and a bad value", () => {
    expect(() => parseXmp("<x><y a='1'/></x>", "f")).toThrow(PresetError);
    expect(() => parseXmp(XMP.replace('"+25"', '"lots"'), "f")).toThrow(/Contrast2012/);
  });
});

const COSTYLE = `<?xml version="1.0"?>
<SL Engine="900">
<E K="Name" V="Faded Film" />
<E K="Contrast" V="-12" />
<E K="Saturation" V="0" />
<E K="GradationCurve" V="0,0.06;0.5,0.52;1,0.95" />
<E K="GradationCurveRed" V="0,0;1,1" />
<E K="GradationCurveBlue" V="0,0.05;1,1" />
<E K="WhiteBalance" V="1.05;1;0.95" />
<E K="ColorBalanceShadow" V="0.975;0.975;1" />
<E K="ColorCorrections" V="0,1,0,0,0,0,0,0,0,30,30,0,100,0,0,0,0,0" />
<E K="Highlight" V="1;1;1;1" />
<E K="UUID" V="1234" />
</SL>`;

describe(".costyle styles", () => {
  const p = parseCostyle(COSTYLE, "file");

  it("reads the curves, white balance multipliers and sliders", () => {
    expect(p.name).toBe("Faded Film");
    expect(p.sliders.contrast).toBe(-12);
    expect(p.sliders.saturation).toBeUndefined();
    expect(p.sliders.curve).toEqual([
      [0, 0.06],
      [0.5, 0.52],
      [1, 0.95],
    ]);
    expect(p.sliders.channelCurves).toEqual([null, null, [[0, 0.05], [1, 1]]]);
    expect(p.sliders.wbGains).toEqual([1.05, 1, 0.95]);
  });

  it("lists the settings it does not model and skips neutral ones", () => {
    const text = p.notes.join("\n");
    expect(text).toMatch(/ColorBalanceShadow .*not modelled/);
    expect(text).toMatch(/ColorCorrections .*not modelled/);
    expect(text).not.toMatch(/Highlight 1|UUID/);
  });

  it("rejects a curve with falling x and a file of another kind", () => {
    expect(() => parseCostyle(COSTYLE.replace("0.5,0.52", "1.5,0.52"), "f")).toThrow(PresetError);
    expect(() => parseCostyle(COSTYLE.replace("0.5,0.52", "0.5.1,0.52"), "f")).toThrow(PresetError);
    expect(() => parseCostyle("<x/>", "f")).toThrow(/not a Capture One style/);
  });
});

// CIELAB lightness, chroma and hue angle (degrees) of a display colour: an independent yardstick
// for the model, which works in OKLab.
function lch(rgb: Vec3): Vec3 {
  const [l, a, b] = rgbToLab(rgb);
  return [l, Math.hypot(a, b), ((Math.atan2(b, a) * 180) / Math.PI + 360) % 360];
}
const grey = (v: number): Vec3 => [v, v, v];
const STEPS = [-100, -60, -30, 0, 30, 60, 100];

// The measure of `probe` after each slider step, which must rise strictly (or fall, for -1).
function expectMonotone(make: (v: number) => Sliders, probe: Vec3, measure: (out: Vec3) => number, sign: 1 | -1, steps = STEPS) {
  const m = steps.map((v) => measure(slidersTransform(make(v))(probe)));
  for (let i = 1; i < m.length; i++) expect(sign * (m[i] - m[i - 1])).toBeGreaterThan(1e-4);
}

const SAMPLE: Vec3[] = [];
for (const r of [0, 0.3, 0.7, 1]) for (const g of [0, 0.5, 1]) for (const b of [0.1, 0.6, 1]) SAMPLE.push([r, g, b]);
const RED: Vec3 = [0.75, 0.2, 0.2];
const YELLOW: Vec3 = [0.8, 0.75, 0.25];
const GREEN: Vec3 = [0.3, 0.6, 0.3];
const BLUE: Vec3 = [0.25, 0.35, 0.75];
const ORANGE: Vec3 = [0.85, 0.5, 0.2];

describe("preset model", () => {
  it("is the identity for a neutral preset", () => {
    const neutral: Sliders = {
      exposure: 0, wbGains: [1, 1, 1], temperature: 0, tint: 0, contrast: 0, highlights: 0, shadows: 0, whites: 0, blacks: 0,
      parametric: { values: [0, 0, 0, 0], splits: [0.25, 0.5, 0.75] }, saturation: 0, vibrance: 0,
      hsl: { hue: Array(8).fill(0), sat: Array(8).fill(0), lum: Array(8).fill(0) }, grayscale: false,
    };
    for (const s of [{}, neutral]) for (const c of SAMPLE) expect(slidersTransform(s)(c)).toEqual(c);
  });

  it("moves lightness the way each tone slider says, more with a larger value", () => {
    const L = (o: Vec3) => lch(o)[0];
    expectMonotone((v) => ({ exposure: v / 50 }), grey(0.4), L, 1);
    expectMonotone((v) => ({ contrast: v }), grey(0.2), L, -1);
    expectMonotone((v) => ({ contrast: v }), grey(0.8), L, 1);
    expectMonotone((v) => ({ blacks: v }), grey(0.1), L, 1);
    expectMonotone((v) => ({ shadows: v }), grey(0.3), L, 1);
    expectMonotone((v) => ({ highlights: v }), grey(0.7), L, 1);
    expectMonotone((v) => ({ whites: v }), grey(0.9), L, 1);
  });

  it("keeps black, white and (for contrast) mid grey in place", () => {
    const midGrey = 0.4613; // display value of 18 % grey
    for (const v of [-100, 100]) {
      for (const k of ["contrast", "blacks", "shadows", "highlights", "whites"] as const) {
        const t = slidersTransform({ [k]: v });
        expect(t(grey(0))[1]).toBeCloseTo(0, 6);
        expect(t(grey(1))[1]).toBeCloseTo(1, 6);
      }
      expect(slidersTransform({ contrast: v })(grey(midGrey))[1]).toBeCloseTo(midGrey, 3);
    }
  });

  it("keeps a bright gamut-edge colour's hue when it brightens it", () => {
    for (const s of [{ exposure: 0.5 }, { highlights: 100 }, { whites: 100 }, { contrast: 100 }, { saturation: 100 }]) {
      for (const c of [[1, 1, 0], [1, 0, 0], [0, 1, 1]] as Vec3[]) {
        const out = slidersTransform(s)(c);
        expect(Math.abs(lch(out)[2] - lch(c)[2]), JSON.stringify([s, c])).toBeLessThan(3);
        expect(lch(out)[1], JSON.stringify([s, c])).toBeGreaterThan(0.8 * lch(c)[1]);
      }
    }
  });

  it("keeps the grey ramp in order for any mix of tone settings", () => {
    const ramp = Array.from({ length: 101 }, (_, i) => grey(i / 100));
    for (let k = 0; k < 32; k++) {
      const pick = (bit: number) => ((k >> bit) & 1 ? 100 : -100);
      const t = slidersTransform({
        contrast: pick(0), blacks: pick(1), shadows: pick(2), highlights: pick(3), whites: pick(4),
        parametric: { values: [pick(1), pick(3), pick(0), pick(2)], splits: [0.2, 0.45, 0.7] },
      });
      const out = ramp.map((c) => t(c)[1]);
      for (let i = 1; i < out.length; i++) expect(out[i]).toBeGreaterThanOrEqual(out[i - 1] - 1e-9);
    }
  });

  it("moves each parametric region up with its value, and ignores a region of width 0", () => {
    const splits: [number, number, number] = [0.25, 0.5, 0.75];
    for (let i = 0; i < 4; i++) {
      const values = (v: number) => [0, 0, 0, 0].map((_, j) => (j === i ? v : 0)) as [number, number, number, number];
      expectMonotone((v) => ({ parametric: { values: values(v), splits } }), grey(0.125 + 0.25 * i), (o) => o[1], 1);
    }
    const t = slidersTransform({ parametric: { values: [80, 0, 0, 0], splits: [0, 0.5, 0.75] } });
    for (const c of SAMPLE) expect(t(c)).toEqual(c);
  });

  it("warms with temperature and turns magenta with tint", () => {
    expectMonotone((v) => ({ temperature: v }), grey(0.5), (o) => o[0] - o[2], 1);
    expectMonotone((v) => ({ tint: v }), grey(0.5), (o) => o[1] - (o[0] + o[2]) / 2, -1);
  });

  it("raises chroma with saturation and vibrance, dull colours and colours away from skin most", () => {
    const C = (o: Vec3) => lch(o)[1];
    expectMonotone((v) => ({ saturation: v }), GREEN, C, 1);
    expectMonotone((v) => ({ vibrance: v }), GREEN, C, 1);
    expect(C(slidersTransform({ saturation: -100 })(RED))).toBeLessThan(0.5);
    const gain = (c: Vec3) => C(slidersTransform({ vibrance: 100 })(c)) / C(c);
    expect(gain([0.45, 0.55, 0.45])).toBeGreaterThan(gain([0.2, 0.8, 0.2]));
    const skin: Vec3 = [0.76, 0.6, 0.5];
    const notSkin: Vec3 = [0.5, 0.6, 0.76]; // the same channels in reverse: a dull blue of similar chroma
    expect(gain(skin)).toBeLessThan(gain(notSkin));
  });

  it("acts on a band's own colours and leaves the others and the greys alone", () => {
    const blueSat = (v: number): Sliders => ({ hsl: { hue: Array(8).fill(0), sat: [0, 0, 0, 0, 0, v, 0, 0], lum: Array(8).fill(0) } });
    expectMonotone(blueSat, BLUE, (o) => lch(o)[1], 1);
    const t = slidersTransform(blueSat(-100));
    expect(lch(t(BLUE))[1]).toBeLessThan(0.4 * lch(BLUE)[1]);
    for (const c of [RED, YELLOW, GREEN]) expect(deltaE2000(rgbToLab(t(c)), rgbToLab(c))).toBeLessThan(0.5);

    const blueLum = (v: number): Sliders => ({ hsl: { hue: Array(8).fill(0), sat: Array(8).fill(0), lum: [0, 0, 0, 0, 0, v, 0, 0] } });
    expectMonotone(blueLum, BLUE, (o) => lch(o)[0], 1);
    // Hue + turns orange toward yellow.
    const orangeHue = (v: number): Sliders => ({ hsl: { hue: [0, v, 0, 0, 0, 0, 0, 0], sat: Array(8).fill(0), lum: Array(8).fill(0) } });
    expectMonotone(orangeHue, ORANGE, (o) => lch(o)[2], 1);

    const all = slidersTransform({ hsl: { hue: Array(8).fill(100), sat: Array(8).fill(100), lum: Array(8).fill(100) } });
    for (const v of [0.1, 0.5, 0.9]) expect(deltaE2000(rgbToLab(all(grey(v))), rgbToLab(grey(v)))).toBeLessThan(0.05);
  });

  it("grayscale gives neutral output and a lifted black curve lifts black", () => {
    const g = slidersTransform({ grayscale: true })([0.8, 0.2, 0.1]);
    expect(g[0]).toBe(g[1]);
    expect(g[1]).toBe(g[2]);
    const lifted = slidersTransform(parseXmp(XMP, "f").sliders)([0, 0, 0]);
    expect(lifted[1]).toBeGreaterThan(0.05);
  });

  it("names the look from the preset and cuts it to the camera's limit", () => {
    const r = readImport("x.costyle", new TextEncoder().encode(COSTYLE.replace("Faded Film", "A Very Long Style Name")));
    expect(r.name).toBe("A Very Long");
  });

  it("drops @ and non-ASCII from a name, then trims and cuts it", () => {
    const cases = [
      ["@A095@Lead", "A095Lead"],
      [" Café @ ", "Caf"],
      ["@@\u00e9", "Imported"],
      ["Twelve @ ch! x", "Twelve  ch!"],
    ];
    for (const [text, name] of cases) {
      expect(lookName(text)).toBe(name);
      expect(nameProblem(name)).toBe("");
    }
  });

  it("says first in every preset report that the ΔE is against this model", () => {
    for (const [file, text] of [["x.xmp", XMP], ["x.costyle", COSTYLE]]) expect(readImport(file, new TextEncoder().encode(text)).notes[0]).toBe(PRESET_NOTE);
  });
});

describe("preset numbers", () => {
  it("rejects values out of range in .xmp", () => {
    for (const [from, to] of [
      ['crs:Version="15.0"', 'crs:Version="15.0" crs:Exposure2012="+2000"'],
      ['"+25"', '"+150"'],
      ['"+25"', `"${"9".repeat(400)}"`],
      ['crs:ParametricShadowSplit="30"', 'crs:ParametricShadowSplit="60"'],
      ['crs:ParametricShadowSplit="30"', 'crs:ParametricShadowSplit="120"'],
      ["128, 132", "300, 132"],
    ])
      expect(() => parseXmp(XMP.replace(from, to), "f"), to).toThrow(PresetError);
  });

  it("rejects values out of range in .costyle", () => {
    for (const [from, to] of [
      ['V="-12"', 'V="-300"'],
      ['<E K="UUID"', '<E K="Exposure" V="9" /><E K="UUID"'],
      ["1.05;1;0.95", "0;1;0.95"],
      ["1.05;1;0.95", "0;0;0"],
    ])
      expect(() => parseCostyle(COSTYLE.replace(from, to), "f"), to).toThrow(PresetError);
  });

  it("accepts equal parametric splits", () => {
    const text = XMP.replace('crs:ParametricShadowSplit="30"', 'crs:ParametricShadowSplit="50" crs:ParametricMidtoneSplit="50"');
    expect(() => parseXmp(text, "f")).not.toThrow();
  });

  it("fits a parametric region of width 0 to a finite ΔE", () => {
    const text = XMP.replace('crs:ParametricShadowSplit="30"', 'crs:ParametricShadowSplit="0" crs:ParametricShadows="+40"');
    const r = new FitProblem(readImport("x.xmp", new TextEncoder().encode(text)).transform).result(defaultValues());
    expect(Number.isFinite(r.mean)).toBe(true);
  });

  it("stops a fit whose target is not a colour", () => {
    expect(() => new FitProblem(() => [NaN, 0, 0])).toThrow(/not to a colour/);
  });
});

describe("XML reader", () => {
  it("rejects a DOCTYPE, mismatched tags and unknown entities", () => {
    expect(() => parseXml('<!DOCTYPE x [<!ENTITY a "b">]><x>&a;</x>')).toThrow(XmlError);
    expect(() => parseXml("<a><b></a></b>")).toThrow(XmlError);
    expect(() => parseXml("<a>&nope;</a>")).toThrow(XmlError);
  });

  it("rejects deep nesting with its own error", () => {
    expect(() => parseXml(`${"<a>".repeat(6000)}${"</a>".repeat(6000)}`)).toThrow(/nested deeper/);
  });

  it("decodes entities, CDATA and skips comments", () => {
    const x = parseXml(`<a k="&lt;&#65;&#x42;"><!-- c --><![CDATA[<raw>]]></a>`);
    expect(x.attrs.k).toBe("<AB");
    expect(x.text).toBe("<raw>");
  });
});

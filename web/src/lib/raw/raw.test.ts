import { existsSync, readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { describe, expect, it } from "vitest";
import { decodeOrf, decodeRaw } from "./decode";
import { parseOrf } from "./orf";
import { type TagValue, buildOrf, encodeOlympus, rng, u16 } from "./synthetic";

// A 6x4 16-bit ORF with a known mosaic and a crop of 4x4 at column 2.
const W = 6;
const H = 4;
const RAW = Array.from({ length: W * H }, (_, i) => 300 + 10 * i);
const CROP: Record<number, TagValue> = {
  0x0612: { type: 3, values: [2, 0] },
  0x0613: { type: 3, values: [0, 0] },
  0x0614: { type: 4, values: [4] },
  0x0615: { type: 4, values: [4] },
};

function small(orientation = 1, ip: Record<number, TagValue | null> = {}): Uint8Array {
  return buildOrf({ width: W, height: H, data: u16(RAW), orientation, ip: { ...CROP, ...ip } });
}

describe("ORF container (synthetic)", () => {
  it("reads geometry, maker note values and the raw strip", () => {
    const bytes = small();
    const info = parseOrf(bytes);
    expect(info).toMatchObject({ width: 6, height: 4, packing: "u16", cfa: [0, 1, 1, 2], black: [256, 250, 252, 254], white: 4095 });
    expect(info.wb).toEqual([2, 1.5]);
    expect(info.wbKelvin.get(5300)).toEqual([480 / 256, 400 / 256]);
    expect(info.colorMatrix?.[0]).toBeCloseTo(456 / 256, 9);
    expect(info.colorMatrix?.[1]).toBeCloseTo(-164 / 256, 9);
    expect(info.crop).toEqual({ left: 2, top: 0, width: 4, height: 4 });
    expect(Array.from(decodeRaw(bytes, info))).toEqual(RAW);
  });

  it("bins 2x2 CFA blocks of the crop, black subtracted, greens averaged", () => {
    const { info, image } = decodeOrf(small());
    expect([image.width, image.height]).toEqual([2, 2]);
    // Block (1, 1): crop x 2..5 -> raw columns 4, 5 of rows 2, 3.
    const at = (x: number, y: number) => RAW[y * W + x];
    const k = (v: number, s: number) => (v - info.black[s]) / (4095 - info.black[s]);
    const px = Array.from(image.rgb.subarray(9, 12));
    expect(px[0]).toBeCloseTo(k(at(4, 2), 0), 6);
    expect(px[1]).toBeCloseTo((k(at(5, 2), 1) + k(at(4, 3), 2)) / 2, 6);
    expect(px[2]).toBeCloseTo(k(at(5, 3), 3), 6);
  });

  it("rotates the binned image by the TIFF orientation", () => {
    const plain = decodeOrf(small(1)).image;
    const cw = decodeOrf(small(6)).image;
    expect([cw.width, cw.height]).toEqual([plain.height, plain.width]);
    // Orientation 6: the source's top-left pixel lands top-right; orientation 8: bottom-left.
    expect(Array.from(cw.rgb.subarray(3, 6))).toEqual(Array.from(plain.rgb.subarray(0, 3)));
    const ccw = decodeOrf(small(8)).image;
    expect(Array.from(ccw.rgb.subarray(6, 9))).toEqual(Array.from(plain.rgb.subarray(0, 3)));
  });

  it("rejects files that are not ORF", () => {
    expect(() => parseOrf(new Uint8Array([0x49, 0x49, 0x34, 0x12, 8, 0, 0, 0, 0, 0]))).toThrow(/not an ORF/);
    expect(() => parseOrf(new Uint8Array([1, 2, 3, 4, 5, 6, 7, 8]))).toThrow(/byte order/);
  });

  it("decodes codec strips of any size other than 2 bytes per pixel", () => {
    // Full-range noise codes to well over 1.4 bytes per pixel.
    const w = 64;
    const h = 48;
    const r = rng(3);
    const px = Uint16Array.from({ length: w * h }, () => Math.floor(r() * 4096));
    const data = encodeOlympus(px, w, h);
    expect(data.length / (w * h)).toBeGreaterThan(1.4);
    const bytes = buildOrf({ width: w, height: h, data });
    const info = parseOrf(bytes);
    expect(info.packing).toBe("olympus");
    expect(decodeRaw(bytes, info)).toEqual(px);
  });

  it("reads unpacked 16-bit data in the file's byte order", () => {
    const bytes = buildOrf({ width: W, height: H, data: u16(RAW, true), bigEndian: true, ip: CROP });
    const info = parseOrf(bytes);
    expect(info).toMatchObject({ littleEndian: false, packing: "u16", cfa: [0, 1, 1, 2], black: [256, 250, 252, 254] });
    expect(Array.from(decodeRaw(bytes, info))).toEqual(RAW);
  });
});

describe("ORF maker note validation", () => {
  const bad: [string, Record<number, TagValue | null>, RegExp][] = [
    ["negative crop origin", { 0x0612: { type: 8, values: [-30000, 0] } }, /does not fit/],
    ["odd crop width", { 0x0614: { type: 4, values: [3] } }, /does not fit/],
    ["zero crop height", { 0x0615: { type: 4, values: [0] } }, /does not fit/],
    ["crop past the edge", { 0x0612: { type: 3, values: [4, 0] } }, /does not fit/],
    ["incomplete crop", { 0x0615: null }, /incomplete crop/],
    ["short black level", { 0x0600: { type: 3, values: [256, 256] } }, /black level: 2 values/],
    ["black at white", { 0x0600: { type: 3, values: [4095, 256, 256, 256] } }, /not below white/],
    ["short WB", { 0x0100: { type: 3, values: [512, 384] } }, /WB as shot: 2 values/],
    ["zero WB gain", { 0x0100: { type: 3, values: [0, 384, 256, 256] } }, /not positive/],
    ["bad temperature WB", { 0x010a: { type: 3, values: [480, 0, 256, 256] } }, /WB 5300 K/],
    ["valid bits 20", { 0x0611: { type: 3, values: [20, 0] } }, /outside 8..16/],
    ["valid bits 4", { 0x0611: { type: 3, values: [4, 0] } }, /outside 8..16/],
  ];
  for (const [what, ip, msg] of bad) {
    it(`rejects ${what}`, () => {
      expect(() => parseOrf(small(1, ip))).toThrow(msg);
    });
  }
});

// Oracle data from a local camera file: web/src/lib/raw/orf_oracle.py writes testdata/oracle.json
// (gitignored, derived from the photo) with the decoded rows/columns of the ORF it names.
const ORACLE = fileURLToPath(new URL("./testdata/oracle.json", import.meta.url));
const oracle = existsSync(ORACLE) ? JSON.parse(readFileSync(ORACLE, "utf8")) : null;
const haveOrf = oracle !== null && existsSync(oracle.orf);
const SKIP_REASON = oracle
  ? `ORF ${oracle.orf} named by testdata/oracle.json is absent`
  : "no testdata/oracle.json: run `uv run --no-project --with rawpy python3 web/src/lib/raw/orf_oracle.py <E-M10 II .ORF>`";

describe.skipIf(!haveOrf)(`E-M10 II ORF against the reference decoder${haveOrf ? "" : ` (skipped: ${SKIP_REASON})`}`, () => {
  const bytes = haveOrf ? new Uint8Array(readFileSync(oracle.orf)) : new Uint8Array();

  it("parses the container as the reference does", () => {
    const info = parseOrf(bytes);
    expect([info.width, info.height]).toEqual([oracle.width, oracle.height]);
    expect(info.packing).toBe("olympus");
    expect(info.white).toBe(oracle.white);
    // rawpy reports black per colour R, G, B, G2; the maker note per CFA site R, Gr, Gb, B.
    const [r, g, b, g2] = oracle.black;
    expect(info.black).toEqual([r, g, g2, b]);
    expect(info.wb[0]).toBeCloseTo(oracle.wb[0], 6);
    expect(info.wb[1]).toBeCloseTo(oracle.wb[2], 6);
    expect(info.cfa).toEqual(oracle.pattern.flat().map((c: number) => (c === 3 ? 1 : c)));
  });

  it("decodes every sampled row and column bit for bit", () => {
    const info = parseOrf(bytes);
    const t0 = performance.now();
    const raw = decodeRaw(bytes, info);
    console.log(`decoded ${info.width}x${info.height} in ${(performance.now() - t0).toFixed(0)} ms`);
    for (const [y, row] of Object.entries(oracle.rows as Record<string, number[]>))
      expect(Array.from(raw.subarray(+y * info.width, (+y + 1) * info.width)), `row ${y}`).toEqual(row);
    for (const [x, col] of Object.entries(oracle.cols as Record<string, number[]>))
      expect(Array.from({ length: info.height }, (_, y) => raw[y * info.width + +x]), `column ${x}`).toEqual(col);
  });

  it("bins to a half-size preview", () => {
    const t0 = performance.now();
    const { info, image } = decodeOrf(bytes);
    const ms = performance.now() - t0;
    console.log(`decode + bin to ${image.width}x${image.height} in ${ms.toFixed(0)} ms`);
    const half = [info.crop.width / 2, info.crop.height / 2];
    expect([image.width, image.height]).toEqual(info.orientation === 6 || info.orientation === 8 ? half.reverse() : half);
  });
});

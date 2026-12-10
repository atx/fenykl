// ORF container: the raw strip, its geometry and the Olympus maker note values the preview needs.
import { type Ifd, type TiffEntry, TiffReader, tiffHeader } from "./tiff";

// ORF headers carry "IIRO" or "IIRS" (0x4F52 / 0x5352) instead of TIFF's 42.
const MAGIC = [0x4f52, 0x5352, 42];

const T_WIDTH = 0x100;
const T_HEIGHT = 0x101;
const T_STRIP_OFFSETS = 0x111;
const T_ORIENTATION = 0x112;
const T_STRIP_BYTES = 0x117;
const T_EXIF = 0x8769;
const T_CFA_EXIF = 0xa302;
const T_MAKER_NOTE = 0x927c;

// Olympus maker note: "OLYMPUS\0", byte order, version 3, then an IFD; offsets relative to its start.
const MN_IMAGE_PROCESSING = 0x2040;
const IP_WB_RB = 0x0100;
const IP_COLOR_MATRIX = 0x0200;
const IP_BLACK = 0x0600;
const IP_VALID_BITS = 0x0611;
const IP_CROP = [0x0612, 0x0613, 0x0614, 0x0615];
// WB_RBLevels per colour temperature: tag -> kelvin.
const IP_WB_KELVIN: [number, number][] = [
  [0x0102, 3000],
  [0x0103, 3300],
  [0x0104, 3600],
  [0x0105, 3900],
  [0x0107, 4300],
  [0x0108, 4500],
  [0x0109, 4800],
  [0x010a, 5300],
  [0x010b, 6000],
  [0x010c, 6600],
  [0x010d, 7500],
];

// Colour of each 2x2 CFA site (row-major): 0 red, 1 green, 2 blue.
export type Cfa = [number, number, number, number];

export interface Crop {
  left: number;
  top: number;
  width: number;
  height: number;
}

export type RawPacking = "olympus" | "u16";

export interface OrfInfo {
  width: number;
  height: number;
  dataOffset: number;
  dataLength: number;
  packing: RawPacking;
  // Byte order of the file, for unpacked 16-bit data.
  littleEndian: boolean;
  cfa: Cfa;
  // Black level per CFA site, in the order of `cfa`.
  black: [number, number, number, number];
  white: number;
  // WB gains as shot (R, B; G = 1).
  wb: [number, number];
  // WB gains per colour temperature in kelvin.
  wbKelvin: Map<number, [number, number]>;
  // The camera's own camera-to-RGB matrix from the maker note (rows sum to 1), when present.
  colorMatrix: number[] | null;
  crop: Crop;
  // TIFF orientation 1..8.
  orientation: number;
}

export class OrfError extends Error {}

function req(r: TiffReader, ifd: Ifd, tag: number, what: string): number {
  const e = ifd.get(tag);
  if (!e) throw new OrfError(`missing ${what} (tag 0x${tag.toString(16)})`);
  return r.int(e);
}

function makerNoteIp(r: TiffReader, exif: Ifd): { r: TiffReader; ip: Ifd } {
  const mn = exif.get(T_MAKER_NOTE);
  if (!mn) throw new OrfError("no maker note");
  const o = mn.offset;
  r.check(o, 16);
  const sig = String.fromCharCode(...r.bytes.subarray(o, o + 8));
  if (sig !== "OLYMPUS\0") throw new OrfError("maker note is not the Olympus version 3 kind");
  const bo = String.fromCharCode(r.bytes[o + 8], r.bytes[o + 9]);
  const mr = new TiffReader(r.bytes, bo === "II");
  const top = mr.ifd(o + 12, o).entries;
  const ipe = top.get(MN_IMAGE_PROCESSING);
  if (!ipe) throw new OrfError("maker note has no ImageProcessing IFD");
  return { r: mr, ip: mr.ifd(o + mr.int(ipe), o).entries };
}

function cfaPattern(r: TiffReader, exif: Ifd): Cfa {
  const e = exif.get(T_CFA_EXIF);
  if (!e || e.count !== 8) return [0, 1, 1, 2];
  const w = r.u16(e.offset);
  const h = r.u16(e.offset + 2);
  // Some writers store the 2x2 size in the other byte order; both read as 2 or 512.
  if ((w !== 2 && w !== 512) || (h !== 2 && h !== 512)) throw new OrfError(`unsupported CFA size ${w}x${h}`);
  const p = [0, 1, 2, 3].map((i) => r.u8(e.offset + 4 + i));
  if (p.some((c) => c > 2)) throw new OrfError(`unsupported CFA colours ${p.join(",")}`);
  return p as Cfa;
}

// Exactly 2 bytes per pixel is unpacked 16-bit; anything else is the Olympus lossless codec, whose
// size varies with the picture (about 1 to over 1.5 bytes per pixel).
function packing(width: number, height: number, length: number): RawPacking {
  return length === 2 * width * height ? "u16" : "olympus";
}

// WB gains (R, B) from a WB_RBLevels entry: R, B, G, G at 256 = 1.0.
function wbPair(r: TiffReader, e: TiffEntry, what: string): [number, number] {
  if (e.count < 4) throw new OrfError(`${what}: ${e.count} values, expected 4`);
  const v = r.ints(e);
  if (!(v[0] > 0 && v[1] > 0)) throw new OrfError(`${what}: gains ${v[0]}, ${v[1]} not positive`);
  return [v[0] / 256, v[1] / 256];
}

// The crop from the maker note, or the whole even-sized frame when it has none.
function cropOf(r: TiffReader, ip: Ifd, width: number, height: number): Crop {
  const entries = IP_CROP.map((t) => ip.get(t));
  if (entries.every((e) => !e)) return { left: 0, top: 0, width: width & ~1, height: height & ~1 };
  if (!entries.every((e) => e)) throw new OrfError("incomplete crop in the maker note");
  const [left, top, w, h] = entries.map((e) => r.int(e!));
  const ok = left >= 0 && top >= 0 && w >= 2 && h >= 2 && !(w & 1) && !(h & 1) && left + w <= width && top + h <= height;
  if (!ok) throw new OrfError(`crop ${w}x${h} at ${left},${top} does not fit the ${width}x${height} raw image`);
  return { left, top, width: w, height: h };
}

export function parseOrf(bytes: Uint8Array): OrfInfo {
  const { reader: r, magic, ifd0: ifd0Off } = tiffHeader(bytes);
  if (!MAGIC.includes(magic)) throw new OrfError(`not an ORF file (header magic 0x${magic.toString(16)})`);
  const ifd0 = r.ifd(ifd0Off).entries;
  const width = req(r, ifd0, T_WIDTH, "image width");
  const height = req(r, ifd0, T_HEIGHT, "image height");
  const stripOffsets = ifd0.get(T_STRIP_OFFSETS);
  const stripBytes = ifd0.get(T_STRIP_BYTES);
  if (!stripOffsets || !stripBytes) throw new OrfError("missing raw strip");
  if (stripOffsets.count !== 1) throw new OrfError(`raw data in ${stripOffsets.count} strips, expected 1`);
  const dataOffset = r.int(stripOffsets);
  const dataLength = r.int(stripBytes);
  r.check(dataOffset, dataLength);
  const orientationEntry = ifd0.get(T_ORIENTATION);
  const orientation = orientationEntry ? r.int(orientationEntry) : 1;

  const exif = r.ifd(req(r, ifd0, T_EXIF, "Exif IFD")).entries;
  const cfa = cfaPattern(r, exif);
  const { r: mr, ip } = makerNoteIp(r, exif);

  const bitsE = ip.get(IP_VALID_BITS);
  const bits = bitsE ? mr.int(bitsE) : 12;
  if (bits < 8 || bits > 16) throw new OrfError(`valid bits ${bits} outside 8..16`);
  const white = 2 ** bits - 1;
  const blackE = ip.get(IP_BLACK);
  if (blackE && blackE.count < 4) throw new OrfError(`black level: ${blackE.count} values, expected 4`);
  const black = (blackE ? mr.ints(blackE).slice(0, 4) : [0, 0, 0, 0]) as OrfInfo["black"];
  if (black.some((b) => !(b >= 0 && b < white))) throw new OrfError(`black level ${black.join(",")} not below white ${white}`);
  const wbE = ip.get(IP_WB_RB);
  const wb = wbE ? wbPair(mr, wbE, "WB as shot") : ([1, 1] as [number, number]);
  const wbKelvin = new Map<number, [number, number]>();
  for (const [tag, k] of IP_WB_KELVIN) {
    const e = ip.get(tag);
    if (e) wbKelvin.set(k, wbPair(mr, e, `WB ${k} K`));
  }
  const cmE = ip.get(IP_COLOR_MATRIX);
  const colorMatrix = cmE && cmE.count === 9 ? mr.s16s(cmE).map((v) => v / 256) : null;

  return {
    width,
    height,
    dataOffset,
    dataLength,
    packing: packing(width, height, dataLength),
    littleEndian: r.little,
    cfa,
    black,
    white,
    wb,
    wbKelvin,
    colorMatrix,
    crop: cropOf(mr, ip, width, height),
    orientation,
  };
}

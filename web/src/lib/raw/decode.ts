// ORF file to half-size linear camera RGB: container, raw decode, 2x2 binning.
import { type LinearImage, binHalf } from "./bin";
import { decompressOlympus } from "./olympus";
import { type OrfInfo, parseOrf } from "./orf";

export interface DecodedOrf {
  info: OrfInfo;
  image: LinearImage;
}

// The full-resolution mosaic, one u16 per photosite.
export function decodeRaw(bytes: Uint8Array, info: OrfInfo): Uint16Array {
  const data = bytes.subarray(info.dataOffset, info.dataOffset + info.dataLength);
  if (info.packing === "olympus") return decompressOlympus(data, info.width, info.height);
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const out = new Uint16Array(info.width * info.height);
  for (let i = 0; i < out.length; i++) out[i] = view.getUint16(2 * i, info.littleEndian);
  return out;
}

export function decodeOrf(bytes: Uint8Array): DecodedOrf {
  const info = parseOrf(bytes);
  const raw = decodeRaw(bytes, info);
  return { info, image: binHalf(raw, info.width, info.crop, info.cfa, info.black, info.white, info.orientation) };
}

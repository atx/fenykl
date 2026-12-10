// Minimal TIFF reader: byte order, IFD chains and tag values, enough for ORF files.

export class TiffError extends Error {}

// Bytes per value of each TIFF field type; 13 is IFD (a LONG offset).
const TYPE_SIZE: Record<number, number> = { 1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 6: 1, 7: 1, 8: 2, 9: 4, 10: 8, 11: 4, 12: 8, 13: 4 };

export interface TiffEntry {
  tag: number;
  type: number;
  count: number;
  // Absolute file offset of the value bytes (inline values point into the entry).
  offset: number;
}

export type Ifd = Map<number, TiffEntry>;

export class TiffReader {
  readonly view: DataView;
  readonly little: boolean;

  constructor(
    readonly bytes: Uint8Array,
    little: boolean,
  ) {
    this.view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    this.little = little;
  }

  u8(off: number): number {
    this.check(off, 1);
    return this.view.getUint8(off);
  }

  u16(off: number): number {
    this.check(off, 2);
    return this.view.getUint16(off, this.little);
  }

  u32(off: number): number {
    this.check(off, 4);
    return this.view.getUint32(off, this.little);
  }

  check(off: number, n: number) {
    if (off < 0 || off + n > this.bytes.byteLength) throw new TiffError(`read of ${n} bytes at ${off} past the end of the file`);
  }

  // Reads the IFD at `off`; value offsets are relative to `base` (0 for the file, the maker note start inside it).
  ifd(off: number, base = 0): { entries: Ifd; next: number } {
    const n = this.u16(off);
    const entries: Ifd = new Map();
    for (let i = 0; i < n; i++) {
      const e = off + 2 + 12 * i;
      const tag = this.u16(e);
      const type = this.u16(e + 2);
      const count = this.u32(e + 4);
      const size = TYPE_SIZE[type];
      if (size === undefined) continue;
      const len = size * count;
      const offset = len <= 4 ? e + 8 : base + this.u32(e + 8);
      entries.set(tag, { tag, type, count, offset });
    }
    return { entries, next: this.u32(off + 2 + 12 * n) };
  }

  // Integer values of an entry (BYTE, SHORT, LONG, their signed forms and IFD).
  ints(e: TiffEntry): number[] {
    this.check(e.offset, TYPE_SIZE[e.type] * e.count);
    const out: number[] = [];
    for (let i = 0; i < e.count; i++) out.push(this.int(e, i));
    return out;
  }

  int(e: TiffEntry, i = 0): number {
    const o = e.offset;
    switch (e.type) {
      case 1:
      case 7:
        return this.u8(o + i);
      case 6:
        this.check(o + i, 1);
        return this.view.getInt8(o + i);
      case 3:
        return this.u16(o + 2 * i);
      case 8:
        this.check(o + 2 * i, 2);
        return this.view.getInt16(o + 2 * i, this.little);
      case 4:
      case 13:
        return this.u32(o + 4 * i);
      case 9:
        this.check(o + 4 * i, 4);
        return this.view.getInt32(o + 4 * i, this.little);
      default:
        throw new TiffError(`tag 0x${e.tag.toString(16)} has non-integer type ${e.type}`);
    }
  }

  // Signed 16-bit values regardless of the declared type (Olympus stores signed data as SHORT).
  s16s(e: TiffEntry): number[] {
    return this.ints(e).map((v) => (v << 16) >> 16);
  }
}

// Byte order from the header's first two bytes; the magic number is not checked (ORF uses its own).
export function tiffHeader(bytes: Uint8Array): { reader: TiffReader; magic: number; ifd0: number } {
  if (bytes.byteLength < 8) throw new TiffError("file too short for a TIFF header");
  const bo = String.fromCharCode(bytes[0], bytes[1]);
  if (bo !== "II" && bo !== "MM") throw new TiffError("not a TIFF/ORF file (no byte order mark)");
  const reader = new TiffReader(bytes, bo === "II");
  return { reader, magic: reader.u16(2), ifd0: reader.u32(4) };
}

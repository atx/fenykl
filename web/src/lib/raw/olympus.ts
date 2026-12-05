// Olympus lossless raw codec (12-bit sensors). Written from a prose description of the codec's
// behaviour (no code copied) and verified bit for bit against rawpy on camera files. The format:
//
// - The bitstream starts 7 bytes into the strip and is read MSB first, with no byte stuffing.
// - Each row keeps one state triple per column parity (last magnitude m, smoothed difference s,
//   small-magnitude run count c), all zero at the row start.
// - A pixel's code: a sign bit, 2 low bits, then the high part of the magnitude as up to 12 zeros
//   ended by a 1 (high = number of zeros); 12 zeros escape to a plain (15 - nbits)-bit high part.
//   Then nbits more bits; nbits grows with the bit length of m and is larger after a run of small
//   magnitudes (c < 3).
// - The difference d = +/-magnitude + s (the negative form is -magnitude - 1), and the pixel is
//   pred + 4 d + low, pred coming from the same-colour neighbours two columns left (w), two rows
//   up (n) and both (nw).

const HEADER_BYTES = 7;
const ESCAPE_ZEROS = 12;
const MAX_VALUE = 0xfff;
// Largest width or height accepted, far above any sensor, so a bad header cannot allocate gigabytes.
export const MAX_SIDE = 16384;
// The cheapest pixel code: sign, 2 low bits, the 1 ending a zero-length high part and 2 bits.
const MIN_BITS_PER_PIXEL = 6;

// The codec's prediction for pixel (row, col) from the same-colour neighbours already decoded.
export function predict(px: Uint16Array, width: number, row: number, col: number): number {
  const i = row * width + col;
  if (row < 2) return col < 2 ? 0 : px[i - 2];
  if (col < 2) return px[i - 2 * width];
  const w = px[i - 2];
  const n = px[i - 2 * width];
  const nw = px[i - 2 * width - 2];
  const dw = Math.abs(w - nw);
  const dn = Math.abs(n - nw);
  if ((w < nw && nw < n) || (n < nw && nw < w)) return dw > 32 || dn > 32 ? w + n - nw : (w + n) >> 1;
  return dw > dn ? w : n;
}

export function decompressOlympus(data: Uint8Array, width: number, height: number): Uint16Array {
  if (!(width >= 2 && height >= 1 && width <= MAX_SIDE && height <= MAX_SIDE))
    throw new Error(`Olympus raw size ${width}x${height} out of range`);
  if (width & 1) throw new Error(`Olympus raw width ${width} is odd`);
  const minBytes = HEADER_BYTES + Math.ceil((width * height * MIN_BITS_PER_PIXEL) / 8);
  if (data.length < minBytes) throw new Error(`Olympus raw data truncated: ${data.length} bytes, at least ${minBytes} needed`);
  const out = new Uint16Array(width * height);
  const end = data.length;
  let pos = HEADER_BYTES;
  // Bit buffer: the low `nb` bits of `acc` are unread, oldest first. Past `end` it fills with
  // zeros; the row check below rejects a stream that used them.
  let acc = 0;
  let nb = 0;

  for (let row = 0; row < height; row++) {
    let m0 = 0;
    let s0 = 0;
    let c0 = 0;
    let m1 = 0;
    let s1 = 0;
    let c1 = 0;
    const base = row * width;
    for (let col = 0; col < width; col++) {
      const odd = col & 1;
      const m = odd ? m1 : m0;
      const s = odd ? s1 : s0;
      const c = odd ? c1 : c0;

      while (nb <= 24) {
        acc = (acc << 8) | (pos < end ? data[pos] : 0);
        pos++;
        nb += 8;
      }
      const sl = (acc >>> (nb - 3)) & 7;
      nb -= 3;
      const negative = sl >> 2;
      const low = sl & 3;

      const b = c < 3 ? 2 : 0;
      const len = 32 - Math.clz32(m);
      const nbits = Math.max(2 + b, len - b);

      const peek = (acc >>> (nb - ESCAPE_ZEROS)) & ((1 << ESCAPE_ZEROS) - 1);
      let high: number;
      if (peek === 0) {
        nb -= ESCAPE_ZEROS;
        while (nb <= 24) {
          acc = (acc << 8) | (pos < end ? data[pos] : 0);
          pos++;
          nb += 8;
        }
        const k = 16 - nbits;
        high = ((acc >>> (nb - k)) & ((1 << k) - 1)) >> 1;
        nb -= k;
      } else {
        const zeros = Math.clz32(peek) - (32 - ESCAPE_ZEROS);
        high = zeros;
        nb -= zeros + 1;
      }
      while (nb <= 24) {
        acc = (acc << 8) | (pos < end ? data[pos] : 0);
        pos++;
        nb += 8;
      }
      const mag = (high << nbits) | ((acc >>> (nb - nbits)) & ((1 << nbits) - 1));
      nb -= nbits;

      const d = (negative ? -mag - 1 : mag) + s;
      const sNext = (3 * d + s) >> 5;
      const cNext = mag > 16 ? 0 : c + 1;
      if (odd) {
        m1 = mag;
        s1 = sNext;
        c1 = cNext;
      } else {
        m0 = mag;
        s0 = sNext;
        c0 = cNext;
      }

      const pred = predict(out, width, row, col);
      const i = base + col;
      const v = pred + 4 * d + low;
      if (v < 0 || v > MAX_VALUE) throw new Error(`Olympus raw data corrupt at row ${row}, column ${col}`);
      out[i] = v;
    }
    if (pos * 8 - nb > end * 8) throw new Error(`Olympus raw data truncated at row ${row}`);
  }
  return out;
}

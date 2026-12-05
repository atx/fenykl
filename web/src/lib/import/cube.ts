// .cube LUT files (the Adobe/Resolve text format): an optional 1D LUT per channel, an optional 3D
// LUT, the input domain, comments (skipped). Strict: anything malformed is rejected with the line it is on.
import type { Vec3 } from "../preview/stock";

// Caps, so that a hostile file cannot make the page allocate much: 65^3 entries is the largest
// common grid. The text is read a line at a time, never split whole, and a line is short.
export const CUBE_BYTES_MAX = 16 * 1024 * 1024;
export const CUBE_3D_MAX = 65;
export const CUBE_1D_MAX = 65536;
const LINE_MAX = 4096;

export class CubeError extends Error {}

export interface Cube {
  title: string;
  domainMin: Vec3;
  domainMax: Vec3;
  size1d: number; // 0 when absent
  lut1d: Float32Array; // size1d x RGB
  size3d: number; // 0 when absent
  lut3d: Float32Array; // size3d^3 x RGB, red fastest
  // After a 1D LUT: the range of its output that the 3D LUT spans (LUT_3D_INPUT_RANGE).
  range3d: [number, number];
}

const NUMBER_RE = /^[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?$/;

function num(s: string, line: number): number {
  if (!NUMBER_RE.test(s)) throw new CubeError(`line ${line}: "${s}" is not a number`);
  const v = Number(s);
  if (!Number.isFinite(Math.fround(v))) throw new CubeError(`line ${line}: ${s} is out of range`);
  return v;
}

function triple(parts: string[], line: number): Vec3 {
  if (parts.length !== 3) throw new CubeError(`line ${line}: expected 3 numbers, found ${parts.length}`);
  return [num(parts[0], line), num(parts[1], line), num(parts[2], line)];
}

function size(parts: string[], line: number, max: number): number {
  if (parts.length !== 1 || !/^\d{1,6}$/.test(parts[0])) throw new CubeError(`line ${line}: bad size`);
  const n = Number(parts[0]);
  if (n < 2 || n > max) throw new CubeError(`line ${line}: size ${n} is outside 2..${max}`);
  return n;
}

export function parseCube(bytes: Uint8Array): Cube {
  if (bytes.length > CUBE_BYTES_MAX) throw new CubeError(`the file is larger than ${CUBE_BYTES_MAX >> 20} MB`);
  const text = new TextDecoder("utf-8", { fatal: false }).decode(bytes);
  const cube: Cube = {
    title: "",
    domainMin: [0, 0, 0],
    domainMax: [1, 1, 1],
    size1d: 0,
    lut1d: new Float32Array(0),
    size3d: 0,
    lut3d: new Float32Array(0),
    range3d: [0, 1],
  };
  let range1d: [number, number] | null = null;
  let range3d: [number, number] | null = null;
  const rows: number[] = [];
  let firstRow = 0;
  for (let start = 0, no = 1; start < text.length; no++) {
    let end = text.indexOf("\n", start);
    if (end < 0) end = text.length;
    if (end - start > LINE_MAX) throw new CubeError(`line ${no}: longer than ${LINE_MAX} characters`);
    const line = text.slice(start, end).trim();
    start = end + 1;
    if (line === "" || line[0] === "#") continue;
    const parts = line.split(/\s+/);
    const word = parts[0];
    if (/^[A-Za-z_]/.test(word)) {
      if (rows.length) throw new CubeError(`line ${no}: keyword ${word} after the table started`);
      const rest = parts.slice(1);
      if (word === "TITLE") cube.title = line.slice(5).trim().replace(/^"(.*)"$/, "$1");
      else if (word === "LUT_3D_SIZE") cube.size3d = size(rest, no, CUBE_3D_MAX);
      else if (word === "LUT_1D_SIZE") cube.size1d = size(rest, no, CUBE_1D_MAX);
      else if (word === "DOMAIN_MIN") cube.domainMin = triple(rest, no);
      else if (word === "DOMAIN_MAX") cube.domainMax = triple(rest, no);
      else if (word === "LUT_1D_INPUT_RANGE" || word === "LUT_3D_INPUT_RANGE") {
        if (rest.length !== 2) throw new CubeError(`line ${no}: ${word} takes 2 numbers`);
        const r: [number, number] = [num(rest[0], no), num(rest[1], no)];
        if (word === "LUT_1D_INPUT_RANGE") range1d = r;
        else range3d = r;
      } else throw new CubeError(`line ${no}: unknown keyword ${word}`);
      continue;
    }
    if (!rows.length) firstRow = no;
    rows.push(...triple(parts, no));
    if (rows.length > 3 * (cube.size1d + cube.size3d ** 3))
      throw new CubeError(`line ${no}: more table rows than the sizes give`);
  }
  if (!cube.size1d && !cube.size3d) throw new CubeError("no LUT_3D_SIZE or LUT_1D_SIZE");
  const want = cube.size1d + cube.size3d ** 3;
  if (rows.length !== 3 * want)
    throw new CubeError(`the table has ${rows.length / 3} rows${firstRow ? ` from line ${firstRow}` : ""}, the sizes give ${want}`);
  // The Resolve input range of the first section is the file's domain.
  const first = cube.size1d ? range1d : range3d;
  if (first) {
    cube.domainMin = [first[0], first[0], first[0]];
    cube.domainMax = [first[1], first[1], first[1]];
  }
  if (cube.size1d && range3d) cube.range3d = range3d;
  for (let c = 0; c < 3; c++)
    if (!(cube.domainMin[c] < cube.domainMax[c])) throw new CubeError("the domain minimum is not below its maximum");
  if (!(cube.range3d[0] < cube.range3d[1])) throw new CubeError("the 3D input range minimum is not below its maximum");
  cube.lut1d = Float32Array.from(rows.slice(0, 3 * cube.size1d));
  cube.lut3d = Float32Array.from(rows.slice(3 * cube.size1d));
  return cube;
}

function lerp1d(lut: Float32Array, n: number, c: number, x: number): number {
  const f = Math.min(Math.max(x, 0), 1) * (n - 1);
  const i = Math.min(Math.floor(f), n - 2);
  const t = f - i;
  return lut[3 * i + c] * (1 - t) + lut[3 * (i + 1) + c] * t;
}

// The cube applied to one colour: domain to 0..1, the 1D LUT, then the 3D LUT (trilinear).
export function applyCube(cube: Cube, rgb: Vec3): Vec3 {
  let v = [0, 1, 2].map((c) => (rgb[c] - cube.domainMin[c]) / (cube.domainMax[c] - cube.domainMin[c]));
  if (cube.size1d) {
    const shaped = v.map((x, c) => lerp1d(cube.lut1d, cube.size1d, c, x)) as Vec3;
    if (!cube.size3d) return shaped;
    const [lo, hi] = cube.range3d;
    v = shaped.map((x) => (x - lo) / (hi - lo));
  }
  const n = cube.size3d;
  const f = v.map((x) => Math.min(Math.max(x, 0), 1) * (n - 1));
  const i = f.map((x) => Math.min(Math.floor(x), n - 2));
  const t = f.map((x, k) => x - i[k]);
  const out: Vec3 = [0, 0, 0];
  for (let corner = 0; corner < 8; corner++) {
    const dr = corner & 1;
    const dg = (corner >> 1) & 1;
    const db = (corner >> 2) & 1;
    const w = (dr ? t[0] : 1 - t[0]) * (dg ? t[1] : 1 - t[1]) * (db ? t[2] : 1 - t[2]);
    const at = 3 * (i[0] + dr + n * (i[1] + dg + n * (i[2] + db)));
    for (let c = 0; c < 3; c++) out[c] += w * cube.lut3d[at + c];
  }
  return out;
}

// A 3D cube of `size` sampling `fn` over 0..1, as .cube text.
export function writeCube(fn: (rgb: Vec3) => Vec3, size: number, title: string): string {
  const lines = [`TITLE "${title}"`, `LUT_3D_SIZE ${size}`];
  for (let b = 0; b < size; b++)
    for (let g = 0; g < size; g++)
      for (let r = 0; r < size; r++) {
        const o = fn([r / (size - 1), g / (size - 1), b / (size - 1)]);
        lines.push(o.map((x) => x.toFixed(6)).join(" "));
      }
  return `${lines.join("\n")}\n`;
}

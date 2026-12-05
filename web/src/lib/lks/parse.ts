// FENYKL.LKS parser (sdk/docs/looks.md 1-4), the port of sdk/lib/looks_parse.c. It works on the
// file's bytes, as the camera does: sizes, the BOM and odd bytes behave the same in both. It reads
// the whole file at once; the camera reads it in chunks and keeps only LINE_MAX bytes of a line,
// so a longer line is judged from those bytes here too.
import { DIAGS, EFFECTS, END, FILE_MAX, LINE_MAX, LOOKS_MAX, MAGIC, PARAMS, type Param, VERSION } from "../gen/schema";
import { type Look, defaultValues, isValidId, nameProblem } from "../looks";

export interface LksDiag {
  line: number; // 1-based; 0 for the whole file
  look: number; // the [look] section's place in the file, -1 outside a look
  code: string;
  text: string; // the line, trimmed, at most LINE_MAX characters, one per byte
}

export interface LksResult {
  status: string; // "ok", or the file-level code that rejected the file
  looks: Look[];
  diags: LksDiag[];
}

const SCOPE = new Map(DIAGS.map((d) => [d.code, d.scope]));
const KEYS = new Map(PARAMS.map((p) => [p.key, p]));
const EFFECT_PREFIXES = new Set(EFFECTS.map((e) => e.prefix).filter((p) => p !== ""));

const enum Section {
  None, // before the first section
  Look, // a [look] being filled
  Extra, // a [look] beyond LOOKS_MAX: skipped
  Skip, // an unknown section: skipped
}

interface Line {
  s: string; // trimmed
  no: number;
}

// Longer than the bound: the camera has only the first LINE_MAX bytes, so its value is bad.
const isOver = (l: Line) => l.s.length > LINE_MAX;

const isBlank = (c: string) => c === " " || c === "\t";

// Only spaces and tabs, as in C (String.trim also strips \r, \v, \f and more).
function trim(s: string): string {
  let a = 0;
  let b = s.length;
  while (a < b && isBlank(s[a])) a++;
  while (b > a && isBlank(s[b - 1])) b--;
  return s.slice(a, b);
}

const isComment = (s: string) => s.length === 0 || s[0] === "#" || s[0] === ";";

// [+-]digits, at most 4 digits; null when it does not parse.
export function parseInt4(s: string): number | null {
  let i = 0;
  let neg = false;
  if (s[0] === "+" || s[0] === "-") {
    neg = s[0] === "-";
    i = 1;
  }
  if (i === s.length || s.length - i > 4) return null;
  let v = 0;
  for (; i < s.length; i++) {
    const d = s.charCodeAt(i) - 48;
    if (d < 0 || d > 9) return null;
    v = v * 10 + d;
  }
  return neg ? 0 - v : v; // "-0" is 0, not -0
}

// The value of a key, or null when it does not parse (an enum: unknown name).
function parseValue(p: Param, s: string): number | null {
  if (p.type === "bool") return s === "on" ? 1 : s === "off" ? 0 : null;
  if (p.type === "enum") {
    const i = p.values.indexOf(s);
    return i < 0 ? null : i;
  }
  const v = parseInt4(s);
  return v !== null && v >= p.min && v <= p.max ? v : null;
}

class Parser {
  readonly lines: string[];
  pos = 0; // next line index
  looks: Look[] = [];
  diags: LksDiag[] = [];
  look = -1; // [look] sections started, minus one
  section = Section.None;
  bad = false;
  head: Line = { s: "", no: 0 };
  cur: Look | null = null;
  seen = new Set<string>();

  constructor(text: string) {
    // Lines end in "\n"; a "\r" before it belongs to the line end, a lone "\r" is a character.
    const lines = text.split("\n");
    if (lines[lines.length - 1] === "") lines.pop();
    this.lines = lines.map((l) => trim(l.endsWith("\r") ? l.slice(0, -1) : l));
  }

  next(): Line | null {
    if (this.pos >= this.lines.length) return null;
    const s = this.lines[this.pos++];
    return { s, no: this.pos };
  }

  diag(l: Line | null, code: string) {
    const inLook = this.section === Section.Look || this.section === Section.Extra;
    const text = l ? l.s.slice(0, LINE_MAX) : "";
    this.diags.push({ line: l ? l.no : 0, look: inLook ? this.look : -1, code, text });
    if (SCOPE.get(code) === "look") this.bad = true;
  }

  // Closes the current section: a [look] with an id and a name and no error is kept.
  close() {
    if (this.section !== Section.Look || !this.cur) return;
    if (!this.seen.has("id")) this.diag(this.head, "no-id");
    if (!this.seen.has("name")) this.diag(this.head, "no-name");
    if (!this.bad) this.looks.push(this.cur);
    this.cur = null;
  }

  startSection(l: Line) {
    this.close();
    if (isOver(l) || trim(l.s.slice(1, -1)) !== "look") {
      this.section = Section.Skip;
      this.diag(l, "unknown-section");
      return;
    }
    this.look++;
    if (this.looks.length === LOOKS_MAX) {
      this.section = Section.Extra;
      this.diag(l, "too-many");
      return;
    }
    this.section = Section.Look;
    this.bad = false;
    this.head = l;
    this.seen.clear();
    this.cur = { id: "", name: "", values: defaultValues() };
  }

  // A key that is neither id, name nor in the schema.
  unknown(l: Line, key: string) {
    const dot = key.indexOf(".");
    if (dot < 0) this.diag(l, "unknown-key");
    else this.diag(l, EFFECT_PREFIXES.has(key.slice(0, dot)) ? "unknown-key" : "unknown-effect");
  }

  first(l: Line, slot: string): boolean {
    if (this.seen.has(slot)) {
      this.diag(l, "dup-key");
      return false;
    }
    this.seen.add(slot);
    return true;
  }

  pair(l: Line, eq: number, look: Look) {
    const key = trim(l.s.slice(0, eq));
    const v = trim(l.s.slice(eq + 1));
    const over = isOver(l);
    if (key === "id") {
      if (!this.first(l, key)) return;
      if (over || !isValidId(v)) return this.diag(l, "bad-id");
      look.id = v;
      if (this.looks.some((k) => k.id === v)) this.diag(l, "dup-id");
      return;
    }
    if (key === "name") {
      if (!this.first(l, key)) return;
      if (over || nameProblem(v)) return this.diag(l, "bad-name");
      look.name = v;
      return;
    }
    const p = KEYS.get(key);
    if (!p) return this.unknown(l, key);
    if (!this.first(l, key)) return;
    const val = over ? null : parseValue(p, v);
    if (val !== null) {
      look.values[key] = val;
      return;
    }
    // An enum name from a newer schema: the default, the look is kept unless the key's unknown code
    // rejects it (mode).
    this.diag(l, p.type === "enum" ? p.unknown : "bad-value");
  }

  bodyLine(l: Line) {
    if (!l.s.includes("=") && l.s.length >= 2 && l.s[0] === "[" && l.s[l.s.length - 1] === "]") return this.startSection(l);
    if (this.section === Section.Skip || this.section === Section.Extra) return;
    if (this.section === Section.None || !this.cur) return this.diag(l, "outside-look");
    // A key that does not end inside the bound is a bad line too.
    const eq = l.s.slice(0, LINE_MAX).indexOf("=");
    if (eq <= 0) return this.diag(l, "bad-line");
    this.pair(l, eq, this.cur);
  }
}

// "fenykl-looks 1" (trimmed): null, "no-header" or "bad-version". The version is plain decimal:
// no sign, no leading zero.
function headerProblem(l: Line): string | null {
  const s = l.s;
  if (!s.startsWith(MAGIC) || (s.length > MAGIC.length && !isBlank(s[MAGIC.length]))) return "no-header";
  const v = trim(s.slice(MAGIC.length));
  if (isOver(l) || v.length === 0 || v[0] < "1" || v[0] > "9" || parseInt4(v) !== VERSION) return "bad-version";
  return null;
}

// One character per byte, so that the parser sees what the camera sees.
function bytesToText(bytes: Uint8Array): string {
  let s = "";
  for (let i = 0; i < bytes.length; i += 0x8000) s += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return s;
}

export function parseLks(bytes: Uint8Array): LksResult {
  const reject = (code: string, l: Line | null): LksResult => ({
    status: code,
    looks: [],
    diags: [{ line: l ? l.no : 0, look: -1, code, text: l ? l.s.slice(0, LINE_MAX) : "" }],
  });
  if (bytes.length > FILE_MAX) return reject("too-big", null);
  const bom = bytes.length >= 3 && bytes[0] === 0xef && bytes[1] === 0xbb && bytes[2] === 0xbf;
  const ps = new Parser(bytesToText(bom ? bytes.subarray(3) : bytes));

  let l = ps.next();
  while (l && isComment(l.s)) l = ps.next();
  const header = l ?? { s: "", no: ps.pos + 1 };
  const code = headerProblem(header);
  if (code) return reject(code, header);
  const end = ps.lines.indexOf(END, ps.pos);
  if (end < 0) return reject("no-end", null);

  while (ps.pos < end) {
    l = ps.next() as Line;
    if (!isComment(l.s)) ps.bodyLine(l);
  }
  ps.close();
  ps.section = Section.None;
  ps.next();
  while ((l = ps.next())) {
    if (isComment(l.s)) continue;
    ps.diag(l, "after-end");
    break;
  }
  return { status: "ok", looks: ps.looks, diags: ps.diags };
}

export function parseLksText(text: string): LksResult {
  return parseLks(new TextEncoder().encode(text));
}

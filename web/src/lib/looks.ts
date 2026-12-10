// The look records the page edits, and the list operations on them. Parameters come from the
// generated schema, so a new effect parameter needs no change here.
import { DIAGS, GROUPS, ID_MAX, LOOKS_MAX, NAME_MAX, PARAMS } from "./gen/schema";

export interface Look {
  id: string; // stable identity: made once, kept on rename and reorder
  name: string;
  values: Record<string, number>; // param key -> value (enum: index, bool: 0 or 1)
}

const ID_RE = new RegExp(`^[a-z0-9-]{1,${ID_MAX}}$`);
// Printable ASCII but "@", which starts a glyph escape in the camera's title strings.
const NAME_RE = new RegExp(`^[\\x20-\\x3f\\x41-\\x7e]{1,${NAME_MAX}}$`);

// The switches that make a look monochrome: the schema's group mono_by keys.
const MONO_KEYS = [...new Set(GROUPS.map((g) => g.monoBy).filter((k) => k !== ""))];

export function isMonochrome(values: Readonly<Record<string, number>>): boolean {
  return MONO_KEYS.some((k) => values[k] === 1);
}

export function defaultValues(): Record<string, number> {
  return Object.fromEntries(PARAMS.map((p) => [p.key, p.default]));
}

const LOOK_DIAGS = new Set(DIAGS.filter((d) => d.scope === "look").map((d) => d.code));

// Whether diagnostic `code` makes the camera skip the look it is in (an enum's unknown code: mode).
export function rejectsLook(code: string): boolean {
  return LOOK_DIAGS.has(code);
}

export function isValidId(id: string): boolean {
  return ID_RE.test(id);
}

// Why the camera would reject this name, or "" when it is fine.
export function nameProblem(name: string): string {
  if (!NAME_RE.test(name)) return `1 to ${NAME_MAX} plain ASCII characters, no @`;
  if (name.trim() !== name) return "no spaces at the start or end";
  return "";
}

// Why look `i` has an id the camera would reject, or "" when it is fine.
export function idProblem(looks: readonly Look[], i: number): string {
  const id = looks[i].id;
  if (!isValidId(id)) return `1 to ${ID_MAX} of a-z, 0-9 and -`;
  if (looks.some((l, j) => j !== i && l.id === id)) return "another look has this id";
  return "";
}

// Why the camera would reject look `i` (name, id, values out of range), empty when it would keep it.
export function lookProblems(looks: readonly Look[], i: number): string[] {
  const look = looks[i];
  const out: string[] = [];
  const name = nameProblem(look.name);
  if (name) out.push(`name: ${name}`);
  const id = idProblem(looks, i);
  if (id) out.push(`id: ${id}`);
  for (const p of PARAMS) {
    const v = look.values[p.key];
    if (!Number.isInteger(v) || v < p.min || v > p.max) out.push(`${p.key}: ${v} is outside ${p.min}..${p.max}`);
  }
  return out;
}

// A fresh id for look `i` from its name, unique among the other looks.
export function regenerateId(looks: readonly Look[], i: number): string {
  const taken = new Set(looks.filter((_, j) => j !== i).map((l) => l.id));
  return uniqueId(slugify(looks[i].name), taken);
}

export function slugify(name: string): string {
  const slug = name
    .toLowerCase()
    .replace(/[^a-z0-9]+/g, "-")
    .replace(/^-+|-+$/g, "")
    .slice(0, ID_MAX)
    .replace(/-+$/, "");
  return slug || "look";
}

// `base`, or `base-2`, `base-3`, ... cut so the result stays within ID_MAX.
export function uniqueId(base: string, taken: ReadonlySet<string>): string {
  if (!taken.has(base)) return base;
  for (let n = 2; ; n++) {
    const suffix = `-${n}`;
    const id = base.slice(0, ID_MAX - suffix.length) + suffix;
    if (!taken.has(id)) return id;
  }
}

// `base`, or `base 2`, `base 3`, ... cut so the result stays within NAME_MAX.
export function uniqueName(base: string, taken: ReadonlySet<string>): string {
  if (base.length <= NAME_MAX && !taken.has(base)) return base;
  for (let n = 2; ; n++) {
    const suffix = ` ${n}`;
    const name = base.slice(0, NAME_MAX - suffix.length).trimEnd() + suffix;
    if (!taken.has(name)) return name;
  }
}

export function sameLook(a: Look, b: Look): boolean {
  return a.id === b.id && a.name === b.name && PARAMS.every((p) => a.values[p.key] === b.values[p.key]);
}

export function newLook(looks: readonly Look[]): Look {
  if (looks.length >= LOOKS_MAX) throw new Error(`a file holds at most ${LOOKS_MAX} looks`);
  const names = new Set(looks.map((l) => l.name));
  let n = looks.length + 1;
  while (names.has(`Look ${n}`)) n++;
  const name = `Look ${n}`;
  const id = uniqueId(slugify(name), new Set(looks.map((l) => l.id)));
  return { id, name, values: defaultValues() };
}

// Moves item `from` to position `to`; returns the new order and where `selected` went.
export function moveItem<T>(
  items: readonly T[],
  from: number,
  to: number,
  selected: number,
): { items: T[]; selected: number } {
  const out = items.slice();
  const [moved] = out.splice(from, 1);
  out.splice(to, 0, moved);
  return { items: out, selected: out.indexOf(items[selected]) };
}

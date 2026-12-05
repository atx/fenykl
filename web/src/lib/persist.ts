// The working set (and the one-step undo) in localStorage, so a reload keeps them. The page works
// without storage (private windows, blocked site data): every access is guarded and a failure only
// loses this. Values are stored as the looks file names them: enums by name, bools as booleans.
import { LOOKS_MAX, PARAMS } from "./gen/schema";
import { type Look, defaultValues } from "./looks";

export const SET_KEY = "fenykl-looks.set";
export const UNDO_KEY = "fenykl-looks.undo";
const FORMAT = 1;

export interface Saved {
  looks: Look[];
  selected: number;
  what?: string; // the undo slot: what the undo brings back, for its button
}

// A stored set: `dropped` looks beyond LOOKS_MAX were left out (stored by a page with a higher cap).
export interface Restored extends Saved {
  dropped: number;
}

type Stored = number | string | boolean;

export function serialize(s: Saved): string {
  const looks = s.looks.map((l) => ({
    id: l.id,
    name: l.name,
    values: Object.fromEntries(
      PARAMS.map((p): [string, Stored] => {
        const v = l.values[p.key];
        return [p.key, p.type === "enum" ? p.values[v] : p.type === "bool" ? v === 1 : v];
      }),
    ),
  }));
  return JSON.stringify({ format: FORMAT, looks, selected: s.selected, what: s.what });
}

// A stored value as a parameter value, or null when it is not one (unknown enum names included).
function value(key: string, v: unknown): number | null {
  const p = PARAMS.find((q) => q.key === key);
  if (!p) return null;
  if (p.type === "enum") return typeof v === "string" && p.values.includes(v) ? p.values.indexOf(v) : null;
  if (p.type === "bool") return typeof v === "boolean" ? Number(v) : null;
  return Number.isInteger(v) && (v as number) >= p.min && (v as number) <= p.max ? (v as number) : null;
}

// The stored set, null when there is none or it is not a set of looks in this format (checked
// field by field; unknown parameters dropped, missing or bad ones at their defaults). Looks beyond
// LOOKS_MAX are left out and counted.
export function restore(text: string | null): Restored | null {
  if (!text) return null;
  let data: unknown;
  try {
    data = JSON.parse(text);
  } catch (e) {
    if (e instanceof SyntaxError) return null;
    throw e;
  }
  const d = data as { format?: unknown; looks?: unknown; selected?: unknown; what?: unknown };
  if (d?.format !== FORMAT || !Array.isArray(d.looks) || d.looks.length === 0) return null;
  const looks: Look[] = [];
  for (const l of d.looks.slice(0, LOOKS_MAX) as { id?: unknown; name?: unknown; values?: Record<string, unknown> }[]) {
    if (typeof l?.id !== "string" || typeof l.name !== "string" || typeof l.values !== "object" || !l.values) return null;
    const values = defaultValues();
    for (const [k, v] of Object.entries(l.values)) {
      const x = value(k, v);
      if (x !== null) values[k] = x;
    }
    looks.push({ id: l.id, name: l.name, values });
  }
  const sel = Number.isInteger(d.selected) ? (d.selected as number) : 0;
  const what = typeof d.what === "string" ? d.what : undefined;
  return { looks, selected: Math.min(Math.max(sel, 0), looks.length - 1), what, dropped: d.looks.length - looks.length };
}

export function load(key: string): Restored | null {
  try {
    return restore(localStorage.getItem(key));
  } catch (e) {
    if (e instanceof DOMException) return null; // storage blocked
    throw e;
  }
}

// Saves `s` under `key`, or removes the key for null.
export function save(key: string, s: Saved | null) {
  try {
    if (s) localStorage.setItem(key, serialize(s));
    else localStorage.removeItem(key);
  } catch (e) {
    if (!(e instanceof DOMException)) throw e; // storage blocked or full: the set lives on in memory
  }
}

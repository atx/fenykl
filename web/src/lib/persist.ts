// The working set (and the one-step undo) in localStorage, so a reload keeps them. The page works
// without storage (private windows, blocked site data): every access is guarded and a failure only
// loses this. Values are stored as the looks file names them: enums by name, bools as booleans.
import { LOOKS_MAX, PARAMS, type Param } from "./gen/schema";
import { type Look, defaultValues, rejectsLook } from "./looks";

export const SET_KEY = "fenykl-looks.set";
export const UNDO_KEY = "fenykl-looks.undo";
const FORMAT = 1;

export interface Saved {
  looks: Look[];
  selected: number;
  what?: string; // the undo slot: what the undo brings back, for its button
}

// A stored set: `dropped` looks beyond LOOKS_MAX were left out (stored by a page with a higher cap),
// and so were the `skipped` looks the camera would skip (an enum name whose unknown code rejects the
// look, as the LKS parser does), by name and key. `looks` is empty when every stored look was skipped.
export interface Restored extends Saved {
  dropped: number;
  skipped: { name: string; key: string }[];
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

const KEYS = new Map(PARAMS.map((p) => [p.key, p]));

// A stored value as a parameter value, or null when it is not one (unknown enum names included).
function value(p: Param, v: unknown): number | null {
  if (p.type === "enum") return typeof v === "string" && p.values.includes(v) ? p.values.indexOf(v) : null;
  if (p.type === "bool") return typeof v === "boolean" ? Number(v) : null;
  return Number.isInteger(v) && (v as number) >= p.min && (v as number) <= p.max ? (v as number) : null;
}

// The stored set, null when there is none or it is not a set of looks in this format (checked
// field by field; unknown parameters dropped, missing or bad ones at their defaults). A look the
// camera would skip is left out, and looks beyond LOOKS_MAX kept ones are left out and counted.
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
  const sel = Number.isInteger(d.selected) ? (d.selected as number) : 0;
  const looks: Look[] = [];
  const skipped: Restored["skipped"] = [];
  let dropped = 0;
  let selected = 0; // kept looks before the stored selection
  for (const [i, l] of (d.looks as { id?: unknown; name?: unknown; values?: Record<string, unknown> }[]).entries()) {
    if (looks.length === LOOKS_MAX) {
      dropped++;
      continue;
    }
    if (typeof l?.id !== "string" || typeof l.name !== "string" || typeof l.values !== "object" || !l.values) return null;
    const values = defaultValues();
    let rejected = "";
    for (const [k, v] of Object.entries(l.values)) {
      const p = KEYS.get(k);
      if (!p) continue;
      const x = value(p, v);
      if (x !== null) values[k] = x;
      else if (rejectsLook(p.unknown)) rejected = k;
    }
    if (rejected) {
      skipped.push({ name: l.name, key: rejected });
      continue;
    }
    if (i < sel) selected++;
    looks.push({ id: l.id, name: l.name, values });
  }
  const what = typeof d.what === "string" ? d.what : undefined;
  return { looks, selected: Math.max(Math.min(selected, looks.length - 1), 0), what, dropped, skipped };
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

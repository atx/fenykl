// The starter library: the looks in lib/library/*.lks, one look per file, bundled into the page.
import { parseLksText } from "./lks/parse";
import { type Look, uniqueId } from "./looks";

// File path to text, in path order.
export const LIBRARY_FILES: Record<string, string> = import.meta.glob("./library/*.lks", {
  query: "?raw",
  import: "default",
  eager: true,
});

export interface LibraryLook {
  about: string; // the file's first comment
  look: Look;
}

// A bundled file the parser does not take cleanly is a bug in the page: fail loudly.
export const LIBRARY: LibraryLook[] = Object.entries(LIBRARY_FILES).flatMap(([file, text]) => {
  const r = parseLksText(text);
  if (r.status !== "ok" || r.diags.length) throw new Error(`${file}: ${r.status} ${r.diags.map((d) => d.code).join(" ")}`);
  const about = /^#\s*(.*)$/m.exec(text)?.[1] ?? "";
  return r.looks.map((look) => ({ about, look }));
});

// The set a new page starts with, and the Defaults button's set: everyday colour, matte, cinematic
// and mono. IR false colour stays in the library only: its six-axis is strong while uncalibrated and
// it fights the camera's R/B swap.
export const DEFAULT_SET_IDS = ["punchy-slide", "golden-hour", "warm-fade", "teal-orange", "hard-mono"] as const;

// A fresh copy of the default set.
export function defaultLookSet(): Look[] {
  const byId = new Map(LIBRARY.map((item) => [item.look.id, item.look]));
  return DEFAULT_SET_IDS.map((id) => {
    const src = byId.get(id);
    if (!src) throw new Error(`default set: no library look ${id}`);
    return { ...src, values: { ...src.values } };
  });
}

// A copy of `look` with an id no look in `looks` has.
export function withFreshId(look: Look, looks: readonly Look[]): Look {
  return { ...look, values: { ...look.values }, id: uniqueId(look.id, new Set(looks.map((l) => l.id))) };
}

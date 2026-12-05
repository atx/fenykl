// Operations on the working set that the store applies: what keeps a set from being written, and
// what a file or share link does to the set. Pure, so they are tested without the page.
import { LOOKS_MAX } from "./gen/schema";
import type { LksResult } from "./lks/parse";
import { defaultLookSet } from "./library";
import { type Look, lookProblems, regenerateId, sameLook } from "./looks";

// Why `looks` cannot be written (export or share), one line per problem; empty when it can.
export function blockers(looks: readonly Look[]): string[] {
  const lines = looks.flatMap((l, i) => lookProblems(looks, i).map((p) => `${l.name || l.id || `look ${i + 1}`}: ${p}`));
  if (looks.length > LOOKS_MAX) lines.push(`${looks.length} looks: the camera reads at most ${LOOKS_MAX}`);
  return lines;
}

// The set a new page starts with, untouched: nothing to lose when it is replaced.
export function isStarterSet(looks: readonly Look[]): boolean {
  const starter = defaultLookSet();
  return looks.length === starter.length && looks.every((l, i) => sameLook(l, starter[i]));
}

// What loading parsed looks does to the set.
export type LoadPlan =
  | { kind: "reject"; why: string } // nothing to load
  | { kind: "append"; looks: Look[]; selected: number; renamed: string } // renamed: the old id, or ""
  | { kind: "full" } // one look, but the set has no room
  | { kind: "replace"; looks: Look[]; ask: boolean }; // ask: the current set has work in it

// A file replaces the set; a link with one look is added to the set (with a new id if its id is
// taken), a link with more replaces it, after asking unless the set is the untouched starter.
export function planLoad(current: readonly Look[], r: LksResult, from: "file" | "link"): LoadPlan {
  if (r.status !== "ok") return { kind: "reject", why: `rejected (${r.status})` };
  if (r.looks.length === 0) return { kind: "reject", why: "holds no looks" };
  if (from === "file") return { kind: "replace", looks: r.looks, ask: false };
  if (r.looks.length > 1) return { kind: "replace", looks: r.looks, ask: !isStarterSet(current) };
  if (current.length >= LOOKS_MAX) return { kind: "full" };
  const looks = [...current, { ...r.looks[0] }];
  const last = looks.length - 1;
  const clash = current.some((l) => l.id === looks[last].id);
  const renamed = clash ? looks[last].id : "";
  if (clash) looks[last].id = regenerateId(looks, last);
  return { kind: "append", looks, selected: last, renamed };
}

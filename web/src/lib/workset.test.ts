import { describe, expect, it } from "vitest";
import { LOOKS_MAX } from "./gen/schema";
import type { LksResult } from "./lks/parse";
import { defaultLookSet } from "./library";
import { type Look, newLook } from "./looks";
import { blockers, isStarterSet, planLoad } from "./workset";

function set(n: number): Look[] {
  const looks: Look[] = [];
  for (let i = 0; i < n; i++) looks.push(newLook(looks));
  return looks;
}

const ok = (looks: Look[]): LksResult => ({ status: "ok", looks, diags: [] });

function look(id: string, name: string): Look {
  const l = newLook([]);
  return { ...l, id, name };
}

describe("blockers", () => {
  it("lists every look the camera would reject, and the cap", () => {
    const looks = set(2);
    looks[1].name = " lead";
    expect(blockers(looks)).toEqual([" lead: name: no spaces at the start or end"]);
    expect(blockers(set(LOOKS_MAX))).toEqual([]);
    expect(blockers([...set(LOOKS_MAX), look("extra", "Extra")]).at(-1)).toMatch(new RegExp(`at most ${LOOKS_MAX}`));
  });
});

describe("planLoad", () => {
  it("refuses rejected and empty files", () => {
    expect(planLoad(set(2), { status: "no-end", looks: [], diags: [] }, "file")).toEqual({ kind: "reject", why: "rejected (no-end)" });
    expect(planLoad(set(2), ok([]), "link").kind).toBe("reject");
  });

  it("replaces the set with a file, without asking", () => {
    expect(planLoad(set(3), ok([look("a", "A")]), "file")).toEqual({ kind: "replace", looks: [look("a", "A")], ask: false });
  });

  it("adds a one-look link to the set, with a new id when its id is taken", () => {
    const current = [look("portra", "Mine"), look("b", "B")];
    const p = planLoad(current, ok([look("portra", "Portra 400")]), "link");
    expect(p.kind).toBe("append");
    if (p.kind !== "append") return;
    expect(p.looks.map((l) => l.id)).toEqual(["portra", "b", "portra-400"]);
    expect(p.selected).toBe(2);
    expect(p.renamed).toBe("portra");
    expect(current.length).toBe(2);
    const q = planLoad(current, ok([look("fresh", "Fresh")]), "link");
    expect(q.kind === "append" && q.renamed === "" && q.looks[2].id === "fresh").toBe(true);
  });

  it("says so when a one-look link finds the set full", () => {
    expect(planLoad(set(LOOKS_MAX), ok([look("a", "A")]), "link")).toEqual({ kind: "full" });
  });

  it("asks before a set link replaces work, not the untouched starter set", () => {
    const two = [look("a", "A"), look("b", "B")];
    expect(planLoad(set(2), ok(two), "link")).toEqual({ kind: "replace", looks: two, ask: true });
    const starter = defaultLookSet();
    expect(isStarterSet(starter)).toBe(true);
    expect(planLoad(starter, ok(two), "link")).toEqual({ kind: "replace", looks: two, ask: false });
    const one = planLoad(starter, ok([look("a", "A")]), "link");
    expect(one.kind === "append" && one.looks.length === starter.length + 1).toBe(true);
  });

  it("sees any change to the starter set as work", () => {
    const edited = defaultLookSet();
    edited[2].values["tone.shadows"] += 1;
    const renamed = defaultLookSet();
    renamed[0].name = "Mine";
    const moved = defaultLookSet().reverse();
    for (const looks of [edited, renamed, moved, defaultLookSet().slice(1), set(1)]) expect(isStarterSet(looks)).toBe(false);
  });
});

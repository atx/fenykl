import { describe, expect, it } from "vitest";
import { ID_MAX, LOOKS_MAX, NAME_MAX, PARAMS } from "./gen/schema";
import { ICON_GLYPHS } from "./icons";
import { type Look, isValidId, lookProblems, moveItem, nameProblem, newLook, regenerateId, slugify, uniqueId, uniqueName } from "./looks";

describe("moveItem", () => {
  const items = ["a", "b", "c", "d", "e"];

  it("keeps the selected item selected wherever it ends up", () => {
    for (let from = 0; from < items.length; from++) {
      for (let to = 0; to < items.length; to++) {
        for (let sel = 0; sel < items.length; sel++) {
          const r = moveItem(items, from, to, sel);
          expect(r.items[r.selected]).toBe(items[sel]);
          expect(r.items[to]).toBe(items[from]);
          expect([...r.items].sort()).toEqual(items);
        }
      }
    }
  });
});

describe("ids", () => {
  it("slugs names into valid ids", () => {
    for (const name of ["Portra 400", "  Tri-X!! ", "????", "A very long look name indeed"]) {
      expect(isValidId(slugify(name))).toBe(true);
    }
    expect(slugify("Portra 400")).toBe("portra-400");
  });

  it("makes unique ids that stay within the length limit", () => {
    const long = "x".repeat(ID_MAX);
    const taken = new Set<string>([long]);
    for (let i = 0; i < 12; i++) {
      const id = uniqueId(long, taken);
      expect(isValidId(id)).toBe(true);
      expect(taken.has(id)).toBe(false);
      taken.add(id);
    }
  });

  it("fills a file up to the look limit with distinct ids and names", () => {
    const looks: Look[] = [];
    while (looks.length < LOOKS_MAX) looks.push(newLook(looks));
    expect(new Set(looks.map((l) => l.id)).size).toBe(LOOKS_MAX);
    expect(looks.every((l) => isValidId(l.id) && nameProblem(l.name) === "")).toBe(true);
    expect(() => newLook(looks)).toThrow();
  });
});

describe("names", () => {
  it("rejects what the camera cannot show", () => {
    expect(nameProblem("Portra 400")).toBe("");
    expect(nameProblem("")).not.toBe("");
    expect(nameProblem("Café")).not.toBe("");
    expect(nameProblem("@A095@Natural")).not.toBe("");
    expect(nameProblem(" Portra")).not.toBe("");
    expect(nameProblem("x".repeat(NAME_MAX + 1))).not.toBe("");
  });
});

describe("uniqueName", () => {
  it("numbers taken names and cuts them to stay within the limit", () => {
    expect(uniqueName("A copy", new Set(["A"]))).toBe("A copy");
    expect(uniqueName("A copy", new Set(["A copy", "A copy 2"]))).toBe("A copy 3");
    const long = "x".repeat(NAME_MAX);
    const taken = new Set([long]);
    for (let i = 0; i < 12; i++) {
      const name = uniqueName(`${long} copy`, taken);
      expect(name.length).toBeLessThanOrEqual(NAME_MAX);
      expect(taken.has(name)).toBe(false);
      taken.add(name);
    }
  });
});

describe("icons", () => {
  it("has a glyph for every icon value in the schema", () => {
    const icon = PARAMS.find((p) => p.key === "icon");
    expect(icon?.values.length).toBeGreaterThan(0);
    for (const v of icon?.values ?? []) expect(ICON_GLYPHS[v], v).toBeDefined();
  });
});

describe("regenerateId", () => {
  it("makes the id from the name, unique among the other looks", () => {
    const a = newLook([]);
    const b = newLook([a]);
    a.name = "Portra 400";
    b.name = "Portra 400";
    a.id = regenerateId([a, b], 0);
    b.id = regenerateId([a, b], 1);
    expect(a.id).toBe("portra-400");
    expect(b.id).toBe("portra-400-2");
    expect(regenerateId([a, b], 0)).toBe("portra-400");
    expect(lookProblems([a, b], 0)).toEqual([]);
  });
});

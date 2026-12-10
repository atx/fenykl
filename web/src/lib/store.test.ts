// The store's flows with the browser globals it touches stubbed (storage, location, history).
// Effects (the saving to storage) do not run outside a browser; persist.test.ts covers the format.
import { beforeEach, describe, expect, it, vi } from "vitest";
import { FILE_MAX, LOOKS_MAX } from "./gen/schema";
import { DEFAULT_SET_IDS } from "./library";
import type { LksResult } from "./lks/parse";
import { shareFragment } from "./lks/share";
import { writeLks } from "./lks/write";
import { type Look, newLook } from "./looks";
import { SET_KEY, UNDO_KEY } from "./persist";
import { isStarterSet } from "./workset";

const storage = new Map<string, string>();
const loc = { hash: "", pathname: "/looks/", search: "", origin: "https://example.test" };
vi.stubGlobal("localStorage", {
  getItem: (k: string) => storage.get(k) ?? null,
  setItem: (k: string, v: string) => storage.set(k, v),
  removeItem: (k: string) => storage.delete(k),
});
vi.stubGlobal("location", loc);
vi.stubGlobal("history", { replaceState: () => (loc.hash = "") });

const { store } = await import("./store.svelte");
const initial: Look[] = JSON.parse(JSON.stringify(store.looks));

const look = (id: string, name: string): Look => ({ ...newLook([]), id, name });
const ok = (looks: Look[]): LksResult => ({ status: "ok", looks, diags: [] });

beforeEach(() => {
  store.looks = [look("a", "A"), look("b", "B")];
  store.selected = 0;
  store.undo = null;
  store.pending = null;
  store.report = null;
  store.previewLook = null;
  store.clearEditHistory();
});

// A fresh store, constructed from the stored set and undo slot given.
async function storeFrom(set: unknown, undo: unknown) {
  storage.set(SET_KEY, JSON.stringify(set));
  storage.set(UNDO_KEY, JSON.stringify(undo));
  vi.resetModules();
  const fresh = (await import("./store.svelte")).store;
  storage.clear();
  return fresh;
}

describe("restoring the stored set", () => {
  const hdr = { id: "h", name: "HDR", values: { mode: "hdr" } };

  it("leaves out a look of an unknown mode and says so", async () => {
    const fresh = await storeFrom({ format: 1, looks: [{ id: "a", name: "A", values: {} }, hdr], selected: 1 }, null);
    expect(fresh.looks.map((l) => l.id)).toEqual(["a"]);
    expect(fresh.selected).toBe(0);
    expect(fresh.notice).toMatch(/“HDR” \(unknown mode\)/);
  });

  it("names both a skipped look and the looks beyond LOOKS_MAX in one notice", async () => {
    const looks = Array.from({ length: LOOKS_MAX + 1 }, (_, i) => ({ id: `l${i}`, name: `L${i}`, values: {} }));
    const fresh = await storeFrom({ format: 1, looks: [hdr, ...looks], selected: 0 }, null);
    expect(fresh.looks.length).toBe(LOOKS_MAX);
    expect(fresh.notice).toMatch(/“HDR” \(unknown mode\).*1 more did not fit/);
  });

  it("starts with the default set when no stored look is left, and drops such an undo slot", async () => {
    const fresh = await storeFrom({ format: 1, looks: [hdr], selected: 0 }, { format: 1, looks: [hdr], selected: 0 });
    expect(isStarterSet(fresh.looks)).toBe(true);
    expect(fresh.undo).toBeNull();
    expect(fresh.notice).toMatch(/“HDR” \(unknown mode\)/);
  });
});

describe("store", () => {
  it("starts a fresh page with the untouched default set", () => {
    expect(initial.map((l) => l.id)).toEqual([...DEFAULT_SET_IDS]);
    expect(isStarterSet(initial)).toBe(true);
  });

  it("adds a one-look link and selects it", () => {
    store.load(ok([look("a", "Again")]), "link", "the link");
    expect(store.looks.map((l) => l.id)).toEqual(["a", "b", "again"]);
    expect(store.selected).toBe(2);
    expect(store.undo).toBeNull();
  });

  it("asks before a set link replaces the set, and undoes it once", () => {
    const theirs = [look("x", "X"), look("y", "Y"), look("z", "Z")];
    store.load(ok(theirs), "link", "the link");
    expect(store.pending?.looks.length).toBe(3);
    expect(store.modal).toBe(true);
    store.answer(false);
    expect(store.looks.map((l) => l.id)).toEqual(["a", "b"]);
    store.load(ok(theirs), "link", "the link");
    store.answer(true);
    expect(store.looks.map((l) => l.id)).toEqual(["x", "y", "z"]);
    store.undoLast();
    expect(store.looks.map((l) => l.id)).toEqual(["a", "b"]);
    expect(store.undo).toBeNull();
  });

  it("deletes the selected look with an undo, never the last one", () => {
    store.selected = 1;
    store.remove();
    expect(store.looks.map((l) => l.id)).toEqual(["a"]);
    store.remove();
    expect(store.looks.length).toBe(1);
    store.undoLast();
    expect(store.looks.map((l) => l.id)).toEqual(["a", "b"]);
  });

  it("gates export on the looks' problems", () => {
    store.looks[1].name = "";
    store.export();
    expect(store.report?.title).toMatch(/before exporting/);
    expect(store.report?.lines[0]).toMatch(/name/);
  });

  it("loads a link from the fragment, clears it, and lets only the latest of two loads win", async () => {
    const one = await shareFragment(writeLks([look("one", "One")]));
    const two = await shareFragment(writeLks([look("two", "Two")]));
    loc.hash = one;
    const first = store.openFragment();
    loc.hash = two;
    const second = store.openFragment();
    await Promise.all([first, second]);
    expect(store.looks.map((l) => l.id)).toEqual(["a", "b", "two"]);
    expect(loc.hash).toBe("");
  });

  it("keeps the fragment of a damaged link and reports it", async () => {
    loc.hash = "#lks=!!";
    await store.openFragment();
    expect(store.report?.title).toMatch(/cannot be read/);
    expect(loc.hash).toBe("#lks=!!");
    expect(store.looks.length).toBe(2);
  });

  it("reports an import file the browser cannot read instead of waiting on it", async () => {
    const file = { name: "gone.cube", size: 10, arrayBuffer: () => Promise.reject(new DOMException("gone", "NotReadableError")) };
    await store.importFile(file as unknown as File);
    expect(store.importing?.error).toMatch(/could not be read: gone/);
    store.closeImport();
  });

  it("records parameter edits, coalesces drags, and supports undo/redo and reset", () => {
    store.setParam("tone.contrast", 3);
    expect(store.current.values["tone.contrast"]).toBe(3);
    expect(store.canUndoEdit).toBe(true);

    store.beginEdit();
    store.setParam("colour.warmth", 4);
    store.setParam("colour.warmth", 7);
    store.commitEdit();
    expect(store.current.values["colour.warmth"]).toBe(7);

    store.undoEdit();
    expect(store.current.values["colour.warmth"]).toBe(0);
    expect(store.current.values["tone.contrast"]).toBe(3);
    expect(store.canRedoEdit).toBe(true);

    store.redoEdit();
    expect(store.current.values["colour.warmth"]).toBe(7);

    store.resetEffect("colour");
    expect(store.current.values["colour.warmth"]).toBe(0);
    expect(store.current.values["tone.contrast"]).toBe(3);

    store.resetLook();
    expect(store.current.values["tone.contrast"]).toBe(0);
  });

  it("duplicates a look with a fresh id and copies its values", () => {
    store.setParam("tone.shadows", 4);
    store.duplicate(0);
    expect(store.looks.length).toBe(3);
    expect(store.selected).toBe(1);
    expect(store.current.id).not.toBe("a");
    expect(store.current.values["tone.shadows"]).toBe(4);
    store.setParam("tone.shadows", -2);
    expect(store.looks[0].values["tone.shadows"]).toBe(4);
  });

  it("asks before Defaults replaces the set, and undoes it once", () => {
    store.loadDefaults();
    expect(store.pending?.looks.map((l) => l.id)).toEqual([...DEFAULT_SET_IDS]);
    expect(store.looks.map((l) => l.id)).toEqual(["a", "b"]);
    store.answer(true);
    expect(store.looks.map((l) => l.id)).toEqual([...DEFAULT_SET_IDS]);
    expect(store.undo?.looks.map((l) => l.id)).toEqual(["a", "b"]);
    store.loadDefaults();
    expect(store.pending).toBeNull();
    store.undoLast();
    expect(store.looks.map((l) => l.id)).toEqual(["a", "b"]);
  });

  it("drops the edit history when the set is replaced", () => {
    store.setParam("tone.contrast", 3);
    const loaded = look("a", "A from card");
    loaded.values["tone.contrast"] = -4;
    store.load(ok([loaded]), "file", "FENYKL.LKS");
    expect(store.canUndoEdit).toBe(false);
    store.undoEdit();
    expect(store.looks[0].values["tone.contrast"]).toBe(-4);
  });

  it("drops the history of a deleted look before a new look reuses its id", () => {
    store.selected = 1;
    store.setParam("tone.contrast", 3);
    store.remove();
    const newB = look("b", "New B");
    newB.values["tone.contrast"] = -4;
    store.load(ok([newB]), "link", "the link");
    store.undoEdit();
    expect(store.looks.find((l) => l.name === "New B")?.values["tone.contrast"]).toBe(-4);
  });

  it("closes an open edit when the selection changes", () => {
    store.beginEdit();
    store.setParam("tone.contrast", 2);
    store.select(1);
    store.setParam("tone.contrast", 4);
    store.commitEdit();
    store.undoEdit();
    expect([store.looks[0].values["tone.contrast"], store.looks[1].values["tone.contrast"]]).toEqual([2, 0]);
    store.undoEdit();
    expect(store.looks[0].values["tone.contrast"]).toBe(0);
  });

  it("keeps the history of a look whose id is regenerated", () => {
    store.setParam("tone.contrast", 3);
    store.current.name = "Renamed";
    store.regenerateId();
    store.undoEdit();
    expect(store.current.values["tone.contrast"]).toBe(0);
  });

  it("gives every duplicate a distinct name within the limit, and says when the set is full", () => {
    store.looks = [look("x", "Portra 400!!")];
    store.selected = 0;
    store.duplicate(0);
    store.duplicate(0);
    expect(store.looks.map((l) => l.name)).toEqual(["Portra 400!!", "Portra 400 3", "Portra 400 2"]);
    expect(store.problems.flat()).toEqual([]);
    store.looks = Array.from({ length: LOOKS_MAX }, (_, i) => look(`l${i}`, `L${i}`));
    store.duplicate(0);
    expect(store.looks.length).toBe(LOOKS_MAX);
    expect(store.notice).toMatch(/slots are used/);
  });

  it("rejects an over-long file from its first FILE_MAX + 1 bytes, without reading the rest", async () => {
    const text = writeLks([look("x", "X")]);
    const file = new File([text, "#".repeat(4 * FILE_MAX)], "big.lks");
    const whole = vi.spyOn(file, "arrayBuffer");
    await store.openFile(file);
    expect(whole).not.toHaveBeenCalled();
    expect(store.report?.title).toMatch(/nothing loaded/);
    expect(store.report?.lines.join()).toMatch(/too-big/);
    expect(store.looks.map((l) => l.id)).toEqual(["a", "b"]);
  });

  it("reports a file the browser cannot read", async () => {
    const gone = new DOMException("the file is gone", "NotReadableError");
    const file = { name: "gone.lks", slice: () => new Blob(), size: 10 } as unknown as File;
    vi.spyOn(Blob.prototype, "arrayBuffer").mockRejectedValueOnce(gone);
    await store.openFile(file);
    expect(store.report).toEqual({ title: "gone.lks could not be read", lines: ["the file is gone"] });
  });
});

// Server-side render smoke test for the full App component tree across neutral, monochrome,
// extreme colour-mix, and every starter library look.
import { render } from "svelte/server";
import { beforeEach, describe, expect, it, vi } from "vitest";
import { GROUPS, PARAMS } from "./lib/gen/schema";
import { LIBRARY } from "./lib/library";
import { defaultValues } from "./lib/looks";

vi.stubGlobal("localStorage", {
  getItem: () => null,
  setItem: () => {},
  removeItem: () => {},
});
vi.stubGlobal("location", { hash: "", pathname: "/", search: "", origin: "https://example.test" });
vi.stubGlobal("history", { replaceState: () => {} });

const { store } = await import("./lib/store.svelte");
const { default: App } = await import("./App.svelte");
const { default: MixMatrix } = await import("./components/MixMatrix.svelte");
const { default: Plane2D } = await import("./components/Plane2D.svelte");
const { default: HueWheel } = await import("./components/HueWheel.svelte");

beforeEach(() => {
  store.looks = [{ id: "look-1", name: "Look 1", values: defaultValues() }];
  store.selected = 0;
  store.report = null;
  store.share = null;
  store.pending = null;
  store.importing = null;
  store.libraryOpen = false;
  store.previewLook = null;
});

describe("App render smoke", () => {
  it("renders the full workspace on a neutral look without throwing", () => {
    const { body } = render(App);
    expect(body).toContain("fenykl looks");
    expect(body).toContain("Tone");
    expect(body).toContain("Colour");
    expect(body).toContain("Six-axis");
    expect(body).not.toContain('aria-label="Mode"');
  });

  it("renders cleanly with Monochrome, extreme colour mix, and every library look", () => {
    const extreme = defaultValues();
    extreme["colour.mono"] = 1;
    extreme["colour.mix.r.g"] = 50;
    extreme["colour.mix.r.b"] = 50;
    extreme["colour.mix.g.r"] = -50;
    extreme["colour.mix.g.b"] = -50;
    store.looks = [{ id: "extreme", name: "Extreme", values: extreme }, ...LIBRARY.map((l) => l.look)];
    for (let i = 0; i < store.looks.length; i++) {
      store.selected = i;
      const { body } = render(App);
      expect(body).toContain(store.looks[i].name.replace(/&/g, "&amp;"));
    }
  });

  it("renders Library and Share dialogs without throwing", () => {
    store.libraryOpen = true;
    const lib = render(App).body;
    const modal = lib.slice(lib.indexOf("Starter Library"));
    expect(modal).toContain("Blank Look");
    expect(modal).not.toContain(">Preview<");
    store.libraryOpen = false;
    store.openShare();
    expect(render(App).body).toContain("Share looks");
    store.closeShare();
  });

  it("renders Plane2D, MixMatrix, and HueWheel instruments cleanly", () => {
    const byKey = new Map(PARAMS.map((p) => [p.key, p]));
    const vals = { ...defaultValues(), "colour.mix.r.b": 50, "colour.mix.g.b": -35, "colour.warmth": 3 };
    const wb = GROUPS.find((g) => g.kind === "plane2d")!;
    const mix = GROUPS.find((g) => g.kind === "matrix3x3")!;
    const wheel = GROUPS.find((g) => g.kind === "hue_wheel")!;
    expect(render(Plane2D, { props: { group: wb, params: wb.params.map((k) => byKey.get(k)!), values: vals } }).body).toContain("A3");
    expect(render(MixMatrix, { props: { group: mix, params: mix.params.map((k) => byKey.get(k)!), values: vals } }).body).toContain("+50%");
    expect(render(HueWheel, { props: { group: wheel, params: wheel.params.map((k) => byKey.get(k)!), values: vals } }).body).toContain("Red");
  });
});

import { describe, expect, it } from "vitest";
import { LOOKS_MAX } from "./gen/schema";
import { newLook } from "./looks";
import { restore, serialize } from "./persist";

describe("stored set", () => {
  it("round-trips, with enums by name and bools as booleans", () => {
    const look = newLook([]);
    look.values["tone.shadows"] = 3;
    look.values.icon = 3;
    look.values["colour.mono"] = 1;
    const text = serialize({ looks: [look], selected: 0, what: "x" });
    const data = JSON.parse(text);
    expect(data.format).toBe(1);
    expect(data.looks[0].values.icon).toBe("portrait");
    expect(data.looks[0].values["colour.mono"]).toBe(true);
    expect(restore(text)).toEqual({ looks: [look], selected: 0, what: "x", dropped: 0, skipped: [] });
  });

  it("repairs what it can", () => {
    const look = newLook([]);
    look.values["tone.shadows"] = 3;
    const values = { "tone.shadows": 3, "tone.whites": 99, icon: "no-such-icon", "colour.mono": 1, gone: 1 };
    const r = restore(JSON.stringify({ format: 1, looks: [{ id: look.id, name: look.name, values }], selected: 7 }));
    expect(r?.selected).toBe(0);
    expect(r?.looks).toEqual([look]);
  });

  it("keeps the first LOOKS_MAX looks of a longer stored set and counts the rest", () => {
    const looks = Array.from({ length: LOOKS_MAX + 2 }, (_, i) => ({ id: `l${i}`, name: `L${i}`, values: {} }));
    const r = restore(JSON.stringify({ format: 1, looks, selected: LOOKS_MAX + 1 }));
    expect(r?.looks.map((l) => l.id)).toEqual(looks.slice(0, LOOKS_MAX).map((l) => l.id));
    expect(r?.dropped).toBe(2);
    expect(r?.selected).toBe(LOOKS_MAX - 1);
  });

  it("leaves out a look of an unknown mode, as the camera skips it", () => {
    const looks = [
      { id: "a", name: "A", values: { "tone.shadows": 2 } },
      { id: "b", name: "B", values: { mode: "hdr" } },
      { id: "c", name: "C", values: { mode: "normal", icon: "no-such-icon" } },
      { id: "d", name: "D", values: {} },
    ];
    const r = restore(JSON.stringify({ format: 1, looks, selected: 2 }));
    expect(r?.looks.map((l) => l.id)).toEqual(["a", "c", "d"]);
    expect(r?.looks[0].values["tone.shadows"]).toBe(2);
    expect(r?.selected).toBe(1);
    expect(r?.skipped).toEqual([{ name: "B", key: "mode" }]);
    expect(r?.dropped).toBe(0);
  });

  it("counts only kept looks against LOOKS_MAX, and keeps none when every look is skipped", () => {
    const looks = Array.from({ length: LOOKS_MAX + 1 }, (_, i) => ({ id: `l${i}`, name: `L${i}`, values: i === 0 ? { mode: "hdr" } : {} }));
    const r = restore(JSON.stringify({ format: 1, looks, selected: 0 }));
    expect(r?.looks.map((l) => l.id)).toEqual(looks.slice(1).map((l) => l.id));
    expect(r?.dropped).toBe(0);
    const none = restore(JSON.stringify({ format: 1, looks: [looks[0]], selected: 0 }));
    expect(none).toEqual({ looks: [], selected: 0, what: undefined, dropped: 0, skipped: [{ name: "L0", key: "mode" }] });
  });

  it("ignores what is not a set of looks in this format", () => {
    const ok = { id: "a", name: "A", values: {} };
    for (const text of [null, "", "{", "[]", '{"format":1,"looks":[]}', '{"format":1,"looks":[{"id":1}]}', JSON.stringify({ looks: [ok] }), JSON.stringify({ format: 2, looks: [ok] })]) {
      expect(restore(text)).toBeNull();
    }
  });
});

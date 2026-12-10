import { describe, expect, it } from "vitest";
import { defaultValues } from "../looks";
import { lookParams } from "./look";
import { stockLook } from "./stages";
import { wbFineGains } from "./stock";

const look = (values: Record<string, number>) => ({ id: "t", name: "T", values: { ...defaultValues(), ...values } });

function plain(p: ReturnType<typeof stockLook>) {
  return { ...p, matrix: Array.from(p.matrix), sixA1: Array.from(p.sixA1), sixD0: Array.from(p.sixD0), tone: Array.from(p.tone) };
}

describe("lookParams", () => {
  it("gives the stock look for an all-default look, so both sides match", () => {
    expect(plain(lookParams(look({})))).toEqual(plain(stockLook()));
  });

  it("routes warmth to the WB fine-tune and mono to zero Cb/Cr gains", () => {
    const p = lookParams(look({ "colour.warmth": 5, "colour.mono": 1 }));
    expect(p.wbFine.ab).toBe(5);
    expect(p.cbcr).toEqual([0, 0]);
    expect(plain(p).tone).toEqual(plain(stockLook()).tone);
  });

  it("turns warmth toward amber into more R and less B with G held, and back toward blue", () => {
    expect(wbFineGains(3, 0).map((x) => x.toFixed(2))).toEqual(["1.06", "1.00", "0.94"]);
    expect(wbFineGains(-3, 0).map((x) => x.toFixed(2))).toEqual(["0.94", "1.00", "1.06"]);
  });

  it("turns tint toward magenta into R and B gains with G held, as the camera does", () => {
    const p = lookParams(look({ "colour.tint": 3 }));
    expect(p.wbFine.gm).toBe(-3);
    const [r, g, b] = wbFineGains(p.wbFine.ab, p.wbFine.gm);
    expect([r, g, b].map((x) => x.toFixed(2))).toEqual(["1.06", "1.00", "1.06"]);
  });
});

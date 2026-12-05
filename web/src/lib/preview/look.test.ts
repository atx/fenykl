import { describe, expect, it } from "vitest";
import { defaultValues } from "../looks";
import { lookParams } from "./look";
import { stockLook } from "./stages";

const look = (values: Record<string, number>) => ({ id: "t", name: "T", values: { ...defaultValues(), ...values } });

function plain(p: ReturnType<typeof stockLook>) {
  return { ...p, matrix: Array.from(p.matrix), sixA1: Array.from(p.sixA1), sixD0: Array.from(p.sixD0), tone: Array.from(p.tone) };
}

describe("lookParams", () => {
  it("gives the stock look for an all-default look, so both sides match", () => {
    expect(plain(lookParams(look({})))).toEqual(plain(stockLook()));
  });

  it("routes warmth to the WB fine-tune and mono to zero Cb/Cr gains", () => {
    const p = lookParams(look({ "colour.warmth": 10, "colour.mono": 1 }));
    expect(p.wbFine.ab).toBe(7);
    expect(p.cbcr).toEqual([0, 0]);
    expect(plain(p).tone).toEqual(plain(stockLook()).tone);
  });
});

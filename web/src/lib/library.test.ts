import { describe, expect, it } from "vitest";
import { cbcrTable, mixMatrix, sixaxis, toneCompose, toneMap, wb } from "./compile/compile";
import { LIBRARY, LIBRARY_FILES } from "./library";
import { parseLksText } from "./lks/parse";
import { writeLks } from "./lks/write";
import { lookProblems } from "./looks";
import { STOCK_CBCR_TABLE, STOCK_SIX_A1, STOCK_SIX_D0, STOCK_TONE } from "./preview/stock";

describe("starter library", () => {
  it("holds 6 to 10 looks, one per file", () => {
    expect(Object.keys(LIBRARY_FILES).length).toBe(LIBRARY.length);
    expect(LIBRARY.length).toBeGreaterThanOrEqual(6);
    expect(LIBRARY.length).toBeLessThanOrEqual(10);
  });

  for (const [file, text] of Object.entries(LIBRARY_FILES)) {
    it(`${file} parses cleanly, is writable and compiles`, () => {
      const r = parseLksText(text);
      expect(r.status).toBe("ok");
      expect(r.diags).toEqual([]);
      expect(r.looks.length).toBe(1);
      expect(lookProblems(r.looks, 0)).toEqual([]);
      expect(parseLksText(writeLks(r.looks)).looks).toEqual(r.looks);
      const v = r.looks[0].values;
      toneCompose(toneMap(v), Array.from(STOCK_TONE));
      mixMatrix(v);
      cbcrTable(v, STOCK_CBCR_TABLE);
      wb(v, 0, 0);
      sixaxis(v, STOCK_SIX_A1, STOCK_SIX_D0);
    });
  }

  it("has unique ids and names", () => {
    expect(new Set(LIBRARY.map((l) => l.look.id)).size).toBe(LIBRARY.length);
    expect(new Set(LIBRARY.map((l) => l.look.name)).size).toBe(LIBRARY.length);
  });
});

import { describe, expect, it } from "vitest";
import { CUBE_3D_MAX, CUBE_BYTES_MAX, CubeError, applyCube, parseCube } from "./cube";

const enc = (s: string) => new TextEncoder().encode(s);
const parse = (s: string) => parseCube(enc(s));

// A size-2 identity table, red fastest.
const ID2 = ["0 0 0", "1 0 0", "0 1 0", "1 1 0", "0 0 1", "1 0 1", "0 1 1", "1 1 1"].join("\n");

describe(".cube parser", () => {
  it("reads the title and skips comments, BOM and CRLF, with red varying fastest", () => {
    const c = parse(`﻿# made by hand\r\nTITLE "Test LUT"\r\nLUT_3D_SIZE 2\r\n\r\n${ID2.replace(/\n/g, "\r\n")}\r\n`);
    expect(c.title).toBe("Test LUT");
    expect(applyCube(c, [1, 0, 0])).toEqual([1, 0, 0]);
    expect(applyCube(c, [0, 0, 1])).toEqual([0, 0, 1]);
    expect(applyCube(c, [0.25, 0.5, 0.75]).map((x) => +x.toFixed(6))).toEqual([0.25, 0.5, 0.75]);
  });

  it("maps the domain onto the table", () => {
    const c = parse(`LUT_3D_SIZE 2\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 2 2 2\n${ID2}`);
    expect(applyCube(c, [1, 2, 0])).toEqual([0.5, 1, 0]);
  });

  it("applies a 1D shaper before the 3D table", () => {
    // The shaper halves every channel and the 3D table is the identity; then a 1D-only file.
    const c = parse(`LUT_1D_SIZE 2\nLUT_3D_SIZE 2\n0 0 0\n0.5 0.5 0.5\n${ID2}`);
    expect(applyCube(c, [1, 0.5, 0])).toEqual([0.5, 0.25, 0]);
    const d = parse("LUT_1D_SIZE 3\n0 0 0\n0.1 0.2 0.3\n1 1 1\n");
    expect(applyCube(d, [0.5, 0.5, 0.25]).map((x) => +x.toFixed(6))).toEqual([0.1, 0.2, 0.15]);
  });

  it("takes the Resolve input range as the domain", () => {
    const c = parse(`LUT_3D_SIZE 2\nLUT_3D_INPUT_RANGE 0 4\n${ID2}`);
    expect(applyCube(c, [2, 4, 0])).toEqual([0.5, 1, 0]);
  });

  const BAD: Record<string, string> = {
    "no size": ID2,
    "too few rows": `LUT_3D_SIZE 2\n${ID2.split("\n").slice(1).join("\n")}`,
    "too many rows": `LUT_3D_SIZE 2\n${ID2}\n0 0 0`,
    "a bad number": `LUT_3D_SIZE 2\n${ID2.replace("1 1 1", "1 1x 1")}`,
    "nan": `LUT_3D_SIZE 2\n${ID2.replace("1 1 1", "1 NaN 1")}`,
    "a value beyond float range": `LUT_3D_SIZE 2\n${ID2.replace("1 1 1", "1 1e999 1")}`,
    "an empty field": `LUT_3D_SIZE 2\n${ID2.replace("1 1 1", "1 1")}`,
    "size 1": "LUT_3D_SIZE 1\n0 0 0",
    "a size over the cap": `LUT_3D_SIZE ${CUBE_3D_MAX + 1}`,
    "a fractional size": "LUT_3D_SIZE 2.5",
    "a keyword inside the table": `LUT_3D_SIZE 2\n0 0 0\nTITLE "x"\n${ID2.split("\n").slice(1).join("\n")}`,
    "an unknown keyword": `LUT_3D_SIZE 2\nLUT_IN_VIDEO_RANGE\n${ID2}`,
    "an overlong line": `LUT_3D_SIZE 2\n${"0 ".repeat(3000)}\n${ID2}`,
    "an empty domain": `LUT_3D_SIZE 2\nDOMAIN_MIN 0 1 0\nDOMAIN_MAX 1 1 1\n${ID2}`,
  };
  for (const [what, text] of Object.entries(BAD)) {
    it(`rejects ${what}`, () => {
      expect(() => parse(text)).toThrow(CubeError);
    });
  }

  it("rejects a file over the size cap before decoding it", () => {
    expect(() => parseCube(new Uint8Array(CUBE_BYTES_MAX + 1))).toThrow(/larger than/);
  });

  it("names the line of a bad row", () => {
    expect(() => parse(`LUT_3D_SIZE 2\n${ID2.replace("1 1 1", "1 one 1")}`)).toThrow(/line 9/);
  });
});

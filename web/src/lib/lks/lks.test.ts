// The parser and writer against the shared vectors in tests/data/looks (the C code's tests read the
// same files): looks, diagnostics, round trips and the canonical bytes.
import { readFileSync, readdirSync } from "node:fs";
import { describe, expect, it } from "vitest";
import { FILE_MAX, LINE_MAX, LOOKS_MAX, PARAMS } from "../gen/schema";
import type { Look } from "../looks";
import { parseLks } from "./parse";
import { writeLks } from "./write";

const DIR = new URL("../../../../tests/data/looks/", import.meta.url);

interface Expected {
  status: string;
  looks: { id: string; name: string; params: Record<string, number | string | boolean> }[];
  diags: { line: number; look: number; code: string }[];
}

// A look as the vectors write it: only non-default parameters, enums by name, bools as booleans.
function asVector(look: Look) {
  const params: Record<string, number | string | boolean> = {};
  for (const p of PARAMS) {
    const v = look.values[p.key];
    if (v === p.default) continue;
    params[p.key] = p.type === "enum" ? p.values[v] : p.type === "bool" ? v === 1 : v;
  }
  return { id: look.id, name: look.name, params };
}

// The text of line `no` as a diagnostic carries it, as tests/test_looks.py states it for the C
// parser: the line trimmed and cut at LINE_MAX, one character per byte; empty for line 0 or past
// the end.
function lineText(bytes: Uint8Array, no: number): string {
  const bom = bytes[0] === 0xef && bytes[1] === 0xbb && bytes[2] === 0xbf;
  const lines = String.fromCharCode(...(bom ? bytes.subarray(3) : bytes)).split("\n");
  if (no === 0 || no > lines.length) return "";
  let s = lines[no - 1];
  if (s.endsWith("\r")) s = s.slice(0, -1);
  return s.replace(/^[ \t]+|[ \t]+$/g, "").slice(0, LINE_MAX);
}

function vectors(): [string, Uint8Array, Expected][] {
  const names = readdirSync(DIR).filter((f) => f.endsWith(".lks")).map((f) => f.slice(0, -4)).sort();
  const out: [string, Uint8Array, Expected][] = names.map((n) => [
    n,
    readFileSync(new URL(`${n}.lks`, DIR)),
    JSON.parse(readFileSync(new URL(`${n}.json`, DIR), "utf8")),
  ]);
  // Too big for a committed vector: a valid file one byte over the limit.
  const body = "fenykl-looks 1\n\nend\n";
  out.push([
    "too_big",
    new TextEncoder().encode(body + "#".repeat(FILE_MAX + 1 - body.length)),
    { status: "too-big", looks: [], diags: [{ line: 0, look: -1, code: "too-big" }] },
  ]);
  return out;
}

const VECTORS = vectors();

describe("parser vectors", () => {
  it("finds the vectors", () => {
    expect(VECTORS.length).toBeGreaterThan(10);
    expect(readdirSync(DIR).filter((f) => f.endsWith(".json")).length).toBe(VECTORS.length - 1);
  });

  it.each(VECTORS)("%s", (name, bytes, want) => {
    const r = parseLks(bytes);
    expect(r.status).toBe(want.status);
    expect(r.looks.map(asVector)).toEqual(want.looks);
    expect(r.diags.map(({ line, look, code }) => ({ line, look, code }))).toEqual(want.diags);
    expect(r.diags.map((d) => d.text)).toEqual(r.diags.map((d) => lineText(bytes, d.line)));
    if (r.status !== "ok") return;
    const canon = writeLks(r.looks);
    const again = parseLks(new TextEncoder().encode(canon));
    expect(again.diags).toEqual([]);
    expect(again.looks).toEqual(r.looks);
    expect(writeLks(again.looks)).toBe(canon);
    if (name.startsWith("canonical")) expect(new TextEncoder().encode(canon)).toEqual(new Uint8Array(bytes));
  });
});

describe("writer", () => {
  const look = (id: string, name: string): Look => ({
    id,
    name,
    values: Object.fromEntries(PARAMS.map((p) => [p.key, p.default])),
  });

  it("refuses looks the parser would not keep", () => {
    expect(() => writeLks([look("ok", " Lead")])).toThrow(/name/);
    expect(() => writeLks([look("ok", "@A095@Lead")])).toThrow(/name/);
    expect(() => writeLks([look("Bad", "Name")])).toThrow(/id/);
    expect(() => writeLks([look("same", "A"), look("same", "B")])).toThrow(/another look/);
    const wide = look("wide", "Wide");
    wide.values["tone.shadows"] = 8;
    expect(() => writeLks([wide])).toThrow(/tone.shadows/);
    const many = Array.from({ length: LOOKS_MAX + 1 }, (_, i) => look(`l${i}`, `L${i}`));
    expect(() => writeLks(many)).toThrow(/at most/);
    expect(writeLks(many.slice(0, LOOKS_MAX))).toMatch(/^fenykl-looks 1\n/);
  });

  it("writes no mode line for a normal look", () => {
    const r = parseLks(new TextEncoder().encode("fenykl-looks 1\n\n[look]\nid=a\nname=A\nmode=normal\n\nend\n"));
    expect(writeLks(r.looks)).not.toContain("mode=");
  });
});

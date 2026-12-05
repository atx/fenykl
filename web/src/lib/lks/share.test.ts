import { describe, expect, it } from "vitest";
import { FILE_MAX } from "../gen/schema";
import { ShareError, isShareFragment, readShareFragment, shareFragment } from "./share";

describe("share links", () => {
  it("round-trips a looks file through the fragment", async () => {
    const text = "fenykl-looks 1\n\n[look]\nid=a\nname=A ~ /+?\ntone.shadows=+3\n\nend\n";
    const hash = await shareFragment(text);
    expect(isShareFragment(hash)).toBe(true);
    expect(hash).toMatch(/^#lks=[A-Za-z0-9_-]+$/);
    expect(new TextDecoder().decode(await readShareFragment(hash))).toBe(text);
  });

  it("cuts an oversized payload just past the file limit", async () => {
    const hash = await shareFragment("#".repeat(4 * FILE_MAX));
    const bytes = await readShareFragment(hash);
    expect(bytes.length).toBeGreaterThan(FILE_MAX);
    expect(bytes.length).toBeLessThan(2 * FILE_MAX);
  });

  it("refuses a payload too long to be a looks file before inflating it", async () => {
    const noise = Uint8Array.from({ length: FILE_MAX + 2048 }, (_, i) => (i * 7919) & 0xff);
    const hash = "#lks=" + btoa(String.fromCharCode(...noise)).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
    await expect(readShareFragment(hash)).rejects.toThrow(/too long/);
  });

  it("reports damaged links", async () => {
    await expect(readShareFragment("#lks=!!")).rejects.toBeInstanceOf(ShareError);
    await expect(readShareFragment("#lks=AAAA")).rejects.toBeInstanceOf(ShareError);
  });
});

// The bundled IBM Plex fonts ship with their licence (OFL); the copies in public/ must stay those
// of the installed packages.
import { readFileSync } from "node:fs";
import { expect, it } from "vitest";

it.each(["sans", "mono"])("keeps the IBM Plex %s licence", (f) => {
  const name = f === "sans" ? "Sans" : "Mono";
  const copy = readFileSync(new URL(`../../public/licenses/IBM-Plex-${name}-OFL.txt`, import.meta.url), "utf8");
  const pkg = readFileSync(new URL(`../../node_modules/@fontsource/ibm-plex-${f}/LICENSE`, import.meta.url), "utf8");
  expect(copy).toBe(pkg);
});

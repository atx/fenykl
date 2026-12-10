// The canonical FENYKL.LKS writer (sdk/docs/looks.md 3), the port of fenykl_looks_write.
import { END, LOOKS_MAX, MAGIC, PARAMS, type Param, VERSION } from "../gen/schema";
import { type Look, lookProblems } from "../looks";

function valueText(p: Param, v: number): string {
  if (p.type === "bool") return v ? "on" : "off";
  if (p.type === "enum") return p.values[v];
  return v > 0 ? `+${v}` : `${v}`;
}

// The canonical text of `looks`. Throws for a look the parser would not keep: check
// lookProblems() first.
export function writeLks(looks: readonly Look[]): string {
  if (looks.length > LOOKS_MAX) throw new Error(`a file holds at most ${LOOKS_MAX} looks`);
  looks.forEach((look, i) => {
    const problems = lookProblems(looks, i);
    if (problems.length) throw new Error(`look ${i + 1} (${look.id}): ${problems.join("; ")}`);
  });
  let s = `${MAGIC} ${VERSION}\n`;
  for (const look of looks) {
    s += `\n[look]\nid=${look.id}\nname=${look.name}\n`;
    for (const p of PARAMS) {
      const v = look.values[p.key];
      if (v !== p.default) s += `${p.key}=${valueText(p, v)}\n`;
    }
  }
  return `${s}\n${END}\n`;
}

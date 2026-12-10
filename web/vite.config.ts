import { execSync } from "node:child_process";
import { svelte } from "@sveltejs/vite-plugin-svelte";
import { defineConfig } from "vitest/config";

// The commit the page was built from: GITHUB_SHA in Actions, else the local checkout.
function buildCommit(): string {
  const sha = process.env.GITHUB_SHA;
  if (sha) return sha.slice(0, 7);
  try {
    return execSync("git rev-parse --short HEAD", { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] }).trim();
  } catch (err) {
    // Not a git checkout (a source archive) or no git: the command fails (an exit status) or does
    // not start (ENOENT).
    const e = err as { status?: unknown; code?: unknown };
    if (typeof e.status !== "number" && e.code !== "ENOENT") throw err;
    return "unknown";
  }
}

export default defineConfig({
  // Relative asset URLs, so the page works under a GitHub Pages project path.
  base: "./",
  plugins: [svelte()],
  define: { __BUILD_COMMIT__: JSON.stringify(buildCommit()) },
  test: { include: ["src/**/*.test.ts"] },
});

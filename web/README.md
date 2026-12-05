# fenykl looks (web editor)

A Svelte 5 + Vite + TypeScript page where photographers edit custom Picture Mode looks for the
E-M10 Mark II and export `FENYKL.LKS` for the SD card. The file format is described in
`sdk/docs/looks.md`.

Status: the look list, the schema-driven editor (with the tone map graph), Open, Export, Share, the
library, Import and the RAW preview work. The bundled `.ORF` sample is an E-PL3 RAW standing in for an
E-M10 II shot; the sample photos and their licences are listed in `public/samples/CREDITS.md`.

Known limits (`sdk/docs/looks.md` 10.2), also stated under the editor:

- The parameter strengths are not calibrated against the camera yet: every step size is a
  placeholder, so the camera can render a setting stronger or weaker than the preview (the six-axis
  step is known to be far too large).
- After a look change, live view on the camera may keep the previous look's Cb/Cr (saturation),
  six-axis, sharpness and WB fine-tune (warmth, tint) until something recomputes it (a menu exit, a
  capture, a mode change). Stills are correct.

- `src/lib/lks/`: the `FENYKL.LKS` parser and canonical writer, ports of `sdk/lib/looks_parse.c`, and
  the share-link codec (the file text, deflated and base64url-encoded, in `#lks=...`).
- `src/lib/library/`: the starter looks, one `.lks` file each, bundled into the page.
- `src/lib/import/`, `src/lib/fit/`: Import of `.cube` LUTs, `.xmp` and `.costyle` presets, fitted
  to the look parameters in a Web Worker (`sdk/docs/looks.md` 9).
- `src/lib/compile/`: the look compiler, a port of `sdk/lib/looks_compile.c` (bit-exact, integer
  maths with the C code's 32-bit bounds asserted).
- Their tests read the shared vectors in `../tests/data/looks/` (parser) and
  `../tests/data/looks/compile/` (compiler) directly, so the C and TS code stay equal.
- The working set (and one undo of a replace or delete) is kept in `localStorage`; the page works
  without it (private windows).
- A new page starts with the default set (`DEFAULT_SET_IDS` in `src/lib/library.ts`). A share link
  with one look adds it to the set (a new id if its id is taken); a link with more replaces the set,
  asking first unless the set is the untouched default set; Defaults asks the same way. Opening a file
  replaces the set; all can be undone once.
- The IBM Plex fonts are bundled from `@fontsource` (OFL; licences in `public/licenses/`): the page
  requests nothing from other sites.

## Develop

Needs Node 24.

```sh
cd web
npm ci
npm run dev      # dev server with hot reload
npm run check    # svelte-check (types and a11y), warnings fail
npm test         # vitest
npm run build    # static site in web/dist/
npm run preview  # serve web/dist/
```

The build uses relative asset paths (`base: "./"`), so `dist/` works from any URL path, including a
GitHub Pages project site. The page shows the commit it was built from: `GITHUB_SHA` in Actions,
otherwise `git rev-parse --short HEAD`.

## Parameter schema

The editor's controls come from `src/lib/gen/schema.ts`, which is generated from the effect schemas in
`sdk/looks/effects/*.toml` (with `sdk/looks/format.toml`) together with the C tables. Do not edit it by
hand; after changing a schema, run from the repository root:

```sh
uv run python -m fenykl.looks gen
```

and commit the generated files. Each parameter gets its control from its type: a slider for `int`
(range and default from the schema), a toggle for `bool`, a select for `enum`; the panels follow the
effects. A new parameter or effect therefore needs no change in the page.

## Deploy

`.github/workflows/pages.yml` runs on every push to `master`: it regenerates the schema and fails if
`src/lib/gen` is stale, then runs `npm ci`, the check, the tests and the build, and deploys `dist/` to
GitHub Pages. Pages must be enabled once in the repository settings with source "GitHub Actions".

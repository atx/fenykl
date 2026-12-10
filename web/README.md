# fenykl looks (web editor)

A Svelte 5 + Vite + TypeScript page where photographers edit custom Picture Mode looks for the
E-M10 Mark II and export `FENYKL.LKS` for the SD card. The file format is described in
`sdk/docs/looks.md`.

Status: the look list, the schema-driven editor (with its instruments: the tone curve `ToneCurve`,
the warmth/tint plane `Plane2D`, the colour mix `MixMatrix` and the six-axis `HueWheel`),
Open, Export, Share, the library, Import and the RAW preview work. The bundled `.ORF` samples are an E-M10 II RAW and an infrared E-PL3 RAW; the sample photos and their licences are listed in `public/samples/CREDITS.md`.

Known limits (`sdk/docs/looks.md` 10.2), also stated under the editor:

- At ISO LOW (or Auto ISO below 200) the camera ignores a look's tone sliders (contrast, shadows,
  midtones, highlights, blacks, whites); the rest of the look applies. Use ISO 200 or above.
- The step sizes are measured on the camera, except the clip side of blacks and whites (blacks
  below 0, whites above 0). The preview's model of the camera's stock rendering is approximate
  (`src/lib/preview/stock.ts`), so the camera can render a look stronger or weaker than the
  preview; sharpness is not simulated.
- After a look change, live view on the camera shows saturation, Cb/Cr, six-axis, sharpness and
  tone at once and the colour matrix within 1-2 s, but keeps the previous WB fine-tune (warmth,
  tint) until something restarts it (a menu exit, a capture, a mode change). Stills are correct.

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

`.github/workflows/pages.yml` runs on every push to `master` and on pull requests: it regenerates
the schema and fails if `src/lib/gen` or the generated C files (`sdk/include/looks_schema.h`,
`sdk/lib/looks_schema.c`) are stale, then runs `npm ci`, the check, the tests and the build. A push
to `master` also deploys `dist/` to GitHub Pages; a pull request does not. Pages must be enabled
once in the repository settings with source "GitHub Actions".

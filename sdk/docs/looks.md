# Looks file (`sdk/lib/looks_parse.c`, `sdk/lib/looks_compile.c`)

Status: format, schema, C parser and writer, tested in the simulator (`tests/test_looks.py`). The
main plugin reads the file at start and adds one Picture Mode row per look; while a row is current
its tone, sharpness, Cb/Cr, six-axis, matrix and WB fine-tune stages are in (section 10; both ran
on the camera; a movie recorded with REC on P/A/S/M carries the look too, camera-checked). Known
limits of this version (10.2):

- **ISO LOW drops the tone**: at ISO LOW (and with Auto ISO below 200) a look's tone sliders
  (contrast, shadows, midtones, highlights, blacks, whites) have no effect, in stills and live view;
  the rest of the look applies. Use ISO 200 or above (10.2).
- **Calibration**: the step sizes are checked on camera stills (8), except the clip side of blacks
  and whites (blacks < 0, whites > 0). The web preview's model of the camera's stock Natural is
  approximate, so the camera can render a look stronger or weaker than the preview.
- **Live view after a look change** recomputes saturation, Cb/Cr, six-axis and sharpness at once
  and the tone within a tick (10.1), the matrix within about 1-2 s, but keeps the previous WB
  fine-tune (warmth, tint) until something restarts it (a menu exit, a capture, a mode change).
  Stills are correct.
- **RAW white balance carries the look**: a RAW taken with a look records the look's warmth and
  tint in its white balance (and a different colour matrix), so RAW Data Edit, and probably a
  desktop converter's as-shot WB, come out warmer. Set the WB in the converter for a neutral
  result.

The web page's TS port (`web/src/lib/lks/`, `web/src/lib/compile/`) reads the same vectors in
`tests/data/looks/` in its own tests (vitest).

A look is a named record of parameter values (tone, colour, six-axis, sharpness). The camera turns
the values into its pipeline tables; this document covers only the file that carries them. The same
text is the web editor's open/save format, the format of the looks library kept in the repository and
the payload of share links, so one parser and one writer per language (C here, TS in the web page)
read and write it, kept equal by the shared vectors in `tests/data/looks/`.

## 1. File

`C:\FENYKL.LKS` on the card root (8.3 name). Read once at plugin start; the caller feeds the file to
the parser in chunks, twice (5). No file means no looks.

```
fenykl-looks 1
# Comments start with # or ; and are not kept by the writer.

[look]
id=portra
name=Portra 400
icon=portrait
tone.shadows=+3
colour.warmth=+1
sixaxis.r.sat=-1

end
```

- **Text**: ASCII; a UTF-8 BOM at the start is skipped. Lines end in `\n` or `\r\n`. Spaces and tabs
  around a line, around `=` and inside `[ ]` are ignored. Blank lines and comment lines (first
  non-blank character `#` or `;`) are ignored anywhere. There are no end-of-line comments: `#` is a
  valid character in a name. A lone `\r` is an ordinary character (a value ending in one is bad),
  except as the last byte of the file, where it ends the last line like `\r\n`.
- **Size**: at most `file_max` = 32768 bytes.
- **Line length**: a line is at most `line_max` = 64 bytes without its leading and trailing blanks.
  The longest legal line, `colour.saturation=+0010`, has 23, so 41 bytes are left for blanks around
  `=`; the generator checks that every key with its longest value fits. A longer
  line is over-long: a comment stays a comment, any other line is judged from its first `line_max`
  bytes (4), so a value never comes from beyond them.
- **Header**: the first line that is not blank or a comment is `fenykl-looks <version>` (trimmed;
  the version in plain decimal, no sign or leading zero), version 1. A line that does not start
  with the magic, or has a non-blank right after it, is `no-header`; the magic with a version that
  is missing (the bare magic too), malformed or not 1 is `bad-version`. The version changes only for an
  incompatible change; new effects, keys and icons are additions that keep version 1 (older readers skip
  what they do not know, section 4).
- **End**: a line `end` closes the file. A file without it is truncated (a torn copy) and rejected.
  Anything after it other than blank or comment lines is reported once (`after-end`) and ignored.
- **Looks**: one `[look]` section per look, in file order; the order is the order of the Picture Mode
  rows. A reader keeps at most `looks_max` = 10 looks (a parser constant, `FENYKL_LOOKS_MAX`, not a
  field of the file); later ones are skipped (`too-many`).
- **Sections**: a line that starts with `[`, ends with `]` and has no `=`. Any other line with `=`
  is a key line (`[a]=[b]` is the unknown key `[a]`).
- **Keys**: `key=value`, one per line. Key and value are the text before and after the first `=`,
  both trimmed. So a name cannot start or end with a space; the writer refuses such a name.

## 2. Keys of a look

| key | value | default |
| --- | --- | --- |
| `id` | 1..15 of `a-z`, `0-9`, `-`; unique in the file. Required | |
| `name` | 1..12 printable ASCII characters (0x20..0x7e) other than `@`, shown as the row title. Required | |
| parameters | from the effect schemas below | each parameter's default |

A name is at most 12 characters because the Super Control Panel's Picture Mode cell shows about 12
average-width characters next to the mode's icon; a longer name is clipped there. Very wide letters
(a run of `W`) may still clip at 12.

A name has no `@` because the camera's title strings use `@XXXX@` as a glyph escape (pmode.md), so a
name holding one could draw as a glyph.

`id` is the look's identity: made once by the editor, kept when the look is renamed or moved. The
camera keys the selected look and the user's adjustments on top of it by id.

Parameter keys are namespaced by effect: the text before the first `.` names the effect (`tone`,
`colour`, `sixaxis`). Keys without a `.` belong to the effect `look` (`icon`, `sharpness`); `look` is
not a prefix (`look.icon` is a key of an unknown effect). Values:

- **int**: decimal with an optional sign, at most 4 digits, inside the parameter's range.
- **enum**: one of the listed names. An unknown name (an icon added by a newer editor) is reported
  (`unknown-value`) and the key keeps its default; the look is kept. `mode` is the exception: an
  unknown mode rejects the look (`unknown-mode`), because a look of another mode would otherwise
  render as a different, normal look.
- **bool**: `on` or `off`.

The v1 parameter set (`sdk/looks/effects/*.toml` is the reference):

| effect | keys | type, range |
| --- | --- | --- |
| look | `icon` | enum `natural`, `vivid`, `muted`, `portrait`, `monotone`, `custom`; default `custom` |
| look | `sharpness` | int -2..+2 |
| look | `mode` | enum `normal`; default `normal`; an unknown mode rejects the look |
| tone | `tone.blacks`, `tone.shadows`, `tone.midtones`, `tone.highlights`, `tone.whites` | int -7..+7 |
| tone | `tone.contrast` | int -5..+5 |
| colour | `colour.warmth`, `colour.tint` | int -7..+7 |
| colour | `colour.mix.r.g`, `.r.b`, `.g.r`, `.g.b`, `.b.r`, `.b.g` | int -50..+50 % |
| colour | `colour.saturation` | int -10..+10 |
| colour | `colour.cb`, `colour.cr` | int -5..+5 |
| colour | `colour.mono` | bool |
| sixaxis | `sixaxis.{r,y,g,c,b,m}.{hue,sat}` | int -10..+10 (sat +10 / -10: chroma about x1.24-1.30 / x0.73-0.76, hue +-10: about +-16-21 degrees, on weak colours; 8.4) |

Every default except `icon` is 0 (`off`): a look without parameter keys is neutral. A default never
changes once published; a parameter with a different meaning gets a new key.

## 3. Canonical form

`fenykl_looks_write` (and the web page's writer) emits:

```
fenykl-looks 1
<blank line>
[look]
id=<id>
name=<name>
<key>=<value> for each parameter that differs from its default, in schema order
... (blank line, [look], ... for each look)
<blank line>
end
```

`\n` line ends, no spaces, a final `\n`. Ints carry an explicit `+` when positive (`tone.shadows=+3`).
Schema order is the effect order of `sdk/looks/format.toml` (look, tone, colour, sixaxis) and within an
effect the order of its schema file. Parsing a canonical text and writing it back gives the same
bytes; parsing any accepted text, writing it and parsing again gives the same looks. Comments,
unknown keys and rejected looks are not written back.

## 4. Errors

Every problem is reported to the caller's callback as a diagnostic: line number (0 for the whole file),
look index (the `[look]` section's place in the file, -1 outside a look), code and the line's text. The
plugin logs them. Codes are stable strings, shared with the web page; `sdk/looks/format.toml` lists
them. Scopes:

| scope | effect | codes |
| --- | --- | --- |
| file | the file is rejected, no looks | `too-big`, `no-header`, `bad-version`, `no-end` |
| look | that look is rejected (skipped), the others are kept | `bad-line`, `bad-value`, `dup-key`, `bad-id`, `no-id`, `dup-id`, `bad-name`, `no-name`, `unknown-mode`, `too-many` |
| line | the line is skipped | `unknown-key`, `unknown-value`, `unknown-effect`, `unknown-section`, `outside-look`, `after-end` |

- `bad-line`: a line in a look that has no `=` or an empty key.
- `bad-value`: an int or bool key whose value does not parse or is out of range.
- `unknown-value`: an enum key with a name this reader does not know; the key keeps its default.
- `unknown-mode`: a `mode` this reader does not know. Unlike other enums the look is rejected: read as
  `normal` it would show a different look under the same name.
- `dup-key`: a key given twice in one look (the look is rejected, no last-wins guessing).
- `dup-id`: the id of a look that was already kept; the later look is rejected.
- `no-id`, `no-name`: reported at the `[look]` line when the section ends.
- `too-many`: a `[look]` after `looks_max` looks were kept; its lines are not checked.
- `unknown-key` / `unknown-effect`: a key of a known effect that this reader lacks, or a key of an
  effect it lacks. Skipped so that an older plugin reads a newer file.
- `unknown-section`: a section other than `[look]` (also `[look Portra]`); its lines are skipped
  without further diagnostics.
- `outside-look`: a non-comment line between the header and the first section.

An over-long line (1) gets the codes of a line whose value does not parse, from what the reader can
see: the line's first `line_max` bytes, whether it has a `=` and its last character.

- A section line (`[`, `]` at the end, no `=`) is `unknown-section`: its name cannot be `look`.
- A key line whose `=` is among the first `line_max` bytes is read by its key as usual, with a bad
  value: `bad-id`, `bad-name`, `bad-value`, `unknown-value` (the key keeps its default) or
  `unknown-mode` for a known key, after `dup-key`; `unknown-key` or `unknown-effect` for an unknown
  one. So an unknown key with a long value from a newer editor is skipped like any unknown key.
- A key line whose `=` is past that, or a line without `=`, is `bad-line` in a look.
- In place of the header it is `bad-version` if it starts with the magic and a blank, else
  `no-header`.
- Before the first section, in a skipped section and after the end line it is reported as any line
  there (`outside-look`, nothing, `after-end`).

This differs from an unbounded reader in two cases: a line that is legal but for its blanks, such as
`fenykl-looks`, 60 spaces and `1`, is rejected, and a key too long for the bound is `bad-line`, not
`unknown-key` or `unknown-effect`.

A rejected look reports every problem it has, in line order; `no-id` and `no-name` come when its
section ends. A file-level code is the only diagnostic of a rejected file.

## 5. API

The parser and the compiler are linked only into plugins whose `plugin.toml` has a
`[capabilities.looks]` table.

Header `sdk/include/looks.h`; the generated `sdk/include/looks_schema.h` holds the parameter structs
(`struct fenykl_look_params`, one `int8_t` per parameter, one struct per effect), the key table
`fenykl_looks_keys[]` (key, type, min, max, default, offset, the code of an unknown enum name) and
the code names and scopes.

| Call | Result |
| --- | --- |
| `fenykl_looks_init(ps, out, max, fn, ctx)` | starts a parse into `out[0..]` |
| `fenykl_looks_feed(ps, buf, len)` | reads the next `len` bytes of the file, in chunks of any size |
| `fenykl_looks_finish(ps)` | `FENYKL_LOOKS_AGAIN` after the first pass, then looks kept in `out[0..]`, or `-code` for a rejected file |
| `fenykl_looks_parse(buf, len, out, max, fn, ctx)` | the same for a file in one buffer: init, then feed and finish per pass |
| `fenykl_looks_write(looks, n, buf, size)` | canonical text length; `FENYKL_LOOKS_ENOSPC` (-1) if it does not fit; `FENYKL_LOOKS_EINVAL` (-2), nothing written, for a look the parser would not keep (bad or repeated id, bad name or one with a space at either end, value out of range) |
| `fenykl_looks_defaults(look)` | all parameters at their defaults, empty id and name |

The camera reads the file in small chunks (for example 512 bytes), never into one block:

```c
struct fenykl_looks_parser ps;

fenykl_looks_init(&ps, looks, FENYKL_LOOKS_MAX, diag, NULL);
do {
	/* open the file, then for every chunk read: */
	fenykl_looks_feed(&ps, chunk, n);
} while ((r = fenykl_looks_finish(&ps)) == FENYKL_LOOKS_AGAIN);
```

The file is fed twice from its start. The first pass checks the size, the header and the end line
and reports nothing until it ends, so a rejected file reports only its file-level code, as section 4
says; the second reads the looks and reports the rest. Bytes past `file_max` need not be fed: the
first byte over the limit fixes `too-big`. Chunks may split a line, a `\r\n` or the BOM anywhere.
If the file changes between the passes, the second pass makes its own file-level checks, so the
result is still a set of looks or a rejection, though diagnostics may then precede the file-level
one.

No allocation and no global state: the parser keeps its state in `struct fenykl_looks_parser`, which
the caller owns (stack or static, 224 bytes with the v1 schema), buffers at most `line_max` bytes of
the current line and the current `[look]` line, and fills `out` in place. A diagnostic's text points
into the parser: the line trimmed, cut at `line_max` bytes, valid only during the callback. `max` is
the caller's array size, normally `FENYKL_LOOKS_MAX`, and is clamped to it; one `struct fenykl_look`
is 65 bytes.

## 6. Schema and generator

One schema file per effect, `sdk/looks/effects/<effect>.toml`: the effect name, its key prefix and per
parameter `key`, `type` (`int`, `enum`, `bool`), `min`, `max`, `default`, `values` (enum), `label`
and `unit` (for the editor), plus optional editor UI hints (`title`, `muted_by`, `control`,
`place`, `track`, and `[[group]]` widgets) emitted only to `schema.ts`. An enum may name the
look-scope diagnostic its unknown names raise (`unknown`, default `unknown-value`); `mode` names
`unknown-mode`, so both parsers reject such a look from the schema alone. An effect may list the
look modes it applies to (`modes`, values of the look's `mode` enum, default `["normal"]`); the
editor shows its panel only for a look of one of those modes. `sdk/looks/format.toml` holds the
format constants, the effect order and the diagnostic codes. `uv run python -m fenykl.looks gen`
writes:

- `sdk/include/looks_schema.h`, `sdk/lib/looks_schema.c`: the C structs and tables;
- `web/src/lib/gen/schema.ts`: the same for the web page (keys, ranges, labels, units, codes).

The generated files are committed; `tests/test_looks.py` fails when they are stale. Adding a parameter
is a schema edit and a regeneration; the parser needs no change. Effect compilers (look values to
pipeline tables) are hand-written per effect, in C for the camera and TS for the preview (8).

## 7. Decisions

- **Text, not binary**: readable and editable on a PC, diffable in the repository, one format for the
  card, the editor and share links. The parser is small and reads the file line by line.
- **Chunks, not one buffer**: the camera's heap blocks are smaller than `file_max`, and a 32 KiB
  static buffer for a file read once at start is waste. The parser takes chunks and keeps only what
  one line needs; comment lines and the rest of an over-long line are skipped unbuffered.
- **Two passes**: a single pass cannot know a file is truncated (`no-end`) or too big before it has
  reported the diagnostics of the lines it has read. Reading a file of at most 32 KiB twice at start
  costs little and keeps "a rejected file has only its file-level diagnostic".
- **A line bound with slack, judged by its prefix**: `line_max` is a format constant, not derived from
  the schema, so adding a key does not change which lines are legal; the generator only checks the
  longest legal line fits. An over-long line is read from its first `line_max` bytes so that an
  unknown key with a long value stays a skipped line, as "skip what is unknown" promises.
- **An `end` line, no CRC**: the end line catches a truncated copy, the common failure of a file
  written by a PC. A CRC would also catch bit errors, but would make every hand edit, line-end
  conversion and repository edit of a library file invalid.
- **Per-look rejection**: one bad look does not cost the others; the file is only rejected when its
  header or end is missing.
- **Skip what is unknown**: unknown keys, effects and sections are skipped and unknown enum names
  fall back to the default (all logged), so a newer editor's file still loads in an older plugin
  with the parameters it knows. The one exception is an unknown `mode`: it is the one enum whose
  default is not a safe stand-in (the look would render as a different normal look), so that look
  is rejected.
- **Only non-defaults written**: short files, readable diffs; defaults are fixed for that reason.
- **Stable string codes** for diagnostics, so the C and TS parsers are checked against the same
  expected results.

## 8. Compilation (`sdk/lib/looks_compile.c`)

Header `sdk/include/looks_compile.h`. The compiler turns one look's parameters into the camera's
tables. Stock tables are arguments (the plugin reads them from the firmware at run time), none is
built in. Integer arithmetic only, every intermediate within 32 bits, and every division rounds half
away from zero (`n / d` for `d > 0`: `(n + d/2) / d`, negated for `n < 0`, `d/2` truncated), so a port
gives the same numbers. The step sizes were checked on camera stills (2026-12-08..10): contrast,
shadows, midtones and highlights (half a stock Contrast step, 8.1), saturation, Cb/Cr, mono, the mix
and warmth and tint (8.3), six-axis and sharpness (8.4). Blacks > 0 and whites < 0 reach the still
as compiled, but their step (8 levels) is not tuned to a target; the clip side (blacks below 0,
whites above 0) is not checked on stills.

### 8.1 Tone map

A look's tone is an adjustment of the stock output, not a curve of its own: the tone parameters build
A, a monotone map of the 10-bit output levels 0..0x3FF, and the identity when they are all 0.
`fenykl_looks_tone_map` gives A sampled at every 4th level, `a[j] = A(4 j)` for j = 0..256 (level 1024
is one past the top), values 0..1024. A is a monotone cubic through five knots at levels 0, 256, 512,
768 and 1024:

| Knot (level) | Output | Parameters (step) |
| --- | --- | --- |
| 0 | 0, or `8 b` for blacks `b > 0` (lifted black) | blacks `b < 0` moves the knot to level `-12 b` instead (crushed: 0 below it) |
| 256 | `256 + s(shadows) - s(contrast)` | |
| 512 | `512 + s(midtones)` | |
| 768 | `768 + s(highlights) + s(contrast)` | |
| 1024 | 1024, or `1024 + 8 w` for whites `w < 0` (dimmed white) | whites `w > 0` moves the knot to level `1024 - 12 w` instead (clipped above it) |

Here `s(v)` is `12 v` for `v > 0` and `9 v` for `v < 0`: each slider steps by 12 levels on its
positive side and by 9 on its negative side, and contrast moves 256 and 768 by the same amount. That
is half a stock Contrast step. Natural's stock tone tables move both the 256 and the 768 knot by about
22-26 levels per step of Contrast +1/+2 (+1: 234 and 794, +2: 213 and 817) and by about 17-19 per
step of Contrast -1/-2 (-1: 273 and 750, -2: 289 and 730), and stills at stock Contrast +-1/+-2 show
the same asymmetry. On camera stills (ISO 200) contrast, shadows, midtones, highlights, blacks > 0
and whites < 0 moved the output as compiled: the change against A applied per pixel has gain
0.996-1.006, and look contrast +-2 matches stock Contrast +-1. At ISO LOW the tone does not
apply (10.2).

So contrast is an S-curve about 512. Over the parameter ranges the knots always rise strictly. At
an inner knot the tangent is the plain harmonic mean of the two neighbouring slopes,
`2 sa sb / (sa + sb)` (Fritsch-Butland's form without its weighting by the segment widths); at the
ends it is `(3 slope - inner tangent) / 2`, never negative since an inner tangent is at most twice
either slope. Both keep the cubic monotone. Each segment is
a cubic Hermite evaluated exactly at the samples, with the tangents held as tangent x segment width x
4 (rounded). All zero gives `a[j] = 4 j`.

### 8.2 Composition with the stock tables

The camera picks one of seven stock tone tables for Natural (contrast -2..+2, high key, low key;
at ISO LOW contrast 0 picks an identity table instead, 10.2). A
look writes `out[i] = A(T_s[i])` into each of them (`fenykl_looks_tone_compose`, once per table): the
stock table applies first and the look adjusts its output, so the user's contrast and gradation act
on a look as on Natural, and the zero look gives back every stock table unchanged (for entries
<= 0x3FF; larger ones become 0x3FF). Between samples A
is linear: for `y = T_s[i]` (values above 0x3FF taken as 0x3FF), `j = y / 4`,
`out = a[j] + (a[j+1] - a[j]) (y mod 4) / 4`, clamped to 0x3FF.

### 8.3 Colour

- **Matrix** (`fenykl_looks_mix_matrix`): L, s16[9], 0x80 = 1.0; `colour.mix.X.Y` percent p puts
  `p x 0x80 / 100` at row X, column Y; each diagonal is 0x80 minus its row's off-diagonals, so rows sum
  to 0x80 and white stays white.
- **Applying it** (`fenykl_looks_matrix_mul`): `S x L x B` in B's scale, S the R/B swap (rows 0 and 2
  exchanged), applied last so a look is defined in unswapped colour.
- **Bound** (`fenykl_looks_matrix_fit`): the camera develops a per-light product (base x light matrix,
  0x80 = 1.0) correctly up to |c| <= 470. Given those products, the call keeps L if every `S x L x P`
  fits, in the live-view form and in the stills form (each diagonal replaced by 0x80 minus its row's
  off-diagonals, as the stills develop does), else shrinks L to `L_t = I + t (L - I) / 0x80` with the
  largest t that fits (off-diagonals scaled, diagonals recomputed, so rows still sum to 0x80). It
  returns t (0x80: unchanged) for the log, or `FENYKL_LOOKS_EINVAL` (L = identity) when no t in
  0..0x80 fits. The call order at a look change: `fenykl_looks_mix_matrix`, then
  `fenykl_looks_matrix_fit` on the per-light products of every base, then `fenykl_looks_matrix_mul`
  of the fitted L with each base (0x100 = 1.0 there). The fit checks `S x L x (B x M)`, while the
  camera forms `(S x L x B) x M` with its own rounding, so the limit holds to within a few units.
- **Cb/Cr gains** (`fenykl_looks_cbcr_pair`, `fenykl_looks_cbcr_table`): the look's pair in units of
  282 = 1.0 (the stock Natural pair at the middle step) is `282 (10 + saturation) (10 + cb) / 100` for
  Cb and likewise with cr for Cr, so one saturation step is 10 % (as one stock step), -10 is grey,
  and a Cb or Cr step is another 10 %; mono gives {0, 0}. Entry i of the 11-pair table the user's
  saturation step indexes is `pair x stock[i] / 282`, clamped to 1820 (Cb) and 1439 (Cr), the largest
  gains that still act. Camera stills: a saturation step gives 9.2-10.4 % (stock Saturation:
  9.7-10 % a step), a Cb or Cr step acts on its channel alone, and mono gives Cb = Cr = 0. The
  matrix the camera records for a mix matches L to within 0.007 of 1.0.
- **Warmth and tint** (`fenykl_looks_wb`) go to the WB fine-tune, because the stills develop
  renormalises the matrix diagonal: A-B `+= warmth` (toward amber), G-M `-= tint` (toward magenta),
  one camera step per look step, added to the user's steps and clamped to -7..+7. Measured on the
  camera (EXIF WB levels under Sunny): an A-B step moves R by +2 % and B by -2 %, a G-M step toward
  magenta moves R and B both by +2 % with G held.

### 8.4 Six-axis and sharpness

Their constants are in the header.

- **Six-axis** (`fenykl_looks_sixaxis`): the two s16[6] arrays, A1 (chroma) and D0 (hue), are the
  stock arrays plus the look's steps, clamped to s16. A1 moves by 4 per sat step either way, D0 by
  -2 per hue step.
- **Sector order**: the arrays are in the camera's order **R, G, B, Y, C, M**. Camera: from looks
  giving each entry a different value (forward and reversed) and all-sector looks, the fitted
  centres of entries 0..5 lie at the JPEG hue angles atan2(Cr, Cb) of about 107, 230, 348, 172, 291
  and 56 degrees, the hues of red, green, blue, yellow, cyan and magenta; each entry's window reaches
  about to the neighbouring centres. The keys are named by the hue they act on, so `sixaxis.y.sat`
  goes to entry 3.
- **Response** (camera, weak colours, chroma below about 30, near a sector centre):
  - chroma gain about 1 + A1 / 145 for increases (fits 133-165) and 1 + A1 / K for decreases, K
    about 150-160 (sat -10 at a step of 3, A1 -30, measured x0.78-0.82 in two runs); so sat +10 gives
    about x1.24-1.30 (measured) and -10 about x0.73-0.76 (predicted from those step-3 shots); the web
    preview uses K 145 for increases and 150 for decreases;
  - increases compress on strong colours (A1 +36: x1.27 at chroma 10, x1.16 at 50, x1.04 at 100;
    not clipping); decreases weaken on strong colours too (A1 -36: x0.73 at chroma 10, x0.86 at 80);
  - the hue turns by atan(-D0 / K), K about 52-70, so hue +10 / -10 turn by about 16-21 degrees
    (+ counter-clockwise in Cb/Cr, red toward yellow); the turn varies with hue within a sector
    (hue -10: about 28 degrees at the yellow centre, 14 at hue 130);
  - near a centre at low chroma a turn raises chroma by about 1/cos of it; off-centre at mid chroma
    a - turn lowers it (about x0.88-0.92);
  - a sat change also moves luma, by about 0.7-1.5 x the chroma change, and both stages leak a little
    into the neighbouring sectors.

  Every direction was measured at full strength and at small amplitude (A1 +12, +36 and -36; D0 -6,
  -18 and +18).
- **Sharpness** (`fenykl_looks_sharp_table`): the stock gain table times the step's gain (0x100 =
  1.0: 160, 208, 256, 288, 326), clamped to u16; a step outside -2..+2 is clamped to it. One step is
  one stock Natural Sharpness step, measured on the camera as the band-pass (difference of
  Gaussians) ratio against Natural on in-focus text:
  - -2 / -1 (x0.88 / x0.94) are the stock table's own neighbouring entries: stock Sharpness -1 / -2
    is an index shift, so these match on any content;
  - +1 / +2 (x1.03 / x1.07) match stock on text. Stock Sharpness + does not come from the gain
    table (it is flat at 256 above Natural's index) but has the same band shape and a strength that
    depends on the content, so on faint texture the + steps come out at about 1.5 stock steps.
  - Checked with the table: +1 / +2 / -2 measured x1.029 / x1.071 / x0.880 on the same text.

### 8.5 Vectors

`tests/data/looks/compile/<kind>.json` hold cases with inputs (non-default parameters by key,
synthetic stock tables) and the C code's outputs; `tests/test_looks_compile.py` runs the compiler in
the simulator against them and the web page's port must match them bit for bit. The outputs are
regenerated after a deliberate change with `FENYKL_LOOKS_REGEN=1 uv run pytest
tests/test_looks_compile.py`; review the diff. The simulator test also checks the properties itself:
the zero look (identity map, every stock table back unchanged), monotone maps over all parameter
corners and a random sample, each tone knob moving its own knot, monotone compositions, row sums, a maximal shrink and the gain tables.

## 9. Library and import (web page)

### 9.1 Starter library

`web/src/lib/library/*.lks` holds the page's starter looks, one look per file in this format, with
a first comment line that the page shows as the look's description. They have their own names and
use only the v1 parameters. The page bundles them; **Library** adds a copy to the working set with an
id no other look has. `web/src/lib/library.test.ts` parses every file (no diagnostics), writes it
back and runs it through the compiler.

### 9.2 Import by fitting

**Import** takes a `.cube` LUT, a Lightroom/Camera Raw `.xmp` preset or a Capture One `.costyle`
style and fits a look to it (`web/src/lib/fit/`, `web/src/lib/import/`), in a Web Worker. A look
cannot hold a LUT, so the file is matched as well as the parameters allow:

- **Target.** The file is taken as applied to the stock rendering: the target of a test colour `x`
  is `F(stock(x))`, where `stock` is the preview's stage model (`develop()` with the stock look) and
  `F` the LUT or the preset model. The fit searches the look parameters so that `develop(x; look)`
  matches the target. It uses only the stage model's functions, so it follows the stock stages when
  their calibration changes.
- **Test colours** (display sRGB of the stock rendering, mapped to the model's input by its
  inverse): a neutral ramp of 11 greys, 7 skin tones, the primaries and secondaries at two levels, a
  hue ring of 12 hues at 2 chroma and 3 lightness levels, and 48 gamut points of a Halton sequence;
  150 in all.
- **Score**: mean CIEDE2000 (Sharma, Wu and Dalal 2005) over the test colours, in CIELAB D65 from
  sRGB, plus a sparsity penalty: each parameter that is not 0 costs 0.03 plus 0.05 x |value| / range,
  so parameters the file does not need stay at 0.
- **Search**: deterministic, over the integer steps, in stages: tone (scored on the lightness of the
  greys only, so colour does not pull it), then colour (warmth, tint, the mix, saturation, Cb/Cr),
  then six-axis, each stage adding its parameters to the earlier ones. Within a stage, stepwise
  selection: the parameter that helps most on its own (a scan of its range, coarse then fine for
  wide ranges) is added, then coordinate descent over the chosen ones, until no parameter helps;
  then each chosen parameter that the others can stand in for is dropped. Targets without colour
  (CIELAB chroma below 4 everywhere) turn `colour.mono` on and get the `monotone` icon; sharpness
  and the icon of a colour look are not fitted.
- **Report**: the mean and 95th percentile ΔE2000, a word for the mean (below 2 close, below 5
  fair, else rough), the groups of test colours with a mean above 3, and every setting of a preset
  the model does not carry; a preset's report also says that its ΔE is measured against the preset
  model, whose strengths are estimates. Round trip: the tests fit 33-point `.cube` files made from
  looks through the stage model and require a mean ΔE2000 within 0.5 and a p95 within 1 of the true look's own
  error against the file (its floor: the interpolation and the approximate inverse); one busy look,
  where the greedy search stops in a local optimum, has a looser p95 bound. The fit may
  return an equivalent set rather than the original one (contrast gives the same or nearly the same
  map as opposite shadows and highlights steps).

Formats:

| Format | Read | Not matched (listed in the report) |
| --- | --- | --- |
| `.cube` | 3D and/or 1D LUT (1D first), `DOMAIN_MIN/MAX`, `LUT_1D/3D_INPUT_RANGE`, `TITLE`, comments; trilinear | anything the parameters cannot express; LUTs for log footage expect other input |
| `.xmp` | `Exposure2012`, `Contrast2012`, `Highlights2012`, `Shadows2012`, `Whites2012`, `Blacks2012`, `Saturation`, `Vibrance`, `IncrementalTemperature/Tint`, `ToneCurvePV2012` (and Red/Green/Blue), the parametric curve, HSL hue/saturation/luminance per band, `ConvertToGrayscale` | absolute `Temperature`/`Tint` (they depend on the photo), profiles and looks, split toning and colour grading, clarity, dehaze, texture, detail, grain, vignette, masks |
| `.costyle` | `GradationCurve` (and Red/Green/Blue, `Y` as a luminance curve), `Contrast` and `Saturation` (scale not published); `WhiteBalance` (assumed r;g;b multipliers) and `Exposure` (assumed EV), not seen in sample files | colour balance, the colour editor, levels, clarity, every other key |

Limits: a `.cube` is at most 16 MB, with lines of at most 4096 characters, a 3D size of at most 65
and a 1D size of at most 65536; a preset at most 1 MB. Anything malformed is rejected with its line: wrong row counts, numbers that do
not parse, an empty domain, keywords inside the table or unknown keywords. The XML reader accepts no
DOCTYPE, so no entity expansion, and at most 64 levels of nesting. Preset numbers are range-checked:
exposure within ±5 EV, sliders within ±100, parametric splits within 0..100 and not falling, curve points
within their axis, white balance multipliers above 0. The fit does not model the camera's clamp that
shrinks extreme mixes (`fenykl_looks_matrix_fit`, 8.3), so a very strong mix can come out slightly
weaker on the camera.

**Preset model** (`web/src/lib/import/sliders.ts`). Neither editor publishes its processing, and
Lightroom's tone sliders adapt to the photo, so a preset goes through a fixed model of its global
sliders. The model only has to give the fitter a target with the right direction and a plausible
size for each slider. **Every strength constant below is a guess**: nothing was measured against the
editors, and the report says so. The ΔE of a preset import is measured against this model, not
against the editor. Design:

- **Spaces.** Input and output are display sRGB, 0..1. White balance and exposure act on linear
  RGB, where light adds up. Tone and colour act in OKLab / OKLCh (Ottosson 2020; published
  formulas), whose L is close to perceived lightness and whose hue angle stays nearly constant
  when chroma changes, so a lightness edit does not shift hue and a hue band does not drift with
  saturation. For a grey, L is the cube root of the linear luminance, so mid grey (18 %) is
  L = 0.565. Point curves act on display values, the axis their points are written in.
- **Lightness edits keep hue and saturation.** A stage that maps OKLab L to a new value scales the
  whole OKLab vector by the ratio, which is a gain on linear RGB (OKLab is a cube root of a linear
  transform): hue and the chroma-to-lightness ratio stay.
- **Gamut.** After each stage, linear RGB is clipped to 0..1 per channel, as on a display. A bright
  colour at the gamut edge (the sRGB yellow is at L 0.97) then stays saturated when a slider
  brightens it, rather than fading to white.
- **Neutral is the identity.** A stage whose sliders are all 0 or absent is skipped, so a neutral
  preset returns its input exactly.
- **White balance and exposure** (first, as in a raw editor). Gains on linear R, G, B: the file's
  multipliers (Capture One), times `2^(0.35 t / 100)` on R and its inverse on B for temperature t,
  times `2^(-0.3 m / 100)` on G for tint m (+ magenta). The product is divided by its own
  luminance (0.2126 R + 0.7152 G + 0.0722 B), so white balance moves colour, not brightness.
  Exposure is a gain of `2^EV` on top.
- **Tone sliders**, as maps of OKLab L. Each map is monotone on its own, and they are composed, so
  every slider combination is monotone. Contrast is a rational S-curve pivoting on mid grey p:
  below p, `L' = p f(L / p)`, above, `L' = 1 - (1 - p) f((1 - L) / (1 - p))`, with `f(u) =
  u / (u + g (1 - u))`. Its slope is g at the pivot and 1/g at black and white, so
  `g = 2^(0.6 c / 100)` (c = contrast) steepens the midtones by up to x1.5 while 0, p and 1 stay
  put. Blacks, shadows, highlights and whites each add `A (v / 100) w(L)`, where w is a beta window
  `t^a (1 - t)^b`, scaled to peak 1, over its region of L: blacks 0..0.6 (a 2, b 4: peak at
  L 0.2), shadows 0..0.85 (2, 3: 0.34), highlights 0.25..1 (3, 2: 0.7), whites 0.4..1 (4, 2: 0.8).
  The windows are 0 at L = 0 and 1, so black and white stay put; A is 0.07 for blacks and whites
  and 0.10 for shadows and highlights, which keeps each map's slope above 0.4. Order: contrast,
  blacks, shadows, highlights, whites.
- **Parametric curve.** The splits cut the display axis into four regions (shadows, darks, lights,
  highlights). A region of width W from x0 moves its values by `0.25 W (v / 100) 16 t^2 (1 - t)^2`,
  `t = (x - x0) / W`: a bump that is 0 at the region's edges and peaks mid-region, with slope below
  0.8, so the curve stays monotone; neighbouring regions do not overlap. A region of width 0 does
  nothing.
- **Point curves.** Each curve is interpolated with Steffen's monotone cubic (Steffen 1990): it
  passes through the points, never overshoots between them and holds the end values outside them.
  Per channel: parametric, then the master curve, then the channel's own curve. The luminance curve
  (Capture One) maps OKLab L.
- **HSL bands**, in OKLCh. The editors do not publish their bands, so the centres are placed at
  the hues photographs care about: orange at 50 degrees (skin tones fall at 44..56), green at 140
  (foliage 134, the sRGB green 142), blue at 255 (clear sky 255), aqua at 195 (the sRGB cyan,
  turquoise water); red at 25, just short of the sRGB red (29) on the side away from skin; yellow
  at 100, a little below the sRGB yellow (110) so that its band is not squeezed against green;
  magenta at 340, between the sRGB magenta (328) and pinks; purple at 300, between blue and
  magenta. Band i's window is a von Mises bump `exp(k_i (cos(h - c_i) - 1))` that falls to half at
  half the mean distance to its two neighbours, `k_i = ln 2 / (1 - cos(d_i / 2))`, so narrow
  neighbours (red and orange are 25 degrees apart) get narrow windows; the windows are normalised
  to sum to 1, so moving every band alike is a global change. A gate `C^2 / (C^2 + 0.02^2)` on
  chroma keeps greys, whose hue angle is noise, out of every band. Per band, hue 100 turns by
  25 degrees toward the next band in the list; saturation scales chroma by `1 + v / 100` below 0
  (-100 is grey) and `1 + 0.6 v / 100` above; luminance scales lightness by `exp(0.3 v / 100)`.
  Each is weighted by window and gate.
- **Saturation and vibrance**, on OKLCh chroma after the bands. Saturation is the bands' chroma
  gain applied to every colour. Vibrance scales chroma by `1 + 0.7 (v / 100) m(C) s(h)`, with
  `m(C) = 1 / (1 + (C / 0.12)^2)` (dull colours move most, strong ones little) and
  `s(h) = 1 - 0.7 exp(k (cos(h - 50) - 1))`, a guard around the skin hue that falls to half at
  20 degrees from it.
- **Grayscale** comes last: the output is the grey of the colour's OKLab L, identical in R, G
  and B.

The Capture One scales are not published: contrast and saturation are read as -100..100, curves as
display values.

The fitting method takes three ideas from the LookLab of the Caduceus OM-3 project: scoring a look
on a set of test colours with greys, skin and every hue; a sparsity penalty that keeps settings the
file does not need at 0; and a close/fair/rough word for the ΔE. Everything else, including the
preset model, the test colours, the search and every constant, is our own.

## 10. On the camera (`sdk/projects/main`)

`main_looks.c` (capabilities `looks` and `pmode`): the rows. `main_looks_apply.c` and
`main_looks_frag.S` (with the body's `look_tables` facts and the `still` capability): a look's
effects while its row is current (10.1); `main_looks_wb.c`: its warmth and tint. `main_cmx.c` and
`main_cmx_base.c` (`wb_base`): the colour matrix, shared with the R/B swap. Simulator:
`tests/test_main_looks.py` (the file read and the card gate mocked, the pmode library's add wrapped
and its log checked) and `tests/test_main_looks_apply.py` (the effects on the stock image's bytes of
every table and word they check and write; the tone and sharpness tables of two looks equal
those read from the camera's RAM with the same compiler; the WB fine-tune on fake registry entries over plugin-side stored values). The rows ran
on the camera (2026-12-04: ten looks, menu and SCP strip sets, the start on the saved look over
power cuts, the option, a rejected file). The effects ran on the
camera (2026-12-04/05, stills with the silent shutter): each stage alone and all together in the
tables and in stills, a look with every parameter 0 byte-exact stock, look to look with no stock
step, the byte-exact restore, the matrix refit on an R/B swap toggle, the start on a look, the WB
fine-tune (warmer stills, the menu showing the user's steps, those steps kept over a power cut
with the look in, none under custom Kelvin), the setting-layer cache repair (10.1), and the dial
and bracketing gates. Their step sizes were checked on stills later (8).

- **Load**: once at plugin start, after the configuration is loaded and before the Picture Mode
  library starts (the start closes its adds). With the card gate open (README, Cable at run time)
  the file is parsed into an array of `FENYKL_LOOKS_MAX` looks on the loader's stack frame in the
  parser's two passes (5): per pass one `"r"` open and 512-byte `fenykl_fread` chunks fed to the
  parser, up to the first byte past `file_max`, so a huge file costs at most 65 reads. The parser
  (on the stack) copies ids and names into the looks, and the log copies the text of a
  diagnostic's line. The kept looks, their entries and entry ids are then copied into one heap
  block of 99 bytes per look, taken only when the file keeps a look and never freed (the entries
  stay installed until power-off); a refused block is logged and adds no rows. Every file up to `file_max` is read; the largest canonical file, ten looks
  with every key at its longest value, is 6000 bytes. `rpc_fread` returns 0 on error, which is
  indistinguishable from the end of the file. A read error before the end line gives a rejected
  file (`no-header` or `no-end`; in the second pass after the look diagnostics already reported);
  one after the end line goes unnoticed. A file that opens in the first pass but not in the second
  is logged as gone, with no rows.
- **Read chunk**: 512 bytes of whole 64-byte lines, aligned to 64 inside a 575-byte array on the
  loader's stack frame, that the file server writes and the parser reads only through its uncached alias, after a D-cache write-back
  per open: no cache line holds a dirty or stale copy of it, and none is shared with other data.
- **Log** (module `looks`, level from `main.log.level`): no file, a file gone before the second
  pass, a closed card gate, the option off, a rejected file and its code, a refused row, and a
  summary (bytes, looks kept, rows). Every
  diagnostic is logged with its line, look index and code (file scope as an error, look scope as
  a warning, line scope as info) and the first 40 characters of its line; past the first 40
  diagnostics they are only counted, so that a broken file does not push the boot's other records
  out of the log ring.
- **Rows**: one Picture Mode entry (`sdk/docs/pmode.md`) per kept look, in file order: id
  `look.<id>`, title the look's `name`, value 0x1C + the look's place among the kept looks (a
  rejected look leaves no gap), icon the stock mode the look's `icon` names. A row the library
  refuses (its id's hash equals another entry's) is logged; the others keep their values. A row
  develops with Natural's tables, changed by the look's effects while it is current (10.1); EXIF
  and playback say Natural.
- **Option**: `main.looks.on` ("Custom looks", default on), a row of the settings tab (L). It is
  read at plugin start only: a change takes effect at the next boot. Off: the file is not read and
  no rows are added.
- **Selection**: kept by the pmode library by id (`sdk/docs/pmode.md` 4). A look current at power-off
  starts current again when a row with its id is added at the next boot. If none is (its look
  removed from the file or rejected, no file, a rejected file, the option off), the camera starts
  on Natural and the saved selection is cleared. With the card gate closed at start the
  configuration, `pmode.id` included, is not loaded before the install either: the camera starts
  on Natural for that boot and the saved selection keeps its value until the next set
  (`sdk/docs/pmode.md` 4).
- **Sub-settings**: every look row is a `.subs` entry (`sdk/docs/pmode.md` 3, 4): while it is
  current, RIGHT on its row opens Natural's sub-settings page and the full SCP's Contrast,
  Sharpness, Saturation and Gradation cells draw and edit; the values are kept per look by the
  pmode library (by the row's id, so by look id; a new look starts at +-0 / Normal, a mono look
  gets the same four) and swapped into Natural's stores right after the look's effects switch.
  They act on a look as on Natural, since they pick among the composed tables (Gradation Auto
  included). A look removed from the file keeps its values until a new look needs its slot; a
  look's values left in the stores (a boot without the plugin, the look gone, no file, the option
  off) are replaced by Natural's own at the next plugin boot. On the camera (2026-12-04): RIGHT
  on the current look's row opened Natural's page with the look's values, the four SCP cells drew
  and edited, the values stayed per look across moves and over a boot on a look, and a boot
  without the file put Natural's own values back.
- **on_change**: one function for every look row logs `look <id> off`, hands the new current look
  (or none) to the effects, which switch the cheap stages at once (10.1), then logs `look <id> on`
  and records the current look (the id lives in the heap block, so these lines and a refused row's
  are logged as copied text, not through `%s`). It may run on the GUI task in the Picture Mode
  setter, before the stock member write (no I/O, no sleep), or on the pmode library's task (the
  start entry, drift).

### 10.1 A look's effects

While a look's row is current and the gate is open, the look's parameters (8) are compiled into
Natural's develop tables and words; otherwise every one of them holds its stock value. They are
global, so live view and every still developed meanwhile use them. Stages (the cheap ones,
sharpness to six-axis, go in in this order and come out in reverse; tone, the matrix and the WB
fine-tune follow in the tick; a look to another look goes directly, with no stock step between):

| stage | bit | target | how |
| --- | --- | --- | --- |
| Y tone | 01 | Natural's seven tone tables (contrast -2..+2, high key, low key) | in place, `A(T_s)` (8.2), so the user's contrast and gradation pick among the composed tables |
| sharpness | 02 | the sharpness gain table (11 entries) | in place (8.4) |
| Cb/Cr | 04 | the eleven Cb/Cr pair pointers the saturation step indexes | the standby one of two pair sets filled (8.3), then all eleven words to it in one masked region |
| six-axis | 08 | the fn word of Natural's six-axis entry | the standby one of two array sets filled (8.4), then the word to the fragment (`main_looks_frag.S`) that loads it and jumps into the stock fn's tail; last in, first out |
| matrix | 10 | the registry words of the three colour-matrix bases | `main_cmx`: the look's mix fitted (8.3) and copies `S x L_t x B` pointed at, as the R/B swap does |
| WB fine-tune | 20 | the registry words of the A-B (0x84F9) and G-M (0x9679) fine-tune properties, 20 steps each | copies of the stored values with the look's warmth and tint (8.3) on elements 0 (live view, preset, one-touch and underwater takes), 1 (Auto takes) and 0xF (flash light), both words to the standby copy set in one masked region |

- **Neutral stages**: a stage whose parameters are all 0 (`colour.mono` off) stays stock, so a
  look with every parameter 0 writes nothing and develops exactly as Natural.
- **When**: the three cheap stages (sharpness, Cb/Cr, six-axis) are written by `on_change`
  before the stock member write, so a change between a look and a stock mode other than Natural is
  in before live view recomputes for the new mode. Y tone is written by the plugin tick (a 50 ms
  sleep after each pass of the task loop, so the tick period is 50 ms plus the loop's work), right
  after it settles the cheap stages: composing the seven tables cost 5-11 ms per switch on
  the camera, over the setter's 1 ms budget; the switches without tone took 0.3-0.8 ms. The
  `tone` line is logged after the pass, so it comes up to one tick period plus the pass after the
  set (camera: 6-71 ms, tone loop 9-15 ms). Each table
  is composed on the plugin task's stack with no interrupt masked, then copied in one masked region
  (256 halfwords) through the uncached alias; a tone pass writes the whole D-cache back and
  invalidates it before and after the seven tables (each flush with interrupts locked). A pass with
  nothing to write (stock stays stock: no look, or a look whose tone is neutral, while the tables
  hold stock) skips both flushes and its log line. The matrix follows in the same tick through
  `main_cmx`, which refits it when the look or the R/B swap changes and moves the words from one
  copy set to the other with no stock step between. Nothing is kept per look: a look is compiled
  when it goes in (the tone map into the heap block, pairs and six-axis arrays into the standby
  sets in `.shared`, the matrix fit on the plugin task's stack).
- **WB fine-tune**: in the tick, after the matrix. While the look in has warmth or tint and the WB
  kind is not custom Kelvin (whose stills take no fine-tune, so live view keeps matching them; an
  unreadable kind counts as custom Kelvin, logged once: `wb kind unreadable: as CWB`), each tick builds the stored values plus the look's
  offsets; when they differ from the copies the words point at (a WB set, a fine-tune edit, another
  look) or a word no longer points at its copy (a registry rebuild, a move to the override table),
  the standby copy set is filled and both words go to it in one masked region, from the stored
  object or a copy of ours; any other value in either word stores nothing, puts the other word back
  and turns the stage off for the boot (`wb N: SLOT holds V: stage off`; a word whose entry is not
  the property's: `wb N: entry SLOT: stage off`). The stored values are only read: the menu shows
  the user's steps, edits land in them, and a power cut or power-off with the copies in stores the
  user's values. The words a copy was stored into are recorded; when the lookup moves to the
  override table (or back), the old word gets the stored object back, and the restore covers both
  the recorded word and the one the lookup gives now (an override entry cloned from a word holding a
  copy). Live view takes a change at the next through start (a menu exit, a capture, a mode change);
  stills at the next take. Every store and restore changes both words in one masked region, so CPU0
  readers never see them on different sets; it does not stop CPU2, which may read the pair between
  the two stores.
- **Setting-layer cache**: while prop 0xDB1[0] is set (read once by the setting layer's init), the
  setting layer caches each fine-tune usrset's object at its first access through the registry
  and then reads and writes through that pointer. A cache word that resolved while a copy was in
  would point into the copy, so edits would land there: while the copies are in, each tick puts the
  stored object over any cache word pointing into a copy (`wb cache N held V (in 1)`, counted as a
  repair; an edit made in the tick before is lost); while they are out, each tick clears any to 0
  so they resolve again (`(in 0)`), which also catches a word filled from a copy just before the
  restore. Words still 0 are not filled. Watched: the cache words of all 40 usrsets the ROM's
  usrset table (0x603AA9E0) maps to the two properties, one per element (A-B 0x27, 0x5B-0x60,
  0x90, 0xD4, 0xD5, 0x152, 0x23E, 0x240, 0x392-0x398; G-M 0x84-0x8A, 0x91, 0xD6, 0xD7, 0x153,
  0x23F, 0x241, 0x3AB-0x3B1), not only those of the elements read: on the camera, opening the WB
  page list with a look in filled the twelve words of page 1's preset rows (A-B 0x5C-0x60, 0x152;
  G-M 0x86-0x8A, 0x153) with addresses in the copy; later, with the copies out, page 2, a CWB set
  or live view under CWB (not separated) filled those of the current, Flash and one-touch
  elements. With all 40 watched (camera, 2026-12-05), page 1 and then page 2 opened with a look
  in filled 12 and 10 words in the copy, each put back to the stored object by the tick and
  logged once; after the look went out all 40 held 0 or the stored object. The cost is 40
  uncached reads per tick; each repair is its own masked region.
- **Live-view recompute**: Natural and the look rows share one develop key, and live view
  recomputes its key-gated stages (sharpness, Cb/Cr, six-axis) only when the key changes, so a
  change between them would show only at the next recompute (a menu exit, a capture, a mode
  change). At the end of a tick in which one of those three stages changed (a set, or a gate
  change with a look's stages in), the tick posts `fenykl_look_lv_recompute` (body.h, look_tables):
  on CPU2 it resolves every MVR module handle, and in each module whose cached key is Natural's it
  writes the init key back, so the next live-view job recomputes them. The answer is collected in
  a later tick, with no wait; sets in one tick, or while a post is unanswered, share one post. An
  answer that found a module and wrote none (its key was not Natural's at that moment: a job with
  another key in flight, or the last invalidation not consumed yet) posts again, up to 3 posts per
  change; one that found none is final (live view is not running: in the menu and in playback
  CPU2 finds no module, and live view's restart computes everything). A refused post (the
  firmware's cpucall slots full) is tried again every tick, up to 20 in a row. A post with no
  answer after 2 s is lost (the firmware's full cpucall ring drops a post yet reports it posted)
  and not posted again; the next change posts. A lost post holds a shared cpucall slot for the
  boot, so after 3 losses, or 20 refused posts in a row, the recompute is off for the boot. No GUI
  gate: Live Control's strip is
  not a live-view super state, and a post outside live view writes nothing. Tone (written in
  place) shows within a tick and the matrix within about 1-2 s without it; the WB fine-tune is not
  in the cache, so it still waits for the next through start (above). On the camera (2026-12-08),
  with a diagnostic build posting the same CPU2 code (without the per-handle interrupt mask)
  from a bench trigger and automatically at every change of stages: Ember <-> Glass Mono in the Live Control strip read right within 100 ms
  in 52 of 52 chroma-checked changes (22 bench, 30 automatic, also 150 ms apart), with no
  frame-rate cost, no error line, and a still 0.5 s after a recompute right. The main build on the
  camera (2026-12-08): Ember <-> Glass Mono right within 155-368 ms of the key in 41 of 41 sets
  1.2 s apart and in 10 of 10 fast runs (150 ms steps), long scrolls across Natural and the pixel
  rows right at rest, Neon Pop's saturation shown in the strip, the same frame rate as switches
  between stock rows (54.8/s), 184 posts all answered (median 105 ms from the set), none lost or
  refused, a menu round trip posting nothing and a playback round trip's posts finding no module.
  A move from a look to a stock row other than Natural posts 3 times and writes nothing (the
  retry has no entry gate).
- **Ready**: the first tick after the Picture Mode entries are installed reads Natural's seven stock
  tone tables into a heap block and checks each against the image's FNV-1a, checks the sharpness
  table, the eleven pointer words and the six-axis entry (key, fn word and the tail's first word),
  and logs `ready: failed stages XX`. A stage whose check fails is off for the boot (`stock ...`
  line). It also checks the setting-layer cache flag (prop 0xDB1[0]; 0 or unreadable: `wb cache
  flag F: stage off`, F 0 or -1, and the WB stage off for the boot, since the setting layer would
  then read and edit the copies) and records the two fine-tune properties' stored objects (entry
  head and a DRAM object, else `stock wb N: slot S obj O` and the WB stage off for the boot). Until
  then a set or the start entry is recorded and applied by that tick.
- **Heap block**: 4098 bytes (the seven stock tone tables and the tone map), taken at start when
  the file added a row, never freed. Refused: `heap N B refused: no effects`; the rows stay and
  develop as Natural.
- **One writer**: the setter, the library task and the tick may all want a change. Each records
  the wanted look under a masked region; for the cheap stages the first takes a busy flag and writes
  until the state it wrote is the wanted one, a context that finds the flag held leaves the work to
  the holder (counted as `defer`). The holder may be preempted only between masked regions (one per
  table or word group). Y tone has one writer, the tick, outside the busy flag: it reads the wanted
  look under the mask and passes over the seven tables until the look it wrote is still the wanted
  one, so a set during a pass is in by the end of that tick (a set after the pass, by the next
  tick). Both loops stop after 3 passes in one call (3 switches of the cheap stages, 3 tone passes
  in one tick), so sets landing in every pass cannot hold the task: the rest is the next tick's
  (`settle: 3 passes, rest next tick`, `tone: 3 passes, rest next tick`, each logged once a boot
  and counted in the status). Only CPU0 writes; `on_change` does not run on another core
  (`sdk/docs/pmode.md` 2).
- **Ownership**: before each write a target must hold its stock value or our last write, else that
  stage is off for the boot (`... : stage off`) and what the pass wrote is put back. A restore puts
  stock back where a target holds ours and leaves one that holds neither (`... not ours: left`).
  While a look is in, the tick reads the eleven pointer words and the fn word: one the firmware
  rewrote is logged once (`..., not ours: left`) and left alone; the next switch takes one rewritten
  to stock back.
- **Gate**: open while there is no picture-mode / ART bracketing (property 0xD191 is 0), the mode
  dial is on P, A, S or M and neither playback nor an edit screen has closed it; closed, every
  stage is stock within one tick (`gate closed`), and the current look goes back in when it opens
  (`gate open`). An unreadable bracketing property closes it (`bracketing unreadable: gate
  closed`, once).
  Playback and edits: looks apply only while shooting, so an in-camera RAW Data Edit develops
  stock (a look left in would reach it: Vivid at contrast 0 shares Natural's tone table). The tick
  closes the gate when the GUI is in playback (super state 6, `fenykl_gui_playback`) or on an edit
  screen (super state 3, `fenykl_gui_edit`: the edit menu 0x0302, the RAW Data Edit preview
  0x0303) and no still is in flight, as `fenykl_shot_cond` reads it: no block of the still pool
  PRIM in use (`still_used`; a frame holds its block from the capture through develop, encode and
  the card write; a block of the imgwork reserve counts too unless the reserve is claimed, bit 0
  of u16 0xA1C2B04C, since `imgbuff_alloc` tests only the in-use mask and a take may sit there),
  takes not sent to pool 0x2700 (prop 0xE951 at 0, `still_shared`) and no pool over PRIM block 0
  in use (`other_used`, among them the take alternatives 0x0600, 0x0800, 0x2700, 0x3E00). So a
  burst or a still still developing when playback or an edit screen starts keeps the look until
  it is written. Once closed it stays closed, whatever the pools or the screen, until the GUI is
  in a live-view super state again (super 1, any state). An edit reached and done without the
  pools ever reading idle keeps the look: it fails open, no still develops stock. Both routes to an edit close
  the gate. From playback (camera, 2026-12-08): PLAY goes 0x0108 -> 0x0601/0x0602/0x0608 (the gate
  closes there), OK -> 0x0302, RAW Data Edit's preview is 0x0303, and the develop is stock. From
  live view through MENU > Playback Menu > Edit, the GUI goes 0x1102 -> 0x0302 and stays in super
  3 through the picker, RAW Data Edit and the save, never reaching super 6 (camera, 2026-12-08):
  with the gate closed on playback only, it stayed open there and the develop took the current
  look. With the edit screens closing it, that route logs `gate closed` at 0x0302 and develops
  stock, and the gate stays closed through the Playback Menu list until live view (camera,
  2026-12-08). Rec View stays 0x0108 (live
  view; camera, 2026-12-08), so it never closes the gate. Movies take the look too: a clip
  recorded with REC, the dial on P/A/S/M, carries it, the GUI staying 0x0108 (camera,
  2026-12-08). Also on the camera (2026-12-08): two silent bursts of 10, PLAY pressed as soon as
  the camera took it (it ignores PLAY while a burst is written), every frame with the look and
  `gate closed` 3-5 s into playback; the first still after leaving playback with the look. Not
  yet checked on the camera: the pools during a RAW Data Edit and the pools over block 0 during
  playback (one held there keeps the gate open). A dial move to ART or MOVIE also leaves the entry (ART through the pmode library's
  drift, MOVIE through a set of Natural; `docs/pmode.md` 5, 7): back on P/A/S/M the camera is on Natural, with Natural's own sub-settings (a swap the dial's
  mode change dropped is written again once the change is over, `docs/pmode.md` 3). On the camera
  (2026-12-04/05): the dial gate (ART: every stage stock; back on M: Natural); bracketing on with
  a look current: `gate closed`, every stage stock; off again: `gate open`, the look back in; the
  dropped swap, with the mode change's lock byte forced to 1, written within one tick of the byte
  going back to 0.
- **Log** (module `looks`; the matrix under `rbswap`): `look N in: XX, failed XX` per switch of
  the cheap stages (N the look's index in the file's kept looks, -1 stock; the cheap stages now
  holding it and those off for the boot); `tone N in: XX, failed XX` per tone pass in the tick that
  writes (XX 01 or 00: the tables hold the look, tone off for the boot); `lv refresh: stages XX`
  at the end of a tick in which stages changed; `lv recompute: ctx XXXX, written XXXX` per
  answer (the module handles with a ctx, those whose key was Natural's and is now invalid),
  `lv recompute: post N` (warning, once a boot) for a refused post, `lv recompute: post lost (N)`
  (warning) per lost post, `lv recompute: off, N posts lost` or `lv recompute: off, N posts
  refused in a row` (warning, once) when it stops;
  `matrix look t T swap S` per fit (T the fit's t, 128 = unchanged; an error line with L the
  identity when no t fits), `matrix look: no base/light matrix: off`; `wb side K: [0] AB GM` per
  store of the fine-tune words (the copy set and element 0 of both). Status, every 30 s:
  `apply: in N stages XX failed XX gone XX` (stages and failed include tone's bit), `sets N defer N
  switch N refresh N`, `lv posts N forced N retries N` (recompute posts, answers that wrote,
  posts again after an answer that wrote none), `lv lost N refused N, off O` (lost and refused
  posts, 1 when the recompute is off for the boot), `set max N us, gate G, cap N` (the longest `on_change` switch since the
  start, budget 1 ms on the setter's task; the switch loops that stopped at the pass cap),
  `tone N cap N, max N us, mask max N us` (the look the tone tables went to, the ticks whose tone
  loop stopped at the cap, the longest tone loop of a tick and the longest masked table copy; the
  flushes' interrupt-locked time is not in mask max) and `wb in I
  off O resyncs N repairs N` (the fine-tune words on copies, the stage off, stores while in, cache
  words repaired). `set max` is wall time, so it includes interrupts and other tasks: on the
  camera a switch cost 0.3-0.85 ms of its own, each of its three interrupt-locked flushes 132-155
  us, while sets from the Picture Mode strip measured up to 5.7 ms (4 of 10) when interrupts held
  off by a flush ran at its unlock or other work preempted the unmasked parts; menu sets stayed
  under 0.85 ms.

### 10.2 Not done yet

- **ISO LOW: no tone** (a known limit of this version). At ISO LOW a look's tone sliders
  (contrast, shadows, midtones, highlights, blacks, whites) have no effect, in stills and in live
  view (camera, 2026-12-09); every other stage still applies. A still at Auto ISO 125 showed the
  same (live view below 200 under Auto ISO not checked). Natural's group-0 tone picker
  0x604B9C1D, at contrast 0, calls 0x604BDD42(job), and the branch at 0x604B9D16 takes the
  identity table 0x605D8144 when it returns 0, as it does at ISO LOW. That table is not one of the
  seven a look writes (8.2). The camera's Contrast +-1/+-2 picks do not make that call, so stock
  Contrast still works at LOW (a look's tone over them at LOW was not checked). Use ISO 200 or
  above, or Auto ISO that stays at 200 or above.
- **RAW white balance**: the look's warmth and tint go in as a WB fine-tune, so a RAW taken with a
  look records them in its white balance, along with a different colour matrix. On the camera
  (2026-12-08) a RAW taken with a look recorded WB levels 386/544 against 376/674 without it, WB
  bracket 6 4 and another ColorMatrix. RAW Data Edit develops stock (10.1) but from that white
  balance, so its result comes out warmer; a desktop converter's as-shot WB is expected to as well
  (not checked). Set the WB in the converter for a neutral result.

- **Live-view recompute** (10.1): not run during a movie; Live Control offers no Picture Mode
  strip while recording (camera, 2026-12-08), and a clip started 1.1 s after a set carries the new
  look (a look set while recording by another route would recompute the recorded frames from the next one on, if the
  movie path uses the same module). A lost invalidation (a job's writeback landing after the
  write) leaves the key as a consumed one does, so the answer cannot show it: not seen on the
  camera, not retried. The WB fine-tune still waits for the next through start.
- **Calibration** (8): the clip side of blacks and whites (blacks < 0, whites > 0) is not checked
  on stills, and the lift side's step is not tuned to a target. The six-axis steps are measured on
  weak colours and the sharpness steps on in-focus text (8.4). AdobeRGB gets the sRGB-based
  six-axis arrays.
- **A still developing during a change** may read some tables of the old look and some of the new
  one; not checked. A still developed in the first tick after a switch takes the previous look's
  tone (or stock) with the new look's cheap stages. CPU2 (live view) and a CPU0 reader preempted
  inside a table can see one table half old, half new during its copy; the copy is one masked
  region of 256 halfwords instead of a composition, so the window is much shorter than when the
  setter composed the tables in place, the exposure otherwise the same. The mask does not cover
  the D-cache: the tables are written through the uncached alias and the cache is flushed only at
  the pass's start and end, so a CPU0 reader through the cached alias that loaded some of a
  table's lines during the pass (before that table's copy) reads those lines of the old look and
  the rest of the new one until the closing flush. Which alias the firmware's readers use was not
  checked.
- **First draw of a fine-tune row while a look is in**: a cache word filled from a copy holds it
  until the next tick's repair, so a WB page row drawn by that same access shows the copy's value,
  which differs from the stored one on the elements read (Flash's row on page 2; Auto's on page 1
  if its word was not resolved before). Seen on the camera (2026-12-05): WB page 2 opened for the
  first time with a warmth look in drew Flash's row at the copy's A-B step; reopened, it showed the
  stored step. Auto's word was resolved before the look went in.

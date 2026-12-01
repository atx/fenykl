# Pixel-art Picture Modes (`projects/main/main_pixel*.c`)

Experimental, E-M10 II v1.4 only. Three Picture Mode entries in the stock Picture Mode list
(`docs/pmode.md`), each developing as Natural; while one is current, every eligible JPEG still is
turned into pixel art on its developed YC by DSP kernels (`docs/dsp.md`) inside the still pixel hook
(`docs/still.md`), before the JPEG encode, and its Rec View shows the same look (section 6.4).

Status (section 7): the live-view preview, the stills and the Rec View ran on the camera with the
three looks. The kernels are generated at build time (section 5).

## 1. The looks

All three work on a 640 x 480 "4x image" and a 160 x 120 grid of 4 x 4-pixel cells, the size of the
LCD's live view, so a still shows the same cells, relative to the frame, as a preview would.

| entry (id, API value) | title | look |
|---|---|---|
| `pixel.crisp`, 0x16 | Pixel Crisp | per cell a median/contrast-aware colour, an S-curve grade, a dark "ink" line on strong edges, 24-level RGB posterize with a 4 x 4 Bayer dither |
| `pixel.arcade32`, 0x17 | Arcade-32 | the same front end; a 32-colour palette taken from the image itself, pair-wise Bayer dither between the two nearest entries |
| `pixel.handheld4`, 0x18 | Handheld-4 | ink, then auto-contrast (3rd / 97th percentile) onto 4 green tones with a Bayer dither |

Per look the DSP kernel computes everything per cell; the CPU computes the few parameters that need
the whole frame (section 2).

## 2. The still pass

The still hook calls back on REC_IMAGE with the developed YUYV 4608 x 3456 (pitch 9216) and free
scratch memory in the same two-stage block (`docs/still.md` 1). `mpx_still_run` then runs five
stages, each DSP jobs of one kernel, one job at a time (`fenykl_dsp_run`); the kernel is loaded into
the DSP module's one image at the start of its stage (stats and look load the same kernel: the
second load does nothing, so a still decodes three kernels, Crisp's too):

| stage | kernel | jobs (`main_pixel_abi.h`) | what |
|---|---|---|---|
| ready | | | the YC must be 4608 x 3456, pitch 9216, scratch at least `MPX_SCR_SIZE` (about 1.3 MB); the still kernels' tables into scratch; waits up to 250 ms for the DSP module (the live-view stage, section 6.1) |
| decimate | `pixelart_still_decimate` | 12 x 8 groups | YC -> the 4x image in scratch: box means of widths 7,7,7,7,8 in both axes (a group: 36 still rows -> 5 rows) |
| stats | look kernel | Crisp: none; else 1 x 120 grid rows | the look with neutral parameters, for its stats side output, one zero-padded 512-byte row per grid row: Handheld-4 the inked Y per cell (160 B), Arcade-32 the graded planar Y, Cb, Cr (3 x 160 B) |
| params | (CPU) | | Handheld-4: `lo` (3rd percentile, at most 191, so a flat bright frame maps to the brightest tone), `gain` = (255 << 10) / max(hi - lo, 64); Arcade-32: 4 x 4-cell means (1200 samples), weighted median cut to 32 boxes, five weighted Lloyd steps, chroma boost 1.10, the darkest and brightest entries anchored to the 0.7 % / 99.3 % samples, sorted by Y then Cb |
| look | look kernel | 1 x 120 grid rows | the look with those parameters into a second 640 x 480 buffer in scratch (the side output is written again) |
| expand | `pixelart_still_expand` | 6 x 16 groups | the cells back over the YC: 28-30 x 28-29-pixel blocks, cell edges on YUYV pairs |

The still kernels' job sizes are half of what their emulation allows (16 and 32 groups at about
5.4 ms per job; the plugin's 8 and 16 groups emulate at about 2.8 ms), as the first ETIMEOUT turns
the DSP off for the boot; the look kernels emulate at 2.4-3.6 ms for the whole frame. Scratch layout (from `yc.scratch`): stats 60 KB, two 16 KB table
slots, the decimated image, the look's output (614,400 bytes each). Every image address handed to the DSP is the uncached alias; the CPU reads the stats
through it too, so the pass needs no cache work.

Any failure returns < 0 and the hook develops the still again from the raw data: the stock Natural
still, never a half-written YC. Failures: a DSP status (`FENYKL_DSP_*`, -1..-9), a refused load, the
time cap (1 s for the whole pass, checked before every job), the DSP not ready within 250 ms, a YC
of another size. After the first ETIMEOUT or EWEDGE the DSP module is off for the boot (`docs/dsp.md`
4): the plugin task disarms the hook, logs it once, and stills stay stock until power-off.

### 2.1 The parameter blocks (`main_pixel_abi.h`)

Little-endian, static asserts on every offset. **Look kernels**: 1 KiB, `struct mpx_look_param`.

| offset | field |
|---|---|
| 0x00 | u16 look (1 Crisp, 2 Arcade-32, 3 Handheld-4) |
| 0x02, 0x04 | u16 grid width, height (160, 120) |
| 0x06, 0x08 | u16 gy0, gy1: the job's grid rows [gy0, gy1) (Bayer phase, edges) |
| 0x10, 0x12 | u16 Handheld-4 `lo`, `gain` |
| 0x14..0x1F | Handheld-4 palette, planar Y[4], Cb[4], Cr[4] |
| 0x20..0x7F | Arcade-32 palette, planar Y[32], Cb[32], Cr[32] |
| 0x80 | u32 magic 0x31415850 ("PXA1") |
| 0x84, 0x88 | u32 src, dst: row 0 of the 640 x 480 images |
| 0x8C, 0x90 | u32 src, dst pitch |
| 0x94, 0x98 | u32 side output base (0 for Crisp), pitch (>= 512, or 0: every row onto one) |

The kernel reads strips gy0 - 1 .. gy1 (clipped) for its ink halo and writes output rows
4 gy0 .. 4 gy1 - 1 and side-output rows gy0 .. gy1 - 1.

**Decimate and expand**: 256 bytes, `struct mpx_still_param`: 0x00 magic 0x31445850 ("PXD1") /
0x31455850 ("PXE1"), 0x04 src and 0x08 dst (the job's first rows), 0x0C / 0x10 pitches, 0x14
groups, 0x18 the kernel's constant table (DRAM, uncached: the plugin copies it into scratch for each
pass), 0x1C expand's last source row (its prefetch clamp; 0 for decimate). A job covers whole
groups, so it starts at pattern phase 0.

All addresses are the uncached alias.

### 2.2 The look kernels in place

A look job may write its output over its source: dst = src and dst pitch = src pitch, for **one
job over the whole grid** (gy0 0, gy1 the grid height). Split jobs in place are wrong: a job from
gy0 > 0 reads strip gy0 - 1 for its ink halo, which the job above has already overwritten (and
bottom-up order breaks the lower halo instead).

Why one job is safe, from the strip loop (`lv.py`): strip k (source rows 4k..4k+3) is read from
DRAM exactly once, by its four row loads, handed in iteration k - 1 (strip 0 before the loop) and
waited for at the end of that iteration's phase A. Everything after works in lane memory: the
CAD-YC of strip k into ring slot k, and the up / down rows of grid row k from slots k - 1 and k + 1.
Output rows 4k..4k+3 are stored in iteration k + 1, phase B, after the loads of strip k + 2 have
landed, and those stores are waited for before iteration k + 2 hands the loads of strip k + 3.
Hands and waits pair up (4 loads, 4 waits; 4 or 5 stores, 4 or 5 waits), so a load and a store are
never outstanding together, and every row is stored only after its own strip and both
neighbours' were read. Rows are stored top to bottom, four per grid row. The emulator agrees: in
place on a live-view block the output and side output equal the job into another block and the
reference, the bytes verified (no store overlapping an outstanding load), with the same words and
time (`tests/test_pixelart_kernels.py`).

**Geometry.** The kernel takes the grid height, the job rows, the addresses and the pitches from
the block; the width is fixed at 640 pixels (160 cells, 1280 bytes per row, also the lane-memory
banks). The caller folds the start offsets into src and dst (16-byte aligned: the stream engine
drops the low 4 address bits); the height must be a multiple of 4. LCD still live view, the frame
T (rows 0..479 of its 1920 x 1080 x 2 pool block, pitch 3840, the 640 x 480 image at x 40): src =
dst = T + 80, pitches 3840, grid height 120. The movie request (404 rows from row 38) would be a
grid height of 101 and src = T + 38 x pitch plus its x offset in bytes: fine for the kernel when its image
is 640 pixels wide; any other width needs a kernel of variable width. Movie stays stock.

**Side output** (Handheld-4 and Arcade-32; the CPU fits the next frame's parameters to it): 120
rows of 512 bytes, at the block's stats address and pitch. On T, rows 960..1079 of T's own block
at pitch 3840 hold it (the 512 bytes at x 0 of each row; the emulator test's layout), so the
caller needs only T and the pitch; that these rows are idle in LCD still live view is
**inferred**. They rotate with T: the CPU reads the stats of frame n from frame n's block,
before that block is T again (2 or 3 blocks rotate; section 6.1). A fixed buffer
of 61,440 bytes at pitch 512 is the alternative when the block's rotation is not known; a 1 KiB
reply block is too small.

**Time** (emulated minimum, one job over the whole frame at the still-LV geometry, in place or
not): Crisp 3.03 ms (484,632 words), Arcade-32 3.61 ms (584,912), Handheld-4 2.43 ms (364,435),
against a frame of 16.7 ms (60 per second). Single jobs jitter by up to 1.5 ms on the camera.

## 3. Use from the camera

- Shooting Menu 1 > Picture Mode (or the SCP strip): the last three rows, Natural's icon. The
  entries are three `FENYKL_PMODE` declarations; the pmode library's task installs them at boot
  (log module "pixel": `picture mode start 0`; module "pmode": `installed 3 entries`).
- Nothing touches the DSP or the REC code until an entry is first chosen: then, with live view up,
  the palette task (section 6.1), `dsp init`, a trial load of the five kernels (`kernel <name>: N
  words from B bytes`) and the still hook install (`still hook 0`).
- Stills are armed (`stills armed (look L)`, L 1..3 in the table's order) while an entry is current, the mode dial is on P, A,
  S or M and the DSP module is on. Arming keeps the imgwork heap planned (`docs/still.md` 1a: the 3-block reserve mask of
  mode 2 set while armed; takes probably still use all 12 blocks, but a two-stage develop needs blocks 9..11 free),
  so it and the disarm wait for REC idle: the plugin task tries again every tick until the library takes
  the request. Each change logs `plan on/off: imgwork mode M, reserve X` (module "still") and `stills armed/disarmed
  (look L)`, the latter with `, waiting for REC idle` when the plan follows later (a disarm's latch is off at once). A
  patch error ends arming for the boot: `stills arm: E, stock for the boot`, or after a failed disarm `stills disarm:
  E, stock for the boot, imgwork plan left on` (stills stock, the mode-2 plan kept for the boot).
- Per still: `still look L: T ms`; on failure `still: <stage> <code> after T ms: stock still`.
- The status line every 30 s: the stills run, done and failed, the last error and its stage, the
  DSP module's jobs, OKs and errors.

## 4. Limits

- **The gate of the still hook** (`docs/still.md` 3): JPEG (LN; RAW+JPEG's JPEG inferred), single
  drive, no bracketing, the Base sequence, at most one PRIM block in use; plus the mode dial on
  P/A/S/M. A still outside it is a plain Natural still. The pass itself refuses any YC but LN
  4608 x 3456 (other sizes, aspect ratios and the digital tele-converter: stock).
- **Rec View** is developed separately from the raw data (REC_VIEW) and pixelized on its own 640 x 480
  frame with the preview's parameters (section 6.4), so it matches the JPEG up to the resampling and,
  for Handheld-4 and Arcade-32, the parameters (the still fits them to its own frame). LCD and 4:3
  only: on the EVF, HDMI, other aspects, and whenever the DSP is held by a still pass, it shows the
  Natural frame. Playback shows the JPEG with the look.
- **EXIF** says Natural (the entries store Natural's props).
- **Time**: the routed develop adds ~0.13 s to a still. The pass's DSP jobs emulate at about 55 ms
  (decimate 12 x 2.8 ms, look 2 x 2.4-3.6 ms, expand 6 x 2.8 ms); its three kernel loads take
  100-170 ms each as the look kernels do on the camera (section 6.1). The pass took 230-265 ms
  (Crisp), 237-272 ms (Handheld-4) and 327-345 ms (Arcade-32) per still, mechanical and silent
  alike [camera, 2026-12-01]; capped at 1 s. A
  failed pass costs the stock develop on top (~0.4 s).
- **Memory**: the plugin image and `.bss` must end below 0x60E0C000. The DSP image is outside the
  plugin (`docs/dsp.md` 3). Each kernel's word count and packed size are in its generated header
  (section 5); the still kernels' tables are stored as they are.
- After the DSP module turned itself off, a job of ours that never ended may still be queued and
  could write later into a YC block the firmware has reused (`docs/dsp.md` 4, EWEDGE). Power-cycle
  after an EWEDGE.

## 5. The kernels

The kernels are Python, written with `fenykl.dsp`, in the package `projects/main/pixelart/`:
`lv.py` the look kernels (Crisp, Arcade-32, Handheld-4), `still.py` the still's decimate and
expand, `gen.py` the generator. `fenykl plugin build` runs it (plugin.toml `[generate.pixelart]`,
`README.md` Generated sources) on every build into `OUTDIR/<camera>/gen/pixelart/`, which is on the
include path:

- `pixelart_{crisp,arcade32,handheld4,still_decimate,still_expand}.h`, one packed body each:
  `static const struct fenykl_dsp_kernel pixelart_<name>` (the body's 64-byte slots compressed,
  its word count, the CRC-32 of its words; `docs/dsp.md` 3), the still kernels also
  `pixelart_<name>_table[]` (at most 16 KB) and their parameter block magic, which
  `main_pixel_kernels.c` checks against `main_pixel_abi.h`.

The generator checks each body against the SDK's admission rules (`docs/dsp.md` 3) and that the
packed bytes decode to its slots; it needs the standard library and fenykl only and takes under a
second. `tests/test_pixelart_kernels.py` runs every kernel strictly on the emulator and compares it
byte for byte with the integer reference (`tests/pixelart_ref.py`; the emulation harness is
`tests/pixelart_emu.py`). Job sizes are the `MPX_*_JOB_*` constants in `main_pixel_abi.h`.

The test vectors in `tests/data/pixelart/` (the stats side output of a look job and the look
block the CPU builds from it) are checked against the reference by `tests/test_pixelart_vectors.py`,
which also states where each case's stats come from; `main_pixel_cpu.c` reproduces every block in
the simulator (`tests/test_pixelart.py`).

## 6. Live view (`main_pixel_lv.c`, `main_pixel_track.c`, `lib/lvc1_em10ii.c`)

While an entry is current and **Pixel preview** (tab L. Fenykl, group "Pixel art", option
`main.pixel.preview`, default On) is On, the live-view DSP stage (`docs/dsp.md` 7) runs the current
look's kernel in place on each LCD live-view frame T before MVR flips T to the panel. LCD only:
EVF and HDMI show stock live view.

### 6.1 The path

- **The program.** One job over the whole grid (section 2.2): src = dst = T + 80 (the 640 x 480
  image at x 40), pitches 3840, grid height 120, gy0 0. The wrapper writes the src and dst words
  (0x84, 0x88) from T before each start; Handheld-4 and Arcade-32 also the stats word (0x94) =
  T + 960 x 3840, a side-output fix, pitch 3840: rows 960..1079 of T's own block. That those rows
  are idle in LCD still live view is **inferred**. Each look has its own 1 KiB parameter block, so
  a look change is another request for the stage.
- **The controller** (plugin task, every main tick of 50 ms) arms the stage with the look's
  program while every gate holds (6.2) and disarms it, every tick, while one fails. The arm first
  arms the early-flip flag and answers WAIT until it settled (`off: busy, flag`, a few frames, more
  after MENU or playback while live view refills; 4 s of WAIT: one warning, disarm and the
  watchdog's pause); the flag goes off at the first tick 100 ms after the stage's disarm, after a
  still pass at its end (`docs/dsp.md` 7). While armed:
  - **Watchdog:** the stage's setup count (one per frame, run or not) unchanged for 250 ms
    disarms; the stage stays off for 2 s, then arms again. Stock live view stops for up to
    ~140 ms when AF ends, also without the stage [camera].
  - **Look change:** disarm; the arm of the new look answers EBUSY until the stage is idle (no
    setup for 100 ms after the disarm), then arms it.
  - **Lost run:** a stage job past the cmd 0xE bound (0xA111) shows as a run whose T MVR did not
    flip; the stage stops starting programs at once, the controller disarms and pauses 2 s as
    the watchdog (log warning `lost run on T ..., lost N: pause`). The arm after a second lost
    run within 10 s of the one before answers ELOST and the preview is off for the boot (log
    error `lost runs, arm -26: off for the boot`). An arm error (other than EBUSY) and an install
    error end it too.
- **The shot.** The still pass (REC_IMAGE, priority 55 as the plugin task) and the Rec View
  (REC_VIEW, 25) are the two parts of a shot: each begins its part, which disarms the stage, waits
  for the DSP module (`fenykl_dsp_ready`) up to 250 ms, and ends its part. The wait covers an arm
  the part preempted inside its kernel load (100-170 ms on the camera; after a still pass the
  image holds the expand kernel, so the arm reloads), which then sees the shot and disarms, and
  the stage's hold of 40 ms after its disarm and its last start (`docs/dsp.md` 7). Past the wait
  the still or view stays stock (log warning `still: DSP not ready in 250 ms`, `view: DSP not
  ready in 250 ms`). The controller does not arm while a part runs nor for 500 ms after the last
  end: within a shot the Rec View replies about 190 ms before the still pass starts [camera], and
  the next shot's Rec View can come during or after the pass. It checks the shot again after each
  arm. The install, which may sleep, runs before the first check.
- **Parameters.** The first frames of a look use the defaults: Handheld-4 `lo` 0, `gain` 1020;
  Arcade-32 DawnBringer 32. Between two jobs (the last run's T is MVR's last flipped block: its
  job has ended, and T is not run again before the next setup but one) a tick rewrites the look
  block's parameters (bytes 0..0x7F, each word once) and reads the stats side output of that run
  from T's rows 960.. (a run during the read is not checked for: Known limits). Handheld-4: `lo` /
  `hi` from every read (the still's function), smoothed (EMA 1/4, 2-code deadband). Arcade-32: at most every 4th tick the 4 x 4 cell-block means go to the palette
  task (priority 58, below REC_IMAGE and the watchdog), which compares an 8 x 4 descriptor with
  the last one: under a mean difference of 3.5 nothing is fitted, over 18 the new fit replaces the
  palette, between each entry is blended (EMA 1/4) with its nearest unused new entry.
- **Known limits** (cosmetic, one frame at most): a job that starts during the rewrite of the look
  block may see old and new parameters mixed; a stats read during a run blends two adjacent
  frames' stats, which both looks smooth (by design: there is no torn-read check).

### 6.2 Gates (every tick)

A pixel entry current with the preview On; the DSP module started (an entry chosen once with live
view up) and not off; no still pass or Rec View (the stage stays armed through a half-press and
disarms for the shot); the live-view gate `fenykl_lvfx_gate`
(plain still live view on the info panel, no magnify, dial on P/A/S/M, not movie, display live,
the LCD, the 720 x 480 window with the 640 x 480 image, a pool); the stage's MVR state
`fenykl_lvc1_route` (no movie gate, no stock focus peaking, no IMG_POST route, a valid record
index); not in the watchdog's pause. After an ETIMEOUT or EWEDGE the DSP module is off for the boot and so is the
preview.

### 6.3 Log and counters

Module "pxlv": `look L` on an entry change, one line per change of the state: `armed look L`,
`off: <reason>` (off, dsp, shot, live view with the lvfx reason, route with
the stage's, busy (`flag`: the flag settles; `look change`), watchdog pause (`flag`: the flag did
not settle), dead). Warnings, each followed by the 2 s pause: `watchdog: setups N unchanged T us,
trip N`, `lost run on T (a job past the bound), lost N: pause`, `flag unsettled 4000 ms: streak
N, pool N, in flight X: pause`. Errors that end the preview for the boot: `stage install E: off
for the boot`, `arm E: off for the boot`, `lost runs, arm -26: off for the boot`. The status every
30 s: the state, the controller's arms, disarms, busy answers and watchdog trips, the stage's
setups, runs, refusals and lost runs, the stats reads with Handheld-4's `lo` / `gain`, the palette
fits and skips.

### 6.4 Rec View (`main_pixel_recview.c`, the still library's Rec View callback)

REC_VIEW (CPU0, priority 25) develops each shot's Rec View from PRIM into a display buffer, then
replies, and the view appears on img2 about 0.23 s later [camera]. The still library's Rec View
callback (`docs/still.md` 7) runs between that develop and the reply, for an armed shot whose still
the hook will take (the still gate's settings, JPEG only, the L size, no digital tele-converter, one
PRIM block in use), with the view area: on the LCD with 4:3 a 640 x 480 YUYV image at x 40 of a
1920-pixel buffer, pitch 3840 [camera], the layout of the preview's frame. With **Pixel Rec View**
(tab L. Fenykl, group "Pixel art", option `main.pixel.recview`, default On) On:

- **Gate:** a pixel entry current, the LCD, 640 x 480, pitch and base 16-byte aligned; else the
  stock view (`view: stock, <why>`; the library's refusals as `view ..: stock, <why>`, module
  "still").
- **DSP:** the callback begins its part of the shot, which disarms the live-view stage (6.1). A
  still pass running skips at once (a load of ours would make the pass's next job fail).
  Otherwise the callback waits, sleeping, up to 250 ms for the stage's hold or an arm it preempted
  (`fenykl_dsp_ready`), then loads the look kernel (a no-op while the stage left it loaded; after a
  still pass the image holds the expand kernel and is rebuilt) and posts with no sleep in between.
  Skips: the DSP not ready in time or off, a refused load or submit, or wait and load together
  past 300 ms. The job's end comes only from its own callback (`fenykl_dsp_check` for overdue),
  never `fenykl_dsp_wait`, which would also wait on a still-pass job posted while REC_VIEW
  sleeps.
- **The job:** one job of the look kernel over the whole grid, **in place** (source = destination
  = the view: each 4-row source strip is read before any output row over it is written; checked on
  the DSP emulator for all three looks), with the preview's current parameters (Handheld-4 `lo` /
  `gain`, Arcade-32's palette; the defaults and DB32 when the preview shows another look). The stats
  side output of Handheld-4 and Arcade-32 goes to one 512-byte row at pitch 0, which nothing reads.
- **Latency:** wait (up to 250 ms, only right after the stage ran) + load (both in the 300 ms
  cap) + the job (~2.4-3.6 ms emulated). A posted job is always waited for, also a slow one: the
  view is never developed again while the DSP may still write it. Worst case the cap and then the
  module's bound before EWEDGE, up to `queue_ms` (200) + 20 ms to the job's start and 20 ms after
  it: about 0.54 s in REC_VIEW at most.
- **Failure:** ETIMEOUT (the firmware aborted the job, the view half written) returns < 0 and the
  library develops the view again (stock). EWEDGE keeps the view as it is (the job may still write
  it); ENOTRUN and the queue statuses ran nothing on it. **An ETIMEOUT or EWEDGE of a view job
  turns the DSP module off for the boot** (`docs/dsp.md` 4), and with it the preview and the pixel
  stills, as after a still pass's.
- **Log and counters:** `view look L: T us` per view; the status lines `views .. done .. failed ..,
  last error ..` and the skips.
- **Rec View Off:** REC_VIEW develops nothing, so there is nothing to pixelize [camera]. Auto shows
  the same view [camera].

## 7. Status

- **On the camera:** the live-view preview with the three looks in still live view on the LCD:
  ~60 flips/s, no frame read from the panel block unprocessed [camera] (`docs/dsp.md` 7 for the
  stage's results and what was not checked). The Rec View callback's place in REC_VIEW, the view's
  layout and Rec View Off (section 6.4) [camera].
- **On the camera, stills:** pixel stills with the three looks, mechanical and silent: the JPEG
  shows the cell grid, `still look` and the Rec View's `view ...: done` for every still, the stage
  re-armed about 0.8 s after the shot [camera].
- **Simulator and emulator only:** the kernels' decoding (`tests/test_dsp.py`), the kernels against
  the reference (`tests/test_pixelart_kernels.py`), the CPU parameters against the vectors, the
  still pass's failure paths (`tests/test_pixelart.py` with a stub DSP).

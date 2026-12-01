# Still pixel hook (`sdk/lib/still_em10ii.c`)

A plugin callback on the **developed YC of a JPEG still**, between the develop and the JPEG encode:
whatever the callback writes into the YC ends up in the main JPEG, its EXIF thumbnail and (LF and
up) its preview. Built for targets with the `still` capability (`include/still.h`); E-M10 II v1.4
only. A plugin that does not call `fenykl_still_*` gets no byte of it (`--gc-sections`).

## 1. How it works

The REC_IMAGE task (CPU0, priority 55) develops every JPEG job in `rec_jpeg_exec`. Normally that is
one IMGPRO pass from the raw data (PRIM) straight to the JPEG, with no YC buffer a plugin could
reach. The stock **two-stage path** of e-Portrait does it in two steps: Bayer2Ycc into a ~61 MiB
block (0x3D5B851 bytes) at job +0xD8 (YC 4:2:2, format 0x302), face detection, the beauty pass on
that YC, then Ycc2Jpeg encodes from it. The library sends its jobs down that path and replaces the
beauty:

| hook | what it does |
|---|---|
| `rec_jpeg_exec` | per-job latch: an armed kind 0x1001 job that passes the gate (section 3) becomes ours; any other job runs stock, without a log line unless armed |
| `rec_yc_route` | for our job: 1 where stock says 0 (the develop takes the two-stage path), unless job +0xDF == 1 |
| `rec_face_detect` | for our routed job, after the stock call: the YC guards, then the callback; `*found` = 1 if it returned 0, else 0 |
| `rec_beauty` | skipped for a job whose callback returned 0 (and shot +0x177A = 1, as the stock beauty sets it); stock for every other job |

The block comes from the **imgwork heap**, which exists only when the REC set-up planned it
(section 1a); while armed the library plans it where stock would not (but for prop 0xE2D1).

With `*found` = 0 and D0 = 0 the stock code marks job +0xDF = 1 and **develops the job again in one
pass from PRIM**, which the two-stage develop leaves untouched: the stock still, also with the
callback's partial writes (they were in the discarded YC). That fallback is the stock path of an
e-Portrait shot without a face (job +0x0E = 0 too).

The YC the callback gets: `base` its uncached alias, `pitch` = align32(width) x 2 bytes, `w` x `h`
the pixel size (LN 4608 x 3456, pitch 9216, 31.85 MB), byte order **Y0 Cb Y1 Cr (YUYV)**
[camera]. The library writes the D-cache back before and after the call, so the callback may run
on the cached alias without cache work of its own.

`scratch` (uncached, 64-byte aligned) and `scratch_size` name free work memory for the callback:
the upper part of the two-stage block, block +0x1E60000, where the stock beauty pass (skipped on
our job) has its 0x1EFB851-byte work area (`rec_beauty`'s request, section 5). Its contents are
lost after the callback; a guard checks that it lies below `data.dram_end`.

## 1a. The imgwork plan

The REC set-up `rec_plan` 0x604F9B9D (-> 0x604F9E9D) runs in live view on setting changes and at
REC init, reads the props and picks the **imgwork mode** (u16 `data.imgwork_mode` 0xA1C2B048):

| mode | PRIM blocks reserved (pool +0x40) | stock picks it |
|---|---|---|
| 0 | none: no imgwork heap; the allocator 0x6050B7DB returns 0 at once | prop 0xE2D1 != 0; or none of the cases below and an sv (0x810A, 0x949A) at or below a threshold, e.g. a silent single with silent NR Off (NR prop 0xF121 = 0) |
| 1 | 8 (blocks 4..11) | Picture Mode 8 (e-Portrait, `cmp 8,a2` at 0x604FA0B0), >= 100, scene 0x43 and a few other cases |
| 2 | 3 (blocks 9..11) | an NR prop set (0x8441 on mechanical, 0xF121 on silent) or 0x28A1/0xE361/0xE331/0x4501; above the sv threshold |

In mode 0 the route's block is address 0 and Bayer2Ycc writes the 32 MB YC over the bottom of DRAM
(vectors, kernel, code of all three cores): a freeze without a report. Stock e-Portrait never meets
it because its Picture Mode forces mode 1; a Natural shot on the forced route gets whatever the
plain Natural develop needs, and that is mode 0 on a silent single with silent NR Off at low ISO
(read on the camera: mode 0, reserve mask 0 in that configuration).

So **while armed, the sv test never plans mode 0**: `fenykl_still_arm(true)` patches the sv
test's mode-0 exit to the set-up's mode-2 exit (`data.rec_plan_sv_exit` 0x604FA133 0x06 -> 0x02,
the ble at 0x604FA132; it then reaches `mov 2,d0` at 0x604FA134) and runs `rec_plan` once, so the
mode follows at once. Modes 1 and 2 stay stock. `fenykl_still_arm(false)` puts the byte back and
runs `rec_plan` again: stock decides. Mode 2, not 1: its 3 blocks (0x49BF000 bytes) hold the
0x3D5B851-byte block, every camera-run routed shot ran in mode 2 (mechanical, NR Auto), and mode 1
would reserve 8.

The **0xE2D1 case stays stock** (its `jmp 0x604FA138` at 0x604FA081): stock tests it first and lets
it override every other case, even e-Portrait's mode 1, and RAW-edit code in sec5 (0x60E9752B) reads
the prop next to its own `rec_plan` call, so mode 2 with it set is a combination stock never runs.
The silent single that froze the camera read 0xE2D1 = 0. With it set the mode stays 0 and the
per-job gate (section 3) leaves every job stock. In 0x604F9E9D..0x604FA150 only these two branches
reach the mode-0 exit 0x604FA138, which follows an unconditional `bra` (`tests/test_still.py` checks
this against the stock image).

- **Cost while armed:** the reserve mask of mode 2 (blocks 9..11) is set where stock would plan mode
  0, as on every NR-Auto mechanical shot; nothing where stock already plans a heap. Takes are
  probably not limited to 9 blocks: `imgbuff_alloc` 0x6050AC48 scans PRIM from block 0 and its
  per-block test (pool vtable +44, 0x6050C7C8) reads only the in-use mask, not the reserve mask
  (inferred from the code, not run). The cost read in the code is the develop's: a two-stage
  develop's first claim of the reserve needs blocks 9..11 free (section 3).
- **Busy:** the arm and the disarm change the plan only while REC is idle: sec3 loaded, no PRIM
  block in use (the reserve's blocks not counted while the reserve is claimed, bit 0 of u16
  0xA1C2B04C; no take or develop in flight) and no live allocation in
  either imgwork heap (`data.imgwork_heaps`, u16 +0x10 == u16 +0x50, the firmware's own emptiness
  test 0x605092F9). Otherwise `FENYKL_STILL_EAGAIN`; a disarm turns the per-job latch off at once
  all the same, and the plan follows on a later call. The reason: the mode setter 0x6050B670 does
  not refuse a switch while the old heap holds a block; it sets bit 1 of u16 0xA1C2B04C, and every
  allocation returns 0 until the free of the last block clears it (0x6050BB16..0x6050BB39). A
  switch in the middle of a routed develop would leave the next allocation at address 0.
- **Why a patch and not a hook:** the set-up's entry 0x604F9E9D is not shown CPU0-only (it is
  also reached from MVR code 0x60534531 and from sec5; the cores of those callers were not traced)
  and its first five bytes straddle an aligned 8-byte block, which a hook may do only on a
  CPU0-only entry (README, Hooks). A hook after the stock call would also switch 2 -> 0 -> 2 on
  every setting change while armed; with the patch, stock switches while armed pass through mode
  0 only where prop 0xE2D1 picks it.
- **Other cores:** the patch is a single byte, so a core runs either the stock or the patched
  displacement, never a torn instruction; a core whose I-cache still holds the stock line plans
  mode 0 until that line is evicted (the next CPU0 run plans mode 2 again).
- **Mode 0 from elsewhere** while armed is still possible: prop 0xE2D1 (above), the mode setter
  0x6050B670's direct callers besides the set-up (0x60509E9E, sec5 0x60E9xxxx: RAW edit and its
  neighbours) and the imgwork init 0x6050B656, which zeroes the mode word. The arm reads the mode
  back but only logs it; the per-job gate (section 3) is the backstop: it leaves a job stock while
  the allocator would return 0, and the route checks the same again.
- **Patch error:** `FENYKL_HOOK_EBYTES` (unexpected code at the exit) or another `fenykl_code_patch`
  error leaves the byte as it was. A failed arm leaves the library disarmed and stock. A failed
  disarm leaves the latch off (every job stock) but the plan on: the byte patched and mode 2 where
  stock would plan 0, for the rest of the boot unless a later disarm succeeds.
- **Log:** `plan on: imgwork mode 2, reserve e00` and `plan off: imgwork mode M, reserve X` (INFO)
  at each change; after an arm, WARN `plan on: imgwork heap off (state S)` or `imgwork heap failed`
  when the set-up left mode 0 (prop 0xE2D1, or a stock set-up run interleaved) or the heap failed:
  the gate then leaves jobs stock until a setting change plans a heap; `status:` lines carry the
  plan and the mode.

## 2. Use

```c
#include <still.h>

static int my_still(const struct fenykl_still_yc *yc)
{
	/* edit yc->h rows of yc->w pixels at yc->base, yc->pitch bytes apart; < 0: the stock still */
	return 0;
}

/* plugin task, every tick until it returns 0 (FENYKL_STILL_EAGAIN: REC code not loaded yet, or a
   still in flight) */
int r = fenykl_still_install(my_still);

/* plugin task, on a change and every tick while it returns FENYKL_STILL_EAGAIN (REC busy) */
r = fenykl_still_arm(want && fenykl_still_dial_pasm());
```

`plugin.toml` lists no hook: the four, and Rec View's (section 7), are SDK hooks (`target.toml`
`sdk_hooks`). A plugin built for
several targets keeps its calls in a file built only where the capability exists:

```toml
[capabilities.still]
sources = ["feat_still.c"]
```

- **Install** needs REC idle: the patched bytes of the four spans contain instruction boundaries, so
  a task preempted inside them would resume on a broken instruction. `fenykl_still_install` returns
  `FENYKL_STILL_EAGAIN` until sec3 (REC code) is loaded and while a PRIM frame is in flight; between
  that check and the patch a new shot is not ruled out (a window of a few microseconds, at boot).
  Hooks go in beauty, face, route, then the latch, so no job is ours before all four are in; a
  failure rolls back all of them. There is no remove: disarm instead.
- **Arm** is level-triggered and changes the imgwork plan (section 1a), so it takes effect only
  with REC idle; call it again on `FENYKL_STILL_EAGAIN`. The latch makes a change mid-job affect
  the next job only: a disarm during our job still completes it (callback, beauty skipped,
  encode) and returns EAGAIN with the latch already off; an arm during a stock job is refused with
  EAGAIN and leaves it stock. A patch error (`FENYKL_HOOK_EBYTES`: unexpected code at the exit)
  leaves the byte as it was: after a failed arm the library is disarmed; after a failed disarm the
  latch is off but the plan stays on (section 1a).
- **The callback** runs on REC_IMAGE with interrupts on. A long pass is harmless to the watchdog
  (priority 55) but delays the next job, Rec View and the card write; keep a time cap of its own.
  No firmware call that waits without a bound (short `fenykl_task_sleep` polls are fine), no
  `fenykl_log_flush`.
- **Dial**: `fenykl_still_dial_pasm()` (plugin task) is true on P, A, S and M. SCN and ART shots
  can report Natural's Picture Mode, so a plugin arms only on these dial positions.
- **Log** (module "still"): one INFO line per armed job (`job ...: done (0)`, or why it fell
  back), one WARN line per armed job left stock by the gate, `fenykl_still_status` for the counters
  (`fenykl_still_get_stats`).

## 3. Gate: what the library leaves stock

Checked per armed job at its start; any of them makes the job stock (counted in `skipped`):

| condition | why |
|---|---|
| kind 0x1001 only | other kinds (0x1004 scene e-Portrait, 0x1008/0x1009, 0x100B) have their own paths and are not counted |
| job +0x110 (u16) == 1 | the value of every camera-run JPEG job (LN and LF); 3 is the ORF job, which never reaches `rec_jpeg_exec` |
| job +0xDF != 1 | a job already marked for the one-pass develop |
| Picture Mode (shot +0x482B, the code of prop 0x9481) == 2, Natural | the only mode run on the forced route. e-Portrait (8) routes itself and needs its own face and beauty; art filters and the other modes are not proven on the two-stage develop |
| prop 0x8391 == 0 (not sequential) | each routed job takes the two-stage develop (+61 MiB) and the callback's time on REC_IMAGE; a burst was never run that way |
| props 0x85F1, 0x96C1, 0x96E2 == 0 | AE/HDR, flash and focus bracketing have their own take paths, not run |
| `data.imgwork_mode` != 0 and bit 1 of `data.imgwork_state` (u16 0xA1C2B04C) clear (WARN `imgwork heap off` / `imgwork heap failed`) | the imgwork allocator's two return-0 states (0x6050B827, 0x6050B84B): the two-stage block would be address 0 and Bayer2Ycc would write the YC over the bottom of DRAM. The plan keeps the sv test's mode 0 away while armed (section 1a); this covers what it does not: prop 0xE2D1, the setter's other callers, the imgwork init, a stale I-cache line on another core, and a switch with a live allocation. `rec_yc_route` checks both again before it forces the route (the allocation follows it), so a change between the job's start and its route leaves it stock (`job ...: stock, imgwork heap off at the route`); the job then stays stock at the develop's later asks (`rec_src_yc`, the dst selectors) |
| `data.seq_kind` == 1, the Base sequence | multiple exposure (10), panorama (7), WB/ISO/ART bracketing (3) and the other classes have their own sequences |
| at most one PRIM block in use, the imgwork reserve's blocks (pool +0x40) not counted while the reserve is claimed (bit 0 of u16 0xA1C2B04C) | the two-stage path allocates its ~61 MiB block (0x604F079D) after the route; the allocator's first claim of the reserve (0x6050CAB0) fails while any reserve block is in use and is retried with `OlyTaskSleep(0)` at priority 55. `imgbuff_alloc` 0x6050AC48 scans PRIM from block 0 and its per-block test (0x6050C7C8) reads only the in-use mask, so a take may sit in a reserve block: unclaimed, every block in use counts. With only the job's own raw block in use the reserve is free unless that block is itself in 9..11, which the scan from block 0 makes unlikely (not run). That the heap exists at all is the plan's part (section 1a) |

An unregistered prop fails the gate. On our routed job the stock face detection runs as on
e-Portrait (camera-proven on routed Natural shots); a non-zero result, a face found with a YC that
fails a guard, or any guard failure falls back to the stock still. Guards on the YC that
`rec_src_yc` describes: address == job +0xD8 (else the route did not hold), format 0x302, no
separate chroma plane, even and bounded sizes, at most 0x1E60000 bytes (one half of the block),
4-byte aligned, inside the image arena (`data.image_arena` .. `data.dram_end`).

**RAW+JPEG:** the ORF job is a job of its own and stays stock; the JPEG job goes through the same
dispatch and gets the callback if its +0x110 is 1 [inferred, not run]. **Other sizes than LN and
LF**, the digital tele-converter and aspect ratios other than 4:3 were not run on the forced route
(the guards bound what the callback may see).

## 4. Cost (camera, LN, CPU0)

- Stock one-pass develop + encode of a Natural LN JPEG: **0.22-0.24 s** in `rec_jpeg_exec`.
- Routed (two-stage develop, stock face detection, Ycc2Jpeg): about **0.35 s** in
  `rec_jpeg_exec` besides the callback's own time, i.e. ~0.13 s over stock; plus a transient 61 MiB
  block in the image arena.
- The fallback (two-stage develop, face detection, then the one-pass develop): about 0.4 s, from
  e-Portrait shots without a face.
- Pixel work on the YC: a cached full-frame read 1.9-2.5 s; a cached read-modify-write of every Y
  byte with the write-backs 1.9 s; a 256-row band moved through the uncached alias 0.7-0.95 s.
- Colour: a stock Natural shot and a routed one of the same scene (no pixel change) differ by a
  mean luma 1.0 of 255 (max 8), the same mean Y/Cb/Cr within 0.3 and the same WB levels: no
  visible shift of the routed path.

## 5. Firmware (`arch/em10ii/firmware.toml`)

Functions `rec_jpeg_exec` 0x604F8D3D, `rec_yc_route` 0x604FA222, `rec_face_detect` 0x604F0971,
`rec_beauty` 0x604F0A33, `rec_view_develop` 0x604FF3BB (hooks, all CPU0-only: every caller is
REC_IMAGE or REC_VIEW code), `rec_src_yc` 0x604F8B93, `rec_view_dst` 0x604F700C and `rec_plan`
0x604F9B9D (called); data `image_arena`, `imgwork_mode`, `imgwork_state`, `imgwork_heaps` and the
code byte `rec_plan_sv_exit` (`tests/test_still.py` checks it, its target and the set-up's two
branches to its mode-0 exit against the stock image). Entry bytes and RET operands read from the
v1.4 image; every CALL to them uses the declared operands; no branch target and no stored word in
the patched bytes. `tests/test_fwapi.py` checks the relocate spans against the stock image.

Job record (REC_IMAGE work record): u16 +0x0E result, u16 +0x44 kind, +0xBC shot record, u8 +0xC8
pixel-size index, +0xD4 face buffer, +0xD8 the two-stage YC block, u8 +0xDF one-pass marker, u16
+0x110 file kind (`movhu` at 0x604F25EA). Shot record: u8 +0x482B Picture Mode, u16 +0x177A the
beauty's mark.

## 6. Status and open points

- **Simulator** (`tests/test_still.py`): the four hooks installed on mocks of the stock develop
  sequence at the real addresses with the real spans: install refusals, unarmed and e-Portrait jobs
  stock, the routed Natural job with callback and skipped beauty, every failure ending in the stock
  fallback with job +0x0E = 0, the gate (the two imgwork refusals included, at the job, at the
  route and at the view; a reserve block in use counted unless claimed), the per-job latch, a
  reused job record; the plan on a stand-in of the set-up whose two mode-0 exits are the stock
  bytes at their real addresses: the arm patches the sv exit and the mode becomes 2, set-up runs
  while armed give 2 for the low sv, 0 for prop 0xE2D1 (its job stock) and leave 1 and 2, the
  disarm restores stock, refusals while a PRIM block is in use (a reserve block without the
  claim too), an imgwork allocation is live or sec3 is out, and an unexpected byte at the exit
  left as it was.
- **Camera** [camera, 2026-11-28/30], in the main plugin: Natural JPEG stills routed with the pixel
  looks applied by the callback in the face step, the imgwork plan on while armed; the still look
  took ~384-417 ms per shot with the silent shutter and ~341-344 ms with the mechanical one. Earlier
  builds of the same hooks [camera, 2026-11-19/20]: YUYV byte order; e-Portrait LN and LF shots
  with a pass on the YC (LF main image, preview and thumbnail from the YC); passes up to 120 s on
  REC_IMAGE with the camera responsive.
- Not run on the camera: the fallback after a callback error on a routed Natural job (the stock
  e-Portrait no-face fallback is camera-proven, the routed Natural one is the same code path), a
  face in a routed Natural frame, RAW+JPEG, sizes other than LN/LF, keystone compensation and the
  digital tele-converter (their props are not located, so not gated), and SCN/ART dial positions
  whose shots report Picture Mode 2 (a plugin gates on the dial itself, as the main plugin does).
- A failed allocation of the two-stage block is only logged by the firmware and Bayer2Ycc
  then writes through job +0xD8 = 0. The allocator fails only in imgwork mode 0 and after a mode
  switch with a live allocation (section 1a); the plan rules out the sv test's mode 0 while armed
  and the idle rule the second for the library's own switches, and the gate (at the job's start
  and again at its route) leaves a job stock in either state whatever caused it. Armed silent
  singles without the plan froze the camera; that configuration read mode 0 and reserve mask 0.
- Rec View is developed from PRIM by REC_VIEW; without a Rec View callback it shows the unedited
  frame. With the main plugin's callback it shows the look [camera, 2026-11-28/30] (section 7).

## 7. Rec View callback

`fenykl_still_view_install(fn)` (plugin task, needs REC idle like the still hooks; idempotent)
installs the SDK hook `rec_view_develop`, REC_VIEW's one-pass develop of the view (0x604FF3BB,
task REC_VIEW, CPU0, priority 25). After the stock develop of a job, `fn` gets the view area as a
`struct fenykl_still_yc` (scratch 0) when all of these hold; otherwise the view stays stock:

| condition | why |
|---|---|
| armed (`fenykl_still_arm`) | the same arm as the stills |
| kind 0x2001 and job +0x60 == 0 | kind 0x2002 calls the same develop with +0x44 set to 0x2001 around it and +0x60 == 1; 0x2006 (brackets) and the others keep their kinds |
| develop result 0 | a failed develop (or abort, 0x1F01) shows what the firmware shows |
| no view JPEG (job +0xD0 & 0x2000) | the Wi-Fi view JPEG is encoded from the same develop |
| the settings part of the still gate (section 3) | Picture Mode Natural, single drive, no bracketing, the Base sequence, the imgwork heap planned and not failed |
| JPEG only: props 0x8231 == 0 (no ORF) and 0x8141 not 4 (RAW) or 3 (the fourth file kind) | the view must show what the still gets: RAW has no JPEG job, RAW+JPEG's JPEG is not run on the route |
| shot +0x481A == 0, the L pixel size (the column of the size tables 0x60614A54 / 0x60614BE0 that `rec_src_yc` reads; 4608 wide in every aspect row) | the plugins' passes take the L YC only |
| prop 0x83C1 == 0 (digital tele-converter off; the shot's digital zoom comes from 0x8372 only with it on) | not run on the route |
| at most one PRIM block in use (the reserve's blocks not counted while claimed) | as the still gate, checked at the view (the JPEG job checks again at its start) |
| `rec_view_dst` (0x604F700C, the stock destination of the view) gives format 0x302, one plane, a window inside the buffer row, in DRAM | the guards |

Not knowable at the view: the JPEG job's own refusals at its start (its file kind, a fallback mark,
the PRIM count then), and the plugin pass's own checks; a view can show what its still then does
not get. An unregistered prop fails the gate. The props and the size index are from listings, not
read on the camera for these settings.

The area: base = buffer + (y x MemHw + x) x 2 (uncached), pitch = MemHw x 2. On the LCD with 4:3:
a 640 x 480 window at (40, 0) of a buffer 1920 pixels wide, pitch 3840, not yet on screen at
the call; img2 shows the buffer about 0.23 s after REC_VIEW's reply and the buffer is not rewritten
while it is shown [camera, 2026-11-29, 3 shots]. Rec View Off: no view job. `fn` < 0 develops the
view again from the raw data (the stock view; the second develop is not run on the camera).
`fenykl_still_status` prints the view counters (jobs, calls, failures, skips); one INFO line per
armed view job (module "still").

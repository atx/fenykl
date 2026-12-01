# Own DSP programs (`sdk/lib/dsp_*_em10ii.c`)

E-M10 II only. A plugin runs its own program ("kernel") on the image DSP at 0x9D000000 as a job of the
firmware's DSP driver: a stock cmd 0xF (memcpy) request whose program address a setup wrapper on CPU1
replaces, for the plugin's own requests only. The firmware keeps its queue, interrupt, timeout and
clocking; the SDK adds the program image, its admission, the request checks and the shutdown rules.

Status: cmd 0xF jobs: **simulator and host tests only** (`tests/test_dsp.py`); the image load and
the live-view stage's cmd 0xE jobs ran on the camera (section 7). Parts of the mechanism ran on the
camera outside this library; each fact below is tagged **[camera]** (measured on the camera),
**[listing]** (read in the v1.4 firmware) or **[inferred]**. Section 6 sums up what ran where.

## 1. Use

```toml
targets = ["em10ii"]

[capabilities.dsp]
```

```c
#include <dsp.h>
#include "blur.h"			/* generated: struct fenykl_dsp_kernel my_blur */

static uint8_t blur_param[192] __attribute__((aligned(64)));	/* .bss */
static uint8_t blur_reply[192] __attribute__((aligned(64)));

	fenykl_dsp_init(50);			/* once, CPU0 task: arm the wrapper */
	fenykl_dsp_load(&my_blur);		/* decode into the one image */
	/* fill blur_param through FENYKL_UNCACHED(blur_param) */
	r = fenykl_dsp_run(&my_blur, blur_param, blur_reply, sizeof(blur_param));
```

| call | context | does |
|---|---|---|
| `fenykl_dsp_init(queue_ms)` | CPU0 task, once, after live view is up (the frame words come from the firmware's DSP program copy, loaded at boot; a failed check turns the module off for the boot) | writes the D-cache back, copies and checks the frame words (section 3), arms the wrapper on CPU1 (`cpucall_post`, compare-and-swap, read back; waits up to 200 ms). `queue_ms` (clamped to 1..5000): how long a job may wait behind other jobs in the driver's queue before it counts as wedged |
| `fenykl_dsp_load(kernel)` | CPU0 task, never concurrently with a submit from another task | retires the tag, decodes frame + body + tail into the image and admits the copy the DSP fetches; nothing when `kernel` is the one loaded (cheap before every post); `EBUSY` while a job is outstanding or the live-view stage holds the image (section 7), `EOFF` before init or once off |
| `fenykl_dsp_verify()` | CPU0 task, as load | the admission on the loaded image (one uncached read of every u32 of the image, no CRC); a failure rebuilds it from its kernel, counted in `reloads_forced` (EINVAL when that fails); OK with nothing loaded; for arm points (a still pass, live view entering its run), not per job |
| `fenykl_dsp_submit(kernel, param, reply, len, done, ctx)` | CPU0 task | posts one job; `kernel` must be the loaded one, else `EINVAL` (another task's load in between is caught); `done(ctx, status)` runs in **interrupt context on CPU0** |
| `fenykl_dsp_wait()` | CPU0 task | sleep-polls (1 tick) for the outstanding job; its status, or `EWEDGE`; without an outstanding job the last job's status, `EINVAL` before the first |
| `fenykl_dsp_check()` | CPU0 task, never sleeps | the overdue check of `wait`, once: `EBUSY` while the outstanding job is in time, `EWEDGE` when overdue (off for the boot), else 0; for callers that take results from the callback |
| `fenykl_dsp_run(kernel, param, reply, len)` | CPU0 task | submit, then wait |
| `fenykl_dsp_ready()` | CPU0 task (it may end a drained hold of the live-view stage) | started, on, no job outstanding, no load running, the image not held by the live-view stage, not in a movie state |
| `fenykl_dsp_get_stats(&s)` | any | why off, jobs, ok, errors, stray callbacks, the wrapper's own / foreign counts; `loads` (image rebuilds, failed ones and forced reloads too) |

Statuses (`enum fenykl_dsp_status`): `OK`; `EINVAL` (bad kernel, image, block or context, nothing
posted); `EBUSY` (a job is outstanding, a load runs or the live-view stage holds the image); `EOFF` (not started, start failed, or off for the boot);
`EPOST` (`dsp_cmd` returned 0xA100: nothing queued); `EQUEUE` (status 0xA102 / 0xA103: the driver's
queue refused it); `ETIMEOUT` (status 0xA111: the firmware's 8-tick timeout aborted the job);
`EWEDGE` (no callback within the bound); `ENOTRUN` (status 0, but the wrapper did not start our
image: the stock copy ran on the request); `EGATE` (movie state).

The API is asynchronous (`fenykl_dsp_submit` with a callback in interrupt context, plus the
blocking `fenykl_dsp_wait`), because live view needs the CPU free while a frame's job runs. Jobs
are allowed inside the still capture path (the YC pass of a shot), not only in still live view.

One job at a time. N strip jobs for a still are N `fenykl_dsp_run` calls (or submit + wait); live view
uses one or two per frame. The done callback may not call any `fenykl_dsp_*` function: posting from
interrupt context is refused (the driver allocates a pool block on the post, not known to be
interrupt-safe).

## 2. The kernel ABI

### 2.1 What a job starts with

- **The request words**: the cmd 0xF setup 0x6045D64E writes the request's three words to DSP local
  memory 0x000, 0x004 and 0x008, then the program address to 0x9D200010 [listing:
  0x6045D64E..0x6045D66D]. The wrapper runs that setup first and only then stores our image's address.
  The SDK always sends:

  | local memory | word | value |
  |---|---|---|
  | 0x000 | param | uncached address of the parameter block (plugin `.bss`, 64-byte aligned) |
  | 0x004 | reply | uncached address of the reply block (plugin `.bss`, 64-byte aligned, same length) |
  | 0x008 | len | the blocks' length: a multiple of 64, 64..4096 |

  So the request is always a valid copy between two plugin buffers: if the wrapper does not act (not
  armed, a stale tag), the stock program copies the parameter block into the reply block and nothing
  else happens; the job then ends `ENOTRUN`.
- **The image** (section 3): words 0..9 are the stock cmd 0xF program's frame (word 0 calls word 10, its delay
  slots set the stack and link registers, word 5 halts, words 6..9 idle), the kernel body starts at
  word 10, and the SDK appends a halt and four idle words after it. Own programs in exactly this
  frame ran on the camera, the smallest (15 words, no body) included, and a body at word 10 that sets
  its own registers needs none of the stock words after 9 [camera].
- **Registers**: assume none. The body sets every register it uses. (Registers and local memory may
  survive from the previous job [inferred]; never rely on it.)
- **Stream engine**: its channel registers do not survive from one job to the next (`fenykl.dsp`'s
  stream model): the kernel programs every channel it uses.
- **Time**: the firmware ends a cmd 0xF job that has not raised its done interrupt after 8 ticks
  (1 ms each, counted from the end of the start routine) with status 0xA111; callbacks of such jobs
  came 9.0..9.6 ms after the post [camera]. The SDK turns itself off after the first 0xA111 (section
  4), so a kernel must stay well inside: plan for at most 6 ms per job, measured.

### 2.2 How the kernel gets its arguments

1. Load the three request words with local word loads (`ldw`, the op-slot 0x1a: a local word load
   at byte address ra + 4 x imm13 modulo 0x2000, verified on the camera as an op) from 0x000..0x008.
2. Stream the parameter block (`len` bytes from word 0's address) into local memory with a stream
   load (32-bit local loads ran on the camera at 1.33 us per KiB plus 0.38 us per command [camera]),
   wait for it, then read its fields with `ldw`.
3. Program the stream channels for the image data from those fields, run, and optionally write a
   small result (a checksum, a count, a version word) to the reply block with a stream store.

Steps 1 and 2 with a DRAM address taken from a loaded register were not run on the camera
[inferred]: every own kernel on the camera so far took its addresses from the stock program's setup
words or from immediates.

### 2.3 Parameter block layout (convention of the pixel-art kernels, not checked by the SDK)

The block is plain data of the plugin and the kernel; the SDK checks only where it lies. Suggested
layout, 192 bytes, streamed by the kernel to local memory 0x0C0 so that the table lands at 0x100:

| offset | local | field |
|---|---|---|
| 0x00 | 0x0C0 | u32 magic / version (the kernel ends at once on a mismatch) |
| 0x04 | 0x0C4 | u32 src: source image, DRAM, uncached alias |
| 0x08 | 0x0C8 | u32 dst: destination image, DRAM, uncached alias |
| 0x0C | 0x0CC | u32 source row pitch, bytes |
| 0x10 | 0x0D0 | u32 destination row pitch, bytes |
| 0x14 | 0x0D4 | u32 strips in this job |
| 0x18..0x3F | 0x0D8..0x0FF | u32 scalars (rows per strip, levels, flags) |
| 0x40..0x5F | 0x100..0x11F | palette Y[32] (u8) |
| 0x60..0x7F | 0x120..0x13F | palette Cb[32] |
| 0x80..0x9F | 0x140..0x15F | palette Cr[32] |
| 0xA0..0xBF | 0x160..0x17F | zero |

A kernel prototype that reads B[2] = dst, B[3] = src, B[4] / B[5] = pitches, G[2] = strips and a
table at local 0x100 (a harness convention, not the camera's) gets them by a prologue that does
2.2 steps 1 and 2 and then moves the fields into those registers.

The image buffers named in the block (live-view frames, the still's YC buffer) are not checked by the
SDK: the plugin owns their validity, size and bounds, and the kernel must not write outside them.

## 3. Program images and admission

- A body comes from `fenykl.dsp` assembled at origin 10 (`assemble(bundles, origin=10)`): words of
  40 bytes, little-endian, as ten u32 each (`Word.to_bytes()`). Control targets are absolute word
  indices. A plugin's build-time generator (`README.md` Generated sources) writes the packed header
  with `fenykl.dsp_pack.kernel_header(KernelBody(name, words), source, prefix)`:
  `static const struct fenykl_dsp_kernel <prefix>_<name> = { lz, len, n, crc }`, the body's n
  64-byte slots (the word, then 24 zero bytes) compressed, and `zlib.crc32` of the n * 40 word
  bytes (`kernel_header(KernelBody("blur", words), "gen.py", "my")` gives `my_blur` above).
  `fenykl.dsp_pack.admission_errors(words)` applies the admission's rules on the words (size,
  control targets) at build time.
- **Packing**: an LZ4-style block format (sequences of a token, literal and match length
  extensions, literals, a 16-bit offset; it ends after literals). The slot layout packs well: the
  main plugin's five bodies, 381,568 slot bytes (238,480 word bytes), pack to 36,793 bytes; zlib
  level 9 would give 24,446 bytes but needs an inflater of several hundred lines, while the decoder
  (`lib/dsp_lz.c`) is about a hundred. It writes straight into the image through the uncached alias,
  in whole u32 stores (the bytes of a u32 collect in a register first); a match whose offset is a
  multiple of 4 (97% of the match bytes: the slots repeat at 64 bytes) moves whole u32s, read back
  from the image, masked at its ends; other match bytes come from the u32 that holds them. It refuses (the load ends `EINVAL`) an offset of 0 or past the bytes written, a count past
  the input or the output, a stream that ends after a match or any output length but exactly n
  slots: it never writes outside the body's slots and never reads outside the packed bytes.
- **The image**: one per boot, owned by the module, at a link-time address from `target.toml`
  `[dsp]`: `image_base` 0x60FEA800, `image_size` 0x20000, 2048 slots of 64 bytes, the last 128 KiB of
  the `[tp]` test program slots (slots 12..15, `docs/devmon.md` 2), used only through the uncached
  alias 0xA0FEA800. The DSP fetches word i from start + 64 i (the 64-byte pitch is the hardware's)
  and takes the address written to 0x9D200010 as is: 64-byte aligned, uncached alias; own images ran
  from 0xA0F8C400 in the same region [camera]. The region is never loaded by the loader and unused
  by the firmware; `dsp_int.h` checks at build time that it is 64-byte aligned, exactly 2048 slots
  and inside the `[tp]` slots. Every load rewrites the image, so jobs run the kernel loaded last; a
  load during a job is refused (`EBUSY`), and so is a submit during a load.
- **Shared with test programs**: test programs (`fenykl tp build`) and `dev exec` uploads use the
  same slots; DSP test programs keep buffers in slots 8..15. **The plugin DSP module and DSP test
  programs must not share a boot.** A plugin should arm the module lazily, only when the user
  first picks a feature that needs it (the main plugin: a pixel Picture Mode), so that a boot that
  never picks one leaves the region to the test programs.
- The image is written and read only through the uncached alias. The stock driver path does no cache
  maintenance [listing], and `.bss` (the parameter and reply blocks) is cleared through the cache at
  start, which is why `fenykl_dsp_init` writes the D-cache back before anything else.
- **Frame words** are not in the SDK: `fenykl_dsp_init` copies words 0..9 of the stock cmd 0xF program
  from its DRAM copy at 0xA3260C00 (loaded at boot [listing]) and refuses to start unless their
  CRC-32 is 0x1C6B1E52. The appended halt and idle words are frame words 5 and 3.
- **Admission** (`fenykl_dsp_load`), on the decoded slot copy the DSP fetches, in one pass that reads
  every u32 of the image once (CRC-32 by a 1 KiB `.rodata` table): the body's CRC; the
  frame's CRC; 15..2048 words in all; every slot's 24 tail bytes zero; every control
  form's target below n (a control form: op, bits 313..319, 0..3, or bit 229 clear with an op other
  than the return 4: which of the two the sequencer honours is open, so either counts; the target is
  bits 15..22 and 128..132); a halt followed by four idle words. A refused load leaves the image
  unloaded: no job is posted until a load succeeds.

## 4. Rules and why

| rule | why |
|---|---|
| post with `dsp_cmd` 0x6045CDCD, never the cmd 0xF wrapper 0x6045CD5F | the wrapper copies dst's unaligned head and tail bytes from src on the CPU right after the post, even when the post failed [listing 0x6045CD6B..0x6045CDB1] |
| the setup word 0x615DFB7C is written on CPU1, compare-and-swap, read back | the DSP task (CPU1) reads the setup table through its D-cache [listing 0x6045D7BB..0x6045D7C4]; a CPU0 write would not reach that cache |
| the wrapper stays armed for the boot and acts only on a record whose callback word is the SDK's done entry and whose argument is the current tag | the firmware's own cmd 0xF posts (the movie maker-note copy) get the stock setup untouched |
| the request is always a safe copy (blocks in plugin `.bss`, non-overlapping, 64..4096 bytes) | if the wrapper does not act, the stock program runs on these words (it needs 16-byte alignment and len % 16 == 0) |
| the blocks are whole 64-byte lines (aligned, len % 64 == 0), used only through the uncached alias, apart from each other (and, being in `.bss`, from the image) | a cached variable sharing a line could write a stale line back over them; the image must not be a copy target |
| the wrapper stores only the image's uncached start, a link-time constant; a record with any other address in `fdsp_sh` keeps the stock program | no runtime pointer reaches the DSP's program register |
| the image is written only by a load, never while a job is outstanding or once the module is off | a job reads its program while it runs; after `EWEDGE` a job of ours may still run |
| on ETIMEOUT, EWEDGE, EPOST and at the start of every load the shared tag is retired (set to 0) | a record of ours that reaches the setup later gets the stock copy of its own safe request, never our image on buffers the plugin may already reuse, nor an image a load is writing |
| one job outstanding | the driver queue holds 1 running + 3 waiting jobs of all users [listing]; ours must not crowd the firmware's |
| off for the boot after the first 0xA111, also a late or second one | the driver reaches 0xA111 only after its abort, a busy poll of a DSP register with no bound at priority 21 on CPU1 [listing]; it always ended [camera], but a second attempt is not worth the risk. A done interrupt inside the timeout window can bring status 0 and then 0xA111 for one job [inferred from the listing]: the first ends the job, the second still turns the module off |
| EWEDGE: no callback within queue_ms + 20 ms from the post, or 20 ms after the wrapper started the image; then never touch the DSP again | a job without callback may still be queued or running and write its reply later; the module keeps the image, blocks and callback entry valid and posts nothing more. The plugin must not reuse those buffers for the boot |
| the callback is CPU0 interrupt context | the done ISR runs the callback on the posting core [listing]; post errors come through the cpucall ring handler, also interrupt context |
| no job while the MVR gate byte 0xA1C2EEB0 is set (movie; its width is from camera reads, not a listing) | the firmware's peaking job and the movie maker-note copy post only then; no stock user posts in still live view [inferred from the call graph, camera checks of the gate and of the driver's record pointer] |
| never read 0x9C001000..0x9C0015FF or 0x9C100024 / 28 / 2C | reads there are not known to be side-effect free; the module reads no 0x9C... or 0x9D... register at all |

Jobs inside the still capture path (the YC pass of a shot) are allowed: the shot's own DSP users
(keystone resampling, multi-frame composites) are other modes and wait for our job like any queued
job. Cache rule for image buffers: if the CPU touched a buffer through the cached alias, call
`fenykl_dcache_flush()` before the submit, do not write it through the cache while the job runs, and
flush again before reading the result through the cache.

The CPU1 code (`dsp_cpu1_em10ii.c`) uses only its stack, the uncached shared block `fdsp_sh`,
link-time addresses (the image's among them), the setup word and 0x9D200010; `tests/test_dsp.py` checks its object for
references to cached data and for any other 0x9D... address.

## 5. The shared block

`fdsp_sh` (`dsp_int.h`, two 64-byte lines, one per writer, uncached on both cores): CPU0 writes the
current tag and the image address before a post; CPU1 writes the arm's answer and the slot value it
found, the own and foreign record counts, and the time and tag of the last start (`ran_t`,
`ran_tag`), which the overdue check reads. `fenykl_dsp_get_stats` exports the counts.

## 6. Status

- **Camera**: the frame-word check and the arm on CPU1 (the start of every pixel Picture Mode), the
  image load, and the live-view stage's cmd 0xE jobs (section 7). Own DSP programs ran
  behind the stock setup words through the same program register outside this library.
- **Simulator and host tests only**: cmd 0xF jobs through `fenykl_dsp_submit` / `wait` / `check`,
  their error paths (`ETIMEOUT`, `EWEDGE`, `EQUEUE`, `EPOST`, `ENOTRUN`, a late second callback),
  the admission's refusals (`tests/test_dsp.py`, `tests/test_dsp_selftest.py`).
- **Not run on the camera**: a kernel that reads its request words with `ldw` and streams from a
  DRAM address loaded into a register (section 2.2); strips and bursts of cmd 0xF jobs.
- **Open**: the firmware's own cmd 0xF user (the movie maker-note copy) with the wrapper armed,
  and a kernel that never halts (`ETIMEOUT`, then off): no result is recorded here.

## 7. The live-view stage: own programs in the cmd 0xE job (`lib/lvc1_em10ii.c`, `include/lvc1.h`)

**Status:** with the three looks (Crisp, Arcade-32, Handheld-4), still live view ran at ~60
flips/s with every shown frame processed (setups = ran = flips, `early` 0, no unprocessed frame
read from the panel block); the flag unarmed about 110 ms after the stage's disarm; MENU and PLAY
returns lost no run; half-presses kept every frame processed; shots with the stage armed to the
exposure ran the still pass and Rec View as before [camera]. Not checked on the camera: movie,
EVF, HDMI.

### 7.1 The stock stage

Movie focus peaking runs a deferred flip [listing]: the MVR IMG handler 0x6053BC77 (CPU2) keeps
frame N unflipped and stores a request for it when `gate_chk` 0x6053CD7D returns 1; the next
frame's handler posts that request to MVR_DISP (CPU2), which builds a cmd 0xE record
(0x6051C26B: callback 0x6051C30F, +8 the block T, u16 +0xC MemHw, +0xE OffsetX, +0x10 OffsetY,
+0x12 AreaHw, +0x14 AreaVw, +0x16 Sv), posts it with `dsp_cmd`, waits for the callback without a
timeout and only then flips T with the stock flip. The DSP works in place on T while T is held
by the pool (state 2, not handed out to the IPU). That keeps T unshown until the job ended only
because in movie no other flip shows T first: the frame selector 0x6051E549 (MVR_MAIN, once per
frame) stores record +0x25B = 0 whenever the gate byte is set. In still live view in Natural it
stores 1, the early flip: the IMG handler's IPU pass flips T at its mid-pass interrupt, ~2 ms into
the write (`mvr_shown` and the img1 shadow together), and MVR_DISP's later flip of T changes
nothing on the panel [listing, camera]. `gate_chk` needs the movie gate byte 0xA1C2EEB0, so in
still live view the stage is off. With movie peaking there is one cmd 0xE setup per
displayed frame (50/s), +8 one of the 3 rotating pool blocks, the area 1920, 0, 38, 720, 404, and
2.1..2.4 ms from a setup to the flip of its block [camera]. In still live view nothing writes a
flipped block later than 8 ms after its flip [camera, rows 400..470].

### 7.2 What the module adds

- **The early-flip flag** (`lvc1_em10ii.c`, a 72-byte leaf in the payload, inline assembly). The
  selector's getter call at 0x6051E55C (`firmware.toml` `mvr_sel_call`) becomes a call of the
  leaf: one aligned code word, `dd 28 14 01` -> `dd` + the displacement (any payload address lies
  within 16 MiB above the call, so the displacement's top byte, 0 at 0x6051E560, stays; the build
  asserts it). Unarmed the leaf tail-jumps to the getter (stock). Armed (block +0x10) it counts the
  entry (+0x14), keeps a flip streak (+0x18: one more when `mvr_shown` differs from the last armed
  entry's, +0x1C, else 0) and stores 1 as the gate byte at (A0): the selector stores +0x25B = 0,
  frames flip after the IPU pass as with stock still-LV focus peaking, and the stage's T is not
  shown before MVR_DISP's flip after the job. The selector reloads A0 and D0 and writes D1 before
  reading them after the call and uses A2, A3 and SP, which the leaf keeps [listing]. Armed, the
  flag gives +0x25B = 0 in every record, the flip rate unchanged (30/s Natural, 60/s with the
  stage), entries on CPU2 only, and stock again on unarm; with the stage armed the img1 shadow
  rotates strictly over the 3 blocks, no older frame shown [camera, a test build with the same
  leaf]. In movie the gate byte is set and the flag changes nothing. **Order**, kept by
  `fenykl_lvc1_arm` / `fenykl_lvc1_disarm`: the flag first, the stage only once it settled (6 armed
  entries in a row each with a new flip, the pool's 5 records, no record in flight, MVR_MAIN's or
  an IMG handler's (`mvr_rec_idx` 1..3), with +0x25B = 1); the stage disarmed first, the flag only
  100 ms (`FENYKL_LVC1_FLAG_HOLD_US`) after that and after the last arm call, by the first disarm
  call then: a request stored before the disarm posts up to a frame interval late, and its frame
  must not flip early. The stage armed with the early flip on would run on shown frames, and a
  kernel longer than the 2 ms to the next early flip would show the older frame again.
- **The gate leaf** (`lib/lvc1/leaf.S`, 73 bytes, pinned in `lvc1_em10ii.c`) in the boot1 0xFF padding at
  0x6005C000 (`firmware.toml` `lvc1_pad`), its control block at 0x6005C100 (used through
  0xA005C100 only: +0 armed, +4 device, +0x10 flag, CPU0; +8 entries, +0xC taken, the gate leaf on
  CPU2; +0x14..+0x1C the flag leaf's).
  `gate_chk`'s getter call at 0x6053CD80 becomes a call of the leaf: one aligned code word,
  `dd 04 2c ff` -> `dd 80 f2 b1` (the leaf lies below the call and within 16 MiB, so the
  displacement's top byte and the rest of the instruction stay). The leaf tail-jumps to the getter
  (stock) unless armed, the gate byte is 0 and the device word set; then it counts an entry and,
  with Qpkt +0x28 == 0, counts it taken and jumps to 0x6053CD98, past the gate and peaking tests,
  so the stock tests left (MovTeleStat != 2, the +0x38 / +0x2C test) return 1. Qpkt +0x28 is the
  u32 index of the frame's display address in the Qpkt's pair at +0x3C (0x6053CF4D stores the two
  together) and the flip 0x6051A690 takes a different path for index 0 and 1 [listing]: the leaf
  turns the stage on for display 0 only, the display of the LCD flips (MVR's display 0 read-back
  equals img1 [camera]). A Qpkt of display 1 keeps the stock result. Skipping the peaking test
  keeps the IPU outline path of the CREATE_PARAM filler off. After the call `gate_chk` uses only
  D0, D1, A2, SP and (4,SP); the leaf clobbers only D0 and the flags and uses no MUL / DIV (MDR
  holds the getter's return).
- **The cmd 0xE wrapper** on the setup word 0x615DFB78 (stock 0x6045D8F8), installed on CPU1 by
  compare-and-swap like the cmd 0xF wrapper and never undone. A record whose callback is MVR_DISP's
  0x6051C30F, with the gate byte 0 and a program configured: the stock cmd 0xF setup on the
  program's copy request (param, reply, len: local words 0..2 as for a cmd 0xF job, the stock copy
  program in 0x9D200010), and, while armed and for a T that is a live record of the pool's flip
  rotation (id +4 != 0, +6 == 1, +0xE == 0), differs from the setup before's, puts every fix target
  T + add on 16 bytes and whose area holds the program's rectangle at its pitch, the parameter
  fixes (word = T + add) and the module's image in 0x9D200010. The arm checks what depends on the
  program alone: every fix a byte of the rectangle (row add / pitch in y..y+h-1, byte add % pitch
  in 2x..2(x+w)-1) or a side output in the block's rows from y + h on (add below the block's
  0x3F4800 bytes; the side output's extent is the caller's: the pixel looks' stats at row 960)
  and, for a kernel marked `w640`, w == 640 and h a multiple of 4. Every other record keeps the stock cmd 0xE
  setup: movie peaking is unchanged. A refused record still runs the copy, which ends at once: MVR
  then flips T unchanged (it waits for the callback without a timeout, so every job must end).
- **Once per T.** The handler that posts request N - 1 stores N or clears the request in the same
  run (both steps are under the same Qpkt +0x55 == 0 test of 0x6053BC77 [listing]); the wrapper
  also runs the copy for a T equal to the setup before's (`repeats`), since a non-idempotent look
  must not run twice on one frame.
- **The hold, and FIFO sharing.** The driver runs one job at a time from one FIFO (1 running +
  3 queued); MVR_DISP waits for each job's callback before its next post, so the stage adds at
  most one job. Our cmd 0xF jobs and the stage still collide on the one image: a load rewrites it,
  and a cmd 0xE job may be running it. So the module counts the stage as its outstanding job:
  while armed, and until 40 ms (FDSP_E_HOLD_US) after both the disarm and the wrapper's last
  start, `fenykl_dsp_load`,
  `fenykl_dsp_verify` and `fenykl_dsp_submit` return `EBUSY` and `fenykl_dsp_ready` is false. At
  most one job of ours is ever in the driver's queue. A still pass or Rec View that starts while the
  stage holds the image gets `EBUSY`; the controller must disarm first (a shot, MENU). The module
  turning off (ETIMEOUT, EWEDGE) disarms the stage.
- **Program changes.** A request the handler stored before a disarm still posts one frame later
  (33 ms at 30 frames/s), and the wrapper reads param, reply and len without a lock. So
  `fenykl_lvc1_arm` with a request other than the stage's returns `EBUSY` until the stage has been
  disarmed and has seen no setup for 100 ms; the same request re-arms at once.
- **No status of the stage's jobs reaches the plugin**: their callback is MVR_DISP's on CPU2. A
  job of ours past the cmd 0xE bound ends 0xA111: MVR drops that frame and its pool record stays
  handed out until MENU frees the pool (stock behaviour). A wedged job freezes the panel until the
  watchdog disarms; MVR_DISP stays blocked, and movie peaking would freeze live view for the boot.
- **The deferral's witness** (`early`): at every armed setup (not a repeat) the wrapper compares T
  with MVR's last flipped block and the img1 shadow 0xA1C1A050. MVR_DISP waits for the job's
  callback before its flip, so a T found there was shown before its job: an early flip. `early`
  0 is necessary, not sufficient: it is read at the setup, not at the job's end, so it reads the
  same for a 20 us job as for a 3 ms look; that nothing else shows T during the job is
  [inferred] from MVR_DISP's wait, and a sample at the job's end would need the cmd 0xE callback.
  With the flag off the same frames also count as lost runs (MVR's last flipped block is T, not
  the run before's). No frame of the looks was read from the panel block unprocessed [camera:
  reads with a sampling window under 30 ms, several thousand per look].
- **Lost runs.** With the flag armed, MVR_DISP's flip after the job's callback is T's only flip,
  and MVR_DISP builds the next record only after it [listing], so at the next setup MVR's last
  flipped block (0xA1C2BE00) should be T after every run that ended well; that the flip writes
  that word before the next post is **inferred**. The wrapper checks it at each armed setup after
  a start: a T that is not there was dropped, the job ended 0xA111 (`lost`, the last one's T in
  `lost_blk`). Only within one armed stretch: a setup while disarmed (its frame is no longer
  deferred, a stock flip may come first) and the arm (a run before the disarm may have had no
  setup after it) forget the run unchecked; the arm also forgets the T before it, so the first
  setup is no repeat. Live view restarting after MENU or playback runs frames that MVR does not
  flip (12 selector entries and 1 flip in the second of a PLAY return, the pool at 3 records, and
  9 unflipped entries in the next, with the stage off [camera]); a run then looks lost (one did,
  70 ms after such an arm, with a job of 20-66 us far below the bound [camera]). So the stage arms
  only after the flag's settle, counted from the restart: the streak needs flips in a row and
  starts again at every entry without one, and the pool must be complete. From then on the
  wrapper starts no program in that armed stretch (the copy runs); the next arm from disarmed lets
  programs start again. A second lost run within 10 s of the one before turns the stage off for
  the boot, as the module is after a cmd 0xF 0xA111: that arm and every later one return
  `FENYKL_LVC1_ELOST`. A job past the bound repeats on every armed frame, so it is caught at the
  first re-arm; a one-off (inferred: below about 20 frames/s a request stored before a disarm can
  start the program after the re-arm and be flipped out of order) costs one frame and one leaked
  pool record. A setup that never comes (live view stopped after the run) leaves it unseen.
- **The hold covers an abort.** The end of a stage job, normal or the driver's abort past the
  bound, never reaches the plugin; after a disarm no later setup shows it either. So the hold is
  timed from the start, 40 ms: the 15-tick bound and 25 ms for the abort (cmd 0xF aborts called
  back within 1.6 ms of their 8-tick bound [camera]). The hold starts at the arm's load, so a
  higher task that runs between the load and the armed word sees it too. A still pass or Rec View
  that disarms the stage waits, sleeping, up to 250 ms for the module (`fenykl_dsp_ready`).

### 7.3 Use

```c
static const struct fenykl_lvc1_prog prog = {
	.kernel = &pixelart_crisp, .param = blk, .reply = reply, .len = 1024,
	.pitch = 3840, .x = 40, .y = 0, .w = 640, .h = 480, .w640 = true,
	.n_fix = 2, .off = { 0x84, 0x88 }, .add = { 80, 80 },	/* src = dst = T + 80 */
};
	fenykl_dsp_init(200);
	fenykl_lvc1_device(lcd);		/* the leaf's device word, any time */
	/* every tick while wanted: installs once, arms the flag (FENYKL_LVC1_WAIT until it
	   settled), then loads the kernel and arms the stage */
	r = fenykl_lvc1_arm(&prog);
	...
	fenykl_lvc1_disarm();			/* every tick while not wanted: the flag after its hold */
```

The kernel has the cmd 0xF job's ABI (section 2): frame words 0..9, the parameter block address
in local word 0. Its parameter block is the plugin's; per job the wrapper writes only the fix
words, before the DSP starts. Arm it only while still live view runs on the LCD with the 720 x 480
window and a pool, no magnify, P/A/S/M, not movie, record +0x130 == 0 (stock peaking would switch
the IPU outline on) and +0x21D == 0 (IMG_POST frames bypass the stage): `fenykl_lvfx_gate` and
`fenykl_lvc1_route`. `fenykl_lvfx_gate(now)` (`include/lvfx.h`, the opt-in `lvfx` capability)
checks the camera state (GUI on the plain live-view screen and its info panel, no magnify, the
mode dial, movie, live display registers, the LCD) and the 720 x 480 window with the 4:3 image
and a pool; it returns the first unmet condition (`fenykl_lvfx_why_name` names it). The stage may stay armed through a half-press [camera]; the flag is not
checked beyond that (a shot, movie, EVF, HDMI); it is armed while the stage is wanted plus its
hold. Disarm before MENU, a shot or a mode change, and run a watchdog on the stats' `setups` (one
per frame while armed, whether the program ran or was refused): a count that stays the same for
100 ms means live view stopped. `fenykl_lvc1_get_stats` gives the leaf's counts, the wrapper's
(setups, ran, copies, refused, repeats, stock, the last T, the last started T, the lost runs,
`early`) and the flag's (armed, arms, unarms, entries, streak) with the settle's other inputs
(`pool`, `early_recs`).

Normal counts: about two leaf entries per displayed frame once a request is stored (the
handler's stored-request test calls `gate_chk` too), `ran` equal to the new flips, one flag entry
per frame with the streak growing by one each, `early` 0, `lost` 0, `refused` 0 [camera:
setups = ran = flips].

Known limits:

- The lost-run check needs MVR's last flipped block to be written by MVR_DISP's flip before its
  next post, and the flag armed (an early flip would make every run look lost). `lost` stayed 0
  over 150 s with the flag and a test program [camera]. A false one stops the stage until the next
  arm; two within 10 s turn it off for the boot. Lost runs more than 10 s apart each leak a pool record until MENU.
- The settle (6 flips in a row, the pool complete) is chosen from one PLAY return [camera];
  whether MVR can still drop a frame after 6 flips in a row at a restart is not measured.
- The flag stays armed 100 ms after the stage's disarm and until the next disarm call after that:
  the plugin's next tick into movie (it changes nothing there: the gate byte is set),
  and through a still pass, which runs at the plugin task's priority and holds its ticks off (live
  view is stopped then).
- `fenykl_lvc1_arm` answers WAIT as long as the flag does not settle (a live-view mode with
  another pool count, or more selector entries than flips); the caller bounds it. The main
  plugin disarms after 4 s of WAIT with one warning (streak, pool count, records in flight from
  the stats) and pauses 2 s (`docs/pixelart.md` 6).

## 8. Open risks

- The image region is shared with test programs (section 3); nothing but this rule keeps a test
  program from writing it while the plugin's module is armed.
- Load time: about 950 instructions per slot (simulator), about 38 ms for the 1742-word body at
  the camera's measured rate of about 22.5 ns per instruction; a look kernel's load took 100-170 ms
  on the camera [camera]. The CRC-32 alone is about 390 instructions per slot, so under 20 ms for
  that body needs a cheaper check than CRC-32 or fewer loads.
- The wrapper stays armed for the boot, also under the firmware's own cmd 0xF user (the movie
  maker-note copy); no result of that is recorded here.
- Request words read by `ldw` and handed to the stream engine, and a DRAM-to-DRAM stream over many
  strips and jobs, have not run on the camera.
- The wrapper's entry stub runs on the DSP task's stack (CPU1, priority 21): 28 bytes plus the
  wrapper's own frame; the stack's size is not known.
- `EWEDGE` from a long stock job ahead of ours (a still's keystone or composite job) is possible with
  a short `queue_ms`; it is permanent for the boot.

# Picture Mode entries (`sdk/lib/pmode_em10ii.c`, `pmode_rule_em10ii.c`, `pmode_subs_em10ii.c`)

Status: simulator-tested (`tests/test_pmode.py`, `tests/sim/pmode_em10ii/`). E-M10 II v1.4 only
(capability `pmode`, opt-in: linked only into plugins whose `plugin.toml` has a
`[capabilities.pmode]` table, as its hidden option is not for every plugin).

- On the camera [camera, 2026-11-28/29], with the main plugin's three entries (0x16, 0x17, 0x18):
  the install, the 26-row list, selection from the menu and the SCP strip with the cursor on the
  chosen row at every reopen, direct moves between entries, the start on the saved entry after a
  power cycle, the SCP strip's borrowed icons (Vivid's on one entry), the live-view indicator
  showing the icon mode's image, drift after a dial round trip (section 7) and Live Control's icon
  field. On a one-entry build of the same mechanism shots had Natural's EXIF [camera,
  2026-11-20].
- On the camera [camera, 2026-12-01], with Handheld-4 current: the full SCP's Picture Mode cell
  shows the icon glyph and the entry's title, highlighted under the cursor; the header reads
  "Picture Mode" and "Saturation" on those cells; back on Natural the stock cell returns.
- On the camera [camera, 2026-12-04], with the main plugin's ten look rows: entries added at
  runtime with the values 0x1C..0x25, menu and SCP strip sets, the start on the saved entry.
- Simulator only: the header on Gradation and the Live Control icon switch's two code patches for
  the values past the stock enum.
- Per-entry sub-settings (`.subs`, section 3, sub-settings), on the camera with the main plugin's
  look rows [camera, 2026-12-04/05]: RIGHT on the current entry's row opened Natural's page with
  the entry's values, the four SCP cells drew and edited, values stayed per entry across moves
  and over a boot on an entry (boot rule, cfg slots), a boot without the entry put Natural's own
  values back, a dial move to ART swapped Natural's values back, and with the mode change's lock
  byte forced to 1 the swap skipped its writes and held within a tick of the byte's clear. The
  sync left to 0x6F's hook in the setter is supported by the EXIF and chroma of a still right
  after a set; the stores' values at that moment were not read.

## 1. What it does

Plugin Picture Modes ("entries") become rows of the stock Picture Mode list (Shooting Menu 1 >
Picture Mode, the SCP Picture Mode item and its strip), after Partial Color, in the order of their
API values. Each develops as Natural (the library patches no tone table, section 6), borrows the
icons of a stock mode for the SCP cell and the live-view indicator, and the plugin can ask at any
time which entry, if any, is the current Picture Mode, or be told when that changes, to run its own
effects (live view, the recorded image) only then.

Modules know nothing of each other: each declares its entries at file scope or adds them at
runtime (entries built from a file, e.g. custom looks), and the library installs them all at once.

Without the plugin the camera knows nothing of them: the stored Picture Mode is Natural's, so the
camera boots into Natural in every screen and file.

## 2. API (`include/pmode.h`)

```c
#define FENYKL_PMODE_HOLE_MIN 0x16u	/* holes of the stock enum */
#define FENYKL_PMODE_HOLE_MAX 0x18u
#define FENYKL_PMODE_LOOK_MIN 0x1Cu	/* past the stock enum */
#define FENYKL_PMODE_LOOK_MAX 0x25u
#define FENYKL_PMODE_MAX 13u

enum fenykl_pmode_icon {
	FENYKL_PMODE_ICON_NATURAL,	/* the default */
	FENYKL_PMODE_ICON_VIVID, FENYKL_PMODE_ICON_MUTED, FENYKL_PMODE_ICON_PORTRAIT,
	FENYKL_PMODE_ICON_MONOTONE, FENYKL_PMODE_ICON_CUSTOM, FENYKL_PMODE_ICON_IENHANCE,
};

typedef void (*fenykl_pmode_change_fn)(const struct fenykl_pmode *old,
				       const struct fenykl_pmode *new);

struct fenykl_pmode {
	const char *id;		/* stable identity, persisted (as a hash); ASCII, 1..23 */
	const char *title;	/* menu row and SCP strip; ASCII, 1..15 */
	fenykl_pmode_change_fn on_change;	/* optional */
	uint8_t value;		/* API value */
	uint8_t icon;		/* enum fenykl_pmode_icon */
	bool subs;		/* borrow Natural's sub-settings, kept per entry (section 3, sub-settings) */
};

/* file scope: const struct fenykl_pmode sym in .fenykl_pmode (prefix static for a local one) */
FENYKL_PMODE(sym, "id", "Title", value, .icon = ..., .on_change = ...);

int fenykl_pmode_add(const struct fenykl_pmode *e);	/* plugin task, before the start */
int fenykl_pmode_start(void);				/* plugin task, once, after fenykl_cfg_init */
const struct fenykl_pmode *fenykl_pmode_current(void);	/* any task or core */
void fenykl_pmode_get_stats(struct fenykl_pmode_stats *st);
void fenykl_pmode_status(void);
extern struct fenykl_log_module fenykl_pmode_log;	/* module "pmode" */
```

Example (`projects/main/main_pixel.c`):

```c
static FENYKL_PMODE(mpx_pm_crisp, "pixel.crisp", "Pixel Crisp", 0x16);
...
	if (fenykl_pmode_current() == &mpx_pm_crisp)
```

- **Declaring**: `FENYKL_PMODE` puts the entry in the linker section `.fenykl_pmode`
  (`arch/em10ii/link.ld`, iterated as one array like the cfg library's `.fenykl_cfg`). Compile time
  checks an id of 1..23 and a title of 1..15 characters (string literals) and a value in one of
  the two ranges; the linker refuses more than `FENYKL_PMODE_MAX` declarations.
- **Adding** (`fenykl_pmode_add`): an entry the caller owns (not const data of the library, kept
  unchanged until power-off), checked as a declaration is, at run time: id, title, value, icon, no
  value or id hash another declared or added entry has, at most `FENYKL_PMODE_MAX` entries in
  all. Plugin task, before `fenykl_pmode_start`: the start closes the adds, so the list
  the install takes is known before the library task exists. 0, `FENYKL_PMODE_EARG` or
  `FENYKL_PMODE_EBUSY` (after the start, whatever it returned); every refusal is logged. The list
  holds what was declared and added, so the row count follows the adds: no unused rows.
  An added entry's id may live anywhere, e.g. in a heap block outside the plugin image, where the
  log's `%s` prints only the address (`docs/logging.md` 3): the library formats every line that
  names an id at once and logs it as copied text (`fpm_log_id`).
- **Values** are the entries' own and never derived from the declaration order: the camera keeps
  the value in its state while the entry is current, so an entry keeps its value across builds.
  The values are 0x16..0x18, the holes of the stock enum (used by pixel art: Pixel Crisp 0x16,
  Arcade-32 0x17, Handheld-4 0x18), and the ten values 0x1C..0x25 past the stock enum (custom
  looks); 0x19..0x1B stay unused. Capacity is fixed: 13 entries, the tables are sized for them. The
  entries take the list rows after the stock ones in value order: slot k is row 23 + k.
- **Starting** (`fenykl_pmode_start`): checks the declared entries (a bad one or two with one value
  or id, also with an added one: logged, `FENYKL_PMODE_EARG`, nothing installed for the boot) and creates the library task
  "FYKPM" (priority `FENYKL_LIB_TASK_PRIO` 55, 4 KiB stack). The task runs every 100 ms. Until the
  install it tries it: it waits for sections 2..4, live view (so a closed menu), the Picture Mode
  props holding a stock pair, and the setting and mode-rule lookups the boot builds. A stock word
  that differs from v1.4 refuses the attempt; the install is attempted up to 5 times in all, 1 s
  apart (the boot may still build what the check reads), then given up for the boot and logged
  once. Installed, the task tracks the
  state (the tick): drift, the hidden option, on_change. There is no removal: the
  entries stay for the boot.
- **`fenykl_pmode_current`**: the current entry, NULL if a stock mode is current, nothing is
  installed or the install failed. Three word reads in uncached lines, no call into the firmware,
  so it is safe from a 1 ms task, a firmware task or another core (on another core compare the
  pointer only). A set through the menu,
  the SCP or another setting-layer path shows at once; props written past the setting layer show at
  the next tick.
- **`on_change(old, new)`**: called once per change of `fenykl_pmode_current()`, `old` and `new`
  entries or NULL: `old`'s function, then `new`'s if it is another function. `old` is always the
  `new` of the previous call (NULL before the first), so a module that keeps what it was told
  never misses a step. The start entry goes out at the end of the install in the same masked
  region in which `current()` first names it; a set before that sees `current()` NULL and passes
  `old` NULL. on_change must not set Picture Mode (setting 0x6F) itself: a set from within a
  setter-side call is not supported. Contexts:
  - a Picture Mode set on CPU0: from the library's setter, in the firmware task that sets (the menu
    and the SCP set from the GUI task, from the static analysis), **before the stock
    member write**, so whatever the callback changes (colour tables, its own state) is in place
    before live view recomputes and before a shot. No sleeping, no file I/O, keep it short. During
    the call `current()` still returns `old`.
  - every other change (the start entry at the install's end, a set on another core, props
    written past the setting layer, drift): from the library task.
  A set that runs while the library task delivers is delivered by it right after its own call, the
  library task does not deliver while a set runs, and it decides each delivery in the same masked
  region in which it updates the state `current()` reads, so no two calls overlap from these two
  paths and none is lost or repeated. A set through a row outside the library's lists (not
  expected) moves no tag and delivers nothing itself; the library task delivers whatever
  `current()` then says.
- **Sub-settings** (`.subs`, opt-in per entry): while the entry is current, RIGHT on its row opens
  Natural's sub-settings page (Contrast, Sharpness, Saturation, Gradation) and the full SCP's four
  cells draw and edit, on Natural's stored values, which the library swaps per entry: each entry
  keeps its own values by id (a new entry starts at +-0 / Normal), Natural keeps its own. The swap
  runs right after the delivery's on_change calls return (setter or library task), so a module's
  effects go in first. An entry without `.subs` behaves as before: a set of it zeroes the current
  contrast, sharpness and saturation, the current gradation keeps the previous mode's (section 3),
  RIGHT and the SCP cells are dead, and Natural's own values stay in the stores. The stats say
  `subs` 1 (in), 0 (no entry asked), -1 (refused for the boot), -2 (off: cfg not loaded at the
  install), with the swaps, the stock writes of the stores plus one per held row write (edits) and the
  longest swap in microseconds (wall time on the running task, not masked; a library-task swap
  includes its sync); `fenykl_pmode_status` logs them.
- **Icon**: `.icon` picks the stock mode whose icons the entry shows in the SCP strip (both icon
  sizes), in the full SCP's Picture Mode cell (that mode's icon glyph, before the entry's title) and
  in the live-view Picture Mode indicator. The Shooting Menu 1 Picture Mode row
  shows no icon for an entry (its source is not traced).

## 3. What it patches

Every swap is a data word, checked against its v1.4 value just before it is replaced
(compare-and-swap with the D-cache written back around it, interrupts masked), except two code
patches of the Live Control icon switch that go in only with an entry at 0x1C or above (pixel
art's entries alone patch no code). With `n` entries:

| what | words | change |
|---|---|---|
| mode rule of 0x6F (`data.pmode_rule`) | record +4 | the 32 conditions copied, each of the 11 remaps with `n` more pairs {value, Natural's target} |
| per-id check of 0x6F (`data.setting_value_checks` +8) | the check word | a check that allows the entries' values and calls the stock check for every other value (section 5) |
| setting record 0x6F (`data.setting_rec_pmode`) | +4 vals, +8 xlat, +0xC size | 23 + n-row copies (0x5C0 -> 0x5C0 + 0x40 n bytes; 0x680 for 3) |
| Picture Mode page (`data.pmode_view_desc`) | +4 rows, +8 count | 23 + n title rows (count 0x17 -> 0x17 + n), the entries' kind-5 inline titles |
| SCP item 0x19 (`data.scp_item_pmode`) | +4, +8, +0x24, counts +0xC, +0x28 | a cell per entry with its icon mode's two icons and the entry's title |
| Live Control icon (`data.pmode_lv_icon_cases`) | the word of each hole entry's value | 0x6097F925 (`ret`) -> the case label of the icon mode |
| Live Control icon switch, pointer (`data.pmode_lc_icon_table`, code) | imm32 at 0x6097F8A0, only with an entry from 0x1C | 0x60BDD7A0 -> a 0x26-word copy of the jump table |
| Live Control icon switch, bound (`data.pmode_lc_icon_bound`, code) | `cmp 27,d0` at 0x6097F896, only with an entry from 0x1C | `a0 1b` -> `a0 25` (`cmp 37,d0`) |
| live-view indicator (`slots.pmode_lv_icon`) | the LV info viewer's icon callback word 0x615F5878 | 0x60A228F7 -> the library's wrapper, which calls it first |
| full SCP cell (`slots.pmode_scp_cell`) | the SCP viewer's Picture Mode cell callback word 0x615F4E00 | 0x60A0109A -> the library's wrapper, which calls it first |
| full SCP header (`slots.pmode_scp_label`) | the SCP viewer's header callback word 0x615F4D80 | 0x60A00667 -> the library's wrapper, which calls it first |
| full SCP cell title (`slots.pmode_scp_panel_fill`, `slots.pmode_scp_panel_data`) | the SCP panel's vtable words 0x60CA885C (first fill) and 0x60CA8880 (data change) | 0x609BDD4E, 0x609BE075 -> the library's wrappers, which call them first |
| custom setter of 0x6F (`slots.pmode_setter`) | hook entry +0x34 | the library's setter |

Each slot's member row is Natural's {2, 0} plus a tag word (word 2): Natural's row has tag 1, slot
k's row tag 2 + k. The setting layer's get composes the props into a zeroed row and returns the
first of rows 0..n-2 equal to it in all 16 words, else the last row. Exactly one of Natural's row
and the entries' rows is untagged, the current one; the others carry their tags. So {2, 0} matches
only the untagged row (or reaches it as the last row) and reads back as Natural or the current
entry. The tags are distinct because the menu finds each row's value by the same search on the
row's own words: a tagged row must match itself and no earlier row, or two list rows would read
back as the same value.

The setter moves the untagged slot: it clears the new row's tag first and then tags the old row, so
in between both are untagged and {2, 0} reads back as the earlier of the two rows, the old or the
new value, never a third (with one shared tag order, "tag first", every row would be tagged in
between and {2, 0} would read back as the last entry). Every copy is a strict extension of its stock
table, pointers go in before counts, and a row other than Natural's is untagged only while the
counts include it: a reader between two swaps sees the stock 23 entries or all 23 + n, and {2, 0}
always reads back as Natural or an entry. The copies live in `.shared` lines; the firmware gets
their uncached alias.

The live-view indicator: the LV info panel draws the Picture Mode image from GUI data slot 0x2C
+0x1A and hides the widget when it is 0. In live view the LV info viewer (vtable 0x60D5A02C, show
0x60A20772) produces that field: its show runs 0x72 per-item callbacks from the RAM table 0x615F57BC
({adj, fn}, adj 0xFFFFFFFF: `calls fn`, A0 = viewer, result unused), then publishes slot 0x2C if it
changed. Entry 23's callback 0x60A228F7 clears u16 viewer +0x1E (the slot's +0x1A) and u16 +0x220
(u8 +0x220 and +0x221), returns at one of two early gates (setting 0x6D == 1; the viewer's display
kind u32 +0x774: 0 passes, 1 passes only with u32 +0x780 == 0, +0x7B8 != 0 and +0x778 one of the
three words at 0x60D58074, any other kind returns), else looks the value of 0x6F up in
`data.pmode_lv_images` {value, image} (u16 +0x1E) and `data.pmode_lv_indexes` {value, index} (u8
+0x220), writing nothing on a miss, and stores u8 +0x221 = 2. An entry's value is in neither table,
so the indicator went blank. The library swaps the word 0x615F5878 (`slots.pmode_lv_icon`, checked
to hold 0x60A228F7 with 0xFFFFFFFF before it, the two tables checked by their FNV-1a) for a wrapper.
The wrapper clears u8 +0x221 (so a gate return never reads a previous call's 2) and calls the stock
callback. Then, on CPU0, if +0x221 is 2 (the table path ran), +0x1E is still 0 (the value missed)
and an entry is current, it stores the image and index of the entry's icon mode, which the install
reads from the two stock tables by the icon's stock value. The gates and every stock value stay
exactly as stock. The word goes in after the Live Control words and comes out before them.

The full SCP's Picture Mode cell: the full SCP (OK in live view) is drawn from GUI data slot 0x33,
which the SCP viewer (vtable 0x60D467FC, show 0x60A00311, panel 0x1B) produces. Its show reads the
slot into viewer +0x5C0, runs 0x44 per-item callbacks from the RAM table 0x615F4CAC ({adj, fn}, adj
0xFFFFFFFF: `calls fn`, A0 = viewer, result unused; written once by the static constructor
0x609FF883) and publishes the slot. Entry 42's callback 0x60A0109A fills the Picture Mode cell at
viewer +0x6C0 (slot 0x33 +0x100): it clears u16 +0x6C0 (a string id) and u8 +0x6C3 (the state),
returns unless the value of 0x6F is one of the seven non-art stock modes (a chain of compares at
0x60A010CC), else looks the value up in `data.scp_pmode_cell_strings` (23 {value, string id} pairs)
and stores the state: 2 when u16 viewer +0x5B8, the kind of the cell under the cursor, is 0xD (this
cell), else 1. Entry 43 does the same for the art values. An entry's value passes neither, so the
cell stayed empty. The library swaps the word 0x615F4E00 (`slots.pmode_scp_cell`, checked to hold
0x60A0109A with 0xFFFFFFFF before it, the table checked by its FNV-1a) for a wrapper that calls the
stock callback and then, on CPU0, if the state is still 0 (the gate returned) and an entry is
current, stores the string id of the entry's icon mode, read at install from the stock table, and
the state as the stock path does.

The panel side: panel id 0x1B is type 0x6019 (show-panel 0x60961118), class vtable 0x60CA86F0, the
only panel code that reads slot 0x33 (into panel +0x5C0, so the cell is at panel +0x6C0 too). Its
first fill (vt+0x16C, 0x609BDD4E) and its data change (vt+0x190, 0x609BE075, the cell part when slot
0x33 changed) run the cell updater 0x609BEB34: widget 0x41 shows the string id with the stock
set_lang 0x60974898 (0 hides it) in the colours of the state; with u8 +0x5C3 bit 1 (an art value) it
shows the art cell +0x6D0 instead. The ids are strings with an icon glyph escape: 0x6B2 is
`@A095@Natural` (English string resource; the "3" on the camera is glyph 0xA095). The cell record
has no kind for inline text and the slot is copied by value, so the title cannot travel through the
viewer. The library swaps both panel words (`slots.pmode_scp_panel_fill`,
`slots.pmode_scp_panel_data`, checked to hold their v1.4 values) for wrappers that call the stock
method and then, on CPU0 with an entry current, the non-art cell drawn (state != 0, string id != 0)
and widget 0x41 present at panel +0x318 + 4 * 0x41, set the widget's inline text with the stock
`gui_widget_set_text` 0x60974F9C: the string's leading `@XXXX@` escape and the spaces after it (from
`gui_res_string`, the loaded language) followed by the entry's ASCII title. The text widget draws
inline text instead of its lang id; the stock set_lang frees it on the next change of slot 0x33, so
a stock mode reverts by itself. set_text returns early on an equal text, so the wrapper sets it on
every call without a redraw.

The header above the grid: entry 26's callback 0x60A00667 writes u16 viewer +0x5C0 (slot 0x33 +0, a
string id; the panel hides the header on 0) from `data.scp_pmode_labels`, a table chosen by the
cursor's cell kind (0xD Picture Mode: all non-art values -> 0xCB "Picture Mode"; 0x10 Saturation:
0xE3 "Saturation", Monotone 0x249 "B&W Filter"; 0x11 Gradation: 0x248, Monotone 0x24A "Pict.
Tone"), nothing written on a miss: with an entry current the header kept slot 0x33's old value (0
on the camera: blank). The library swaps the word 0x615F4D80 (`slots.pmode_scp_label`, 0xFFFFFFFF
before it, the 0x118 bytes of the three tables checked by FNV-1a) for a wrapper that calls the stock
one and then, on CPU0 with an entry current and the cursor on kind 0xD, 0x10 or 0x11, writes the
label the tables give Natural (a non-art, non-Monotone mode, which is how the cells draw for an
entry). The slot words go in last (live-view icon, SCP cell, header, panel fill, panel data) and
come out first, in reverse.

| icon | stock value | SCP cell string |
|---|---|---|
| i-Enhance | 7 | 0x252 `@A019@i-Enhance` |
| Vivid | 0 | 0x6B1 `@A094@Vivid` |
| Natural | 1 | 0x6B2 `@A095@Natural` |
| Muted | 2 | 0x265 `@A024@Muted` |
| Portrait | 5 | 0x6B3 `@A096@Portrait` |
| Monotone | 3 | 0x3BA `@A041@ Monotone` |
| Custom | 6 | 0x3BC `@A045@ Custom` |

The Live Control icon: the function at 0x6097F881 gets 0x6F, returns for values over 0x1B
(`cmp 27,d0` at 0x6097F896) and jumps through the 0x1C-word table at 0x60BDD7A0 (`mov 0x60bdd7a0,a0`
at 0x6097F89E, `mov (d0,a0),a0; jmp (a0)`). Each case loads an image id and stores it as u16 at
0x619A3D52, slot 0x2C +0x1A of the Live Control producer 0x609809AD, which only a state function
of the Live Control super state calls. The words of 4 and 0x16..0x19 hold 0x6097F925, a `ret`, so
no image is written and the previous one stays. The library checks all 28 words against v1.4 and
gives the word of each hole entry's value the stock word of its icon mode (on the camera, Live
Control drew Natural's image 0x233 for an entry with Natural's icon through these words).

A value past 0x1B returns at the bound (`ret [d2],16` at 0x6097F89A, no image written). With an
entry there the library builds a copy of 0x26 words (values 0..0x25) in a `.shared` line: the 28
stock words, `ret` (0x6097F925) for the free values 0x1C..0x25, and each entry's value (hole or
not) the case label of its icon mode. It then patches two code immediates of the switch: first the
pointer, the imm32 of `mov 0x60bdd7a0,a0` (`fc dc a0 d7 bd 60` at 0x6097F89E; the imm32 at
0x6097F8A0 is 4-aligned), 0x60BDD7A0 -> the copy's uncached alias, with `fenykl_code_patch_word`
(one aligned store, so a core fetching it sees the old or the new word whole); then the bound,
`cmp 27,d0` -> `cmp 37,d0` (bytes `a0 1b` -> `a0 25` at 0x6097F896; the imm8 is sign-extended and
the `bls` after it unsigned, so any bound up to 0x7F keeps the compare as is), with
`fenykl_code_patch` (2 bytes compared, the one that differs written). Both go through the uncached
alias with interrupts masked, the D-cache written back and CPU0's I-cache invalidated (`hooks.c`);
the switch runs in the GUI task (CPU0, from the static analysis). Between the two patches a reader
sees the copy with the stock bound, which reads exactly the stock words for 0..0x1B. With an entry
from 0x1C, the install compares the 2 code bytes and the word with their v1.4 values once the list
is taken, before it writes anything; the patches themselves compare again before they write. With
holes only the code is neither checked nor written. Removal (a rollback) runs in reverse: the bound
first, so no value past 0x1B reaches the pointer, then the pointer; the copy stays as it is for the
boot. A bound that cannot be put back (its bytes not ours, or the I-cache invalidation failing)
is logged and keeps the pointer on the copy: the stock pointer with bound 0x25 would read past the
28 stock words (word 0x1C holds 0x80).
The case labels are stock code, so no plugin code runs in that path.

| icon | stock value | case label (word) | image id | index |
|---|---|---|---|---|
| i-Enhance | 7 | 0x6097F8A8 | 0x231 | 1 |
| Vivid | 0 | 0x6097F8AD | 0x232 | 2 |
| Natural | 1 | 0x6097F8B2 | 0x233 | 3 |
| Muted | 2 | 0x6097F8B7 | 0x234 | 4 |
| Portrait | 5 | 0x6097F8BC | 0x235 | 5 |
| Monotone | 3 | 0x6097F8C1 | 0x236 | 6 |
| Custom | 6 | 0x6097F8C6 | 0x237 | 7 |

Choosing an entry without `.subs` runs the per-mode sync's default case (the entries' values are
unknown to it): the current contrast, sharpness, saturation, effect and mono filter become 0; the
current gradation (0x69) and 0x3C7 keep their values (the sync preloads both from the currents and
the default case reads no store), so the gradation of the mode or entry before stays: Low Key on
a `.subs` entry or on Natural is still Low Key after a set of an entry without `.subs`. A `.subs`
entry syncs as Natural on its own values (sub-settings below).

### Sub-settings of `.subs` entries (`pmode_subs_em10ii.c`)

Natural's stores (0x78 contrast, 0x79 sharpness, 0x7A saturation, 0x139 gradation; sel 2 values
-2..+2, gradation Low Key 0, Normal 1, High Key 2, Auto 3) are the edit buffer of whichever row
holds them: Natural's own values or a `.subs` entry's. A delivery of another row reads the stores
into the holder's row and writes the new row into them through the setting layer
(`setting_set_sel(id, v, 0, 2)`, only the values that differ, each read back; a value that does
not read back is logged), with the stores' after-set hooks muted. A stock mode change (the mode
dial: 0x6029E901 and its siblings) sets the lock byte `data.usrset_lock` (0x61874628) to 1 before
its snapshot of the settings and back to 0 after its commit and the shadow restore, and usrset_set
(0x602CB645) skips every store write while it is 1 (the setting layer's shadow is still written,
then restored from the snapshot); the commit writes all settings back from its working copy. So the
swap writes no store while the byte is 1 (`mode change, store 78 not written`, read before each
write through the cached alias on CPU0, the view usrset_set has). A write that does not read back
anyway (a change starting between that check and the write, or any other cause) is logged at
error level (`store 78 holds 2 after 0`). Either way the swap does not hold (`row 1 -> 0, ... us,
not held`): the stores are stale, no row reads them (neither the next swap nor the tracker), the
swap does not sync them (the stock hooks still may), and the library task tries the holder's row
again each tick, as a delivery (a set meanwhile is delivered at the next tick): no write while the
byte is 1, then the write, until it holds (`row 0 held after N tries`), then it syncs once as
Natural if 0x6F reads Natural or a `.subs` entry. A tick that skips counts as a try; a row still
not held after 50 tries (5 s) is logged once at error level (`row 0 not held after 50 tries`); the
tries go on. [the byte's writer and reader and the transaction from the code; on the camera a dial
change held the byte 210-730 ms as the dev monitor read it (CPU1, may lag), and the byte forced to
1 dropped the swap's writes, which held once it was 0 (before the skip existed); with the skip,
the byte forced to 1 gave the skip line and no error line, the row held within a tick of the byte's
clear, and a 9 s hold gave exactly one `not held after 50 tries` (2026-12-05)] In the setter the
swap writes the stores only: 0x6F's after-set hook runs after the member write of every set and
syncs. In the library task (drift, a set on another core, the start) it syncs once itself
(`pmode_sync(0, 1)`) when 0x6F then reads Natural or a `.subs` entry; after a dial change to an art
mode nothing syncs. The wrappers decide "a `.subs` entry is current" on
`setting_get_sel(0x6F, 0, 2)` mapped to an installed entry, not on `fenykl_pmode_current()`, which
follows props written past the setter only at the next tick. A call on another core runs the stock function only.

Patch points, after the library's own install (whose check wants config 3's RIGHT words and 0x6F's
hook entry stock), only if an entry has `.subs` and cfg is loaded. All are checked first (each
stock word, the adj words before the two cell slots, the FNV-1a of the cell tables); any mismatch
refuses all of them for the boot (logged per word), and a word changed during the install rolls
back the ones in, in reverse. The entries and the plugin's effects are not affected by a refusal.

| # | point | word | stock | ours |
|---|---|---|---|---|
| 1 | config 3 RIGHT pointer (`data.pmode_config` +0x14) | 0x60D30E04 | 0x60D2D10C | a `.shared` copy: the 0x15 stock records, then {1, value, 0, 0xE, 4, 0} per `.subs` entry (group 0xE id 4: Natural's page). Only the holder's record is live: the others, and Natural's while an entry holds the stores, get value 0xFFFF |
| 2 | ... count (+0x18) | 0x60D30E08 | 0x15 | 0x15 + the `.subs` entries (after the pointer) |
| 3 | `slots.scp_actuator_factory` | 0x60D29D3C | 0x609F526A | the stock factory; an object with the five stock words of the detail SCP's init (vtable 0x60D37F84, +0x38 0, u8 +0x90 0x22, +0x94 0xFFFFFFFF, +0x98 0x609F61ED) gets its re-latch pointer +0x98 wrapped and, with a `.subs` entry current, its sub-setting cells' ids that read 2000 become Natural's (0x79, 0x78, 0x7A, 0x139); any other object stays as the stock factory made it |
| - | per object +0x98 | heap | 0x609F61ED | the stock re-latch (run before every read of the ids), then the same rewrite. Dies with the object; passes through for any other mode and while the points are out |
| 4, 5 | `slots.pmode_scp_sharpness`, `_contrast` | 0x615F4E10, 0x615F4E18 | 0x60A0118F, 0x60A0124A | the stock cell; a blank cell is filled for a `.subs` entry as the stock body fills it for Natural (current 7 / 8 through the setting layer, `data.scp_sub_cell_tables`) |
| 6-10 | `slots.pmode_store_*` (+0x18 of 0x78, 0x79, 0x7A, 0x139, 0x3F8) | 0x6033BE84 + 0x3C k | 0x602A0D24 | muted during a swap: nothing (a row write that held counts one edit after it); else an edit is counted, and with a `.subs` entry current the sync as Natural; else the stock hook (it syncs only when 0x6F reads Natural). 0x3F8 is wrapped, not swapped |
| 11 | `slots.pmode_sync_hook` (+0x18 of 0x6F), last | 0x6033B344 | 0x602A0CD6 | a `.subs` entry current: `pmode_sync(0, 1)` and the REC mode notify instead of the sync of the entry's value; else stock |

0x6F's +0x30 hook (bank 1) is left stock. Nothing removes the points at run time (no removal of
entries, and `.subs` has no switch).

## 4. Persistence and boot

- The props stored at power-off are always a stock pair; with an entry current they are Natural's
  {2, 0}. EXIF and playback say Natural.
- The hidden option `pmode.id` (INT 0..0x7FFFFFFF, no settings row) remembers the entry current at
  the last set by id: 31 bits of the FNV-1a of its id, 0 for none (an id whose hash is 0 is
  refused). Adding or removing a module, or reordering the build, does not change which entry
  boots current. The tick writes the option only after a set (or after it dropped the entry, 5), so
  a value the cfg library loads late is not overwritten.
- At install the entry whose id hash the option holds starts current only if the props are
  {2, 0}; an id no installed entry has (its module removed) or other props start on the stock mode
  and the option is cleared. Starting current is no set: for an entry without `.subs` the
  per-mode sync does not run, so contrast and the other sub-settings are what the boot restored
  (Natural's, 0 after a set of the entry); for a `.subs` entry the start delivery swaps its row
  into the stores and syncs.
  The start entry goes out as on_change(NULL, entry) at the end of the install.
- Boot without the plugin: Natural everywhere, nothing to clean up.
- **Sub-settings** (hidden options of the library, written by the library task, saved by cfg 2 s
  after the last change): 13 slots `pmode.subN.id` (an entry's id hash, 0 free) and `pmode.subN.v`
  (its values as four decimal digits, each the sel 2 value + 5, in the order contrast, sharpness,
  saturation, gradation: 5556 is 0 / 0 / 0 / Normal, 6477 is +1 / -1 / +2 / High Key),
  `pmode.sub.nat` (Natural's own values while an entry holds the stores; not written in a boot
  without a `.subs` entry) and `pmode.sub.holder` (the id hash of the entry whose values the
  stores hold, 0 Natural; with stale stores it never goes to 0 but names the entry whose row
  they held before the swap that did not hold, so the boot rule never reads them as Natural's
  own; a look set less than a tick before a dial move to ART thus persists as the holder until
  Natural's row holds [simulator only; cfg saves 2 s after the change, so this covers a stale
  window that lasts that long]). At the install each `.subs` entry takes the slot with its id hash,
  else a free one, else one whose id no installed entry has and that is not the holder's (reset to
  the defaults). A removed or renamed entry keeps its slot until a new entry needs it; one added
  back under its id gets its values back. A slot or `nat` with a digit outside the stock list takes
  the defaults (logged W). Swaps, slot assignments and edits reach cfg at the next tick: the store
  hooks count every stock write of the stores (the page, the SCP, Reset, a Myset recall) and the
  tick reads them into the holder's row unless a swap ran meanwhile or the stores are stale. Each
  row write that holds (a swap, a stale row written again, the boot rule's) also counts one, after
  its muted writes (one that does not hold leaves the stores stale, which the tick does not read),
  so the tick reads the new holder's row once (a stock write muted inside the swap reaches
  it; unchanged values write no option). Each stock mode change also counts five: after its
  commit it runs every setting's +0x18 hook (0x6029D40B(0)), Natural's five stores' among them,
  with no write and no log line [code; +5 per dial move seen on the camera].
- **Boot rule** (once, at the install's end, before the start entry's delivery; also with no
  entries and with the points refused, never when the install itself was refused): the persisted
  holder H decides. H = 0: the stores are Natural's own (read into Natural's row); else Natural's
  row is `pmode.sub.nat`. Then the row of the entry delivered so far (none before the start
  delivery, so Natural's; an entry's only when a set delivered it before the boot rule; Natural's
  row if it has no `.subs` or the points are out) is written into the stores, unless H = 0 and
  Natural's row is the one; a write that holds syncs once as Natural if 0x6F reads Natural or a
  `.subs` entry. The holder is thus always the delivered entry's row. A write that does not hold
  (the install inside a mode change) syncs nothing, leaves the stores stale and the holder option
  at H, and the tick writes the row again like a swap's, also with the points refused, with no
  `.subs` entry or with no entry at all (then always Natural's row, whatever entry is current; a
  set's swap writes it, too) [simulator]. The start
  delivery right after swaps the start entry's row in (a second write and sync when H names an entry
  and a look starts current). So a look current at boot gets its cfg row (the stores after a relay
  cut hold the last soft power-off values), and a look's values left in the stores (a boot without
  the plugin, a removed look, a missing or refused FENYKL.LKS) are replaced by Natural's own at the
  first plugin boot. The boot rule runs as a delivery: a set landing meanwhile neither delivers nor
  swaps; the library task's delivery right after the boot rule delivers whatever is current then and
  swaps from the holder's row. With cfg not loaded at the install (card gate closed at
  `fenykl_cfg_init`, `fenykl_cfg_get_stats` `loaded` false) there are no points, no boot rule and no
  option is set for the boot (`sub-settings: cfg not loaded: off`).
- Accepted losses: a change less than ~2.1 s before a power cut or soft power-off (cfg has no
  power-off flush). A Picture Mode change in that window before a soft power-off can leave cfg
  saying Natural held the stores while the flash holds an entry's values: the next boot then keeps
  them as Natural's. Natural edited in a boot without the plugin after an entry's values were left
  in the stores is overwritten by the cfg rows at the next plugin boot that starts on that entry.
- Reset and Myset: a Reset, or a Myset recall whose Picture Mode is Natural, made while an entry is
  current keeps that entry current: the props are already Natural's {2, 0}, so unless the recall
  sets 0x6F through the setter, nothing tells the library that Natural was chosen, and the
  plugin's effects stay on. Select Natural in the menu or the SCP to leave the entry.
  A Myset saved while an entry is current stores Natural. [inferred from the design; not run on the
  camera]
- Known ambiguity: if the user chose Natural while the plugin was absent (or something restored
  {2, 0} past the setting layer at power-off), the next boot with the plugin starts on the saved
  entry. One menu selection fixes it. If the card is not mounted when `fenykl_cfg_init` runs, the
  option is loaded later than the install: the camera starts on Natural for that boot and the
  option keeps its value until the next set.

## 5. Fail-safes and side effects

- Every stock word, list and table the install reads or replaces is checked first: the setting
  record and its lookup (and no count override on 0x6F), the hook entry with its empty setter word,
  the member list, the page descriptor, config and title rows, the 23 member rows and values, the
  rule record, its lookup, the FNV-1a of its conditions and remaps, the per-id check words, the SCP
  item and its three tables, the 28 words of the Live Control icon table, the Live Control
  switch's bound bytes and table pointer in code (only with an entry past 0x1B), the LV viewer's
  icon callback word and the word before it, and the FNV-1a of the two tables the callback searches,
  the SCP viewer's cell and header callback words and the words before them, the FNV-1a of the
  cell's string table and of the three header tables, and the SCP panel's two vtable words.
  Any mismatch: logged, nothing written. A word that changes during the install: everything done
  so far is put back (reverse order).
- Any install failure (a refused declaration, the stock check after its retries, a rollback that
  exhausted the retries, the task not created): logged once, nothing stays written (except a word
  that rollback finds holding neither the stock value nor ours: someone else's, left in place and
  logged), `fenykl_pmode_current()` is NULL for the boot and no on_change runs. `current()` names
  an entry only once every word is in.
- The live-view icon wrapper runs where the viewer shows (the GUI task, CPU0, from the static
  analysis). On another core it only calls the stock callback. It never logs.
- The setter runs where the firmware sets 0x6F. On another core it only moves the tags and calls
  the stock member write. It always calls the stock member write, so the props are exactly the
  stock row's.
- Props written past the setting layer while an entry is current (no set between two ticks that
  both see props other than {2, 0}): Natural's row is untagged again, so a later {2, 0} reads as
  Natural, and the option is cleared (stats `drift`).
- The value check of 0x6F: the stock check (0x6029E24C, entered with `calls` by the reader
  0x6029E71F, D0 = value, D1 = a flag) maps a value to its Picture Mode Settings show flag through a
  table of the 23 stock values and refuses every other value, so it refuses the entries. The
  library's check allows the entries' values and calls the stock check for every other value with
  the same D0 and D1 and returns its result. The stock check is a plain `calls` target
  (`movm [d2,d3],(sp); add -4,sp` at entry, `ret [d2,d3],12`), so the call has the reader's own
  convention and runs in the reader's context. Stock modes hidden in Picture Mode Settings stay
  refused (and out of the SCP strip, which skips refused values); the entries are always allowed.
- The mode rule copy gives each entry Natural's rule in every state, except that it does not unlock
  a locked state (e.g. bracketing): the entries are grayed there and re-applied to the forced value.
- The library task calls `fenykl_cfg_set` for its option. It has the cfg saver's priority, so the
  two do not preempt each other; the plugin task (priority 11) may preempt it.

## 6. Tone

The library patches no tone table: an entry develops with Natural's tables. A plugin that wants
more changes them itself while its entry is current: `projects/main` records the wanted look in
`on_change` and writes its cheap stages there, while a look's tone goes into Natural's seven tone
tables from the plugin tick, since composing them is over `on_change`'s budget (`docs/looks.md`
10.1).

## 7. Known gaps and open questions

- **Values past the stock enum** (0x1C..0x25): ran on the camera with ten look rows (Status at the
  top). Every list the install copies is data with a data count, the live-view icon and SCP
  wrappers cover any value, and the Live Control icon switch gets its two code patches (section
  3). Firmware code that indexes a fixed array by
  the value of 0x6F without a bound was not seen in the static analysis, which did not cover every
  reader of 0x6F (e.g. reads through controller vtables).
- **Live Control code patches on removal**: a rollback puts the bound back before the pointer, but
  a GUI task preempted between its `bls` (past the patched bound, with a value from 0x1C) and its
  `mov 0x60bdd7a0,a0` would read past the stock table (word 0x1C holds 0x80) once the pointer is
  back. A rollback runs only during the install (no removal afterwards), and only that window of
  three instructions with Live Control drawing and an entry from 0x1C current at the same moment
  hits it; not guarded.
- **Live Control icon on other cores**: the code patches invalidate CPU0's I-cache only; the switch
  runs on CPU0 (GUI task, from the static analysis). Another core that ran it would keep the old
  bytes until its line refills, and the bound (0x6097F896) and the pointer (0x6097F8A0) are in
  different lines: its I-cache could hold the old bytes of either one, so the new bound with the
  stock pointer is possible there. Only relevant if the switch runs off CPU0.
- **36 rows**: with 13 entries the Picture Mode page, the setting record and the SCP strip have
  36 rows or cells. The camera ran 36 on the Shooting Menu page and the SCP strip (the main
  plugin's ten look rows) [camera, 2026-12-04]; Live Control's strip with 36 was not run on the
  camera. Stock code that sizes a buffer, a u8 counter or a page or scroll structure by
  the row count was not traced.
- **Entries without `.subs`**: a set runs the per-mode sync's default case (0x602A38C1: its
  switch is bounded at 0x1B too, so the values past the stock enum land there like the holes),
  which zeroes contrast, sharpness, saturation, effect and mono filter and keeps the previous
  mode's gradation.
- **Sub-settings of `.subs` entries** (sections 3 and 4): RIGHT's page title and the SCP header say the
  Natural labels; after a Reset with an entry current, Natural's saved values come back when
  Natural is selected; a Myset saved on an entry stores its sub-settings as Natural's; RIGHT on
  Natural's row does nothing while an entry holds the stores, nor on a row that is not current;
  Gradation Auto is selectable on an entry; bank 1 (0x6F +0x30) syncs the entry's value through
  the stock default case on dial changes (role open, no symptom seen). Picture Mode bracketing
  with an entry current: the stores keep the entry's values, so a Natural-coded frame carries
  them (not run). A stock write of the stores from another task during a swap is muted: no sync
  and no edit count of its own. The swap counts one edit after its writes, so the next tick reads
  the stores into the new holder's row, the write included unless the swap's own later write of
  that store replaced it; the sync follows from 0x6F's after-set hook (setter) or the swap's own
  (library task). The window is the swap's writes, sub-ms in the setter; in the library task it
  also spans any time a GUI task preempts the swap. A write
  of the stores past the setting layer (sel 1) is not tracked until the next swap reads them.
  The sync left to 0x6F's hook in the setter (no sync in the swap) is the design's; on the camera
  a still right after a set had the new entry's values in its EXIF and chroma, the stores' values
  at that moment were not read.
- **Bracketing re-apply**: picture-mode bracketing re-applies the forced stock value; an entry
  neither takes part in it nor keeps its own state through it.
- **Setter task**: the task that runs the setter (and the setter-side on_change) for menu and SCP
  sets is the GUI task by static analysis only.
- **Sets on two cores at once**: the setter's tag move masks interrupts on its own core only; a
  set on CPU1 (or another core) at the same moment as one on CPU0 could leave two rows untagged or
  none. Whether the firmware ever sets 0x6F off CPU0 is not known (the setter counts it,
  `other_core`); no fix for now.
- **No Shooting Menu 1 icon**: the Picture Mode row of Shooting Menu 1 shows no icon while an entry
  is current; its icon source is not traced.
- **SCP Sharpness and Contrast cells blank** for an entry without `.subs`: their callbacks
  (entries 44 and 45 of the SCP viewer, 0x60A0118F and 0x60A0124A) return at the same seven-value
  gate as the Picture Mode cell [camera, 2026-11-29]; for a `.subs` entry the library fills them
  (section 3, sub-settings).
- **SCP cell after a dial change to ART**: the cell wrapper also sees an empty cell for the art
  values (entry 43 draws those); props written past the setter (the ART dial) show in `current()`
  only at the next tick, so for up to one tick the wrapper may draw the entry's icon mode in the
  Picture Mode cell next to the art cell. Other writers of the cell at viewer +0x6C0 among the SCP
  viewer's other callbacks were searched only in 0x60A0084F..0x60A01A00 (none).
- **SCP header label**: the wrapper writes the Natural labels for kinds 0xD, 0x10 and 0x11 with an
  entry current; the other kinds' labels are stock. Picture Mode and Saturation seen on the
  camera, Gradation not.
- **SCP cell title**: set by the panel wrappers after the stock updater ("Handheld-4" fits on the
  camera). Whether a 15-character title fits the cell's width (the stock longest is `@A019@i-Enhance`), and
  whether anything else in the panel re-sets widget 0x41 between two data changes, is open.
- **Language**: the icon glyph escape comes from the loaded language's string, the title is the
  entry's ASCII title in every language.
- **Live Control** (the other control panel style) [camera, 2026-11-29]: its strip lists the
  entries with their titles and Natural's icon, and opening it with an entry current writes
  Natural's image (0x233) to its icon field through the jump-table words; its right-column Picture
  Mode cell stays blank with an entry current (not covered).
- **Other writers of viewer +0x1E**: the viewer's other 0x71 callbacks were not searched for
  writes of the image field; the wrapper's write would lose to a later one.
- **The index byte** (viewer +0x220, slot 0x2D +4): what it drives, and on which screen, is not
  traced; the wrapper writes the stock index of the icon mode.
- **Dial round trips drop the entry**: mode dial to ART or MOVIE and back to P left Natural current
  on the camera [camera, 2026-11-29]: the ART change wrote the props past the setter (drift), the
  MOVIE change set Natural's row. Reselect the entry from the menu.
- **Switching directly between two entries**: all entries store the same props {2, 0}, so a move
  from one entry to another writes the props unchanged. `current()` and on_change follow at once
  [camera], so a plugin that keys its own effects on them follows. Live view does not recompute
  by itself on such a move (same develop key); the main plugin has it recompute after its looks
  change sharpness, Cb/Cr or six-axis (`fenykl_look_lv_recompute`, `sdk/docs/looks.md` 10.1). On
  the camera (2026-12-08), Ember <-> Glass Mono in the Live Control strip read right within
  100 ms in 52 of 52 changes with that recompute; the colour matrix follows within 1-2 s and the
  WB fine-tune at the next through start.

## 8. Tests

`tests/test_pmode.py` builds `tests/sim/pmode_em10ii/test_pmode.c` with the library, entry files
of their own (`ent_a.c`: one entry; `ent_b.c`: two, the higher value declared first; `ent_dup.c`:
a second entry with a taken value; `ent_bad.c`: an icon out of range), ten looks the test adds at
runtime (0x1C..0x25) and the stock image's bytes of every region it checks, at their run
addresses, the Live Control switch's code bytes among them (read as the switch reads them: bound,
then the table its pointer names). Modelled: the setting layer, the page's title
lookup, the mode-rule engine, the SCP lookup; the stock value check, the live-view icon callback,
the SCP cell and header callbacks and the SCP panel's two methods are mocks at their addresses.
Twelve runs: one entry; three entries from two files; the option naming the entry with Natural's
and with Vivid's props; the option naming an entry whose file is not linked; three entries in the
other link order with the option naming the middle one; two declared entries and ten added before
the start, the option naming an added one; one declared entry and two looks (0x1E, 0x24), the free
values around them reaching `ret`; two refused declarations (a taken value, a bad icon; an add
refused after them); a set the moment the setter word is in; three declared entries and ten looks
added before the start (the add refusals, 13 entries, the code patches and their rollback at each
step, a bound left over, sets over values past 0x1B). Every boot run refuses an add after the
start. Every write-back of the D-cache checks that the bound 0x25 never meets the stock pointer. The one- and three-entry installs (holes only)
pass with the switch's code changed and leave it as it is. They cover the waits, every stock check and
its refusal, rollback at each swap, sets and read-back, the rule in every condition's state, the
wrappers, on_change and sets preempting the library task; see `test_pmode.c` for
the checks. Seventeen more runs cover the sub-settings on a mock setting layer (stores, currents, the
per-mode sync, the stock hooks, the SCP actuator's factory and re-latch and the two cells as mocks
at their addresses; cfg loaded with no file): the points in their order, the RIGHT copy, setter
swaps between entries, Natural, Vivid and an entry without `.subs` (on_change before the swap,
the member write after it, no sync before the hook), an edit tracked and persisted, the cells and
the actuator wrap (each of its five checks), the hook's stock path on an art value while
`current()` still names the entry, the drift and a set on another core (one sync in the task), a
swap preempting the tracker's read, swaps a mode change drops (whole, partly, ending on ART or back
on M after its hook pass, a set landing inside the write again, a setter swap, the error line
after 50 tries, a dropped edit reaching no row, a tick inside a set leaving the write to it, a
look set less than a tick before the change); cfg not loaded, each point's refusal alone and a
word taken during the install; the boot rule inside a mode change; the boot rule on a first boot
with a look current, with its row held, the repair on a stock mode, with the look gone, with the
points refused and with no entry; the boot rule inside a mode change with the points refused (a
look current), with no `.subs` entry (the row written by the tick, or by a set before it) and with
no entry at all; a set landing before the boot rule; a set of a look, Vivid and
Natural landing at each of the boot rule's setting-layer gets (27 more runs); Natural's row not
persisted without a `.subs` entry; the slots (kept, free, evicted, never the holder's) and a bad
digit at load. A link with 14 declarations fails on the linker script's count check.

# Picture Mode entries (`sdk/lib/pmode_em10ii.c`, `pmode_rule_em10ii.c`)

Status: simulator-tested (`tests/test_pmode.py`, `tests/sim/pmode_em10ii/`). E-M10 II v1.4 only
(capability `pmode`, opt-in: linked only into plugins whose `plugin.toml` has a
`[capabilities.pmode]` table, as its hidden option is not for every plugin).

- On the camera [camera, 2026-11-28/29], with the main plugin's three entries (0x16, 0x17, 0x18):
  the install, the 26-row list, selection from the menu and the SCP strip with the cursor on the
  chosen row at every reopen, direct moves between entries, the start on the saved entry after a
  power cycle, the SCP strip's borrowed icons (Vivid's on one entry), the live-view indicator
  showing the icon mode's image, drift after a dial round trip (section 7) and Live Control's icon
  field. The tone curve went in and out with the entry on a one-entry build of the same mechanism
  [camera, 2026-11-20]; shots have Natural's EXIF.
- On the camera [camera, 2026-12-01], with Handheld-4 current: the full SCP's Picture Mode cell
  shows the icon glyph and the entry's title, highlighted under the cursor; the header reads
  "Picture Mode" and "Saturation" on those cells; back on Natural the stock cell returns.
- Simulator only: the header on Gradation, and the tone curves of the current code (the main
  plugin declares none).

## 1. What it does

Plugin Picture Modes ("entries") become rows of the stock Picture Mode list (Shooting Menu 1 >
Picture Mode, the SCP Picture Mode item and its strip), after Partial Color, in the order of their
API values. Each develops as Natural, optionally with its own Y tone curve, borrows the icons of a
stock mode for the SCP cell and the live-view indicator, and the plugin can ask at any time which
entry, if any, is the current Picture Mode, or be told when that changes, to run its own effects
(live view, the recorded image) only then.

Modules know nothing of each other: each declares its entries at file scope, and the library
installs them all at once.

Without the plugin the camera knows nothing of them: the stored Picture Mode is Natural's, so the
camera boots into Natural in every screen and file.

## 2. API (`include/pmode.h`)

```c
#define FENYKL_PMODE_HOLE_MIN 0x16u	/* holes of the stock enum */
#define FENYKL_PMODE_HOLE_MAX 0x18u
#define FENYKL_PMODE_MAX 3u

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
	const uint16_t *tone;	/* 256 values 0..0x3FF, or NULL: Natural's curve */
	fenykl_pmode_change_fn on_change;	/* optional */
	uint8_t value;		/* API value */
	uint8_t icon;		/* enum fenykl_pmode_icon */
};

/* file scope: const struct fenykl_pmode sym in .fenykl_pmode (prefix static for a local one) */
FENYKL_PMODE(sym, "id", "Title", value, .icon = ..., .tone = ..., .on_change = ...);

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
  checks an id of 1..23 and a title of 1..15 characters (string literals) and a value in the
  holes; the linker refuses more than `FENYKL_PMODE_MAX` declarations.
- **Values** are the entries' own and never derived from the declaration order: the camera keeps
  the value in its state while the entry is current, so an entry keeps its value across builds.
  The values are 0x16..0x18, the holes of the stock enum (used by pixel art: Pixel Crisp 0x16,
  Arcade-32 0x17, Handheld-4 0x18); 0x19..0x1B stay unused (section 7 for values past them). The
  entries take the list rows after the stock ones in value order: slot k is row 23 + k.
- **Starting** (`fenykl_pmode_start`): checks the declared entries (a bad one or two with one value
  or id: logged, `FENYKL_PMODE_EARG`, nothing installed for the boot) and creates the library task
  "FYKPM" (priority `FENYKL_LIB_TASK_PRIO` 55, 4 KiB stack). The task runs every 100 ms. Until the
  install it tries it: it waits for sections 2..4, live view (so a closed menu), the Picture Mode
  props holding a stock pair, and the setting and mode-rule lookups the boot builds. A stock word
  that differs from v1.4 refuses the attempt; the install is attempted up to 5 times in all, 1 s
  apart (the boot may still build what the check reads), then given up for the boot and logged
  once. Installed, the task tracks the
  state (the tick): the tone curve, drift, the hidden option, on_change. There is no removal: the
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
- **Icon**: `.icon` picks the stock mode whose icons the entry shows in the SCP strip (both icon
  sizes), in the full SCP's Picture Mode cell (that mode's icon glyph, before the entry's title) and
  in the live-view Picture Mode indicator. The Shooting Menu 1 Picture Mode row
  shows no icon for an entry (its source is not traced).
- **Tone**: `.tone` is read while the entry is current (section 6).

## 3. What it patches

No code patch; every swap is a data word, checked against its v1.4 value just before it is replaced
(compare-and-swap with the D-cache written back around it, interrupts masked). With `n` entries:

| what | words | change |
|---|---|---|
| mode rule of 0x6F (`data.pmode_rule`) | record +4 | the 32 conditions copied, each of the 11 remaps with `n` more pairs {value, Natural's target} |
| per-id check of 0x6F (`data.setting_value_checks` +8) | the check word | a check that allows the entries' values and calls the stock check for every other value (section 5) |
| setting record 0x6F (`data.setting_rec_pmode`) | +4 vals, +8 xlat, +0xC size | 23 + n-row copies (0x5C0 -> 0x5C0 + 0x40 n bytes; 0x680 for 3) |
| Picture Mode page (`data.pmode_view_desc`) | +4 rows, +8 count | 23 + n title rows (count 0x17 -> 0x17 + n), the entries' kind-5 inline titles |
| SCP item 0x19 (`data.scp_item_pmode`) | +4, +8, +0x24, counts +0xC, +0x28 | a cell per entry with its icon mode's two icons and the entry's title |
| Live Control icon (`data.pmode_lv_icon_cases`) | the word of each entry's value | 0x6097F925 (`ret`) -> the case label of the icon mode |
| live-view indicator (`slots.pmode_lv_icon`) | the LV info viewer's icon callback word 0x615F5878 | 0x60A228F7 -> the library's wrapper, which calls it first |
| full SCP cell (`slots.pmode_scp_cell`) | the SCP viewer's Picture Mode cell callback word 0x615F4E00 | 0x60A0109A -> the library's wrapper, which calls it first |
| full SCP header (`slots.pmode_scp_label`) | the SCP viewer's header callback word 0x615F4D80 | 0x60A00667 -> the library's wrapper, which calls it first |
| full SCP cell title (`slots.pmode_scp_panel_fill`, `slots.pmode_scp_panel_data`) | the SCP panel's vtable words 0x60CA885C (first fill) and 0x60CA8880 (data change) | 0x609BDD4E, 0x609BE075 -> the library's wrappers, which call them first |
| custom setter of 0x6F (`slots.pmode_setter`) | hook entry +0x34 | the library's setter |
| Y tone table (`data.tone_y_std`) | 512 bytes in place | the current entry's curve, only while it applies (6) |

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
gives the word of each entry's value the stock word of its icon mode. That this gives Live
Control's icon is inferred and untested.

| icon | stock value | case label (word) | image id | index |
|---|---|---|---|---|
| i-Enhance | 7 | 0x6097F8A8 | 0x231 | 1 |
| Vivid | 0 | 0x6097F8AD | 0x232 | 2 |
| Natural | 1 | 0x6097F8B2 | 0x233 | 3 |
| Muted | 2 | 0x6097F8B7 | 0x234 | 4 |
| Portrait | 5 | 0x6097F8BC | 0x235 | 5 |
| Monotone | 3 | 0x6097F8C1 | 0x236 | 6 |
| Custom | 6 | 0x6097F8C6 | 0x237 | 7 |

Choosing an entry runs the per-mode sync's default case (the entries' values are unknown to it):
the current contrast, sharpness, saturation, effect and mono filter become 0, i.e. Natural at its
defaults.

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
  and the option is cleared. Starting current is no set: the per-mode sync does not run, so contrast
  and the other sub-settings are what the boot restored (Natural's, 0 after a set of the entry; with
  a contrast other than 0 the firmware does not use the patched tone table). The start entry goes
  out as on_change(NULL, entry) at the end of the install.
- Boot without the plugin: Natural everywhere, nothing to clean up.
- Reset and Myset: a Reset, or a Myset recall whose Picture Mode is Natural, made while an entry is
  current keeps that entry current: the props are already Natural's {2, 0}, so unless the recall
  sets 0x6F through the setter, nothing tells the library that Natural was chosen, and the tone
  curve and the plugin's effects stay on. Select Natural in the menu or the SCP to leave the entry.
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
  item and its three tables, the 28 words of the Live Control icon table, the LV viewer's icon
  callback word and the word before it, and the FNV-1a of the two tables the callback searches,
  the SCP viewer's cell and header callback words and the words before them, the FNV-1a of the
  cell's string table and of the three header tables, and the SCP panel's two vtable words.
  Any mismatch: logged, nothing written. A word that changes during the install: everything done
  so far is put back (reverse order). The tone table's FNV-1a must be the image's, else the entries
  are installed without tone curves.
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

## 6. Tone curve

Format: `uint16_t[256]`, the stock tables' format: entry i is the output for the input i / 255 of
full scale, values 0..0x3FF (0x3FF = white). The stock table it replaces (`data.tone_y_std`) is the
identity up to entry 192 (0, 4, ..., 768) and then a shoulder to 1023.

The current entry's curve is in the table only while all of these hold, checked every tick:

- an entry with a curve is current (`fenykl_pmode_current`);
- gradation Normal: props 0x8EB9 == 0 and 0x9961 == 0 (high key, low key and auto pick other
  tables);
- no picture-mode / ART bracketing: prop 0xD191 == 0 (bracketing develops other modes, which may
  share the table).

The setter puts the stock table back at once when a row other than the one whose curve is in is
chosen, before the member write; on a move to another entry the next tick puts that entry's curve
in. The firmware picks this table for Natural at contrast 0 (which choosing an entry sets) and also
for Vivid at 0 and Muted at +1, which are not developing while an entry is current. HDR is not
gated: its live-view kinds pick other tables, and the one HDR kind that picks this table then
develops with the curve. A table that does not hold what the library expects (someone else changed
it) is left alone and the tone curves are off for the boot. The curves must stay unchanged while
installed (the switch back checks that the table still holds the curve it put in).

## 7. Known gaps and open questions

- **Values past the holes**: only 0x16..0x18 are supported. Every list the install copies is data
  with a data count, and the live-view icon wrapper covers any value, but the Live Control icon
  switch is bounded at 0x1B in code (`cmp 27,d0` at 0x6097F896): values from 0x1C need that
  immediate patched and a longer copy of the jump table (pointer immediate at 0x6097F8A0).
- **Per-entry sub-settings**: a set of an entry runs the per-mode sync's default case, which zeroes
  contrast, sharpness, saturation, effect and mono filter; an entry cannot keep sub-settings of its
  own yet (looks will want a hook there).
- **Bracketing re-apply**: picture-mode bracketing re-applies the forced stock value; an entry
  neither takes part in it nor keeps its own state through it.
- **Setter task**: the task that runs the setter (and the setter-side on_change) for menu and SCP
  sets is the GUI task by static analysis only.
- **Sets on two cores at once**: the setter's tag move masks interrupts on its own core only; a
  set on CPU1 (or another core) at the same moment as one on CPU0 could leave two rows untagged or
  none. Whether the firmware ever sets 0x6F off CPU0 is not known (the setter counts it,
  `other_core`); no fix for now.
- **Tone curves while a set runs**: the setter switches the table back to the stock one before
  its member write; the library task leaves the table alone while a set runs and decides the
  curve under the mask in which it writes it, so a set that preempts it is never undone.
- **No Shooting Menu 1 icon**: the Picture Mode row of Shooting Menu 1 shows no icon while an entry
  is current; its icon source is not traced.
- **SCP Sharpness and Contrast cells blank**: with an entry current the full SCP's Sharpness and
  Contrast cells were blank on the camera [camera, 2026-11-29]. Their callbacks (entries 44 and 45
  of the SCP viewer, 0x60A0118F and 0x60A0124A) return at the same seven-value gate as
  the Picture Mode cell, then read settings 7 and 8 and fill their cells from two tables each. A
  wrapper would have to redo that body, including the setting reads, for which the SDK has no
  binding; not done. Saturation and Gradation gate only on Monotone and draw. The Picture Mode cell
  itself has a wrapper (section 3).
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
  whether anything else in the panel re-sets widget 0x41 between two data changes, is open. The
  Sharpness and Contrast cells stay blank for an entry (their callbacks return at the
  same gate, before the setting reads; not covered).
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
  [camera], so a plugin that keys its own effects on them follows; whether live view picks up a
  changed tone table without a props change is not known.

## 8. Tests

`tests/test_pmode.py` builds `tests/sim/pmode_em10ii/test_pmode.c` with the library, entry files
of their own (`ent_a.c`: one entry; `ent_b.c`: two, the higher value declared first; `ent_dup.c`:
a second entry with a taken value; `ent_bad.c`: an icon out of range) and the stock image's bytes
of every region it checks, at their run addresses. Modelled: the setting layer, the page's title
lookup, the mode-rule engine, the SCP lookup; the stock value check, the live-view icon callback,
the SCP cell and header callbacks and the SCP panel's two methods are mocks at their addresses.
Nine runs: one entry; three entries from two files; the option naming the entry with Natural's and
with Vivid's props; the option naming an entry whose file is not linked; three entries in the other
link order with the option naming the middle one; two refused declarations (a taken value, a bad
icon); a set the moment the setter word is in. They cover the waits, every stock check and its
refusal, rollback at each swap, sets and read-back, the rule in every condition's state, the
wrappers, the tone gate, on_change and sets preempting the library task; see `test_pmode.c` for
the checks. A link with 4 declarations fails on the linker script's count check.

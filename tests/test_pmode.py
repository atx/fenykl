"""The Picture Mode entries (sdk/lib/pmode_em10ii.c, pmode_rule_em10ii.c, docs/pmode.md) in the GDB
simulator, on the stock image's bytes of every word, list and table they check or copy, copied to
their run addresses, with entries declared in separate source files and added at runtime (values
past the stock enum among them): the waits, refusals and rollbacks, the rows and their tags in value
order, sets between entries, the mode rule in every condition's state, the chained value check, the
SCP cells, the Live Control icon words and its switch's two code patches, the live-view icon
callback, the full SCP's cell and header callbacks and its panel's
cell title, the hidden option by id, props written past the setter,
on_change, the boot states, and the per-entry sub-settings (sdk/lib/pmode_subs_em10ii.c) on a mock
setting layer
(tests/sim/pmode_em10ii/test_pmode.c)."""

from pathlib import Path

import pytest
from conftest import (
    SIM,
    assert_exit,
    needs_toolchain,
    region,
    run_in_simulator,
    stock_code,
)

from fenykl import fwapi, plugin, sdk

EM10II = sdk.target("em10ii")
# (data name or address, bytes) of every stock region the library checks or copies, and the
# conditions' setting lists the test's rule model reads.
REGIONS = [
    ("setting_rec_pmode", 0x14),
    ("pmode_xlat", 23 * 4),
    ("pmode_rows", 23 * 0x40),
    ("pmode_hook_entry", 0x3C),
    ("pmode_members", 0x22),
    ("pmode_view_desc", 0x14),
    ("pmode_view_rows", 23 * 0x24),
    ("pmode_config", 0x24),
    ("pmode_rule", 0x14),
    ("pmode_rule_remaps", 0x3F4 + 32 * 16),  # the 11 remaps, then the 32 conditions
    (0x6033F950, 0x60343070 - 0x6033F950),  # the conditions' setting lists
    ("setting_value_checks", 0x28),
    ("pmode_show_flags", 23 * 8),
    ("scp_item_pmode", 0x34),
    ("scp_pmode_icons", 0x60D426C4 - 0x60D4237C),  # icon, icon and text tables
    ("pmode_lv_icon_cases", 0x1C * 4),
    ("pmode_lc_icon_bound", 2),  # the switch's code: `cmp 27,d0`, the table pointer
    ("pmode_lc_icon_table", 4),
    ("pmode_lv_images", 0x170),  # images, then indexes
    ("scp_pmode_cell_strings", 0xB8),
    ("scp_pmode_labels", 0x118),
    (0x60CA885C, 0x28),  # the full SCP panel vtable words +0x16C..+0x190
    ("pmode_right_records", 0x15 * 0x18),
    ("scp_sub_cell_tables", 0xA0),
    (0x6033BE6C, 5 * 0x3C),  # the hook-table entries of Natural's five stores
    (0x60D29D38, 8),  # the detail SCP actuator's factory record
]
# The sub-settings' stock functions (fw.S CALLS mocks): section -> run address.
SUBS_STOCK = {
    "hook_sync_stock": 0x602A0CD6,
    "hook_store_stock": 0x602A0D24,
    "factory_stock": 0x609F526A,
    "relatch_stock": 0x609F61ED,
    "cell_sharp_stock": 0x60A0118F,
    "cell_contrast_stock": 0x60A0124A,
}
# Runs of test_pmode.c: (scenario number, entry files linked in this order, id whose hash the
# option holds at boot). full / three: every check with one entry (ent_a.c) and with three
# (ent_a.c, ent_b.c). ours / stock: the option naming Lomo with Natural's / Vivid's props. removed:
# the option naming an entry whose file is not linked. three-boot: the option naming Arcade-32,
# the files in the other order. runtime: Lomo's file not linked, ten looks added before the start
# take 0x1C..0x25, the option naming one of them. dup: two declared entries with one value. bad: a
# declared entry with an icon out of range. window: a set of Lomo the moment the setter is in, the
# option naming Arcade-32. looks: every check with three declared entries and ten added looks.
# two-looks: Lomo and the looks at 0x1E and 0x24 (free values around them), the option naming 0x1E.
SCENARIOS = {
    "full": (0, ["ent_a"], None),
    "ours": (1, ["ent_a"], "sim.lomo"),
    "stock": (2, ["ent_a"], "sim.lomo"),
    "removed": (1, ["ent_a"], "sim.arcade"),
    "three": (3, ["ent_a", "ent_b"], None),
    "three-boot": (1, ["ent_b", "ent_a"], "sim.arcade"),
    "runtime": (4, ["ent_b"], "sim.look.05"),
    "dup": (5, ["ent_b", "ent_dup"], None),
    "bad": (5, ["ent_b", "ent_bad"], None),
    "window": (6, ["ent_a", "ent_b"], "sim.arcade"),
    "looks": (7, ["ent_a", "ent_b"], None),
    "two-looks": (8, ["ent_a"], "sim.look.03"),
    # Sub-settings (Lomo without .subs, Look 01..03 with): subs: the points, swaps, edits, cells,
    # the actuator wrap, drift, the tracker, persistence, swaps inside a mode change (no write
    # while its lock byte is set), writes it drops unseen and an edit muted inside a swap;
    # subs-refused: cfg not loaded, then each point's refusal; subs-first .. subs-no-entries:
    # the boot rule by the persisted holder (first boot with a look current, the look's row
    # back, the repair with a stock mode, with the look gone, with the points refused, with no
    # entry at all); subs-slots: slot keeping, eviction and the packing at load; subs-window: a
    # set landing before the boot rule; subs-plain: entries without .subs only (Natural's row
    # never persisted); subs-full: 13 .subs entries (three declared, ent_subs.c) and a vanished
    # holder's slot: the last gets none; subs-locked: the boot rule and ticks inside a mode change
    # (its lock byte set: no store write until it clears); subs-locked-none, subs-locked-off: the
    # same with the points out (no .subs entry; the points refused, a look current): Natural's
    # row is written once the change is over; subs-locked-set: by sets of Lomo and Natural before
    # the tick; subs-locked-empty: with no entry at all, by the tick.
    "subs": (9, ["ent_a"], None),
    "subs-refused": (10, ["ent_a"], None),
    "subs-first": (11, ["ent_a"], "sim.look.01"),
    "subs-held": (12, ["ent_a"], "sim.look.01"),
    "subs-repair": (13, ["ent_a"], "sim.look.01"),
    "subs-vanished": (14, ["ent_a"], None),
    "subs-points-off": (15, ["ent_a"], "sim.look.01"),
    "subs-no-entries": (16, [], None),
    "subs-slots": (17, ["ent_a"], None),
    "subs-window": (18, ["ent_a"], "sim.look.01"),
    "subs-plain": (20, ["ent_a"], None),
    "subs-full": (21, ["ent_subs"], None),
    "subs-locked": (22, ["ent_a"], None),
    "subs-locked-none": (23, ["ent_a"], None),
    "subs-locked-off": (24, ["ent_a"], "sim.look.01"),
    "subs-locked-set": (25, ["ent_a"], None),
    "subs-locked-empty": (26, [], None),
}
# A set of Look 02, Vivid or Natural landing at each setting-layer get of the boot rule (scenario
# 19, the persisted holder Look 01, Look 01 the start entry): the start delivery then delivers and
# swaps it.
MID_SCENARIO = (19, ["ent_a"], "sim.look.01")
MID_VALUES = {"look": 0x1D, "vivid": 0, "natural": 1}
MID_GETS = range(1, 10)
IDS = ["sim.lomo", "sim.arcade", "sim.handheld", *(f"sim.look.{i:02}" for i in range(1, 11))]


def _id_hash(text: str) -> int:
    """The hidden option's value of an id: 31 bits of its FNV-1a."""
    h = 0x811C9DC5
    for b in text.encode():
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h & 0x7FFFFFFF


def _scenario_source(
    workdir: Path, number: int, saved: str | None, mid: tuple[int, int]
) -> Path:
    rows = "\n".join(f'\t{{"{i}", 0x{_id_hash(i):x}u}},' for i in IDS)
    path = workdir / "scenario.c"
    path.write_text(
        "#include <stdint.h>\n\n"
        "struct sim_id_hash {\n\tconst char *id;\n\tuint32_t hash;\n};\n\n"
        f"const int sim_scenario = {number};\n"
        f"const int32_t sim_saved_start = {_id_hash(saved) if saved else 0};\n"
        f"const unsigned int sim_mid_get = {mid[0]};\n"
        f"const uint32_t sim_mid_value = {mid[1]};\n"
        f"const struct sim_id_hash sim_id_hashes[] = {{\n{rows}\n}};\n"
        f"const unsigned int sim_id_hashes_n = {len(IDS)};\n"
    )
    return path


def _image_source(workdir: Path) -> Path:
    """sim_image[]: the stock bytes of REGIONS at their run addresses."""
    data = fwapi.load(EM10II.dir / "firmware.toml").data
    arrays, entries = [], []
    for i, (name, size) in enumerate(REGIONS):
        address = name if isinstance(name, int) else data[name].address
        chunk = stock_code("em10ii", address, size)
        arrays.append(
            f"static const uint8_t r{i}[] = {{{', '.join(map(str, chunk))}}};"
        )
        entries.append(f"\t{{0x{address:x}u, {size}u, r{i}}},")
    path = workdir / "image.c"
    path.write_text(
        "#include <stdint.h>\n\n"
        "struct sim_region {\n\tuint32_t addr, len;\n\tconst uint8_t *bytes;\n};\n\n"
        + "\n".join(arrays)
        + "\n\nconst struct sim_region sim_image[] = {\n"
        + "\n".join(entries)
        + f"\n}};\nconst unsigned int sim_image_n = {len(REGIONS)};\n"
    )
    return path


def _run(
    tmp_path: Path,
    number: int,
    entries: list[str],
    saved: str | None,
    mid: tuple[int, int] = (0, 0),
) -> None:
    sim = SIM / "pmode_em10ii"
    slots = fwapi.load(EM10II.dir / "firmware.toml").slots
    result = run_in_simulator(
        tmp_path,
        "pmodesim",
        [
            sim / "test_pmode.c",
            *(sim / f"{name}.c" for name in entries),
            _image_source(tmp_path),
            _scenario_source(tmp_path, number, saved, mid),
            SIM / "devmon" / "sim_write.S",
            SIM / "hooks_em10ii" / "sim_start.S",
            sim / "fw.S",
        ],
        # DRAM with its uncached alias, the timer (cfg), the mock bodies.
        [
            ("--memory-alias", "0x60000000,0x2000000,0xa0000000"),
            region("0x98900000,0x100"),
            region("0x6eb00000,0x10000"),
        ],
        mocked=[
            "psw_get",
            "irq_disable_all",
            "irq_mask_restore",
            "irq_lock",
            "irq_unlock",
            "dcache_flush_all",
            "setting_member_write",
            "gui_res_string",
            "gui_widget_set_text",
            "setting_get_sel",
            "setting_set_sel",
            "pmode_sync",
            "rec_mode_notify",
            "ui_key_get_state",
            "fileif_get_media_status",
            "rpc_fopen",
        ],
        # the stock value check of 0x6F (test_pmode.c's sim_stock_check), the stock live-view
        # icon callback, the SCP cell and header callbacks and the SCP panel's two methods (fw.S,
        # c_lv_icon_stock, c_scp_*_stock); the log records the test counts
        ldflags=[
            "-Wl,--section-start=.fw.value_check_stock=0x6029e24c",
            f"-Wl,--section-start=.fw.lv_icon_stock=0x{slots['pmode_lv_icon'].expected:x}",
            f"-Wl,--section-start=.fw.scp_cell_stock=0x{slots['pmode_scp_cell'].expected:x}",
            f"-Wl,--section-start=.fw.scp_label_stock=0x{slots['pmode_scp_label'].expected:x}",
            *(
                f"-Wl,--section-start=.fw.scp_panel_{m}_stock="
                f"0x{slots[f'pmode_scp_panel_{m}'].expected:x}"
                for m in ("fill", "data")
            ),
            *(f"-Wl,--section-start=.fw.{n}=0x{a:x}" for n, a in SUBS_STOCK.items()),
            "-Wl,--wrap=fenykl_log_rec",
            "-Wl,--wrap=fenykl_log_text",
        ],
        target=EM10II,
        opted_in=["pmode"],
    )
    assert_exit(result, 0, "tests/sim/pmode_em10ii/test_pmode.c")


@needs_toolchain
@pytest.mark.parametrize("scenario", SCENARIOS)
def test_pmode_runs_in_the_simulator(tmp_path, scenario):
    _run(tmp_path, *SCENARIOS[scenario])


@needs_toolchain
@pytest.mark.parametrize("get", MID_GETS)
@pytest.mark.parametrize("value", MID_VALUES)
def test_pmode_subs_set_during_the_boot_rule(tmp_path, value, get):
    _run(tmp_path, *MID_SCENARIO, mid=(get, MID_VALUES[value]))


@needs_toolchain
def test_more_entries_than_the_tables_fail_the_link(tmp_path):
    """The linker script's count check: 14 FENYKL_PMODE declarations do not link."""
    values = [*range(0x16, 0x19), *range(0x1C, 0x26), 0x16]
    source = tmp_path / "many.c"
    source.write_text(
        "#include <pmode.h>\n"
        + "".join(
            f'FENYKL_PMODE(pm{i}, "many.{i}", "Many {i}", 0x{v:x});\n'
            for i, v in enumerate(values)
        )
        + "void plugin_main(uint32_t a, uint32_t b) { (void)a; (void)b; }\n"
    )
    with pytest.raises(plugin.BuildError, match="more than FENYKL_PMODE_MAX"):
        plugin.link([source], tmp_path, EM10II, name="many", opted_in=["pmode"])


def test_usrset_lock_is_the_byte_usrset_set_reads():
    """data.usrset_lock is the byte of the mode-change lock's writer and the getter usrset_set
    calls: `movbu d0,(abs32); retf` at 0x602CC075, `movbu (abs32),d0; retf` at 0x602CC07E."""
    lock = fwapi.load(EM10II.dir / "firmware.toml").data["usrset_lock"].address
    abs32 = lock.to_bytes(4, "little")
    assert stock_code("em10ii", 0x602CC075, 9) == b"\xfc\x82" + abs32 + b"\xde\x00\x00"
    assert stock_code("em10ii", 0x602CC07E, 9) == b"\xfc\xa8" + abs32 + b"\xde\x00\x00"
    # usrset_set 0x602CB645 calls the getter, then compares with 1 and branches past its writes
    call = stock_code("em10ii", 0x602CB647, 10)
    assert call[0] == 0xCD
    assert 0x602CB647 + int.from_bytes(call[1:3], "little", signed=True) == 0x602CC07E
    assert call[5:] == b"\x14\xa0\x01\xc8\x0a"

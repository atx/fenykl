"""The Picture Mode entries (sdk/lib/pmode_em10ii.c, pmode_rule_em10ii.c, docs/pmode.md) in the GDB
simulator, on the stock image's bytes of every word, list and table they check or copy, copied to
their run addresses, with entries declared in separate source files: the waits, refusals and
rollbacks, the rows and their tags in value order, sets between entries, the
mode rule in every condition's state, the chained value check, the SCP cells, the Live Control
icon words, the live-view icon callback, the full SCP's cell and header callbacks and its panel's
cell title, the hidden option by id, props written past the setter,
the tone gate with per-entry curves, on_change, and the boot states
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
    ("tone_y_std", 0x200),
    ("pmode_rule", 0x14),
    ("pmode_rule_remaps", 0x3F4 + 32 * 16),  # the 11 remaps, then the 32 conditions
    (0x6033F950, 0x60343070 - 0x6033F950),  # the conditions' setting lists
    ("setting_value_checks", 0x28),
    ("pmode_show_flags", 23 * 8),
    ("scp_item_pmode", 0x34),
    ("scp_pmode_icons", 0x60D426C4 - 0x60D4237C),  # icon, icon and text tables
    ("pmode_lv_icon_cases", 0x1C * 4),
    ("pmode_lv_images", 0x170),  # images, then indexes
    ("scp_pmode_cell_strings", 0xB8),
    ("scp_pmode_labels", 0x118),
    (0x60CA885C, 0x28),  # the full SCP panel vtable words +0x16C..+0x190
]
# Runs of test_pmode.c: (scenario number, entry files linked in this order, id whose hash the
# option holds at boot). full / three: every check with one entry (ent_a.c) and with three
# (ent_a.c, ent_b.c). ours / stock: the option naming Lomo with Natural's / Vivid's props. removed:
# the option naming an entry whose file is not linked. three-boot: the option naming Arcade-32,
# the files in the other order. dup: two declared entries with one value. bad: a declared entry with
# an icon out of range. window: a set of Lomo the moment the setter is in, the option naming
# Arcade-32.
SCENARIOS = {
    "full": (0, ["ent_a"], None),
    "ours": (1, ["ent_a"], "sim.lomo"),
    "stock": (2, ["ent_a"], "sim.lomo"),
    "removed": (1, ["ent_a"], "sim.arcade"),
    "three": (3, ["ent_a", "ent_b"], None),
    "three-boot": (1, ["ent_b", "ent_a"], "sim.arcade"),
    "dup": (5, ["ent_b", "ent_dup"], None),
    "bad": (5, ["ent_b", "ent_bad"], None),
    "window": (6, ["ent_a", "ent_b"], "sim.arcade"),
}
IDS = ["sim.lomo", "sim.arcade", "sim.handheld"]


def _id_hash(text: str) -> int:
    """The hidden option's value of an id: 31 bits of its FNV-1a."""
    h = 0x811C9DC5
    for b in text.encode():
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h & 0x7FFFFFFF


def _scenario_source(workdir: Path, number: int, saved: str | None) -> Path:
    rows = "\n".join(f'\t{{"{i}", 0x{_id_hash(i):x}u}},' for i in IDS)
    path = workdir / "scenario.c"
    path.write_text(
        "#include <stdint.h>\n\n"
        "struct sim_id_hash {\n\tconst char *id;\n\tuint32_t hash;\n};\n\n"
        f"const int sim_scenario = {number};\n"
        f"const int32_t sim_saved_start = {_id_hash(saved) if saved else 0};\n"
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


@needs_toolchain
@pytest.mark.parametrize("scenario", SCENARIOS)
def test_pmode_runs_in_the_simulator(tmp_path, scenario):
    sim = SIM / "pmode_em10ii"
    number, entries, saved = SCENARIOS[scenario]
    slots = fwapi.load(EM10II.dir / "firmware.toml").slots
    result = run_in_simulator(
        tmp_path,
        "pmodesim",
        [
            sim / "test_pmode.c",
            *(sim / f"{name}.c" for name in entries),
            _image_source(tmp_path),
            _scenario_source(tmp_path, number, saved),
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
            "-Wl,--wrap=fenykl_log_rec",
        ],
        target=EM10II,
        opted_in=["pmode"],
    )
    assert_exit(result, 0, "tests/sim/pmode_em10ii/test_pmode.c")


@needs_toolchain
def test_more_entries_than_the_tables_fail_the_link(tmp_path):
    """The linker script's count check: 4 FENYKL_PMODE declarations do not link."""
    values = [0x16, 0x17, 0x18, 0x16]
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

"""Calls on CPU2 (sdk/arch/em10ii/cpu2.c, cpu2_run.c; lv_recompute.c, lv_recompute_run.c): the
code CPU2 runs uses no cached data and calls no firmware function."""

from conftest import EM10II, needs_toolchain, uncached_only_references

from fenykl import plugin, sdk

pytestmark = needs_toolchain


def test_cpu2_code_touches_only_its_shared_block_and_calls_no_firmware(tmp_path):
    plugin.build(sdk.SDK / "projects" / "hello", tmp_path, EM10II)
    obj = tmp_path / "obj" / "em10ii_cpu2_run.c.o"
    targets = uncached_only_references(
        EM10II.tool("objdump"), tmp_path / "plugin.elf", obj
    )
    named = {t for t in targets if not t.startswith(".L")}
    assert named == {
        "_fc2_sh",
        "_fenykl_cb_cpucall_fn_fc2_run",
        "_fenykl_cbwrap_cpucall_fn_fc2_run",
    }


def test_lv_recompute_code_touches_only_its_shared_block_and_calls_no_firmware(tmp_path):
    """Its block, its callback and its own pointer check; the MVR handle table is a constant."""
    plugin.build(sdk.SDK / "projects" / "hello", tmp_path, EM10II)
    obj = tmp_path / "obj" / "em10ii_lv_recompute_run.c.o"
    targets = uncached_only_references(
        EM10II.tool("objdump"), tmp_path / "plugin.elf", obj
    )
    named = {t for t in targets if not t.startswith(".L")}
    assert named == {
        "_flvr_sh",
        "_flvr_ptr",
        "_fenykl_cb_cpucall_fn_flvr_run",
        "_fenykl_cbwrap_cpucall_fn_flvr_run",
    }

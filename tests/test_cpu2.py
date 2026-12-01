"""Calls on CPU2 (sdk/arch/em10ii/cpu2.c, cpu2_run.c): the code CPU2 runs uses no cached data and
calls no firmware function."""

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

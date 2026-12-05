"""Builds the example plugins end to end (compile, link, pack). The build tests need the cross
toolchain and are skipped without it; the example builds also run the ISA check when
GHIDRA_INSTALL_DIR and JAVA_HOME are set."""

import dataclasses
import os
import re

import pytest
from conftest import needs_toolchain

from fenykl import plugin, sdk
from fenykl.payload import (
    HEADER_SIZE,
    check_image,
    elf_section,
    parse_header,
)

EM10II = sdk.target("em10ii")
EXAMPLES = sorted(p.parent.name for p in (sdk.SDK / "projects").glob("*/plugin.toml"))
# (example, target) for every target an example's plugin.toml lists.
EXAMPLE_TARGETS = [
    (e, t.name)
    for e in EXAMPLES
    for t in plugin.plugin_targets(sdk.SDK / "projects" / e)
]
HAVE_GHIDRA = bool(os.environ.get("GHIDRA_INSTALL_DIR") and os.environ.get("JAVA_HOME"))


@needs_toolchain
@pytest.mark.parametrize(("example", "target"), EXAMPLE_TARGETS)
def test_example_builds(example, target, tmp_path):
    image = plugin.build(
        sdk.SDK / "projects" / example,
        tmp_path,
        sdk.target(target),
        isa_check=HAVE_GHIDRA,
    ).read_bytes()
    assert check_image(image) is None
    header = parse_header(image)
    assert header.entry == HEADER_SIZE
    assert header.load == sdk.target(target).load
    assert b"C:\\FENYKL.LOG" in image
    assert (tmp_path / "isacheck").is_dir() == HAVE_GHIDRA


def test_feature_libraries_follow_the_target_capabilities():
    def names(target):
        return {p.name for p in plugin.lib_sources(sdk.target(target))}

    devmon = {"devmon_proto.c", "devmon_em10ii.c", "devmon_cpu1_em10ii.c"}
    assert {p.name for p in plugin.lib_sources(EM10II, ["devmon"])} == names(
        "em10ii"
    ) | devmon
    assert names("em10ii") == {
        "afc.c",
        "afc_sm.c",
        "card.c",
        "cfg.c",
        "event.c",
        "fnfunc_em10ii.c",
        "hud.c",
        "hud_em10ii.c",
        "hud_rle.c",
        "log.c",
        "log_rec.c",
        "precap_em10ii.c",
        "shot.c",
        "shot_pix.c",
        "slots.c",
        "start.c",
        "still_em10ii.c",
        "string.c",
        "ui.c",
        "ui_em10ii.c",
    }


@needs_toolchain
def test_log_and_cfg_link_for_the_em10ii(tmp_path):
    (tmp_path / "plugin.toml").write_text('targets = ["em10ii"]\n')
    (tmp_path / "main.c").write_text(
        '#include "cfg.h"\n#include "log.h"\n'
        'static FENYKL_LOG_MODULE(m, "m", FENYKL_LOG_INFO);\n'
        'FENYKL_CFG_BOOL(opt, "opt", "Opt", NULL, 0);\n'
        "void plugin_main(uint32_t b, uint32_t s)\n"
        "{ fenykl_log_init(NULL); fenykl_log_task_start(); fenykl_cfg_init();\n"
        '  fenykl_cfg_task_start(); fenykl_log_info(&m, "%u", opt); fenykl_log_flush(); }\n'
    )
    image = plugin.build(tmp_path, tmp_path / "out", EM10II).read_bytes()
    assert check_image(image) is None
    symbols = (tmp_path / "out" / "plugin.map").read_text()
    for name in ("flog_flusher_task", "fcfg_saver_task", "fenykl_card_io_allowed"):
        assert f" {name}\n" in symbols


def test_plugin_targets_refuses_an_unlisted_target(tmp_path):
    (tmp_path / "plugin.toml").write_text('targets = ["em10ii"]\n')
    assert [t.name for t in plugin.plugin_targets(tmp_path)] == ["em10ii"]
    with pytest.raises(plugin.BuildError, match="not for em5"):
        plugin.plugin_targets(tmp_path, "em5")


@needs_toolchain
def test_plugin_may_not_list_a_hook_the_sdk_binds(tmp_path):
    (tmp_path / "plugin.toml").write_text(
        'targets = ["em10ii"]\nhooks = ["appevent_post"]\n'
    )
    (tmp_path / "main.c").write_text("void plugin_main(void) {}\n")
    with pytest.raises(plugin.BuildError, match="the SDK binds it itself"):
        plugin.build(tmp_path, tmp_path / "out", EM10II)


@needs_toolchain
def test_plugin_may_not_list_a_slot_the_sdk_binds(tmp_path):
    (tmp_path / "plugin.toml").write_text(
        'targets = ["em10ii"]\nslots = ["seq_take_end"]\ncpu1_unproven = ["seq_take_end"]\n'
    )
    (tmp_path / "main.c").write_text("void plugin_main(void) {}\n")
    with pytest.raises(
        plugin.BuildError, match="seq_take_end: the SDK binds it itself"
    ):
        plugin.build(tmp_path, tmp_path / "out", EM10II)


# ---- CPU1 sources ----

# No camera has the cpu1 capability (a CPU1 runtime) yet; the build path is tested on one that has.
CPU1_TARGET = dataclasses.replace(EM10II, capabilities=(*EM10II.capabilities, "cpu1"))
WORKER = """#include <fenykl.h>
void work(void);
void work(void)
{
	CALL;
}
"""
MAIN = """#include <fenykl.h>
void work(void);
void plugin_main(uint32_t load_base, uint32_t image_size)
{
	work();
}
"""


def cpu1_plugin(tmp_path, call, cpu1_sources='["work.c"]', target=CPU1_TARGET):
    src = tmp_path / "src"
    src.mkdir()
    (src / "plugin.toml").write_text(
        f'targets = ["em10ii"]\ncpu1_sources = {cpu1_sources}\n'
    )
    (src / "work.c").write_text(WORKER.replace("CALL", call))
    (src / "main.c").write_text(MAIN)
    return plugin.build(src, tmp_path / "out", target)


@needs_toolchain
def test_cpu1_source_calling_a_cpu0_only_function_does_not_build(tmp_path):
    with pytest.raises(
        plugin.BuildError,
        match="fw_rpc_fopen is CPU0-only \\(firmware.toml cores\\), not callable from cpu1_sources",
    ):
        cpu1_plugin(tmp_path, 'fw_rpc_fopen("x", "r")')


@needs_toolchain
def test_cpu1_source_calling_cpu1_safe_functions_builds(tmp_path):
    image = cpu1_plugin(tmp_path, 'fw_dbg_puts("x"); fw_dcache_flush_all()')
    assert check_image(image.read_bytes()) is None


def test_cpu1_sources_must_be_plugin_files(tmp_path):
    with pytest.raises(plugin.BuildError, match="cpu1_sources lists nope.c"):
        cpu1_plugin(tmp_path, "(void)0", cpu1_sources='["work.c", "nope.c"]')


def test_cpu1_sources_need_a_target_with_the_cpu1_capability(tmp_path):
    with pytest.raises(plugin.BuildError, match="target em10ii has no cpu1 capability"):
        cpu1_plugin(tmp_path, "(void)0", target=EM10II)


@needs_toolchain
def test_target_and_capability_macros_reach_the_plugin(tmp_path):
    (tmp_path / "plugin.toml").write_text('targets = ["em10ii"]\n')
    (tmp_path / "main.c").write_text(
        "#include <fenykl.h>\n"
        '_Static_assert(FENYKL_TARGET_EM10II && FENYKL_HAS_EVENT, "target macros");\n'
        "void plugin_main(uint32_t b, uint32_t s) { (void)b; (void)s; }\n"
    )
    plugin.build(tmp_path, tmp_path / "out", EM10II)


@needs_toolchain
def test_shared_data_is_whole_lines_in_the_image(tmp_path):
    out = tmp_path / "out"
    image = plugin.build(sdk.SDK / "projects" / "main", out, EM10II).read_bytes()
    address, size = elf_section((out / "plugin.elf").read_bytes(), ".shared")
    assert address % 64 == 0 and size % 64 == 0 and size > 0
    start = address - parse_header(image).load
    assert len(image) >= start + size
    assert image[start : start + size] == bytes(size)


# ---- SDK libraries ----


@needs_toolchain
def test_log_call_with_more_than_four_arguments_does_not_build(tmp_path):
    (tmp_path / "plugin.toml").write_text('targets = ["em10ii"]\n')
    (tmp_path / "main.c").write_text(
        '#include "log.h"\n'
        'static FENYKL_LOG_MODULE(m, "m", FENYKL_LOG_INFO);\n'
        "void plugin_main(uint32_t b, uint32_t s)\n"
        '{ fenykl_log_info(&m, "%u %u %u %u %u", 1, 2, 3, 4, 5); }\n'
    )
    with pytest.raises(plugin.BuildError, match="at most 4 log arguments"):
        plugin.build(tmp_path, tmp_path / "out", EM10II)


def sprintf_plugin(tmp_path, words):
    """A plugin whose fw_sprintf calls pass `words` variadic words, and none, in expression context."""
    args = "".join(f", {i}" for i in range(words))
    (tmp_path / "plugin.toml").write_text('targets = ["em10ii"]\n')
    (tmp_path / "main.c").write_text(
        "#include <fenykl.h>\n"
        "static char buf[64];\n"
        "void plugin_main(uint32_t b, uint32_t s)\n"
        f'{{ b ? fw_sprintf(buf, "x") : fw_sprintf(buf, "%u"{args}); }}\n'
    )
    return plugin.build(tmp_path, tmp_path / "out", EM10II)


@needs_toolchain
def test_fw_sprintf_with_more_than_eight_variadic_words_does_not_build(tmp_path):
    with pytest.raises(plugin.BuildError, match="fw_sprintf: at most 8 variadic words"):
        sprintf_plugin(tmp_path, 9)


@needs_toolchain
def test_fw_sprintf_with_eight_variadic_words_builds(tmp_path):
    assert check_image(sprintf_plugin(tmp_path, 8).read_bytes()) is None


# ---- capability tables and the shared main plugin ----

MAIN_DIR = sdk.SDK / "projects" / "main"
BODY_CAPABILITIES = ("afc", "lens", "batt", "shot", "wb_base", "look_tables")


def test_main_names_no_firmware_symbol():
    """main reaches the firmware only through the SDK (include/body.h and fenykl.h), so that every
    body with the capabilities builds it unchanged. Only main's own files are scanned: target values
    that SDK headers carry (log.h's timer, hud.h's canvas and palette) are not seen here."""
    found = [
        f"{p.name}:{n}: {m.group()}"
        for p in sorted(MAIN_DIR.glob("*.[chS]"))
        for n, line in enumerate(p.read_text().splitlines(), 1)
        for m in re.finditer(r"\b(?:fw|FW)_\w+", line)
    ]
    assert found == []


def capability_plugin(tmp_path, tables):
    (tmp_path / "plugin.toml").write_text(
        f'targets = ["em10ii"]\nhooks = ["cw_updateDisplay"]\n{tables}'
    )
    for name in ("main.c", "lens.c", "shot.S"):
        (tmp_path / name).write_text("")
    config = plugin._plugin_toml(tmp_path)
    sources = sorted(tmp_path.glob("*.[cS]"))
    return config, sources


def test_capability_tables_select_sources_and_hooks(tmp_path):
    config, sources = capability_plugin(
        tmp_path,
        '[capabilities.lens]\nsources = ["lens.c"]\n'
        '[capabilities.shot]\nsources = ["shot.S"]\nhooks = ["seq_record_frame"]\n'
        'cpu1_unproven = ["seq_record_frame"]\n',
    )
    built, hooks, unproven = plugin.select_capabilities(
        config, tmp_path, sources, EM10II
    )
    assert [p.name for p in built] == ["lens.c", "main.c", "shot.S"]
    assert (hooks, unproven) == (
        ["cw_updateDisplay", "seq_record_frame"],
        ["seq_record_frame"],
    )
    lens_only = dataclasses.replace(EM10II, capabilities=("lens",))
    built, hooks, unproven = plugin.select_capabilities(
        config, tmp_path, sources, lens_only
    )
    assert [p.name for p in built] == ["lens.c", "main.c"]
    assert (hooks, unproven) == (["cw_updateDisplay"], [])


@pytest.mark.parametrize(
    ("tables", "error"),
    [
        (
            '[capabilities.lenz]\nsources = ["lens.c"]\n',
            "no target has capability 'lenz'",
        ),
        ('[capabilities.lens]\nfiles = ["lens.c"]\n', "unknown key files"),
        (
            '[capabilities.lens]\nsources = ["lens.h"]\n',
            "lists lens.h, not a .c or .S file",
        ),
        (
            '[capabilities.lens]\nsources = ["lens.c"]\n[capabilities.batt]\nsources = ["lens.c"]\n',
            "lists lens.c, already under lens",
        ),
        (
            '[capabilities.shot]\nhooks = ["cw_updateDisplay"]\n',
            "lists hook cw_updateDisplay, already listed under the top level",
        ),
        (
            '[capabilities.lens]\nsources = "lens.c"\n',
            "[capabilities.lens] sources must be a list of strings, not 'lens.c'",
        ),
        ('capabilities = ["lens"]\n', "plugin.toml capabilities must be tables"),
        (
            "[capabilities.shot]\nhooks = [1]\n",
            "[capabilities.shot] hooks must be a list of strings",
        ),
    ],
)
def test_capability_tables_are_checked(tmp_path, tables, error):
    config, sources = capability_plugin(tmp_path, tables)
    with pytest.raises(plugin.BuildError, match=re.escape(error)):
        plugin.select_capabilities(config, tmp_path, sources, EM10II)


@needs_toolchain
def test_main_links_the_focus_meter_contrast_client_precap_and_rb_swap_for_the_em10ii(
    tmp_path,
):
    plugin.build(MAIN_DIR, tmp_path, EM10II)
    symbols = (tmp_path / "plugin.map").read_text()
    for name in (
        "feat_fmeter",
        "fenykl_afc_poll",
        "fenykl_cb_cam_cnt_frame_cb_afc_frame_cb",
        "fenykl_cb_cam_req_done_cb_afc_done_cb",
        "fw_cam_request",
        "feat_precap",
        "fenykl_cb_seq_frame_done_cb_precap_frame_done",
        "fenykl_cfg_main_rbswap_on",
        "main_cmx_base_assert",
    ):
        assert f" {name}\n" in symbols


@needs_toolchain
def test_main_links_the_lens_features_and_the_button_function_for_the_em10ii(tmp_path):
    """Focus distance, DoF and the Button Function entry with the E-M10 II lens readings; its
    screenshot action brings the entry's install and the PRIM block 0 lend."""
    plugin.build(MAIN_DIR, tmp_path, EM10II)
    symbols = (tmp_path / "plugin.map").read_text()
    for name in (
        "feat_focus",
        "feat_dof",
        "main_fn_tick",
        "fenykl_fnfunc_install",
        "fenykl_fnfunc_tick",
        "act_shot",
        "fenykl_shot_start",
        "fw_imgbuff_alloc",
        "fw_lens_focal_length_now",
    ):
        assert f" {name}\n" in symbols
    assert re.search(
        r"\.rodata\.ffn_buttons\n\s+0x\w+\s+0x\w+ \S*/lib_fnfunc_em10ii\.c\.o\n",
        symbols,
    )


@needs_toolchain
def test_main_links_the_pixel_picture_modes_and_look_rows_for_the_em10ii(tmp_path):
    """The pixel-art Picture Modes: the opt-in pmode, dsp and lvfx libraries, the still hook and the
    live-view preview in the live-view DSP stage; the look rows with the opt-in looks parser."""
    plugin.build(MAIN_DIR, tmp_path, EM10II)
    symbols = (tmp_path / "plugin.map").read_text()
    for name in (
        "main_pixel_tick",
        "mpx_still_run",
        "fenykl_pmode_start",
        "fenykl_dsp_init",
        "fenykl_still_install",
        "fenykl_still_dial_pasm",
        "mpxlv_tick",
        "fenykl_lvc1_arm",
        "fenykl_lvfx_gate",
        "main_looks_start",
        "fenykl_looks_feed",
        "fenykl_cfg_main_looks_on",
    ):
        assert f" {name}\n" in symbols


@needs_toolchain
def test_main_builds_without_the_body_capabilities(tmp_path):
    """A body with the HUD, settings tab and Button Function entries but none of main's body
    capabilities builds main with no feature, no screenshot entry and no R/B swap."""
    bare = dataclasses.replace(
        EM10II,
        capabilities=tuple(
            c for c in EM10II.capabilities if c not in BODY_CAPABILITIES
        ),
    )
    image = plugin.build(MAIN_DIR, tmp_path, bare)
    assert check_image(image.read_bytes()) is None
    symbols = (tmp_path / "plugin.map").read_text()
    assert " plugin_main\n" in symbols
    for name in (
        "feat_focus",
        "feat_batt",
        "feat_fmeter",
        "act_shot",
        "fenykl_fnfunc_install",
        "main_rbswap_on",
        "main_cmx_base_assert",
    ):
        assert f" {name}\n" not in symbols


# ---- Generators ([generate.<name>]) ----

GENERATOR = """from pathlib import Path

from fenykl import dsp_pack

HERE = Path(__file__).resolve().parent


def generate(outdir):
    with (HERE.parent / "runs.log").open("a") as f:
        f.write("run\\n")
    value = int((HERE / "value.txt").read_text())
    assert value >= 0, "negative value"
    (outdir / "k.h").write_text(f"#define K_VALUE {value}\\n")
"""
GENERATE_TOML = (
    'targets = ["em10ii"]\n\n[generate.k]\nmodule = "kgen.gen"\noutputs = ["k.h"]\n'
)


def generator_plugin(tmp_path, value=7, toml=GENERATE_TOML):
    src = tmp_path / "src"
    (src / "kgen").mkdir(parents=True)
    (src / "plugin.toml").write_text(toml)
    (src / "kgen" / "__init__.py").write_text("")
    (src / "kgen" / "gen.py").write_text(GENERATOR)
    (src / "kgen" / "value.txt").write_text(f"{value}\n")
    return src


def generate(src):
    gen = src.parent / "out" / "gen"
    return plugin.run_generators(src, gen, plugin._plugin_toml(src), EM10II), gen


def runs(src) -> int:
    log = src / "runs.log"
    return len(log.read_text().splitlines()) if log.exists() else 0


def test_a_failing_generator_fails_the_build_with_its_name_and_error(tmp_path):
    src = generator_plugin(tmp_path, value=-1)
    with pytest.raises(
        plugin.BuildError, match=r"(?s)generator k \(kgen.gen\) failed:.*negative value"
    ):
        generate(src)


def test_a_generator_must_write_its_outputs(tmp_path):
    src = generator_plugin(
        tmp_path, toml=GENERATE_TOML.replace('["k.h"]', '["k.h", "j.h"]')
    )
    with pytest.raises(plugin.BuildError, match="generator k did not write j.h"):
        generate(src)


@pytest.mark.parametrize(
    ("table", "error"),
    [
        (
            '[generate.k]\nmodule = "kgen.gen"\n',
            "outputs must not be empty",
        ),
        ('[generate.k]\nscript = "kgen.gen"\n', "unknown key script"),
        ("generate = 1\n", "generate must be tables"),
        (
            '[generate.".."]\nmodule = "kgen.gen"\noutputs = ["k.h"]\n',
            "a generator name is [a-z0-9_]+",
        ),
        *(
            (
                f'[generate.k]\nmodule = "kgen.gen"\noutputs = ["{o}"]\n',
                f"output '{o}' is not a plain file name",
            )
            for o in ("../k.h", "sub/k.h", "/k.h", "..")
        ),
        (
            '[generate.k]\nmodule = "kgen.gen"\noutputs = ["fenykl.h"]\n',
            "output fenykl.h would shadow the SDK's fenykl.h",
        ),
        (
            '[generate.k]\nmodule = "kgen.gen"\noutputs = ["fenykl_fw.h"]\n',
            "would shadow the SDK's fenykl_fw.h",
        ),
        (
            '[generate.k]\nmodule = "kgen.gen"\noutputs = ["fenykl_body.h"]\n',
            "would shadow the SDK's fenykl_body.h",
        ),
        (
            '[generate.k]\nmodule = "kgen.gen"\noutputs = ["k.h"]\n'
            + '[generate.j]\nmodule = "kgen.gen"\noutputs = ["k.h"]\n',
            "[generate.j]: output k.h, already under [generate.k]",
        ),
    ],
)
def test_generator_tables_are_checked(tmp_path, table, error):
    src = generator_plugin(tmp_path, toml=f'targets = ["em10ii"]\n{table}')
    with pytest.raises(plugin.BuildError, match=re.escape(error)):
        generate(src)


@needs_toolchain
def test_generated_headers_are_on_the_include_path(tmp_path):
    src = generator_plugin(tmp_path, value=42)
    (src / "main.c").write_text(
        '#include <fenykl.h>\n#include "k.h"\n'
        '_Static_assert(K_VALUE == 42, "generated");\n'
        "void plugin_main(uint32_t b, uint32_t s) { (void)b; (void)s; }\n"
    )
    plugin.build(src, tmp_path / "out", EM10II)
    assert runs(src) == 1


def test_a_generator_sees_the_standard_library_before_the_plugin_directory(tmp_path):
    src = generator_plugin(tmp_path)
    (src / "csv.py").write_text("raise ImportError('the plugin shadowed csv')\n")
    (src / "kgen" / "gen.py").write_text(
        GENERATOR.replace("from fenykl import dsp_pack", "import csv")
    )
    generate(src)
    assert runs(src) == 1


def test_a_generators_warnings_reach_the_user(tmp_path, capfd):
    src = generator_plugin(tmp_path)
    (src / "kgen" / "gen.py").write_text(
        GENERATOR.replace("from fenykl import dsp_pack", "import warnings").replace(
            "    (outdir", '    warnings.warn("look here")\n    (outdir'
        )
    )
    generate(src)
    err = capfd.readouterr().err
    assert "generator k:" in err and "UserWarning: look here" in err

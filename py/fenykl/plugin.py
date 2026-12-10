"""`fenykl plugin build`: C plugin directory -> plugin.elf -> optional ISA check -> FENYKL.BIN."""

import os
import re
import shutil
import subprocess
import sys
import tomllib
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

from . import fwapi
from .payload import pack_elf
from .sdk import SDK, SdkTarget, all_targets, target

# The SDK library: runtime, logging, configuration, HUD. Every plugin links all of it that its target
# supports; --gc-sections drops what the plugin does not use.
LIB = SDK / "lib"
# Library files of a camera feature, built only for targets with that capability (target.toml). A
# file named <name>_<camera>.c, <camera> exactly a target name (sdk/arch/<camera>/), is that
# camera's part of a library and is built only for it (lib_camera).
LIB_CAPABILITIES = {
    "afc.c": "afc",
    "afc_sm.c": "afc",
    "event.c": "event",
    "fnfunc_em10ii.c": "fnfunc",
    "shot.c": "shot",
    "shot_pix.c": "shot",
    "hud.c": "hud",
    "hud_rle.c": "hud",
    "hud_em10ii.c": "hud",
    "ui.c": "ui",
    "ui_em10ii.c": "ui",
    "precap_em10ii.c": "precap",
    "lvfx_em10ii.c": "lvfx",
    "still_em10ii.c": "still",
    "devmon_proto.c": "devmon",
    "devmon_em10ii.c": "devmon",
    "devmon_cpu1_em10ii.c": "devmon",
    "pmode_em10ii.c": "pmode",
    "pmode_rule_em10ii.c": "pmode",
    "pmode_subs_em10ii.c": "pmode",
    "dsp_em10ii.c": "dsp",
    "dsp_cpu1_em10ii.c": "dsp",
    "dsp_lz.c": "dsp",
    "lvc1_em10ii.c": "dsp",
    "looks_compile.c": "looks",
    "looks_parse.c": "looks",
    "looks_schema.c": "looks",
}
# Capabilities whose library files are linked only into plugins that list the capability's table in
# plugin.toml ([capabilities.<name>], sources may be empty): their options and tasks are not for
# every plugin of the target.
OPT_IN_CAPABILITIES = ("devmon", "pmode", "dsp", "lvfx", "looks")
# The dev monitor's WPA2 passphrase, from the environment at build time (sdk/docs/devmon.md).
DEVMON_KEY_ENV = "FENYKL_DEVMON_KEY"
DEVMON_KEY = re.compile(r"[ !#-\[\]-~]{8,63}")
# Keys of a plugin.toml [capabilities.<name>] table.
CAPABILITY_KEYS = ("sources", "hooks", "cpu1_unproven")
# Keys of a plugin.toml [generate.<name>] table, and its names.
GENERATE_KEYS = ("module", "outputs")
GENERATOR_NAME = re.compile(r"[a-z0-9_]+")
FENYKL_PY = Path(__file__).resolve().parent
# The files fwapi.generate writes into gen/, which generated files may not shadow.
FWAPI_OUTPUTS = ("fenykl_fw.h", "fw_thunks.S", "fw_hooks.S", "fw_symbols.ld")
# Run with -P (no script directory on the path): this fenykl first on the path, the plugin
# directory last (it cannot shadow the standard library); then generate(OUTDIR).
GENERATOR_MAIN = """
import importlib, sys
from pathlib import Path
root, plugin, module, outdir = sys.argv[1:]
sys.path.insert(0, root)
sys.path.append(plugin)
import fenykl
pkg = Path(fenykl.__file__).resolve().parent
if pkg != Path(root) / "fenykl":
    sys.exit(f"fenykl imported from {pkg}, not from {root}")
importlib.import_module(module).generate(Path(outdir))
"""
# Keeps GCC from turning the runtime's copy/clear loops into calls to memcpy/memset themselves.
RUNTIME_CFLAGS = ["-fno-tree-loop-distribute-patterns"]


class BuildError(Exception):
    pass


def _plugin_toml(plugin_dir: Path) -> dict:
    path = plugin_dir / "plugin.toml"
    if not path.is_file():
        raise BuildError(
            f'{path} missing (it lists the cameras, e.g. targets = ["em10ii"])'
        )
    return tomllib.loads(path.read_text())


def plugin_targets(plugin_dir: Path, only: str | None = None) -> list[SdkTarget]:
    """The targets `plugin_dir`/plugin.toml lists, or just `only` if it is one of them."""
    names = _plugin_toml(plugin_dir)["targets"]
    if only is None:
        return [target(n) for n in names]
    if only not in names:
        raise BuildError(
            f"{plugin_dir} is not for {only} (plugin.toml: {', '.join(names)})"
        )
    return [target(only)]


def lib_camera(path: Path) -> str | None:
    """The camera whose part of a library `path` is (<name>_<camera>.c), None for a shared file."""
    name, sep, camera = path.stem.rpartition("_")
    return (
        camera if sep and name and camera in {t.name for t in all_targets()} else None
    )


def lib_sources(target: SdkTarget, opted_in: Sequence[str] = ()) -> list[Path]:
    """The sdk/lib files built for `target`: all but those of features it lacks (LIB_CAPABILITIES),
    those of other cameras (lib_camera) and those of OPT_IN_CAPABILITIES not in `opted_in`."""
    wanted = [
        c for c in target.capabilities if c not in OPT_IN_CAPABILITIES or c in opted_in
    ]
    return [
        p
        for p in sorted(LIB.glob("*.c"))
        if LIB_CAPABILITIES.get(p.name, "") in ("", *wanted)
        and lib_camera(p) in (None, target.name)
    ]


def _names(value: object, where: str) -> list[str]:
    if not isinstance(value, list) or not all(isinstance(v, str) for v in value):
        raise BuildError(f"{where} must be a list of strings, not {value!r}")
    return value


def select_capabilities(
    config: dict, plugin_dir: Path, sources: list[Path], target: SdkTarget
) -> tuple[list[Path], list[str], list[str]]:
    """Apply plugin.toml's [capabilities.<name>] tables to `target`: the sources without those of the
    capabilities it lacks, and the top-level hooks and cpu1_unproven plus those of the ones it has."""
    known = {c for t in all_targets() for c in t.capabilities}
    hooks = list(_names(config.get("hooks", []), "plugin.toml hooks"))
    unproven = list(
        _names(config.get("cpu1_unproven", []), "plugin.toml cpu1_unproven")
    )
    tables = config.get("capabilities", {})
    if not isinstance(tables, dict):
        raise BuildError(
            "plugin.toml capabilities must be tables: [capabilities.<name>]"
        )
    owner: dict[Path, str] = {}
    hook_owner = dict.fromkeys(hooks, "the top level")
    for cap, table in tables.items():
        where = f"plugin.toml [capabilities.{cap}]"
        if cap not in known:
            raise BuildError(
                f"{where}: no target has capability {cap!r} (known: {', '.join(sorted(known))})"
            )
        if not isinstance(table, dict):
            raise BuildError(f"{where} must be a table, not {table!r}")
        unknown_keys = sorted(set(table) - set(CAPABILITY_KEYS))
        if unknown_keys:
            raise BuildError(
                f"{where}: unknown key {', '.join(unknown_keys)} (allowed: {', '.join(CAPABILITY_KEYS)})"
            )
        for name in _names(table.get("sources", []), f"{where} sources"):
            path = plugin_dir / name
            if path not in sources:
                raise BuildError(
                    f"{where} lists {name}, not a .c or .S file in {plugin_dir}"
                )
            if path in owner:
                raise BuildError(f"{where} lists {name}, already under {owner[path]}")
            owner[path] = cap
        cap_hooks = _names(table.get("hooks", []), f"{where} hooks")
        cap_unproven = _names(table.get("cpu1_unproven", []), f"{where} cpu1_unproven")
        for name in cap_hooks:
            if name in hook_owner:
                raise BuildError(
                    f"{where} lists hook {name}, already listed under {hook_owner[name]}"
                )
            hook_owner[name] = f"[capabilities.{cap}]"
        if cap in target.capabilities:
            hooks += cap_hooks
            unproven += cap_unproven
    built = [p for p in sources if owner.get(p, "") in ("", *target.capabilities)]
    return built, hooks, unproven


@dataclass(frozen=True)
class Generator:
    """A plugin.toml [generate.<name>] table: `module` (a Python module of a package in the plugin
    directory) whose generate(outdir) writes `outputs` (file names) into outdir."""

    name: str
    module: str
    outputs: list[str]


def _plain_name(name: str) -> bool:
    return name not in ("", ".", "..") and "/" not in name and "\\" not in name


def generators(config: dict, target: SdkTarget) -> list[Generator]:
    """plugin.toml's [generate.<name>] tables: names [a-z0-9_]+, outputs plain file names, each
    output once and none named as a header of include/, of the target's arch/ or as fwapi's."""
    tables = config.get("generate", {})
    if not isinstance(tables, dict):
        raise BuildError("plugin.toml generate must be tables: [generate.<name>]")
    reserved = {
        p.name for d in (SDK / "include", target.dir) for p in d.iterdir()
    } | set(FWAPI_OUTPUTS)
    owner: dict[str, str] = {}
    out = []
    for name, table in tables.items():
        where = f"plugin.toml [generate.{name}]"
        if not GENERATOR_NAME.fullmatch(name):
            raise BuildError(f"{where}: a generator name is [a-z0-9_]+")
        if not isinstance(table, dict):
            raise BuildError(f"{where} must be a table, not {table!r}")
        unknown_keys = sorted(set(table) - set(GENERATE_KEYS))
        if unknown_keys:
            raise BuildError(
                f"{where}: unknown key {', '.join(unknown_keys)} (allowed: {', '.join(GENERATE_KEYS)})"
            )
        module = table.get("module")
        if not isinstance(module, str) or not module:
            raise BuildError(f"{where}: module must be a module name, not {module!r}")
        outputs = _names(table.get("outputs", []), f"{where} outputs")
        if not outputs:
            raise BuildError(f"{where}: outputs must not be empty")
        for o in outputs:
            if not _plain_name(o):
                raise BuildError(f"{where}: output {o!r} is not a plain file name")
            if o in reserved:
                raise BuildError(f"{where}: output {o} would shadow the SDK's {o}")
            if o in owner:
                raise BuildError(
                    f"{where}: output {o}, already under [generate.{owner[o]}]"
                )
            owner[o] = name
        out.append(Generator(name, module, outputs))
    return out


def run_generators(
    plugin_dir: Path, gen_dir: Path, config: dict, target: SdkTarget
) -> list[Path]:
    """Run the plugin's generators (`generators`), each into an emptied gen_dir/<name>/, and
    return those directories (for the include path). A run's stderr is passed on (warnings), its
    stdout dropped."""
    plugin_dir = plugin_dir.resolve()
    dirs = []
    for gen in generators(config, target):
        outdir = gen_dir / gen.name
        dirs.append(outdir)
        if outdir.exists():
            shutil.rmtree(outdir)
        outdir.mkdir(parents=True)
        result = subprocess.run(
            [
                sys.executable,
                "-B",
                "-P",
                "-c",
                GENERATOR_MAIN,
                str(FENYKL_PY.parent),
                str(plugin_dir),
                gen.module,
                str(outdir.resolve()),
            ],
            cwd=plugin_dir,
            check=False,
            capture_output=True,
            text=True,
        )
        if result.returncode != 0:
            raise BuildError(
                f"generator {gen.name} ({gen.module}) failed:\n{result.stdout}{result.stderr}"
            )
        if result.stderr:
            print(f"generator {gen.name}:\n{result.stderr}", end="", file=sys.stderr)
        missing = [o for o in gen.outputs if not (outdir / o).is_file()]
        if missing:
            raise BuildError(f"generator {gen.name} did not write {', '.join(missing)}")
    return dirs


def tp_defines(target: SdkTarget) -> list[str]:
    """FENYKL_TP_* of the target's exec region (target.toml [tp]) and FENYKL_DSP_IMAGE_* of its DSP
    program image ([dsp]), none without them."""
    flags = []
    if target.tp is not None:
        flags += [
            f"-DFENYKL_TP_BASE=0x{target.tp.base:X}u",
            f"-DFENYKL_TP_SLOT_SIZE=0x{target.tp.slot_size:X}u",
            f"-DFENYKL_TP_SLOTS={target.tp.slots}u",
            f"-DFENYKL_TP_END=0x{target.tp.end:X}u",
        ]
    if target.dsp is not None:
        flags += [
            f"-DFENYKL_DSP_IMAGE_BASE=0x{target.dsp.image_base:X}u",
            f"-DFENYKL_DSP_IMAGE_SIZE=0x{target.dsp.image_size:X}u",
        ]
    return flags


def devmon_key_flags() -> list[str]:
    """The passphrase define of the dev monitor: $FENYKL_DEVMON_KEY (8-63 printable ASCII, no
    quote or backslash), or none and a warning: the public default."""
    key = os.environ.get(DEVMON_KEY_ENV)
    if key is None:
        print(
            f"warning: {DEVMON_KEY_ENV} is not set: the dev monitor's access point uses the "
            "public default passphrase",
            file=sys.stderr,
        )
        return []
    if not DEVMON_KEY.fullmatch(key):
        raise BuildError(
            f"{DEVMON_KEY_ENV} must be 8 to 63 printable ASCII characters without quote or backslash"
        )
    return [f'-DFENYKL_DEVMON_KEY="{key}"']


def _run(cmd: list[str], env: dict[str, str] | None = None) -> str:
    result = subprocess.run(cmd, check=False, capture_output=True, text=True, env=env)
    if result.returncode != 0:
        raise BuildError(f"{' '.join(cmd)}\n{result.stdout}{result.stderr}")
    return result.stdout


def link(
    sources: list[Path],
    outdir: Path,
    target: SdkTarget,
    name: str = "plugin",
    extra_ldflags: tuple[str, ...] = (),
    hooks: Sequence[str] = (),
    cpu1_unproven: Sequence[str] = (),
    firmware: Path | None = None,
    slots: Sequence[str] = (),
    cpu1_sources: Sequence[Path] = (),
    opted_in: Sequence[str] = (),
    include_dirs: Sequence[Path] = (),
) -> Path:
    """Compile the plugin sources with the runtime, the firmware thunks, the stubs of `hooks` and of
    the target's `sdk_hooks`, the descriptors of `slots` and of the target's `sdk_slots` and link
    them. Sources in `cpu1_sources` are built with FENYKL_CPU1 (CPU1 code: CPU0-only firmware calls
    do not compile). The sdk/lib files get FENYKL_PLUGIN_CPU1 = 1 if the plugin has `cpu1_sources`, else
    0. Every file gets FENYKL_TARGET_<NAME> and FENYKL_HAS_<CAPABILITY> (target.toml; an opt-in
    capability only when in `opted_in`).
    `firmware` replaces the target's firmware.toml (simulator tests).
    `opted_in`: the OPT_IN_CAPABILITIES whose library files to link (lib_sources).
    `include_dirs`: more include directories (the generators' outputs, run_generators)."""
    gen = outdir / "gen"
    try:
        fwapi.generate(
            firmware or target.dir / "firmware.toml",
            gen,
            target.tool("objdump"),
            hooks,
            cpu1_unproven,
            slots,
            target.sdk_hooks,
            target.sdk_slots,
            target.sdk_cpu1_unproven,
        )
    except fwapi.ApiError as e:
        raise BuildError(str(e)) from e
    objdir = outdir / "obj"
    objdir.mkdir(parents=True, exist_ok=True)
    flags = [
        *target.cflags,
        f"-I{SDK / 'include'}",
        f"-I{target.dir}",
        f"-I{gen}",
        *(f"-I{d}" for d in include_dirs),
        f"-DFENYKL_LOAD_BASE=0x{target.load:X}u",
        f"-DFENYKL_REGION_END=0x{target.region_end:X}u",
        f"-DFENYKL_TARGET_{target.name.upper()}=1",
        *(
            f"-DFENYKL_HAS_{c.upper()}=1"
            for c in target.capabilities
            if c not in OPT_IN_CAPABILITIES or c in opted_in
        ),
        *tp_defines(target),
    ]
    lib_flags = [*RUNTIME_CFLAGS, f"-DFENYKL_PLUGIN_CPU1={1 if cpu1_sources else 0}"]
    if "devmon" in opted_in:
        lib_flags += devmon_key_flags()
    lib = lib_sources(target, opted_in)
    runtime = [target.dir / "crt0.S", *sorted(target.dir.glob("*.c"))]
    objects = []
    for src in [*runtime, *lib, gen / "fw_thunks.S", gen / "fw_hooks.S", *sources]:
        obj = objdir / f"{src.parent.name}_{src.name}.o"
        extra = RUNTIME_CFLAGS if src in runtime else []
        if src in lib:
            extra = lib_flags
        if src in cpu1_sources:
            extra = [*extra, "-DFENYKL_CPU1"]
        _run([target.tool("gcc"), *flags, *extra, "-c", str(src), "-o", str(obj)])
        objects.append(obj)
    elf = outdir / f"{name}.elf"
    _run(
        [
            target.tool("gcc"),
            *target.cflags,
            "-nostdlib",
            "-T",
            str(target.dir / "link.ld"),
            "-Wl,--gc-sections",
            "-Wl,--orphan-handling=error",
            "-Wl,--no-warn-rwx-segments",
            f"-Wl,-Map={elf.with_suffix('.map')}",
            *extra_ldflags,
            "-o",
            str(elf),
            *map(str, objects),
            str(gen / "fw_symbols.ld"),
            "-lgcc",
        ]
    )
    return elf


def check_isa(elf: Path, workdir: Path, target: SdkTarget) -> str:
    """Run the target's ISA check (toolchain/isacheck/check_isa.py, needs Ghidra) and return its
    report; fails on any ISA error."""
    if target.isa_check is None:
        raise BuildError(
            f"target {target.name} has no ISA check (target.toml isa_check)"
        )
    env = dict(os.environ, MN103_BINUTILS=target.tool(""))
    return _run(
        [
            str(target.isa_check),
            "--workdir",
            str(workdir),
            str(elf),
        ],
        env,
    )


def build(
    plugin_dir: Path,
    outdir: Path,
    target: SdkTarget,
    isa_check: bool = False,
    with_capabilities: Sequence[str] = (),
) -> Path:
    """Build the .c and .S files of `plugin_dir` for `target` into `outdir`/FENYKL.BIN (plus plugin.elf/.map,
    gen/ with the generators' outputs, obj/), less those of capabilities `target` lacks (select_capabilities); `isa_check` also runs
    the target's ISA check on plugin.elf. `with_capabilities` links OPT_IN_CAPABILITIES the
    plugin.toml does not list (a demo build)."""
    sources = sorted([*plugin_dir.glob("*.c"), *plugin_dir.glob("*.S")])
    if not sources:
        raise BuildError(f"no .c or .S files in {plugin_dir}")
    config = _plugin_toml(plugin_dir)
    cpu1_sources = [plugin_dir / n for n in config.get("cpu1_sources", [])]
    unknown = [p.name for p in cpu1_sources if p not in sources]
    if unknown:
        raise BuildError(
            f"cpu1_sources lists {', '.join(unknown)}, not a .c or .S file in {plugin_dir}"
        )
    sources, hooks, cpu1_unproven = select_capabilities(
        config, plugin_dir, sources, target
    )
    cpu1_sources = [p for p in cpu1_sources if p in sources]
    if cpu1_sources and "cpu1" not in target.capabilities:
        raise BuildError(
            f"plugin.toml lists cpu1_sources, but target {target.name} has no cpu1 capability"
        )
    for cap in with_capabilities:
        if cap not in OPT_IN_CAPABILITIES or cap not in target.capabilities:
            raise BuildError(
                f"--with {cap}: not an opt-in capability of {target.name} "
                f"(opt-in: {', '.join(OPT_IN_CAPABILITIES)})"
            )
    opted_in = [
        c
        for c in [*config.get("capabilities", {}), *with_capabilities]
        if c in OPT_IN_CAPABILITIES
    ]
    image = outdir / "FENYKL.BIN"
    image.unlink(missing_ok=True)
    include_dirs = run_generators(plugin_dir, outdir / "gen", config, target)
    elf = link(
        sources,
        outdir,
        target,
        hooks=hooks,
        cpu1_unproven=cpu1_unproven,
        slots=config.get("slots", []),
        cpu1_sources=cpu1_sources,
        opted_in=opted_in,
        include_dirs=include_dirs,
    )
    if isa_check:
        print(check_isa(elf, outdir / "isacheck", target), end="")
    image.write_bytes(pack_elf(elf.read_bytes()))
    return image

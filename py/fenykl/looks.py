"""Generator of the looks file schema (sdk/docs/looks.md): reads sdk/looks/format.toml and the
effect schemas sdk/looks/effects/<effect>.toml and writes the C parameter structs and key table
(sdk/include/looks_schema.h, sdk/lib/looks_schema.c) and the web page's TS module
(web/src/lib/gen/schema.ts). Run `uv run python -m fenykl.looks gen` after changing a schema; a test
checks that the committed files are up to date."""

import argparse
import json
import re
import tomllib
from dataclasses import dataclass
from pathlib import Path

from .sdk import SDK

REPO = SDK.parent
SCHEMA = SDK / "looks"
C_HEADER = SDK / "include" / "looks_schema.h"
C_SOURCE = SDK / "lib" / "looks_schema.c"
TS_MODULE = REPO / "web" / "src" / "lib" / "gen" / "schema.ts"

TYPES = ("int", "enum", "bool")
SCOPES = ("file", "look", "line")
CONTROLS = ("slider", "segmented", "toggle", "select", "icons")
PLACES = ("panel", "header", "hidden")
GROUP_KINDS = ("tone_curve", "plane2d", "matrix3x3", "hue_wheel")
# Parameters a group of each kind takes: the web page's instrument for it reads them by position.
GROUP_SIZES = {"tone_curve": (6,), "plane2d": (2,), "matrix3x3": (6,), "hue_wheel": (6, 8, 10, 12)}
# The diag an enum key with an unknown name raises when its schema does not name one.
UNKNOWN_VALUE = "unknown-value"
# Parameter values are int8_t in the C structs.
VALUE_MIN, VALUE_MAX = -128, 127
WORD_RE = re.compile(r"[a-z][a-z0-9]*")
KEY_RE = re.compile(r"[a-z][a-z0-9]*(\.[a-z][a-z0-9]*)*")
ENUM_NAME_RE = re.compile(r"[a-z][a-z0-9-]*")
HEX_COLOR_RE = re.compile(r"#[0-9a-fA-F]{6}")
# Printable ASCII without spaces: the magic and the end line.
TOKEN_RE = re.compile(r"[!-~]+")
# The parsers read the header version as an unsigned int of at most 4 digits.
VERSION_MAX = 9999
# Diag codes are uint8_t in C; 0 is no diagnostic.
DIAGS_MAX = 255


class SchemaError(Exception):
    pass


@dataclass(frozen=True)
class Param:
    effect: str
    key: str  # the full key in the file: "tone.shadows", or "icon" for the look effect
    field: str  # the C struct member
    tag: str  # the full key as a C identifier: "tone_shadows"
    type: str
    min: int
    max: int
    default: int  # enum: index into values; bool: 0 or 1
    label: str
    unit: str
    values: tuple[str, ...]  # enum names
    control: str = ""  # UI control kind; inferred from type and range when omitted
    place: str = "panel"  # "panel", "header" or "hidden"
    track: tuple[str, ...] = ()  # optional hex gradient stops for the slider track
    muted_by: str = ""  # optional bool param key that mutes this control
    unknown: str = ""  # enum: the diag code of a name this reader does not know


@dataclass(frozen=True)
class Group:
    id: str
    effect: str
    kind: str
    label: str
    mono_label: str
    mono_by: str
    params: tuple[str, ...]  # full param keys
    colors: tuple[str, ...]  # optional hex swatches


@dataclass(frozen=True)
class Effect:
    name: str
    prefix: str
    params: tuple[Param, ...]
    title: str = ""
    muted_by: str = ""
    modes: tuple[str, ...] = ("normal",)
    groups: tuple[Group, ...] = ()


@dataclass(frozen=True)
class Diag:
    code: str
    scope: str
    text: str


@dataclass(frozen=True)
class Schema:
    magic: str
    version: int
    end: str
    path: str
    file_max: int
    looks_max: int
    id_max: int
    name_max: int
    line_max: int
    effects: tuple[Effect, ...]
    diags: tuple[Diag, ...]

    @property
    def params(self) -> tuple[Param, ...]:
        return tuple(p for e in self.effects for p in e.params)

    @property
    def groups(self) -> tuple[Group, ...]:
        return tuple(g for e in self.effects for g in e.groups)


def _int(raw: dict, name: str, where: str) -> int:
    v = raw[name]
    if type(v) is not int:
        raise SchemaError(f"{where}: {name} must be an integer, not {v!r}")
    return v


def _colors(raw: dict, field: str, where: str) -> tuple[str, ...]:
    vals = tuple(raw.get(field, ()))
    if any(not isinstance(c, str) or not HEX_COLOR_RE.fullmatch(c) for c in vals):
        raise SchemaError(f"{where}: {field} entries must be #rrggbb hex colours")
    return vals


def _default_control(kind: str, lo: int, hi: int) -> str:
    if kind == "bool":
        return "toggle"
    if kind == "enum":
        return "select"
    return "segmented" if hi - lo <= 6 else "slider"


def _param(effect: str, prefix: str, raw: dict, where: str) -> Param:
    key = raw["key"]
    if not (KEY_RE if prefix else WORD_RE).fullmatch(key):
        raise SchemaError(f"{where}: bad key {key!r} (no '.' in keys without a prefix)")
    full = f"{prefix}.{key}" if prefix else key
    kind = raw["type"]
    values: tuple[str, ...] = ()
    unknown = ""
    if "unknown" in raw and kind != "enum":
        raise SchemaError(f"{where}: {full}: unknown is for enum keys only")
    if kind == "int":
        lo, hi = (
            _int(raw, "min", f"{where}: {full}"),
            _int(raw, "max", f"{where}: {full}"),
        )
        default = _int(raw, "default", f"{where}: {full}")
    elif kind == "bool":
        lo, hi, default = 0, 1, int(raw["default"])
        if not isinstance(raw["default"], bool):
            raise SchemaError(f"{where}: {full}: bool default must be true or false")
    elif kind == "enum":
        unknown = raw.get("unknown", UNKNOWN_VALUE)
        values = tuple(raw["values"])
        if not values or any(not isinstance(v, str) or not ENUM_NAME_RE.fullmatch(v) for v in values):
            raise SchemaError(f"{where}: {full}: bad enum values {values!r}")
        if len(set(values)) != len(values):
            raise SchemaError(f"{where}: {full}: duplicate enum values")
        if raw["default"] not in values:
            raise SchemaError(f"{where}: {full}: default not among the values")
        lo, hi, default = 0, len(values) - 1, values.index(raw["default"])
    else:
        raise SchemaError(f"{where}: {full}: type must be one of {TYPES}")
    if not VALUE_MIN <= lo <= default <= hi <= VALUE_MAX:
        raise SchemaError(
            f"{where}: {full}: need {VALUE_MIN} <= min <= default <= max <= {VALUE_MAX}"
        )
    control = raw.get("control", _default_control(kind, lo, hi))
    if control not in CONTROLS:
        raise SchemaError(f"{where}: {full}: control must be one of {CONTROLS}")
    place = raw.get("place", "panel")
    if place not in PLACES:
        raise SchemaError(f"{where}: {full}: place must be one of {PLACES}")
    track = _colors(raw, "track", f"{where}: {full}")
    return Param(
        effect=effect,
        key=full,
        field=key.replace(".", "_"),
        tag=full.replace(".", "_"),
        type=kind,
        min=lo,
        max=hi,
        default=default,
        label=raw["label"],
        unit=raw.get("unit", ""),
        values=values,
        control=control,
        place=place,
        track=track,
        muted_by=raw.get("muted_by", ""),
        unknown=unknown,
    )


def _group(effect: str, prefix: str, raw: dict, where: str) -> Group:
    gid = raw["id"]
    if not ENUM_NAME_RE.fullmatch(gid):
        raise SchemaError(f"{where}: bad group id {gid!r}")
    kind = raw["kind"]
    if kind not in GROUP_KINDS:
        raise SchemaError(f"{where}: group {gid}: kind must be one of {GROUP_KINDS}")
    params = tuple(f"{prefix}.{k}" if prefix else k for k in raw["params"])
    if len(params) not in GROUP_SIZES[kind]:
        raise SchemaError(f"{where}: group {gid}: a {kind} takes {GROUP_SIZES[kind]} params")
    return Group(
        id=gid,
        effect=effect,
        kind=kind,
        label=raw.get("label", ""),
        mono_label=raw.get("mono_label", ""),
        mono_by=raw.get("mono_by", ""),
        params=params,
        colors=_colors(raw, "colors", f"{where}: group {gid}"),
    )


def load(root: Path = SCHEMA) -> Schema:
    fmt = tomllib.loads((root / "format.toml").read_text(encoding="utf-8"))
    effects = []
    for name in fmt["effects"]:
        path = root / "effects" / f"{name}.toml"
        raw = tomllib.loads(path.read_text(encoding="utf-8"))
        if raw["effect"] != name:
            raise SchemaError(f"{path}: effect is {raw['effect']!r}, not {name!r}")
        params = tuple(_param(name, raw["prefix"], p, str(path)) for p in raw["param"])
        groups = tuple(
            _group(name, raw["prefix"], g, str(path)) for g in raw.get("group", ())
        )
        title = raw.get("title", name[0].upper() + name[1:])
        modes = tuple(raw.get("modes", ("normal",)))
        if not modes or any(not isinstance(m, str) or not ENUM_NAME_RE.fullmatch(m) for m in modes):
            raise SchemaError(f"{path}: modes must be a non-empty list of enum names")
        effects.append(
            Effect(
                name=name,
                prefix=raw["prefix"],
                params=params,
                title=title,
                muted_by=raw.get("muted_by", ""),
                modes=modes,
                groups=groups,
            )
        )
    listed = {p.name for p in (root / "effects").glob("*.toml")}
    if listed != {f"{n}.toml" for n in fmt["effects"]}:
        raise SchemaError(f"{root / 'effects'}: files do not match format.toml effects")
    where = str(root / "format.toml")
    schema = Schema(
        magic=fmt["magic"],
        version=_int(fmt, "version", where),
        end=fmt["end"],
        path=fmt["path"],
        file_max=_int(fmt, "file_max", where),
        looks_max=_int(fmt, "looks_max", where),
        id_max=_int(fmt, "id_max", where),
        name_max=_int(fmt, "name_max", where),
        line_max=_int(fmt, "line_max", where),
        effects=tuple(effects),
        diags=tuple(Diag(d["code"], d["scope"], d["text"]) for d in fmt["diag"]),
    )
    _check(schema)
    return schema


def _check(schema: Schema) -> None:
    keys = [p.key for p in schema.params]
    by_key = {p.key: p for p in schema.params}
    reserved = {"id", "name"}
    for key in keys:
        if keys.count(key) > 1 or key in reserved:
            raise SchemaError(f"key {key!r} is used twice or reserved")
    for e in schema.effects:
        if not WORD_RE.fullmatch(e.name):
            raise SchemaError(f"bad effect name {e.name!r}")
        if bool(e.prefix) == (e.name == "look") or (e.prefix and e.prefix != e.name):
            raise SchemaError(
                f"effect {e.name}: prefix must be the effect name, empty for look"
            )
        if e.muted_by and (e.muted_by not in by_key or by_key[e.muted_by].type != "bool"):
            raise SchemaError(f"effect {e.name}: muted_by {e.muted_by!r} must be a bool param")
        if "mode" in by_key and by_key["mode"].type == "enum":
            valid_modes = set(by_key["mode"].values)
            for m in e.modes:
                if m not in valid_modes:
                    raise SchemaError(f"effect {e.name}: unknown mode {m!r}")
        effect_keys = {p.key for p in e.params}
        seen_groups: set[str] = set()
        for g in e.groups:
            if g.id in seen_groups:
                raise SchemaError(f"effect {e.name}: duplicate group id {g.id!r}")
            seen_groups.add(g.id)
            for k in g.params:
                if k not in effect_keys:
                    raise SchemaError(f"effect {e.name}: group {g.id}: unknown param {k!r}")
            if g.mono_by and (g.mono_by not in by_key or by_key[g.mono_by].type != "bool"):
                raise SchemaError(f"effect {e.name}: group {g.id}: mono_by {g.mono_by!r} must be a bool param")
    grouped = [k for g in schema.groups for k in g.params]
    for k in grouped:
        if grouped.count(k) > 1:
            raise SchemaError(f"param {k!r} is in more than one group")
    scope = {d.code: d.scope for d in schema.diags}
    for p in schema.params:
        if p.unknown and (p.unknown not in scope or (p.unknown != UNKNOWN_VALUE and scope[p.unknown] != "look")):
            raise SchemaError(f"param {p.key}: unknown must be {UNKNOWN_VALUE} or a look diag")
        if p.muted_by and (p.muted_by not in by_key or by_key[p.muted_by].type != "bool"):
            raise SchemaError(f"param {p.key}: muted_by {p.muted_by!r} must be a bool param")
    # C tags share one namespace: the effect structs, the params struct, the enums.
    tags = ["params", *(e.name for e in schema.effects)]
    tags += [p.tag for p in schema.params if p.type == "enum"]
    if len(set(tags)) != len(tags):
        raise SchemaError(f"C tag collision among fenykl_look_{{{', '.join(tags)}}}")
    if not 1 <= schema.version <= VERSION_MAX:
        raise SchemaError(f"version must be 1..{VERSION_MAX}")
    for name in ("file_max", "looks_max", "id_max", "name_max", "line_max"):
        if getattr(schema, name) < 1:
            raise SchemaError(f"{name} must be positive")
    if not TOKEN_RE.fullmatch(schema.magic) or not TOKEN_RE.fullmatch(schema.end):
        raise SchemaError("magic and end must be printable ASCII without spaces")
    if not re.fullmatch(r"[ -~]+", schema.path):
        raise SchemaError("path must be printable ASCII")
    if any(d.scope not in SCOPES for d in schema.diags):
        raise SchemaError(f"diag scope must be one of {SCOPES}")
    if len(schema.diags) > DIAGS_MAX:
        raise SchemaError(f"more than {DIAGS_MAX} diags")
    codes = [d.code for d in schema.diags]
    if len(set(codes)) != len(codes):
        raise SchemaError("duplicate diag codes")
    if _longest_line(schema) > schema.line_max:
        raise SchemaError(f"line_max {schema.line_max} is shorter than the longest legal line")


def _longest_line(schema: Schema) -> int:
    """The longest legal line without blanks: a key=value line, the header, a look header or the
    end line."""
    widest = {"int": 5, "bool": 3}  # a sign and 4 digits; "off"
    values = [len("id=") + schema.id_max, len("name=") + schema.name_max]
    for p in schema.params:
        value = max(map(len, p.values)) if p.type == "enum" else widest[p.type]
        values.append(len(p.key) + 1 + value)
    return max(*values, len(f"{schema.magic} {schema.version}"), len("[look]"), len(schema.end))


def _c_name(s: str) -> str:
    return re.sub(r"[^A-Za-z0-9]", "_", s).upper()


def _c_string(s: str) -> str:
    return json.dumps(s)


GENERATED = "Generated by `python3 -m fenykl.looks gen` from the sdk/looks schema files: do not edit."


def render_c_header(schema: Schema) -> str:
    out = [
        f"/* {GENERATED} */",
        "#ifndef _FENYKL_LOOKS_SCHEMA_H",
        "#define _FENYKL_LOOKS_SCHEMA_H",
        "",
        "#include <stdint.h>",
        "",
        f"#define FENYKL_LOOKS_MAGIC {_c_string(schema.magic)}",
        f"#define FENYKL_LOOKS_VERSION {schema.version}u",
        f"#define FENYKL_LOOKS_END {_c_string(schema.end)}",
        f"#define FENYKL_LOOKS_PATH {_c_string(schema.path)}",
        f"#define FENYKL_LOOKS_FILE_MAX {schema.file_max}u",
        f"#define FENYKL_LOOKS_MAX {schema.looks_max}u",
        f"#define FENYKL_LOOKS_ID_MAX {schema.id_max}u",
        f"#define FENYKL_LOOKS_NAME_MAX {schema.name_max}u",
        f"#define FENYKL_LOOKS_LINE_MAX {schema.line_max}u",
        f"#define FENYKL_LOOKS_KEYS {len(schema.params)}u",
        f"#define FENYKL_LOOKS_EFFECTS {len(schema.effects)}u",
        "",
    ]
    for p in schema.params:
        if p.type != "enum":
            continue
        name = f"FENYKL_LOOK_{_c_name(p.key)}"
        out.append(f"enum fenykl_look_{p.tag} {{")
        out += [f"\t{name}_{_c_name(v)}," for v in p.values]
        out += ["};", f"#define {name}_COUNT {len(p.values)}u", ""]
    for e in schema.effects:
        out.append(f"struct fenykl_look_{e.name} {{")
        out += [f"\tint8_t {p.field};" for p in e.params]
        out += ["};", ""]
    out.append("/* All parameters of one look, one struct per effect. */")
    out.append("struct fenykl_look_params {")
    out += [f"\tstruct fenykl_look_{e.name} {e.name};" for e in schema.effects]
    out += ["};", ""]
    out.append("/* Diagnostic codes; 0 is no diagnostic. */")
    out.append("enum fenykl_looks_code {")
    out.append("\tFENYKL_LOOKS_OK,")
    out += [f"\tFENYKL_LOOKS_{_c_name(d.code)}," for d in schema.diags]
    out += ["\tFENYKL_LOOKS_CODES", "};", ""]
    out += [
        "enum fenykl_looks_scope {",
        *(f"\tFENYKL_LOOKS_SCOPE_{_c_name(s)}," for s in SCOPES),
        "};",
        "",
        "enum fenykl_looks_type {",
        *(f"\tFENYKL_LOOKS_{_c_name(t)}," for t in TYPES),
        "};",
        "",
        "struct fenykl_looks_key {",
        '\tconst char *key;\t\t/* "tone.shadows" */',
        "\tconst char *const *names;\t/* enum value names, NULL for other types */",
        "\tuint16_t offset;\t\t/* of the value in struct fenykl_look_params */",
        "\tint8_t min, max, def;\t\t/* enum: indices; bool: 0..1 */",
        "\tuint8_t type;\t\t\t/* enum fenykl_looks_type */",
        "\tuint8_t effect;\t\t\t/* index into fenykl_looks_effects */",
        "\tuint8_t unknown;\t\t/* enum: the code of a name this reader does not know */",
        "};",
        "",
        "struct fenykl_looks_effect {",
        '\tconst char *name;\t\t/* "tone" */',
        '\tconst char *prefix;\t\t/* of its keys: "tone", "" for the look effect */',
        "};",
        "",
        "/* Effect names, in canonical order. */",
        "extern const struct fenykl_looks_effect fenykl_looks_effects[FENYKL_LOOKS_EFFECTS];",
        "/* Every key, in canonical order. */",
        "extern const struct fenykl_looks_key fenykl_looks_keys[FENYKL_LOOKS_KEYS];",
        '/* Code names ("dup-id"), indexed by enum fenykl_looks_code; [0] is "ok". */',
        "extern const char *const fenykl_looks_code_names[FENYKL_LOOKS_CODES];",
        "/* enum fenykl_looks_scope by code; [0] unused. */",
        "extern const uint8_t fenykl_looks_code_scope[FENYKL_LOOKS_CODES];",
        "",
        "#endif /* _FENYKL_LOOKS_SCHEMA_H */",
        "",
    ]
    return "\n".join(out)


def render_c_source(schema: Schema) -> str:
    out = [
        f"/* {GENERATED} */",
        "#include <stddef.h>",
        "#include <looks_schema.h>",
        "",
    ]
    for p in schema.params:
        if p.type == "enum":
            names = ", ".join(_c_string(v) for v in p.values)
            out.append(
                f"static const char *const flks_{p.tag}_names[] = {{ {names} }};"
            )
    out += [
        "",
        "const struct fenykl_looks_effect fenykl_looks_effects[FENYKL_LOOKS_EFFECTS] = {",
        *(
            f"\t{{ {_c_string(e.name)}, {_c_string(e.prefix)} }},"
            for e in schema.effects
        ),
        "};",
        "",
        "const struct fenykl_looks_key fenykl_looks_keys[FENYKL_LOOKS_KEYS] = {",
    ]
    for i, e in enumerate(schema.effects):
        for p in e.params:
            names = f"flks_{p.tag}_names" if p.type == "enum" else "NULL"
            unknown = f"FENYKL_LOOKS_{_c_name(p.unknown)}" if p.unknown else "FENYKL_LOOKS_OK"
            out.append(
                f"\t{{ {_c_string(p.key)}, {names}, "
                f"offsetof(struct fenykl_look_params, {e.name}.{p.field}), "
                f"{p.min}, {p.max}, {p.default}, FENYKL_LOOKS_{_c_name(p.type)}, {i}, {unknown} }},"
            )
    out += [
        "};",
        "",
        "const char *const fenykl_looks_code_names[FENYKL_LOOKS_CODES] = {",
        '\t"ok",',
        *(f"\t{_c_string(d.code)}," for d in schema.diags),
        "};",
        "",
        "const uint8_t fenykl_looks_code_scope[FENYKL_LOOKS_CODES] = {",
        "\t0,",
        *(f"\tFENYKL_LOOKS_SCOPE_{_c_name(d.scope)}," for d in schema.diags),
        "};",
        "",
    ]
    return "\n".join(out)


def _ts_param(p: Param) -> str:
    fields = {
        "key": p.key,
        "effect": p.effect,
        "type": p.type,
        "min": p.min,
        "max": p.max,
        "default": p.default,
        "label": p.label,
        "unit": p.unit,
        "values": list(p.values),
        "control": p.control,
        "place": p.place,
        "track": list(p.track),
        "mutedBy": p.muted_by,
        "unknown": p.unknown,
    }
    return "  " + json.dumps(fields) + ","


def _ts_group(g: Group) -> str:
    fields = {
        "id": g.id,
        "effect": g.effect,
        "kind": g.kind,
        "label": g.label,
        "monoLabel": g.mono_label,
        "monoBy": g.mono_by,
        "params": list(g.params),
        "colors": list(g.colors),
    }
    return "  " + json.dumps(fields) + ","


def render_ts(schema: Schema) -> str:
    mode_param = next((p for p in schema.params if p.key == "mode" and p.type == "enum"), None)
    mode_values = mode_param.values if mode_param else ("normal",)
    mode_union = " | ".join(json.dumps(v) for v in mode_values)
    out = [
        f"// {GENERATED}",
        "",
        'export type ParamType = "int" | "enum" | "bool";',
        'export type DiagScope = "file" | "look" | "line";',
        'export type ControlKind = "slider" | "segmented" | "toggle" | "select" | "icons";',
        'export type ParamPlace = "panel" | "header" | "hidden";',
        'export type GroupKind = "tone_curve" | "plane2d" | "matrix3x3" | "hue_wheel";',
        f"export type LookMode = {mode_union};",
        "",
        "export interface Param {",
        '  key: string; // the full key in the file: "tone.shadows", or "icon"',
        "  effect: string;",
        "  type: ParamType;",
        "  min: number; // enum: index; bool: 0",
        "  max: number;",
        "  default: number; // enum: index into values; bool: 0 or 1",
        "  label: string;",
        "  unit: string;",
        "  values: string[]; // enum names",
        "  control: ControlKind;",
        "  place: ParamPlace;",
        "  track: string[]; // optional gradient stops for the slider track",
        "  mutedBy: string; // optional bool key that mutes this control",
        '  unknown: string; // enum: the diag code of an unknown name; "" for other types',
        "}",
        "",
        "export interface Group {",
        "  id: string;",
        "  effect: string;",
        "  kind: GroupKind;",
        "  label: string;",
        "  monoLabel: string;",
        "  monoBy: string;",
        "  params: string[];",
        "  colors: string[];",
        "}",
        "",
        "export interface Effect {",
        "  name: string;",
        '  prefix: string; // "" for the look effect',
        "  title: string;",
        "  mutedBy: string;",
        "  modes: LookMode[];",
        "}",
        "",
        "export interface Diag {",
        "  code: string;",
        "  scope: DiagScope;",
        "  text: string;",
        "}",
        "",
        f"export const MAGIC = {json.dumps(schema.magic)};",
        f"export const VERSION = {schema.version};",
        f"export const END = {json.dumps(schema.end)};",
        f"export const PATH = {json.dumps(schema.path)};",
        f"export const FILE_MAX = {schema.file_max};",
        f"export const LOOKS_MAX = {schema.looks_max};",
        f"export const ID_MAX = {schema.id_max};",
        f"export const NAME_MAX = {schema.name_max};",
        f"export const LINE_MAX = {schema.line_max};",
        "",
        "export const EFFECTS: readonly Effect[] = [",
        *(
            f"  {json.dumps({'name': e.name, 'prefix': e.prefix, 'title': e.title, 'mutedBy': e.muted_by, 'modes': list(e.modes)})},"
            for e in schema.effects
        ),
        "];",
        "",
        "export const GROUPS: readonly Group[] = [",
        *(_ts_group(g) for g in schema.groups),
        "];",
        "",
        "export const PARAMS: readonly Param[] = [",
        *(_ts_param(p) for p in schema.params),
        "];",
        "",
        "export const DIAGS: readonly Diag[] = [",
        *(
            f"  {json.dumps({'code': d.code, 'scope': d.scope, 'text': d.text})},"
            for d in schema.diags
        ),
        "];",
        "",
    ]
    return "\n".join(out)


def render(schema: Schema) -> dict[Path, str]:
    return {
        C_HEADER: render_c_header(schema),
        C_SOURCE: render_c_source(schema),
        TS_MODULE: render_ts(schema),
    }


def main() -> None:
    parser = argparse.ArgumentParser(prog="python3 -m fenykl.looks")
    sub = parser.add_subparsers(dest="cmd", required=True)
    sub.add_parser("gen", help="write the generated C and TS files")
    parser.parse_args()
    for path, text in render(load()).items():
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        print(path.relative_to(REPO))


if __name__ == "__main__":
    main()

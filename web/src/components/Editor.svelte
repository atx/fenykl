<script lang="ts">
  // Right-pane look editor: single-row header (icon popover, name, subtle ID & reset) plus
  // schema-driven section tabs (Tone | Colour | Six-axis | Look) with zero scroll clutter.
  import { EFFECTS, GROUPS, type Group, type LookMode, NAME_MAX, PARAMS, type Param as SchemaParam } from "../lib/gen/schema";
  import { ICON_GLYPHS } from "../lib/icons";
  import { idProblem, nameProblem } from "../lib/looks";
  import { store } from "../lib/store.svelte";
  import Glyph from "./Glyph.svelte";
  import HueWheel from "./HueWheel.svelte";
  import MixMatrix from "./MixMatrix.svelte";
  import Param from "./Param.svelte";
  import Plane2D from "./Plane2D.svelte";
  import ToneCurve from "./ToneCurve.svelte";

  const PARAM_BY_KEY = new Map(PARAMS.map((p) => [p.key, p]));
  const MODE_VALUES = (PARAM_BY_KEY.get("mode")?.values ?? ["normal"]) as LookMode[];
  const HEADER_PARAMS = PARAMS.filter((p) => p.place === "header");
  const ICON_PARAM = HEADER_PARAMS.find((p) => p.control === "icons") ?? null;
  const OTHER_HEADER_PARAMS = HEADER_PARAMS.filter((p) => p !== ICON_PARAM);

  type PanelItem =
    | { kind: "group"; group: Group; params: SchemaParam[] }
    | { kind: "param"; param: SchemaParam };

  const ORDERED_EFFECTS = [...EFFECTS.filter((e) => e.name !== "look"), ...EFFECTS.filter((e) => e.name === "look")];

  function buildPanels(mode: LookMode) {
    return ORDERED_EFFECTS.filter((effect) => effect.modes.includes(mode))
      .map((effect) => {
        const effectParams = PARAMS.filter((p) => p.effect === effect.name && p.place === "panel");
        const effectGroups = GROUPS.filter((g) => g.effect === effect.name);
        const groupByParam = new Map<string, Group>();
        for (const g of effectGroups) for (const k of g.params) groupByParam.set(k, g);

        const emitted = new Set<string>();
        const items: PanelItem[] = [];
        for (const p of effectParams) {
          const g = groupByParam.get(p.key);
          if (g) {
            if (emitted.has(g.id)) continue;
            emitted.add(g.id);
            const gParams = g.params.map((k) => PARAM_BY_KEY.get(k)).filter((x): x is SchemaParam => !!x);
            items.push({ kind: "group", group: g, params: gParams });
          } else {
            items.push({ kind: "param", param: p });
          }
        }
        return { effect, params: effectParams, items };
      })
      .filter((panel) => panel.params.length > 0);
  }

  // The panels of each look mode in the schema.
  const PANELS_BY_MODE = Object.fromEntries(MODE_VALUES.map((m) => [m, buildPanels(m)])) as Record<
    LookMode,
    ReturnType<typeof buildPanels>
  >;

  const REGEN = '<path d="M12.5 5.5A5 5 0 1 0 13 9M12.8 2.5v3h-3"/>';
  const RESET = '<path d="M3.5 8a4.5 4.5 0 1 0 1.3-3.2L3 6.5M3 3v3.5h3.5"/>';
  const ID_TAG = '<path d="M5.5 3.5l-1 9M11.5 3.5l-1 9M3 6h10M2.5 10h10"/>';

  let activeTab = $state(PANELS_BY_MODE[MODE_VALUES[0]][0]?.effect.name ?? "");
  let iconMenuOpen = $state(false);
  let idOpen = $state(false);

  const look = $derived(store.current);
  const lookMode = $derived<LookMode>(MODE_VALUES[look.values.mode] ?? MODE_VALUES[0]);
  const panels = $derived(PANELS_BY_MODE[lookMode]);
  const badName = $derived(nameProblem(look.name));
  const badId = $derived(idProblem(store.looks, store.selected));
  const anyModified = $derived(PARAMS.some((p) => p.place === "panel" && look.values[p.key] !== p.default));
  const currentPanel = $derived(panels.find((p) => p.effect.name === activeTab) ?? panels[0]);

  function modifiedCount(params: readonly SchemaParam[]): number {
    let n = 0;
    for (const p of params) if (look.values[p.key] !== p.default) n++;
    return n;
  }

  // The label of switch `key` while it is on, "" otherwise (or without a switch).
  function mutedBy(key: string): string {
    if (!key || look.values[key] !== 1) return "";
    return PARAM_BY_KEY.get(key)?.label ?? key;
  }

  function onWinKey(e: KeyboardEvent) {
    if (e.key === "Escape" && iconMenuOpen) iconMenuOpen = false;
  }
</script>

<svelte:window onkeydown={onWinKey} />

<aside class="pane p-edit">
  <div class="ed-head">
    <div class="ed-top">
      {#if ICON_PARAM}
        {@const iconName = ICON_PARAM.values[look.values[ICON_PARAM.key]] ?? "custom"}
        <div class="ed-ic-wrap">
          <button
            type="button"
            class="ed-ic-btn"
            aria-label="Choose icon ({iconName})"
            title="Picture Mode icon: {iconName}"
            aria-expanded={iconMenuOpen}
            onclick={() => {
              iconMenuOpen = !iconMenuOpen;
              idOpen = false;
            }}
          >
            <Glyph paths={ICON_GLYPHS[iconName] ?? ICON_GLYPHS.custom} />
          </button>
          {#if iconMenuOpen}
            <div class="ed-ic-pop" role="group" aria-label={ICON_PARAM.label}>
              {#each ICON_PARAM.values as name, i (name)}
                <button
                  type="button"
                  aria-label={name}
                  title={name}
                  aria-pressed={look.values[ICON_PARAM.key] === i}
                  onclick={() => {
                    store.setParam(ICON_PARAM.key, i);
                    iconMenuOpen = false;
                  }}
                >
                  <Glyph paths={ICON_GLYPHS[name] ?? ICON_GLYPHS.custom} />
                </button>
              {/each}
            </div>
          {/if}
        </div>
      {/if}

      <div class="ed-name-wrap">
        <input
          aria-label="Look name"
          bind:value={look.name}
          maxlength={NAME_MAX}
          spellcheck="false"
          placeholder="Look name"
        />
        <span class="cnt" class:over={look.name.length >= NAME_MAX}>{look.name.length}/{NAME_MAX}</span>
      </div>

      <button
        type="button"
        class="ed-act"
        class:on={idOpen || !!badId}
        aria-label="Show look ID ({look.id})"
        title="ID: {look.id}"
        aria-expanded={idOpen}
        onclick={() => {
          idOpen = !idOpen;
          iconMenuOpen = false;
        }}
      >
        <Glyph paths={ID_TAG} />
      </button>

      <button
        type="button"
        class="ed-act"
        disabled={!anyModified}
        aria-label="Reset all adjustments"
        title="Reset all adjustments"
        onclick={() => store.resetLook()}
      >
        <Glyph paths={RESET} />
      </button>
    </div>

    {#if badName}<div class="ed-warn">{badName}</div>{/if}

    {#if idOpen || badId}
      <div class="ed-id-bar">
        <span class="lbl">id</span>
        <code>{look.id}</code>
        <button
          type="button"
          aria-label="Regenerate id from name"
          title="Regenerate id from name"
          onclick={() => store.regenerateId()}
        >
          <Glyph paths={REGEN} />
        </button>
      </div>
      {#if badId}<div class="ed-warn">{badId}</div>{/if}
    {/if}

    {#each OTHER_HEADER_PARAMS as hp (hp.key)}
      <Param param={hp} value={look.values[hp.key]} />
    {/each}
  </div>

  <div class="ed-tabs" role="tablist" aria-label="Adjustment sections">
    {#each panels as panel (panel.effect.name)}
      {@const count = modifiedCount(panel.params)}
      {@const muted = mutedBy(panel.effect.mutedBy)}
      <button
        type="button"
        role="tab"
        aria-selected={currentPanel?.effect.name === panel.effect.name}
        class:is-muted={!!muted}
        onclick={() => (activeTab = panel.effect.name)}
      >
        <span>{panel.effect.title}</span>
        {#if count > 0 && !muted}<i class="tab-dot" aria-hidden="true"></i>{/if}
      </button>
    {/each}
  </div>

  {#if currentPanel}
    {@const count = modifiedCount(currentPanel.params)}
    {@const muted = mutedBy(currentPanel.effect.mutedBy)}
    <div class="ed-panel" class:is-muted={!!muted} role="tabpanel" aria-label={currentPanel.effect.title}>
      {#if muted || count > 0}
        <div class="ed-panel-bar">
          {#if muted}
            <span class="ed-muted-note">Inactive while {muted} is on</span>
          {:else}
            <span class="ed-mod-note">{count} modified</span>
          {/if}
          {#if count > 0}
            <button type="button" class="inst-zero" onclick={() => store.resetEffect(currentPanel.effect.name)}>
              Reset {currentPanel.effect.title.toLowerCase()}
            </button>
          {/if}
        </div>
      {/if}

      {#each currentPanel.items as item (item.kind === "group" ? `g:${item.group.id}` : `p:${item.param.key}`)}
        {#if item.kind === "group"}
          {#if item.group.kind === "tone_curve"}
            <ToneCurve group={item.group} params={item.params} values={look.values} />
          {:else if item.group.kind === "plane2d"}
            <Plane2D group={item.group} params={item.params} values={look.values} />
          {:else if item.group.kind === "matrix3x3"}
            <MixMatrix group={item.group} params={item.params} values={look.values} />
          {:else if item.group.kind === "hue_wheel"}
            <HueWheel group={item.group} params={item.params} values={look.values} {muted} />
          {/if}
        {:else}
          <Param
            param={item.param}
            value={look.values[item.param.key]}
            muted={muted || mutedBy(item.param.mutedBy)}
          />
        {/if}
      {/each}
    </div>
  {/if}

  <p class="ed-calib">
    <strong>Known limits:</strong> this preview only approximates the camera's own rendering, so the
    camera can show a look stronger or weaker; the step sizes are measured on the camera, except
    negative Blacks and positive Whites. At ISO LOW (or Auto ISO below 200) the camera ignores the tone
    sliders; use ISO 200 or above. After a look change, live view shows the Colour mix within 1-2 s
    and keeps the previous Warmth and Tint until a menu exit, a shot or a mode change; stills are
    correct. Sharpness is written to the file
    for the camera but not simulated in this preview.
  </p>
</aside>

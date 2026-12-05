<script lang="ts">
  // 3x3 colour mix matrix driven by a schema `matrix3x3` group: live auto-computed diagonals,
  // horizontal drag-scrubbing on every cell, optional click-to-focus fine slider, camera bound
  // check, and optical B&W filter presets when Monochrome is active.
  import { MAT_ONE, matrixFit, mixMatrix } from "../lib/compile/compile";
  import type { Group, Param as SchemaParam } from "../lib/gen/schema";
  import { BASE_MATRIX } from "../lib/preview/stock";
  import { store } from "../lib/store.svelte";
  import Param from "./Param.svelte";

  let {
    group,
    params,
    values,
  }: {
    group: Group;
    params: SchemaParam[];
    values: Record<string, number>;
  } = $props();

  const CHANNELS = ["R", "G", "B"];
  const BASE_FIXED = BASE_MATRIX.map((v) => Math.round(v * MAT_ONE));
  const GRID = [
    [-1, 0, 1],
    [2, -1, 3],
    [4, 5, -1],
  ];

  const BW_PRESETS: { name: string; swatch: string; vals: number[] }[] = [
    { name: "Neutral", swatch: "#888884", vals: [0, 0, 0, 0, 0, 0] },
    { name: "Yellow", swatch: "#e2c844", vals: [0, -10, 15, -15, 15, 0] },
    { name: "Orange", swatch: "#e4883a", vals: [0, -18, 26, -20, 26, 0] },
    { name: "Red", swatch: "#dc4a42", vals: [0, -24, 36, -24, 36, 0] },
    { name: "Green", swatch: "#4cb45c", vals: [24, -14, 0, 0, 0, 24] },
  ];

  // -1 until the user explicitly clicks a cell to reveal its fine slider.
  let focusedIdx = $state(-1);
  let scrubbingIdx = $state(-1);
  let scrubMoved = false;
  let scrubStartX = 0;
  let scrubStartVal = 0;

  const isMono = $derived(Boolean(group.monoBy && values[group.monoBy] === 1));
  const heading = $derived(isMono && group.monoLabel ? group.monoLabel : group.label || "Colour mix");
  const focusedParam = $derived(focusedIdx >= 0 ? (params[focusedIdx] ?? null) : null);
  const anyModified = $derived(params.some((p) => values[p.key] !== p.default));

  const diagonals = $derived(
    [0, 1, 2].map((r) => {
      const a = params[GRID[r][(r + 1) % 3]];
      const b = params[GRID[r][(r + 2) % 3]];
      return 100 - ((a ? values[a.key] : 0) + (b ? values[b.key] : 0));
    }),
  );

  const fitInfo = $derived.by(() => {
    const l = mixMatrix(values);
    return matrixFit(l, [BASE_FIXED], false).t;
  });

  function cellDown(idx: number, e: PointerEvent) {
    const p = params[idx];
    if (!p) return;
    scrubbingIdx = idx;
    scrubMoved = false;
    scrubStartX = e.clientX;
    scrubStartVal = values[p.key];
    (e.currentTarget as HTMLElement).setPointerCapture(e.pointerId);
    store.beginEdit();
  }

  function cellMove(idx: number, e: PointerEvent) {
    if (scrubbingIdx !== idx) return;
    const p = params[idx];
    if (!p) return;
    const dx = e.clientX - scrubStartX;
    if (Math.abs(dx) > 3) scrubMoved = true;
    store.setParam(p.key, scrubStartVal + Math.round(dx / 3));
  }

  function cellUp(idx: number, e: PointerEvent) {
    if (scrubbingIdx !== idx) return;
    const el = e.currentTarget as HTMLElement;
    if (el.hasPointerCapture(e.pointerId)) el.releasePointerCapture(e.pointerId);
    scrubbingIdx = -1;
    store.commitEdit();
    if (!scrubMoved) focusedIdx = focusedIdx === idx ? -1 : idx;
  }

  function applyPreset(vals: number[]) {
    const patch: Record<string, number> = {};
    params.forEach((p, i) => {
      patch[p.key] = vals[i] ?? 0;
    });
    store.setParams(patch);
  }

  function resetAll() {
    const patch: Record<string, number> = {};
    for (const p of params) patch[p.key] = p.default;
    store.setParams(patch);
  }

  function matchesPreset(vals: number[]): boolean {
    return params.every((p, i) => values[p.key] === (vals[i] ?? 0));
  }
</script>

<div class="inst">
  <div class="inst-head">
    <span>{heading}</span>
    {#if anyModified}
      <button class="inst-zero" type="button" onclick={resetAll}>Zero</button>
    {/if}
  </div>

  {#if isMono}
    <div class="bw-presets" role="group" aria-label="B&W filter presets">
      {#each BW_PRESETS as preset (preset.name)}
        <button type="button" aria-pressed={matchesPreset(preset.vals)} onclick={() => applyPreset(preset.vals)}>
          <i style:background={preset.swatch}></i>{preset.name}
        </button>
      {/each}
    </div>
  {/if}

  <div class="mx-grid" role="grid" aria-label={heading}>
    <div class="mx-corner">out \ in</div>
    {#each CHANNELS as ch, c (ch)}
      <div class="mx-hdr"><i style:background={group.colors[c] ?? "#888"}></i>{ch}</div>
    {/each}

    {#each CHANNELS as ch, r (ch)}
      <div class="mx-hdr"><i style:background={group.colors[r] ?? "#888"}></i>{ch}</div>
      {#each GRID[r] as idx, c (c)}
        {#if idx < 0}
          {@const d = diagonals[r]}
          <div class="mx-diag" class:extreme={d < 40 || d > 160} title="Auto diagonal (row sums to 100%)">
            {d}%
          </div>
        {:else}
          {@const p = params[idx]}
          {@const v = values[p.key]}
          {@const frac = Math.abs(v) / p.max}
          <button
            type="button"
            class="mx-cell"
            class:zero={v === 0}
            class:scrub={scrubbingIdx === idx}
            aria-pressed={focusedIdx === idx}
            title="{p.label}: drag left/right, click for slider, double-click to reset"
            onpointerdown={(e) => cellDown(idx, e)}
            onpointermove={(e) => cellMove(idx, e)}
            onpointerup={(e) => cellUp(idx, e)}
            onpointercancel={(e) => cellUp(idx, e)}
            ondblclick={() => store.resetParam(p.key)}
          >
            <span>{v > 0 ? `+${v}` : v}%</span>
            {#if v !== 0}
              <i
                class="mx-bar"
                style:left={v > 0 ? "50%" : `${(0.5 - frac * 0.5) * 100}%`}
                style:width={`${frac * 50}%`}
              ></i>
            {/if}
          </button>
        {/if}
      {/each}
    {/each}
  </div>

  {#if fitInfo < MAT_ONE}
    <div class="mx-bound">
      Strong mix: camera shrinks off-diagonals to ~{Math.round((Math.max(0, fitInfo) / MAT_ONE) * 100)}%.
    </div>
  {/if}

  {#if focusedParam}
    <div class="mx-focus">
      <Param param={focusedParam} value={values[focusedParam.key]} />
    </div>
  {/if}
</div>

<style>
  .bw-presets { display: flex; flex-wrap: wrap; gap: 4px; margin-bottom: 8px; }
  .bw-presets button {
    display: inline-flex;
    align-items: center;
    gap: 5px;
    height: 22px;
    padding: 0 7px;
    font-size: 11px;
    color: var(--label);
    background: var(--surface);
    border-radius: var(--r);
  }
  .bw-presets button i { width: 6px; height: 6px; border-radius: 50%; flex: none; }
  .bw-presets button:hover { color: var(--text); background: var(--surface-2); }
  .bw-presets button[aria-pressed="true"] { color: var(--text); box-shadow: inset 0 -1.5px 0 var(--accent); background: var(--surface-2); }

  .mx-grid { display: grid; grid-template-columns: 42px repeat(3, minmax(0, 1fr)); gap: 4px; align-items: center; }
  .mx-corner { font-size: 9.5px; color: var(--dim); text-align: center; }
  .mx-hdr { display: flex; align-items: center; justify-content: center; gap: 4px; font-family: var(--num-font); font-size: 11px; color: var(--label); height: 20px; }
  .mx-hdr i { width: 6px; height: 6px; border-radius: 50%; }

  .mx-diag {
    height: 30px;
    display: grid;
    place-items: center;
    font-family: var(--num-font);
    font-size: 11px;
    color: var(--dim);
    border-bottom: 1px dashed var(--line-2);
    font-variant-numeric: tabular-nums;
  }
  .mx-diag.extreme { color: var(--warn); }

  .mx-cell {
    position: relative;
    height: 30px;
    display: grid;
    place-items: center;
    font-family: var(--num-font);
    font-size: 11.5px;
    font-variant-numeric: tabular-nums;
    color: var(--text);
    background: var(--surface);
    border-bottom: 1px solid var(--line-2);
    border-radius: var(--r);
    cursor: ew-resize;
    touch-action: none;
    user-select: none;
    overflow: hidden;
  }
  .mx-cell.zero { color: var(--dim); }
  .mx-cell:hover { background: var(--surface-2); }
  .mx-cell[aria-pressed="true"], .mx-cell.scrub {
    background: var(--accent-soft);
    color: #fff;
  }
  .mx-bar { position: absolute; bottom: 0; height: 2px; background: var(--accent); pointer-events: none; }

  .mx-bound {
    margin-top: 8px;
    font-size: 10.5px;
    color: var(--warn);
  }
  .mx-focus { margin-top: 8px; padding-top: 8px; border-top: 1px solid var(--line); }
</style>

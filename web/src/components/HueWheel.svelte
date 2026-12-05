<script lang="ts">
  // Interactive 6-axis polar hue/saturation wheel driven by a schema `hue_wheel` group:
  // centered polar wheel above a compact 6-colour dot selector and focused Hue/Sat sliders.
  import type { Group, Param as SchemaParam } from "../lib/gen/schema";
  import { type Point, WHEEL_R_MID as R_MID, WHEEL_R_SPAN as R_SPAN, wheelValues, wheelVertex } from "../lib/instruments";
  import { store } from "../lib/store.svelte";
  import Param from "./Param.svelte";

  let {
    group,
    params,
    values,
    muted = "",
  }: {
    group: Group;
    params: SchemaParam[];
    values: Record<string, number>;
    muted?: string; // the label of the switch that makes the wheel inactive, "" while active
  } = $props();

  interface Sector {
    index: number;
    short: string;
    name: string;
    angle: number;
    color: string;
    hueParam: SchemaParam;
    satParam: SchemaParam;
  }

  let svgEl: SVGSVGElement;
  let selected = $state(0);
  let dragging = $state(-1);
  let showAll = $state(false);

  const sectors = $derived.by<Sector[]>(() => {
    const out: Sector[] = [];
    const n = Math.floor(params.length / 2);
    for (let i = 0; i < n; i++) {
      const hueParam = params[i * 2];
      const satParam = params[i * 2 + 1];
      const name = hueParam.label.replace(/\s+hue$/i, "");
      out.push({
        index: i,
        short: name[0]?.toUpperCase() ?? String(i + 1),
        name,
        angle: (i * 360) / n,
        color: group.colors[i] ?? "#4fb3c8",
        hueParam,
        satParam,
      });
    }
    return out;
  });

  const rad = (deg: number) => ((deg - 90) * Math.PI) / 180;
  const xy = (deg: number, r: number): [number, number] => [Math.cos(rad(deg)) * r, Math.sin(rad(deg)) * r];

  const vertices = $derived(
    sectors.map((s) => {
      const h = values[s.hueParam.key] ?? 0;
      const sat = values[s.satParam.key] ?? 0;
      const { x, y } = wheelVertex(s.angle, h, sat, s.satParam.max);
      const [nx, ny] = xy(s.angle, R_MID);
      const [lx, ly] = xy(s.angle, R_MID + R_SPAN + 15);
      return { ...s, h, sat, x, y, nx, ny, lx, ly, mod: h !== 0 || sat !== 0 };
    }),
  );

  const polyPoints = $derived(vertices.map((v) => `${v.x.toFixed(1)},${v.y.toFixed(1)}`).join(" "));
  const neutralRing = $derived(sectors.map((s) => xy(s.angle, R_MID).map((n) => n.toFixed(1)).join(",")).join(" "));
  const outerRing = $derived(sectors.map((s) => xy(s.angle, R_MID + R_SPAN).map((n) => n.toFixed(1)).join(",")).join(" "));
  const innerRing = $derived(sectors.map((s) => xy(s.angle, R_MID - R_SPAN).map((n) => n.toFixed(1)).join(",")).join(" "));
  const activeSector = $derived(vertices[selected] ?? vertices[0]);

  function hueTrack(idx: number): string[] {
    const n = sectors.length;
    if (n < 3) return [];
    return [sectors[(idx + n - 1) % n].color, sectors[idx].color, sectors[(idx + 1) % n].color];
  }

  // The vertex being dragged and its offset from the pointer, so that it moves only by the motion.
  let grab: { dx: number; dy: number } | null = null;

  function svgPoint(e: PointerEvent): Point {
    const rect = svgEl.getBoundingClientRect();
    return { x: ((e.clientX - rect.left) / rect.width) * 216 - 108, y: ((e.clientY - rect.top) / rect.height) * 216 - 108 };
  }

  function nodeDown(idx: number, e: PointerEvent) {
    e.stopPropagation();
    selected = idx;
    const v = vertices[idx];
    if (!v) return;
    const p = svgPoint(e);
    grab = { dx: v.x - p.x, dy: v.y - p.y };
    dragging = idx;
    svgEl.setPointerCapture(e.pointerId);
    store.beginEdit();
  }

  function svgMove(e: PointerEvent) {
    const s = sectors[dragging];
    if (!grab || !s || !svgEl.hasPointerCapture(e.pointerId)) return;
    const p = svgPoint(e);
    const { hue, sat } = wheelValues(s.angle, { x: p.x + grab.dx, y: p.y + grab.dy }, s.satParam.max);
    store.setParams({ [s.hueParam.key]: hue, [s.satParam.key]: sat });
  }

  function svgUp(e: PointerEvent) {
    if (dragging < 0) return;
    if (svgEl.hasPointerCapture(e.pointerId)) svgEl.releasePointerCapture(e.pointerId);
    dragging = -1;
    grab = null;
    store.commitEdit();
  }

  function resetSector(idx: number) {
    const s = sectors[idx];
    if (!s) return;
    store.setParams({ [s.hueParam.key]: s.hueParam.default, [s.satParam.key]: s.satParam.default });
  }
</script>

<div class="inst">
  <div class="inst-head">
    <span>{activeSector ? activeSector.name : group.label}</span>
    <button class="inst-zero" type="button" aria-pressed={showAll} onclick={() => (showAll = !showAll)}>
      {showAll ? "Focused" : "All 6"}
    </button>
  </div>

  <svg
    bind:this={svgEl}
    class="hw-svg"
    viewBox="-108 -108 216 216"
    role="application"
    aria-label="Six-axis colour wheel: drag any colour vertex to adjust its hue and saturation"
    onpointermove={svgMove}
    onpointerup={svgUp}
    onpointercancel={svgUp}
  >
    <polygon class="hw-ring outer" points={outerRing} />
    <polygon class="hw-ring mid" points={neutralRing} />
    <polygon class="hw-ring inner" points={innerRing} />

    {#each vertices as v (v.index)}
      {@const [ox, oy] = xy(v.angle, R_MID + R_SPAN)}
      <line x1="0" y1="0" x2={ox.toFixed(1)} y2={oy.toFixed(1)} class="hw-spoke" />
      <text x={v.lx.toFixed(1)} y={(v.ly + 3.5).toFixed(1)} text-anchor="middle" class="hw-lbl" class:on={selected === v.index}>
        {v.short}
      </text>
    {/each}

    <polygon class="hw-shape" points={polyPoints} />

    {#each vertices as v (v.index)}
      {#if v.mod}
        <line x1={v.nx.toFixed(1)} y1={v.ny.toFixed(1)} x2={v.x.toFixed(1)} y2={v.y.toFixed(1)} class="hw-tether" stroke={v.color} />
      {/if}
      <g
        class="hw-node"
        class:on={selected === v.index}
        role="presentation"
        onpointerdown={(e) => nodeDown(v.index, e)}
        ondblclick={(e) => {
          e.stopPropagation();
          resetSector(v.index);
        }}
      >
        <circle cx={v.x.toFixed(1)} cy={v.y.toFixed(1)} r="13" fill="transparent" />
        {#if selected === v.index}
          <circle cx={v.x.toFixed(1)} cy={v.y.toFixed(1)} r="8.5" class="hw-ring-sel" stroke={v.color} />
        {/if}
        <circle cx={v.x.toFixed(1)} cy={v.y.toFixed(1)} r={selected === v.index ? 5.5 : 4.5} fill={v.color} class="hw-dot" />
      </g>
    {/each}
  </svg>

  <div class="hw-dots" role="group" aria-label="Select colour sector">
    {#each vertices as v (v.index)}
      <button
        type="button"
        class="hw-dot-btn"
        class:mod={v.mod}
        aria-label={v.name}
        title="{v.name} (double-click to reset)"
        aria-pressed={selected === v.index}
        onclick={() => (selected = v.index)}
        ondblclick={() => resetSector(v.index)}
      >
        <i style:background={v.color}></i>
        <span>{v.short}</span>
      </button>
    {/each}
  </div>
</div>

{#if showAll}
  <div class="param-list">
    {#each sectors as s (s.index)}
      <Param param={s.hueParam} value={values[s.hueParam.key]} {muted} trackOverride={hueTrack(s.index)} />
      <Param param={s.satParam} value={values[s.satParam.key]} {muted} trackOverride={["#4c4c50", s.color]} />
    {/each}
  </div>
{:else if activeSector}
  <div class="param-list">
    <Param
      param={activeSector.hueParam}
      value={values[activeSector.hueParam.key]}
      {muted}
      trackOverride={hueTrack(activeSector.index)}
    />
    <Param
      param={activeSector.satParam}
      value={values[activeSector.satParam.key]}
      {muted}
      trackOverride={["#4c4c50", activeSector.color]}
    />
  </div>
{/if}

<style>
  .hw-svg { width: 196px; height: 196px; display: block; touch-action: none; user-select: none; margin: 2px auto 6px; }
  .hw-ring { fill: none; stroke: #202026; stroke-width: 1; }
  .hw-ring.mid { stroke: #34343e; stroke-dasharray: 2 2; }
  .hw-spoke { stroke: #1a1a20; stroke-width: 1; }
  .hw-shape { fill: rgba(79, 179, 200, 0.1); stroke: rgba(236, 236, 232, 0.72); stroke-width: 1.3; stroke-linejoin: round; }
  .hw-tether { stroke-width: 1.2; opacity: 0.65; pointer-events: none; }
  .hw-node { cursor: grab; }
  .hw-node:active { cursor: grabbing; }
  .hw-dot { stroke: #0b0b0d; stroke-width: 1.5; }
  .hw-ring-sel { fill: none; stroke-width: 1.3; opacity: 0.85; }
  .hw-lbl { font-family: var(--num-font); font-size: 10px; fill: var(--dim); pointer-events: none; }
  .hw-lbl.on { fill: var(--text); font-weight: 500; }

  .hw-dots { display: grid; grid-template-columns: repeat(6, 1fr); gap: 4px; margin-top: 2px; }
  .hw-dot-btn {
    position: relative;
    height: 28px;
    display: flex;
    align-items: center;
    justify-content: center;
    gap: 5px;
    font-family: var(--num-font);
    font-size: 11px;
    color: var(--dim);
    border-radius: var(--r);
    transition: background 0.1s, color 0.1s;
  }
  .hw-dot-btn i { width: 8px; height: 8px; border-radius: 50%; flex: none; }
  .hw-dot-btn:hover { background: var(--surface); color: var(--text); }
  .hw-dot-btn[aria-pressed="true"] {
    background: var(--surface-2);
    color: #fff;
    box-shadow: inset 0 -1.5px 0 var(--accent);
  }
  .hw-dot-btn.mod::after {
    content: "";
    position: absolute;
    top: 4px;
    right: 4px;
    width: 4px;
    height: 4px;
    border-radius: 50%;
    background: var(--accent);
  }
</style>

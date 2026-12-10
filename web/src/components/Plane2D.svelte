<script lang="ts">
  // 2D reticle pad driven by a schema `plane2d` group (Warmth A-B vs Tint G-M), without duplicate
  // sliders underneath: supports direct drag, arrow keys, and compact inline steppers.
  import type { Group, Param as SchemaParam } from "../lib/gen/schema";
  import { store } from "../lib/store.svelte";

  let {
    group,
    params,
    values,
  }: {
    group: Group;
    params: SchemaParam[];
    values: Record<string, number>;
  } = $props();

  const xParam = $derived(params[0]);
  const yParam = $derived(params[1]);
  const xv = $derived(xParam ? values[xParam.key] : 0);
  const yv = $derived(yParam ? values[yParam.key] : 0);

  const W = 280;
  const H = 148;
  const PAD = 10;

  let svgEl: SVGSVGElement;
  let dragging = $state(false);

  const xNorm = $derived(xParam ? (xv - xParam.min) / (xParam.max - xParam.min) : 0.5);
  const yNorm = $derived(yParam ? (yv - yParam.min) / (yParam.max - yParam.min) : 0.5);
  const cx = $derived(PAD + xNorm * W);
  const cy = $derived(PAD + (1 - yNorm) * H);
  const defX = $derived(xParam ? PAD + ((xParam.default - xParam.min) / (xParam.max - xParam.min)) * W : PAD + W / 2);
  const defY = $derived(yParam ? PAD + (1 - (yParam.default - yParam.min) / (yParam.max - yParam.min)) * H : PAD + H / 2);
  // A grid line at every whole step inside the pad, apart from the default's axis.
  function steps(p: SchemaParam | undefined): number[] {
    if (!p) return [];
    const out = [];
    for (let v = p.min + 1; v < p.max; v++) if (v !== p.default) out.push((v - p.min) / (p.max - p.min));
    return out;
  }
  const grid = $derived(
    steps(xParam).map((f) => `M${PAD + f * W} ${PAD}V${PAD + H}`).join("") +
      steps(yParam).map((f) => `M${PAD} ${PAD + (1 - f) * H}H${PAD + W}`).join(""),
  );
  const modified = $derived((xParam && xv !== xParam.default) || (yParam && yv !== yParam.default));

  const xLo = $derived(xParam?.track[0] ?? "#4a8fd6");
  const xHi = $derived(xParam?.track[1] ?? "#e89b3c");
  const yLo = $derived(yParam?.track[0] ?? "#4db86a");
  const yHi = $derived(yParam?.track[1] ?? "#d65ca8");

  function updateFromEvent(e: PointerEvent) {
    if (!xParam || !yParam) return;
    const r = svgEl.getBoundingClientRect();
    const nx = Math.max(0, Math.min(1, ((e.clientX - r.left) / r.width * (W + PAD * 2) - PAD) / W));
    const ny = Math.max(0, Math.min(1, 1 - ((e.clientY - r.top) / r.height * (H + PAD * 2) - PAD) / H));
    store.setParams({
      [xParam.key]: Math.round(xParam.min + nx * (xParam.max - xParam.min)),
      [yParam.key]: Math.round(yParam.min + ny * (yParam.max - yParam.min)),
    });
  }

  function down(e: PointerEvent) {
    dragging = true;
    (e.currentTarget as HTMLElement).setPointerCapture(e.pointerId);
    store.beginEdit();
    updateFromEvent(e);
  }

  function move(e: PointerEvent) {
    if (!dragging || !(e.currentTarget as HTMLElement).hasPointerCapture(e.pointerId)) return;
    updateFromEvent(e);
  }

  function up(e: PointerEvent) {
    if (!dragging) return;
    const el = e.currentTarget as HTMLElement;
    if (el.hasPointerCapture(e.pointerId)) el.releasePointerCapture(e.pointerId);
    dragging = false;
    store.commitEdit();
  }

  function keydown(e: KeyboardEvent) {
    if (!xParam || !yParam) return;
    if (e.key === "ArrowLeft") store.setParam(xParam.key, xv - 1);
    else if (e.key === "ArrowRight") store.setParam(xParam.key, xv + 1);
    else if (e.key === "ArrowUp") store.setParam(yParam.key, yv + 1);
    else if (e.key === "ArrowDown") store.setParam(yParam.key, yv - 1);
    else if (e.key === "0" || e.key === "Backspace") resetBoth();
    else return;
    e.preventDefault();
  }

  function resetBoth() {
    if (!xParam || !yParam) return;
    store.setParams({ [xParam.key]: xParam.default, [yParam.key]: yParam.default });
  }
</script>

<div class="inst">
  <div class="inst-head">
    <span>{group.label || "WB fine-tune"}</span>
    <span class="p2d-readout">
      {#if xParam}
        <button type="button" class="nudge" aria-label="Decrease {xParam.label}" onclick={() => store.setParam(xParam.key, xv - 1)}>−</button>
        <span class:zero={xv === xParam.default}>{xv >= 0 ? `A${xv}` : `B${-xv}`}</span>
        <button type="button" class="nudge" aria-label="Increase {xParam.label}" onclick={() => store.setParam(xParam.key, xv + 1)}>+</button>
      {/if}
      <span class="sep">·</span>
      {#if yParam}
        <button type="button" class="nudge" aria-label="Decrease {yParam.label}" onclick={() => store.setParam(yParam.key, yv - 1)}>−</button>
        <span class:zero={yv === yParam.default}>{yv >= 0 ? `M${yv}` : `G${-yv}`}</span>
        <button type="button" class="nudge" aria-label="Increase {yParam.label}" onclick={() => store.setParam(yParam.key, yv + 1)}>+</button>
      {/if}
      {#if modified}
        <button type="button" class="inst-zero" onclick={resetBoth}>Zero</button>
      {/if}
    </span>
  </div>
  <div
    class="p2d-pad"
    role="slider"
    tabindex="0"
    aria-label="{group.label || 'WB fine-tune'} pad: drag or use arrow keys for {xParam?.label} and {yParam?.label}"
    aria-valuemin={xParam?.min}
    aria-valuemax={xParam?.max}
    aria-valuenow={xv}
    aria-valuetext="{xv >= 0 ? `A${xv}` : `B${-xv}`}, {yv >= 0 ? `M${yv}` : `G${-yv}`}"
    onpointerdown={down}
    onpointermove={move}
    onpointerup={up}
    onpointercancel={up}
    onkeydown={keydown}
    ondblclick={resetBoth}
  >
    <svg bind:this={svgEl} class="p2d-svg" viewBox="0 0 {W + PAD * 2} {H + PAD * 2}" aria-hidden="true">
      <defs>
        <linearGradient id="p2d-x-{group.id}" x1="0" y1="0" x2="1" y2="0">
          <stop offset="0%" stop-color={xLo} stop-opacity="0.22" />
          <stop offset="50%" stop-color="#0e0e11" stop-opacity="0" />
          <stop offset="100%" stop-color={xHi} stop-opacity="0.22" />
        </linearGradient>
        <linearGradient id="p2d-y-{group.id}" x1="0" y1="0" x2="0" y2="1">
          <stop offset="0%" stop-color={yHi} stop-opacity="0.2" />
          <stop offset="50%" stop-color="#0e0e11" stop-opacity="0" />
          <stop offset="100%" stop-color={yLo} stop-opacity="0.2" />
        </linearGradient>
      </defs>
      <rect x={PAD} y={PAD} width={W} height={H} fill="#0e0e11" stroke="#222228" stroke-width="1" />
      <rect x={PAD} y={PAD} width={W} height={H} fill="url(#p2d-x-{group.id})" />
      <rect x={PAD} y={PAD} width={W} height={H} fill="url(#p2d-y-{group.id})" />
      <path
        class="p2d-grid"
        d={grid}
      />
      <path class="p2d-axis" d="M{defX} {PAD}V{PAD + H}M{PAD} {defY}H{PAD + W}" />
      <text x={PAD + 6} y={defY - 4} class="p2d-lbl" fill={xLo}>B</text>
      <text x={PAD + W - 6} y={defY - 4} text-anchor="end" class="p2d-lbl" fill={xHi}>A</text>
      <text x={defX + 5} y={PAD + 11} class="p2d-lbl" fill={yHi}>M</text>
      <text x={defX + 5} y={PAD + H - 4} class="p2d-lbl" fill={yLo}>G</text>
      {#if modified}
        <line x1={defX} y1={defY} x2={cx} y2={cy} class="p2d-tether" />
      {/if}
      <circle cx={cx} cy={cy} r="9" class="p2d-halo" />
      <circle cx={cx} cy={cy} r="4" class="p2d-dot" class:mod={modified} />
    </svg>
  </div>
</div>

<style>
  .p2d-pad { touch-action: none; user-select: none; cursor: crosshair; }
  .p2d-readout { display: inline-flex; align-items: center; gap: 3px; font-family: var(--num-font); font-size: 11px; color: var(--text); }
  .p2d-readout .zero { color: var(--dim); }
  .p2d-readout .sep { color: var(--dim); margin: 0 2px; }
  .p2d-readout .nudge {
    width: 17px;
    height: 17px;
    display: grid;
    place-items: center;
    color: var(--dim);
    border-radius: var(--r);
  }
  .p2d-readout .nudge:hover { color: var(--text); background: var(--surface-2); }
  .p2d-svg { display: block; width: 100%; height: auto; touch-action: none; user-select: none; cursor: crosshair; }
  .p2d-grid { stroke: rgba(255, 255, 255, 0.055); stroke-width: 1; }
  .p2d-axis { stroke: rgba(255, 255, 255, 0.18); stroke-width: 1; }
  .p2d-lbl { font-family: var(--num-font); font-size: 9.5px; opacity: 0.85; pointer-events: none; }
  .p2d-tether { stroke: rgba(255, 255, 255, 0.4); stroke-width: 1; stroke-dasharray: 2 2; pointer-events: none; }
  .p2d-halo { fill: none; stroke: rgba(79, 179, 200, 0.45); stroke-width: 1; pointer-events: none; }
  .p2d-dot { fill: #ecece8; stroke: #0b0b0d; stroke-width: 1.5; pointer-events: none; }
  .p2d-dot.mod { fill: #4fb3c8; }
</style>

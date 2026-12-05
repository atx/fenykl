<script lang="ts">
  // Interactive 5-knot tone curve matching the camera's toneMap() spline, layered over a live
  // luminance/RGB histogram of the current preview image.
  import { toneMap } from "../lib/compile/compile";
  import { type Point, TONE_TOP, toneKnot, toneValue } from "../lib/instruments";
  import type { Group, Param as SchemaParam } from "../lib/gen/schema";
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

  const W = 280;
  const H = 176;
  const PAD = 8;

  let svgEl: SVGSVGElement;
  let hoveredKey = $state<string | null>(null);
  let draggingKey = $state<string | null>(null);

  const byKey = $derived(new Map(params.map((p) => [p.key, p])));
  const [kBlacks, kShadows, kMidtones, kHighlights, kWhites, kContrast] = $derived(group.params);

  const map = $derived(toneMap(values));
  const curvePath = $derived(
    map
      .map((y, j) => `${j ? "L" : "M"}${(PAD + (4 * j * W) / TONE_TOP).toFixed(1)} ${(PAD + H - (y * H) / TONE_TOP).toFixed(1)}`)
      .join(""),
  );
  const fillPath = $derived(`${curvePath} L${(PAD + W).toFixed(1)} ${(PAD + H).toFixed(1)} L${PAD} ${(PAD + H).toFixed(1)} Z`);

  const LABELS = ["Blacks", "Shadows", "Midtones", "Highlights", "Whites"];
  const toSvg = (p: Point): Point => ({ x: PAD + (p.x / TONE_TOP) * W, y: PAD + H - (p.y / TONE_TOP) * H });
  const toLevels = (p: Point): Point => ({ x: ((p.x - PAD) / W) * TONE_TOP, y: ((PAD + H - p.y) / H) * TONE_TOP });

  const contrast = $derived(values[kContrast] ?? 0);
  const knots = $derived(
    [kBlacks, kShadows, kMidtones, kHighlights, kWhites].map((key, k) => {
      const value = values[key] ?? 0;
      return { key, index: k, label: LABELS[k], value, ...toSvg(toneKnot(k, value, contrast)) };
    }),
  );

  function histPath(bins: Float32Array, closed: boolean): string {
    const n = bins.length;
    if (!n) return "";
    let d = "";
    for (let i = 0; i < n; i++) {
      const x = PAD + (i / (n - 1)) * W;
      const y = PAD + H - bins[i] * H * 0.88;
      d += `${i ? "L" : "M"}${x.toFixed(1)} ${y.toFixed(1)}`;
    }
    return closed ? `${d} L${(PAD + W).toFixed(1)} ${(PAD + H).toFixed(1)} L${PAD} ${(PAD + H).toFixed(1)} Z` : d;
  }

  const hist = $derived(store.histogram);
  const activeKey = $derived(draggingKey ?? hoveredKey);
  const activeParam = $derived(activeKey ? byKey.get(activeKey) ?? null : null);

  // The knot being dragged and its offset from the pointer, so that it moves only by the motion.
  let grab: { index: number; dx: number; dy: number } | null = null;

  function svgPoint(e: PointerEvent): Point {
    const r = svgEl.getBoundingClientRect();
    return {
      x: ((e.clientX - r.left) / r.width) * (W + PAD * 2),
      y: ((e.clientY - r.top) / r.height) * (H + PAD * 2),
    };
  }

  // Grabs the nearest knot (by x when none is close) where it is: a click changes nothing.
  function onSvgDown(e: PointerEvent) {
    const p = svgPoint(e);
    let best = knots[0];
    let bestDist = Infinity;
    for (const k of knots) {
      const d = Math.hypot(k.x - p.x, k.y - p.y);
      if (d < bestDist) {
        bestDist = d;
        best = k;
      }
    }
    if (bestDist > 38) {
      for (const k of knots) {
        const dx = Math.abs(k.x - p.x);
        if (dx < bestDist) {
          bestDist = dx;
          best = k;
        }
      }
    }
    grab = { index: best.index, dx: best.x - p.x, dy: best.y - p.y };
    draggingKey = best.key;
    svgEl.setPointerCapture(e.pointerId);
    store.beginEdit();
  }

  function onSvgMove(e: PointerEvent) {
    if (!grab || !draggingKey || !svgEl.hasPointerCapture(e.pointerId)) return;
    const p = svgPoint(e);
    store.setParam(draggingKey, toneValue(grab.index, toLevels({ x: p.x + grab.dx, y: p.y + grab.dy }), contrast));
  }

  function onSvgUp(e: PointerEvent) {
    if (!draggingKey) return;
    if (svgEl.hasPointerCapture(e.pointerId)) svgEl.releasePointerCapture(e.pointerId);
    draggingKey = null;
    grab = null;
    store.commitEdit();
  }
</script>

<div class="inst">
  <div class="tc-wrap">
    <svg
      bind:this={svgEl}
      class="tc-svg"
      viewBox="0 0 {W + PAD * 2} {H + PAD * 2}"
      role="application"
      aria-label="Interactive tone curve: drag points vertically to adjust blacks, shadows, midtones, highlights and whites"
      onpointerdown={onSvgDown}
      onpointermove={onSvgMove}
      onpointerup={onSvgUp}
      onpointercancel={onSvgUp}
    >
      <rect x={PAD} y={PAD} width={W} height={H} class="tc-bg" />
      <path
        class="tc-grid"
        d="M{PAD + W / 4} {PAD}V{PAD + H}M{PAD + W / 2} {PAD}V{PAD + H}M{PAD + (3 * W) / 4} {PAD}V{PAD + H}M{PAD} {PAD + H / 4}H{PAD + W}M{PAD} {PAD + H / 2}H{PAD + W}M{PAD} {PAD + (3 * H) / 4}H{PAD + W}"
      />
      {#if hist}
        <path class="tc-hist-l" d={histPath(hist.luma, true)} />
        <path class="tc-hist-r" d={histPath(hist.r, false)} />
        <path class="tc-hist-g" d={histPath(hist.g, false)} />
        <path class="tc-hist-b" d={histPath(hist.b, false)} />
      {/if}
      <path class="tc-ident" d="M{PAD} {PAD + H}L{PAD + W} {PAD}" />
      <path class="tc-fill" d={fillPath} />
      <path class="tc-line" d={curvePath} />
      {#each knots as k (k.key)}
        {@const isActive = activeKey === k.key}
        {@const isMod = k.value !== 0}
        <g
          class="tc-knot"
          class:active={isActive}
          class:mod={isMod}
          role="presentation"
          onpointerenter={() => (hoveredKey = k.key)}
          onpointerleave={() => (hoveredKey = null)}
          ondblclick={(e) => {
            e.stopPropagation();
            store.resetParam(k.key);
          }}
        >
          <circle cx={k.x} cy={k.y} r="11" class="tc-hit" />
          {#if isActive}<circle cx={k.x} cy={k.y} r="7.5" class="tc-halo" />{/if}
          <circle cx={k.x} cy={k.y} r={isActive ? 4.5 : 3.5} class="tc-pt" />
        </g>
      {/each}
      {#if hist && hist.clipLow > 0.02}<circle cx={PAD + 5} cy={PAD + H - 5} r="2.5" class="tc-clip" />{/if}
      {#if hist && hist.clipHigh > 0.02}<circle cx={PAD + W - 5} cy={PAD + 5} r="2.5" class="tc-clip" />{/if}
    </svg>
    {#if activeParam}
      <span class="tc-hud">{activeParam.label} {(values[activeParam.key] > 0 ? "+" : "") + values[activeParam.key]}</span>
    {/if}
  </div>
</div>

<div class="param-list">
  {#each params as param (param.key)}
    <Param
      {param}
      value={values[param.key]}
      highlighted={activeKey === param.key}
      onhover={(on) => (hoveredKey = on ? param.key : null)}
    />
  {/each}
</div>

<style>
  .tc-wrap { position: relative; }
  .tc-svg {
    display: block;
    width: 100%;
    height: auto;
    touch-action: none;
    user-select: none;
    cursor: crosshair;
  }
  .tc-bg { fill: #0e0e11; stroke: #222228; stroke-width: 1; }
  .tc-grid { stroke: #19191f; stroke-width: 1; }
  .tc-ident { stroke: #34343c; stroke-width: 1; stroke-dasharray: 3 3; fill: none; }
  .tc-hist-l { fill: rgba(236, 236, 232, 0.075); }
  .tc-hist-r { fill: none; stroke: rgba(224, 82, 72, 0.24); stroke-width: 1; }
  .tc-hist-g { fill: none; stroke: rgba(76, 184, 96, 0.2); stroke-width: 1; }
  .tc-hist-b { fill: none; stroke: rgba(77, 125, 224, 0.24); stroke-width: 1; }
  .tc-fill { fill: rgba(79, 179, 200, 0.05); pointer-events: none; }
  .tc-line { stroke: #4fb3c8; stroke-width: 1.75; fill: none; stroke-linejoin: round; pointer-events: none; }
  .tc-hit { fill: transparent; cursor: ns-resize; }
  .tc-halo { fill: rgba(79, 179, 200, 0.2); pointer-events: none; }
  .tc-pt { fill: #0b0b0d; stroke: #a9a9a3; stroke-width: 1.5; pointer-events: none; transition: r 0.1s, stroke 0.1s; }
  .tc-knot.mod .tc-pt { fill: #4fb3c8; stroke: #0b0b0d; }
  .tc-knot.active .tc-pt { fill: #ffffff; stroke: #4fb3c8; stroke-width: 1.8; }
  .tc-clip { fill: #e2ef6a; pointer-events: none; }
  .tc-hud {
    position: absolute;
    left: 14px;
    top: 12px;
    font-family: var(--num-font);
    font-size: 10.5px;
    color: var(--text);
    background: rgba(11, 11, 13, 0.8);
    padding: 1px 6px;
    border-radius: var(--r);
    pointer-events: none;
  }
</style>

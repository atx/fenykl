<script lang="ts">
  // Schema-driven control for a single parameter: segmented bar for small integer ranges, clean
  // centre-notched slider, toggle, or select.
  import type { Param } from "../lib/gen/schema";
  import { store } from "../lib/store.svelte";

  let {
    param,
    value,
    muted = "",
    highlighted = false,
    trackOverride = null,
    onhover,
  }: {
    param: Param;
    value: number;
    muted?: string; // the label of the switch that makes this control inactive, "" while active
    highlighted?: boolean;
    trackOverride?: readonly string[] | null;
    onhover?: (on: boolean) => void;
  } = $props();

  let editing = $state(false);
  let draft = $state("");
  let numInput = $state<HTMLInputElement | null>(null);

  $effect(() => {
    if (editing && numInput) {
      numInput.focus();
      numInput.select();
    }
  });

  const span = $derived(param.max - param.min);
  const pct = (v: number) => (span ? ((v - param.min) / span) * 100 : 0);
  const from = $derived(Math.min(pct(value), pct(param.default)));
  const to = $derived(Math.max(pct(value), pct(param.default)));
  const defPct = $derived(pct(param.default));
  const modified = $derived(value !== param.default);
  const shown = $derived((value > 0 ? "+" : "") + value + (param.unit === "%" ? "%" : ""));
  const segments = $derived(param.control === "segmented" ? Array.from({ length: span + 1 }, (_, i) => param.min + i) : []);
  const trackStops = $derived(trackOverride ?? param.track);
  const trackBg = $derived(trackStops.length >= 2 ? `linear-gradient(to right, ${trackStops.join(", ")})` : undefined);

  function startEdit() {
    draft = String(value);
    editing = true;
  }

  // Takes a whole number; anything else (an empty field included) keeps the value.
  function commitNum() {
    editing = false;
    const s = draft.trim();
    if (/^[+-]?\d+$/.test(s)) store.setParam(param.key, Number(s));
  }

  function numKey(e: KeyboardEvent) {
    if (e.key === "Enter") {
      e.preventDefault();
      commitNum();
    } else if (e.key === "Escape") {
      e.preventDefault();
      editing = false;
    }
  }
</script>

{#if param.control === "segmented"}
  <div class="seg-param" class:is-muted={!!muted} title={muted ? `Inactive while ${muted} is on` : undefined}>
    <div class="seg-param-head">
      <span class="sl-lbl">
        <span>{param.label}</span>
        {#if modified}
          <button class="sl-dot" type="button" aria-label="Reset {param.label}" title="Reset {param.label}" onclick={() => store.resetParam(param.key)}></button>
        {/if}
      </span>
      <span class="sl-val" class:zero={!modified}>{shown}</span>
    </div>
    <div class="seg-steps" role="group" aria-label={param.label}>
      {#each segments as step (step)}
        <button
          type="button"
          aria-pressed={value === step}
          onclick={() => store.setParam(param.key, step)}
        >{step > 0 ? `+${step}` : step}</button>
      {/each}
    </div>
  </div>
{:else if param.control === "toggle" || param.type === "bool"}
  <div class="tog" class:is-on={value === 1}>
    <span>{param.label}</span>
    <span class="tog-right">
      <span class="tog-state">{value === 1 ? "On" : "Off"}</span>
      <button
        type="button"
        aria-label={param.label}
        aria-pressed={value === 1}
        onclick={() => store.setParam(param.key, value ? 0 : 1)}
      ></button>
    </span>
  </div>
{:else if param.type === "enum"}
  <label class="sel" class:is-muted={!!muted}>
    <span>{param.label}</span>
    <select value={value} onchange={(e) => store.setParam(param.key, Number(e.currentTarget.value))}>
      {#each param.values as name, i (name)}
        <option value={i}>{name}</option>
      {/each}
    </select>
  </label>
{:else}
  <div
    class="sl"
    role="group"
    aria-label={param.label}
    class:is-mod={modified}
    class:is-muted={!!muted}
    class:is-hi={highlighted}
    title={muted ? `Inactive while ${muted} is on` : undefined}
    onpointerenter={() => onhover?.(true)}
    onpointerleave={() => onhover?.(false)}
  >
    <div class="sl-lbl">
      <span>{param.label}</span>
      {#if modified}
        <button
          class="sl-dot"
          type="button"
          aria-label="Reset {param.label}"
          title="Reset {param.label} to {param.default}"
          onclick={() => store.resetParam(param.key)}
        ></button>
      {/if}
    </div>
    <div class="sl-track-wrap">
      <span class="sl-zero-mark" style:left="calc(5px + (100% - 10px) * {defPct / 100})" aria-hidden="true"></span>
      <input
        class="p-range"
        type="range"
        aria-label={param.label}
        min={param.min}
        max={param.max}
        step="1"
        value={value}
        style:--a="{from}%"
        style:--b="{to}%"
        style:--track-bg={trackBg}
        onpointerdown={() => store.beginEdit()}
        onpointerup={() => store.commitEdit()}
        onpointercancel={() => store.commitEdit()}
        onchange={() => store.commitEdit()}
        oninput={(e) => store.setParam(param.key, Number(e.currentTarget.value))}
        ondblclick={() => store.resetParam(param.key)}
      />
    </div>
    {#if editing}
      <input
        bind:this={numInput}
        class="sl-num"
        type="text"
        inputmode="numeric"
        aria-label="{param.label} value"
        bind:value={draft}
        onblur={commitNum}
        onkeydown={numKey}
      />
    {:else}
      <button
        class="sl-val"
        class:zero={!modified}
        type="button"
        title="Click to type a value"
        onclick={startEdit}
      >{shown}</button>
    {/if}
  </div>
{/if}

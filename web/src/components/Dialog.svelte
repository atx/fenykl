<script lang="ts">
  // Modal dialogs: diagnostics report, link replacement prompt, share link (+ raw LKS preview),
  // starter library cards with live preview, and LUT/preset import with live preview.
  import { toneMap } from "../lib/compile/compile";
  import { grade } from "../lib/fit/fit";
  import { PARAMS } from "../lib/gen/schema";
  import { ICON_GLYPHS } from "../lib/icons";
  import { LIBRARY } from "../lib/library";
  import { writeLks } from "../lib/lks/write";
  import { isMonochrome } from "../lib/looks";
  import { store } from "../lib/store.svelte";
  import { blockers } from "../lib/workset";
  import Glyph from "./Glyph.svelte";

  const ICON_VALUES = PARAMS.find((p) => p.key === "icon")?.values ?? [];
  const FITTED = PARAMS.filter((p) => p.place === "panel");
  const NOTES_SHOWN = 30;

  let copied = $state(false);
  let copyTimer: ReturnType<typeof setTimeout> | undefined;

  function close() {
    store.report = null;
    store.closeShare();
    store.closeImport();
    store.libraryOpen = false;
    store.previewLook = null;
    if (store.pending) store.answer(false);
  }

  function keydown(e: KeyboardEvent) {
    if (e.key === "Escape" && store.modal) close();
  }

  function summary(values: Record<string, number>): string[] {
    return FITTED.filter((p) => values[p.key] !== p.default).map((p) => {
      const v = values[p.key];
      if (p.type === "bool") return p.label;
      return `${p.label} ${v > 0 ? "+" : ""}${v}${p.unit === "%" ? "%" : ""}`;
    });
  }

  function sparkPath(values: Record<string, number>): string {
    const map = toneMap(values);
    let d = "";
    for (let k = 0; k <= 16; k++) {
      const x = 1 + (k / 16) * 34;
      const y = 21 - (map[k * 16] / 1024) * 20;
      d += `${k ? "L" : "M"}${x.toFixed(1)} ${y.toFixed(1)}`;
    }
    return d;
  }

  async function copyLink(link: string) {
    if (!navigator.clipboard) return;
    try {
      await navigator.clipboard.writeText(link);
      copied = true;
      clearTimeout(copyTimer);
      copyTimer = setTimeout(() => (copied = false), 1800);
    } catch (e) {
      if (!(e instanceof DOMException)) throw e;
    }
  }

  const shareText = $derived.by(() => {
    if (!store.share) return "";
    const list = store.share.scope === "set" ? store.looks : [store.current];
    if (blockers(list).length) return "";
    return writeLks(list);
  });

  // Automatically preview an imported look once its fit finishes.
  $effect(() => {
    const res = store.importing?.result;
    if (res) store.previewLook = res.look;
  });
</script>

<svelte:window onkeydown={keydown} />

{#if store.report}
  <div class="dlg-bg" role="presentation" onclick={(e) => e.target === e.currentTarget && close()}>
    <div class="dlg" role="dialog" aria-modal="true" aria-labelledby="dlg-title">
      <h2 id="dlg-title">{store.report.title}</h2>
      {#if store.report.lines.length}
        <ul class="diags">
          {#each store.report.lines as line, i (i)}<li>{line}</li>{/each}
        </ul>
      {/if}
      <div class="dlg-act"><button type="button" class="primary" onclick={close}>Close</button></div>
    </div>
  </div>
{:else if store.pending}
  <div class="dlg-bg" role="presentation">
    <div class="dlg" role="dialog" aria-modal="true" aria-labelledby="dlg-title">
      <h2 id="dlg-title">Replace your looks?</h2>
      <p>
        {store.pending.source[0].toUpperCase() + store.pending.source.slice(1)} holds {store.pending.looks.length}
        looks. Opening it replaces your {store.looks.length} look{store.looks.length === 1 ? "" : "s"}; you can
        undo that once.
      </p>
      <div class="dlg-act">
        <button type="button" onclick={() => store.answer(false)}>Keep mine</button>
        <button type="button" class="primary" onclick={() => store.answer(true)}>Replace</button>
      </div>
    </div>
  </div>
{:else if store.share}
  {@const share = store.share}
  <div class="dlg-bg" role="presentation" onclick={(e) => e.target === e.currentTarget && close()}>
    <div class="dlg" role="dialog" aria-modal="true" aria-labelledby="dlg-title">
      <h2 id="dlg-title">Share looks</h2>
      <p>
        The link carries the looks themselves; nothing is uploaded. One look appends to the receiver's set;
        multiple looks ask before replacing.
      </p>
      <div class="dlg-scope" role="group" aria-label="What to share">
        <button type="button" aria-pressed={share.link !== "" && share.scope === "set"} onclick={() => store.makeLink("set")}>
          All {store.looks.length} look{store.looks.length === 1 ? "" : "s"}
        </button>
        <button type="button" aria-pressed={share.link !== "" && share.scope === "look"} onclick={() => store.makeLink("look")}>
          Only “{store.current.name}”
        </button>
      </div>
      {#if share.link}
        <div class="dlg-link-row">
          <input
            class="dlg-link"
            readonly
            value={share.link}
            aria-label="Share link"
            onfocus={(e) => e.currentTarget.select()}
          />
          <button type="button" class="dlg-copy" onclick={() => copyLink(share.link)}>
            {copied ? "Copied" : "Copy"}
          </button>
        </div>
      {/if}
      {#if shareText}
        <details class="dlg-raw">
          <summary>View FENYKL.LKS text</summary>
          <pre>{shareText}</pre>
        </details>
      {/if}
      <div class="dlg-act"><button type="button" class="primary" onclick={close}>Done</button></div>
    </div>
  </div>
{:else if store.libraryOpen}
  <div class="dlg-bg" role="presentation" onclick={(e) => e.target === e.currentTarget && close()}>
    <div class="dlg" role="dialog" aria-modal="true" aria-labelledby="dlg-title">
      <h2 id="dlg-title">Starter Library</h2>
      <p>Choose a preset to add to your Picture Modes, or start from a blank neutral look.</p>
      <div class="lib-blank">
        <Glyph paths={ICON_GLYPHS.custom} />
        <div class="lib-blank-text">
          <span class="lib-card-name">Blank Look</span>
          <span class="lib-card-about">Neutral stock settings with all adjustments at zero.</span>
        </div>
        <button
          type="button"
          class="add"
          disabled={store.full}
          onclick={() => {
            store.libraryOpen = false;
            store.add();
          }}
        >Start blank</button>
      </div>
      <ul class="lib-grid">
        {#each LIBRARY as item, i (item.look.id)}
          <li class="lib-card">
            <div class="lib-card-top">
              <Glyph paths={ICON_GLYPHS[ICON_VALUES[item.look.values.icon]] ?? ICON_GLYPHS.custom} />
              <span class="lib-card-name">{item.look.name}</span>
              <svg width="36" height="22" viewBox="0 0 36 22" aria-hidden="true">
                <line x1="1" y1="21" x2="35" y2="1" stroke="#282830" stroke-width="1" />
                <path
                  d={sparkPath(item.look.values)}
                  fill="none"
                  stroke={isMonochrome(item.look.values) ? "#a9a9a3" : "#4fb3c8"}
                  stroke-width="1.4"
                />
              </svg>
            </div>
            <div class="lib-card-about">{item.about}</div>
            <div class="lib-card-foot">
              <button
                type="button"
                class="add"
                disabled={store.full}
                onclick={() => store.addFromLibrary(i)}
              >Add</button>
            </div>
          </li>
        {/each}
      </ul>
      <div class="dlg-act"><button type="button" class="primary" onclick={close}>Done</button></div>
    </div>
  </div>
{:else if store.importing}
  {@const imp = store.importing}
  <div
    class="dlg-bg"
    style:background={imp.result && store.previewLook ? "rgba(5, 5, 6, 0.35)" : undefined}
    role="presentation"
  >
    <div class="dlg" role="dialog" aria-modal="true" aria-labelledby="dlg-title">
      <h2 id="dlg-title">Import {imp.file}</h2>
      {#if imp.error}
        <ul class="diags"><li>{imp.error}</li></ul>
        <div class="dlg-act"><button type="button" class="primary" onclick={close}>Close</button></div>
      {:else if !imp.result}
        <p>Fitting the look's parameters to the file: {imp.stage}</p>
        <div
          class="fit-bar"
          role="progressbar"
          aria-label="Fit progress"
          aria-valuemin={0}
          aria-valuemax={100}
          aria-valuenow={Math.round(imp.done * 100)}
        >
          <span style:width="{imp.done * 100}%"></span>
        </div>
        <div class="dlg-act"><button type="button" onclick={close}>Cancel</button></div>
      {:else}
        {@const fit = imp.result.fit}
        {@const word = grade(fit.mean)}
        {@const chips = summary(fit.values)}
        <div class="fit-head">
          <strong>“{imp.result.look.name}”</strong>
          <span class="grade-pill {word}">{word} match</span>
          <span class="fit-de">ΔE2000 mean {fit.mean.toFixed(1)} · p95 {fit.p95.toFixed(1)}</span>
        </div>
        {#if chips.length}
          <div class="fit-chips">
            {#each chips as chip (chip)}<span>{chip}</span>{/each}
          </div>
        {:else}
          <p>No parameter helps: the look stays neutral.</p>
        {/if}
        {#if imp.result.notes.length}
          <p>Notes:</p>
          <ul class="diags">
            {#each imp.result.notes.slice(0, NOTES_SHOWN) as note, i (i)}<li>{note}</li>{/each}
            {#if imp.result.notes.length > NOTES_SHOWN}<li>and {imp.result.notes.length - NOTES_SHOWN} more</li>{/if}
          </ul>
        {/if}
        <div class="dlg-act">
          <button
            type="button"
            onclick={() => (store.previewLook = store.previewLook ? null : imp.result!.look)}
          >
            {store.previewLook ? "Hide preview" : "Preview"}
          </button>
          <button type="button" onclick={close}>Discard</button>
          <button type="button" class="primary" disabled={store.full} onclick={() => store.acceptImport()}>
            {store.full ? "All slots used" : "Add to looks"}
          </button>
        </div>
      {/if}
    </div>
  </div>
{/if}

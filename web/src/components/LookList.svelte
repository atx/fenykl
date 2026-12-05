<script lang="ts">
  import { LOOKS_MAX, PARAMS } from "../lib/gen/schema";
  import { ICON_GLYPHS } from "../lib/icons";
  import { DEFAULT_SET_IDS } from "../lib/library";
  import { type Look, isMonochrome } from "../lib/looks";
  import { store } from "../lib/store.svelte";
  import Glyph from "./Glyph.svelte";

  const ICON_VALUES = PARAMS.find((p) => p.key === "icon")?.values ?? [];
  const PANEL_PARAMS = PARAMS.filter((p) => p.place === "panel");

  const PLUS = '<path d="M8 3v10M3 8h10"/>';
  const DEFAULTS = '<path d="M3 3h4v4H3zM9 3h4v4H9zM3 9h4v4H3zM9 9h4v4H9z"/>';
  const COPY = '<rect x="5" y="5" width="8" height="8"/><path d="M3 11V3h8"/>';
  const BIN = '<path d="M3 4.5h10M6.5 4.5V3h3v1.5M4.5 4.5l.7 9h5.6l.7-9"/>';

  let dragFrom = $state(-1);
  let over = $state(-1);

  function drop(i: number) {
    if (dragFrom >= 0 && dragFrom !== i) store.move(dragFrom, i);
    dragFrom = -1;
    over = -1;
  }

  function keydown(e: KeyboardEvent, i: number) {
    if (e.key === "Enter" || e.key === " ") {
      e.preventDefault();
      store.select(i);
      return;
    }
    if (!e.altKey) return;
    const to = e.key === "ArrowUp" ? i - 1 : e.key === "ArrowDown" ? i + 1 : -1;
    if (to < 0 || to >= store.looks.length) return;
    e.preventDefault();
    store.move(i, to);
  }

  function isModified(look: Look): boolean {
    return PANEL_PARAMS.some((p) => look.values[p.key] !== p.default);
  }
</script>

<aside class="pane p-list">
  <div class="pane-head">
    <span>Picture Modes</span>
    <span class="slot-pill">{store.looks.length}/{LOOKS_MAX}</span>
  </div>

  <ul class="looks" role="listbox" aria-label="Looks">
    {#each store.looks as look, i (look)}
      <li
        class="lk"
        class:drag={dragFrom === i}
        class:over={over === i && dragFrom !== i}
        role="option"
        tabindex="0"
        draggable="true"
        aria-selected={i === store.selected}
        title="Drag, or Alt+Up/Down, to reorder"
        onclick={() => store.select(i)}
        onkeydown={(e) => keydown(e, i)}
        ondragstart={() => (dragFrom = i)}
        ondragover={(e) => {
          e.preventDefault();
          over = i;
        }}
        ondrop={(e) => {
          e.preventDefault();
          drop(i);
        }}
        ondragend={() => {
          dragFrom = -1;
          over = -1;
        }}
      >
        <span class="lk-ic">
          <Glyph paths={ICON_GLYPHS[ICON_VALUES[look.values.icon]] ?? ICON_GLYPHS.custom} />
          <sub>{i + 1}</sub>
        </span>

        <span class="lk-name">{look.name}</span>

        {#if store.problems[i].length}
          <span class="lk-bad" title={store.problems[i].join("\n")}>!</span>
        {:else if isModified(look)}
          <span class="lk-dot" class:mono={isMonochrome(look.values)} aria-hidden="true"></span>
        {/if}

        <span class="lk-row-acts">
          <button
            type="button"
            aria-label="Duplicate {look.name}"
            title="Duplicate"
            disabled={store.full}
            onclick={(e) => {
              e.stopPropagation();
              store.duplicate(i);
            }}
          >
            <Glyph paths={COPY} />
          </button>
          <button
            type="button"
            class="del"
            aria-label="Delete {look.name}"
            title="Delete (undoable)"
            disabled={store.looks.length < 2}
            onclick={(e) => {
              e.stopPropagation();
              store.select(i);
              store.remove();
            }}
          >
            <Glyph paths={BIN} />
          </button>
        </span>
      </li>
    {/each}
  </ul>

  {#if store.undo}
    <div class="lk-undo" role="status">
      <span>Restore {store.undo.what ?? "previous looks"}</span>
      <button type="button" onclick={() => store.undoLast()}>Undo</button>
      <button type="button" aria-label="Dismiss undo" title="Dismiss" onclick={() => (store.undo = null)}>×</button>
    </div>
  {/if}

  <div class="lk-bar">
    <button type="button" class="lk-new" disabled={store.full} onclick={() => (store.libraryOpen = true)}>
      <Glyph paths={PLUS} />{store.full ? `${LOOKS_MAX} slots full` : "New look"}
    </button>
    <button
      type="button"
      class="lk-defaults"
      title="Replace your looks with the {DEFAULT_SET_IDS.length} default looks (asks first, undoable)"
      onclick={() => store.loadDefaults()}
    >
      <Glyph paths={DEFAULTS} />Defaults
    </button>
  </div>

  <div class="list-foot">
    <span>FENYKL.LKS</span>
    <span class="build" title="The fenykl commit this page was built from">{__BUILD_COMMIT__}</span>
  </div>
</aside>

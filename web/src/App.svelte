<script lang="ts">
  import Dialog from "./components/Dialog.svelte";
  import Editor from "./components/Editor.svelte";
  import LookList from "./components/LookList.svelte";
  import Preview from "./components/Preview.svelte";
  import Toolbar from "./components/Toolbar.svelte";
  import { type Tab, type ViewMode, store } from "./lib/store.svelte";

  const TABS: { tab: Tab; label: string }[] = [
    { tab: "list", label: "Looks" },
    { tab: "centre", label: "Preview" },
    { tab: "edit", label: "Edit" },
  ];

  let prevViewMode: ViewMode = "split";

  function keydown(e: KeyboardEvent) {
    if (store.modal) return;
    const mod = e.ctrlKey || e.metaKey;
    const key = e.key.toLowerCase();
    if (mod && key === "e") {
      e.preventDefault();
      store.export();
      return;
    }
    const t = e.target instanceof Element ? e.target : null;
    const inText = !!t?.closest("input[type=text], input:not([type]), textarea");
    if (mod && !inText && key === "z") {
      e.preventDefault();
      if (e.shiftKey) store.redoEdit();
      else store.undoEdit();
      return;
    }
    if (mod && !inText && key === "y") {
      e.preventDefault();
      store.redoEdit();
      return;
    }
    if (e.ctrlKey || e.altKey || e.metaKey || t?.closest("input, select, textarea, [role=slider]")) return;
    if (key === "b") {
      if (store.viewMode === "before") {
        store.viewMode = prevViewMode;
      } else {
        prevViewMode = store.viewMode;
        store.viewMode = "before";
      }
    } else if (key === "s") {
      store.viewMode = store.viewMode === "split" ? "after" : "split";
    } else if (e.key === "ArrowUp") store.select(store.selected - 1);
    else if (e.key === "ArrowDown") store.select(store.selected + 1);
    else return;
    e.preventDefault();
  }
</script>

<svelte:window onkeydown={keydown} />

<div class="app" data-tab={store.tab}>
  <Toolbar />
  <div class="tabs" role="tablist" aria-label="Panes">
    {#each TABS as t (t.tab)}
      <button type="button" role="tab" aria-selected={store.tab === t.tab} onclick={() => (store.tab = t.tab)}>{t.label}</button>
    {/each}
  </div>
  <main class="panes">
    <LookList />
    <Preview />
    <Editor />
  </main>
  <Dialog />
  {#if store.notice}<div class="notice" role="status">{store.notice}</div>{/if}
</div>

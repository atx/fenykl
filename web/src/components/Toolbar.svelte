<script lang="ts">
  import { IMPORT_TYPES } from "../lib/import/importer";
  import { store } from "../lib/store.svelte";
  import Glyph from "./Glyph.svelte";

  let picker: HTMLInputElement;
  let importPicker: HTMLInputElement;

  const UNDO = '<path d="M4.5 6.5H10a3.5 3.5 0 1 1 0 7H7M6.5 4L4 6.5 6.5 9"/>';
  const REDO = '<path d="M11.5 6.5H6a3.5 3.5 0 1 0 0 7h3M9.5 4L12 6.5 9.5 9"/>';

  const TOOLS = [
    { label: "Open", glyph: '<path d="M2 4.5h4l1.2 1.5H14v6.5H2z"/>', run: () => picker.click() },
    {
      label: "Import",
      glyph: '<path d="M3 3h10v10H3zM3 6.3h10M3 9.6h10M6.3 3v10M9.6 3v10"/>',
      run: () => importPicker.click(),
    },
    { label: "Library", glyph: '<path d="M3 2.5v11M6 2.5v11M9 3l3.5 10"/>', run: () => (store.libraryOpen = true) },
    {
      label: "Share",
      glyph: '<circle cx="4" cy="8" r="1.6"/><circle cx="12" cy="4" r="1.6"/><circle cx="12" cy="12" r="1.6"/><path d="M5.4 7.2l5.2-2.4M5.4 8.8l5.2 2.4"/>',
      run: () => store.openShare(),
    },
  ];

  function take(input: HTMLInputElement): File | undefined {
    const file = input.files?.[0];
    input.value = "";
    return file;
  }
  const EXPORT_GLYPH = '<path d="M4 2.5h6l2.5 2.5v8.5H4zM6.5 2.5v3h3v-3M8 8v4M6.3 10.3L8 12l1.7-1.7"/>';
</script>

<header class="tb">
  <div class="brand">
    <svg class="logo" viewBox="0 0 24 24" aria-hidden="true">
      <path
        d="M9.4 11.4C9.7 11 10.6 10.9 12 10.9s2.3.1 2.6.5c.5 1.2 1.1 2.3 2.1 3.1 1.5 1.2 2.3 2.6 2.3 4.2 0 2.3-1.9 3.8-4.4 4H9.4C6.9 22.5 5 21 5 18.7c0-1.6.8-3 2.3-4.2 1-.8 1.6-1.9 2.1-3.1Zm1 3C8.7 15.6 7.9 17.1 8 18.9c.1 1.1.7 2.1 1.6 2.6.4.2.8-.2.5-.6-.5-.7-.7-1.4-.8-2.2 0-1.3.5-2.5 1.6-3.6.3-.3-.1-1-.5-.7Zm3.2 0c1.7 1.2 2.5 2.7 2.4 4.5-.1 1.1-.7 2.1-1.6 2.6-.4.2-.8-.2-.5-.6.5-.7.7-1.4.8-2.2 0-1.3-.5-2.5-1.6-3.6-.3-.3.1-1 .5-.7Z"
        fill="var(--text, #ecece8)"
        fill-rule="evenodd"
      />
      <path
        d="M12 9.5V1.8M10.1 3.1 12 4.7l1.9-1.6M10.2 6 12 7.5 13.8 6M9.1 9.5C7.5 8.1 6.4 6.5 6 4.3M7 7.1l-2.7-.3M14.9 9.5c1.6-1.4 2.7-3 3.1-5.2M17 7.1l2.7-.3"
        fill="none"
        stroke="currentColor"
        stroke-width="1.55"
        stroke-linecap="round"
        stroke-linejoin="round"
      />
    </svg>
    <span>fenykl looks</span>
  </div>

  <button
    type="button"
    class="icon-only"
    aria-label="Undo edit"
    title="Undo (Ctrl+Z)"
    disabled={!store.canUndoEdit}
    onclick={() => store.undoEdit()}
  >
    <Glyph paths={UNDO} />
  </button>
  <button
    type="button"
    class="icon-only"
    aria-label="Redo edit"
    title="Redo (Ctrl+Shift+Z)"
    disabled={!store.canRedoEdit}
    onclick={() => store.redoEdit()}
  >
    <Glyph paths={REDO} />
  </button>

  <span class="tb-sep" aria-hidden="true"></span>

  {#each TOOLS as tool (tool.label)}
    <button type="button" aria-label={tool.label} onclick={tool.run}>
      <Glyph paths={tool.glyph} /><span class="t">{tool.label}</span>
    </button>
  {/each}

  <input
    class="picker"
    type="file"
    accept=".lks,.LKS,text/plain"
    bind:this={picker}
    onchange={() => {
      const file = take(picker);
      if (file) void store.openFile(file);
    }}
  />
  <input
    class="picker"
    type="file"
    accept={IMPORT_TYPES.join(",")}
    aria-label="Import a LUT or preset"
    bind:this={importPicker}
    onchange={() => {
      const file = take(importPicker);
      if (file) void store.importFile(file);
    }}
  />

  <button type="button" class="primary" onclick={() => store.export()}>
    <Glyph paths={EXPORT_GLYPH} /><span class="t">Export</span>
  </button>
</header>

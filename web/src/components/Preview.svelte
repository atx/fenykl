<script lang="ts">
  import { onDestroy, onMount } from "svelte";
  import type { LinearImage } from "../lib/raw/bin";
  import { DecodeCancelled, type OrfDecode, decodeOrfInWorker } from "../lib/raw/load";
  import type { OrfInfo } from "../lib/raw/orf";
  import { PreviewRenderer, type ViewTransform, computeViewUv } from "../lib/preview/gl";
  import { computeHistogram } from "../lib/preview/histogram";
  import { decodeJpeg } from "../lib/preview/jpeg";
  import { lookParams } from "../lib/preview/look";
  import { type LoadedSample, SAMPLE_SCENES, loadSample } from "../lib/preview/samples";
  import { orfWb } from "../lib/preview/source";
  import { LINEAR_SOURCE, type LookParams, type StageParams, develop, rawSource, stageParams, stockLook } from "../lib/preview/stages";
  import { type ViewMode, WB_PRESETS, type WbPreset, store } from "../lib/store.svelte";

  let photo: HTMLDivElement;
  let canvas: HTMLCanvasElement;
  let fileInput: HTMLInputElement;
  let renderer: PreviewRenderer | null = null;
  let size = $state({ w: 0, h: 0 });
  let picture = $state.raw<{ image: LinearImage; orf: OrfInfo | null; name: string } | null>(null);
  let sampleLoaded = $state.raw<LoadedSample | null>(null);
  let sampleSeq = 0;
  // Far above a camera .ORF (about 20 MB) or JPEG; a bigger file is not read.
  const PICTURE_BYTES_MAX = 100 << 20;
  let openSeq = 0;
  let decoding: OrfDecode | null = null;
  let dragOver = $state(false);
  let glError = $state("");
  let afterOverride = $state<LookParams | null>(null);

  let dragMode = $state<"none" | "split" | "pan">("none");
  let panStart = { x: 0, y: 0, panX: 0, panY: 0 };

  const activeImage = $derived(picture ? picture.image : (sampleLoaded?.image ?? null));
  const activeOrf = $derived(picture ? picture.orf : (sampleLoaded?.orf ?? null));
  const source = $derived(activeOrf ? rawSource(orfWb(activeOrf, store.wb), activeOrf.colorMatrix) : LINEAR_SOURCE);
  const before = $derived(stageParams(source, stockLook()));
  const after = $derived(stageParams(source, afterOverride ?? lookParams(store.activePreviewLook)));

  const effectiveSplit = $derived(
    store.peekingBefore || store.viewMode === "before" ? 100 : store.viewMode === "after" ? 0 : store.split,
  );
  const showDivider = $derived(!store.peekingBefore && store.viewMode === "split");

  function setSplit(p: number) {
    store.split = Math.max(0, Math.min(100, p));
  }

  function splitAt(e: PointerEvent) {
    const r = photo.getBoundingClientRect();
    setSplit(((e.clientX - r.left) / r.width) * 100);
  }

  function dividerDown(e: PointerEvent) {
    e.stopPropagation();
    dragMode = "split";
    photo.setPointerCapture(e.pointerId);
    splitAt(e);
  }

  function photoDown(e: PointerEvent) {
    if (store.zoom > 1) {
      dragMode = "pan";
      panStart = { x: e.clientX, y: e.clientY, panX: store.panX, panY: store.panY };
      photo.setPointerCapture(e.pointerId);
      return;
    }
    if (store.viewMode === "split") {
      dragMode = "split";
      photo.setPointerCapture(e.pointerId);
      splitAt(e);
    }
  }

  function photoMove(e: PointerEvent) {
    if (dragMode === "none" || !photo.hasPointerCapture(e.pointerId)) return;
    if (dragMode === "split") {
      splitAt(e);
    } else if (dragMode === "pan" && activeImage) {
      const r = photo.getBoundingClientRect();
      const dpr = window.devicePixelRatio || 1;
      const uv = computeViewUv(r.width * dpr, r.height * dpr, activeImage.width, activeImage.height, {
        fit: store.fitMode,
        zoom: store.zoom,
        panX: 0,
        panY: 0,
      });
      const dx = (e.clientX - panStart.x) * dpr * uv.sx;
      const dy = (e.clientY - panStart.y) * dpr * uv.sy;
      store.panX = Math.max(-uv.maxPanX, Math.min(uv.maxPanX, panStart.panX - dx));
      store.panY = Math.max(-uv.maxPanY, Math.min(uv.maxPanY, panStart.panY - dy));
    }
  }

  function photoUp(e: PointerEvent) {
    if (dragMode === "none") return;
    if (photo.hasPointerCapture(e.pointerId)) photo.releasePointerCapture(e.pointerId);
    dragMode = "none";
  }

  function photoDblClick() {
    store.setZoom(store.zoom > 1 ? 1 : 2);
  }

  function dividerKey(e: KeyboardEvent) {
    if (e.key === "ArrowLeft") {
      e.preventDefault();
      setSplit(store.split - 5);
    } else if (e.key === "ArrowRight") {
      e.preventDefault();
      setSplit(store.split + 5);
    }
  }

  // Drops an open in flight: its decode is cancelled and a result already on its way is ignored.
  function cancelOpen() {
    openSeq++;
    decoding?.cancel();
    decoding = null;
  }

  async function open(file: File) {
    cancelOpen();
    const seq = openSeq;
    if (file.size > PICTURE_BYTES_MAX) {
      store.say(`${file.name}: larger than ${PICTURE_BYTES_MAX >> 20} MB, not a camera picture`);
      return;
    }
    store.say(`Decoding ${file.name}…`);
    try {
      if (/\.orf$/i.test(file.name)) {
        const buf = await file.arrayBuffer();
        if (seq !== openSeq) return;
        decoding = decodeOrfInWorker(buf);
        const r = await decoding.result;
        if (seq !== openSeq) return;
        picture = { image: r.image, orf: r.info, name: file.name };
        store.setZoom(1);
        store.say(`Loaded ${file.name}`);
      } else if (file.type === "image/jpeg" || /\.jpe?g$/i.test(file.name)) {
        const image = await decodeJpeg(file);
        if (seq !== openSeq) return;
        picture = { image, orf: null, name: file.name };
        store.setZoom(1);
        store.say(`Loaded ${file.name}`);
      } else {
        store.say(`${file.name}: not an .ORF or JPEG`);
      }
    } catch (err) {
      if (err instanceof DecodeCancelled || seq !== openSeq) return;
      store.say(`${file.name}: ${err instanceof Error ? err.message : String(err)}`);
    }
  }

  function picked() {
    const f = fileInput.files?.[0];
    if (f) void open(f);
    fileInput.value = "";
  }

  function onDragOver(e: DragEvent) {
    e.preventDefault();
    dragOver = true;
  }

  function onDragLeave(e: DragEvent) {
    if (e.currentTarget === e.target) dragOver = false;
  }

  function onDrop(e: DragEvent) {
    e.preventDefault();
    dragOver = false;
    const f = e.dataTransfer?.files[0];
    if (f) void open(f);
  }

  onMount(() => {
    startRenderer();
    canvas.addEventListener("webglcontextlost", (e) => {
      e.preventDefault();
      renderer = null;
      drawn = null;
    });
    canvas.addEventListener("webglcontextrestored", () => {
      startRenderer();
      schedule();
    });
    const ro = new ResizeObserver(() => {
      const r = photo.getBoundingClientRect();
      const dpr = window.devicePixelRatio || 1;
      size = { w: Math.max(1, Math.round(r.width * dpr)), h: Math.max(1, Math.round(r.height * dpr)) };
    });
    ro.observe(photo);
    if (import.meta.env.DEV) {
      (globalThis as Record<string, unknown>).fenyklPreview = {
        get renderer() {
          return renderer;
        },
        open,
        setAfter(p: LookParams | null) {
          afterOverride = p;
        },
        develop,
        params: () => ({ before, after }),
      };
    }
    return () => ro.disconnect();
  });

  $effect(() => {
    const idx = store.sample;
    if (typeof fetch === "undefined") return;
    const seq = ++sampleSeq;
    loadSample(idx)
      .then((loaded) => {
        if (seq === sampleSeq) sampleLoaded = loaded;
      })
      .catch((err) => {
        if (seq === sampleSeq && !picture) store.say(err instanceof Error ? err.message : String(err));
      });
  });

  type Frame = {
    image: LinearImage;
    before: StageParams;
    after: StageParams;
    w: number;
    h: number;
    split: number;
    view: ViewTransform;
  };
  let next: Frame | null = null;
  let drawn: Frame | null = null;
  let frame = 0;

  function startRenderer() {
    try {
      renderer = new PreviewRenderer(canvas);
      glError = "";
    } catch (err) {
      glError = `Preview unavailable: ${err instanceof Error ? err.message : String(err)}`;
      store.say(glError);
    }
  }

  function schedule() {
    if (!frame) frame = requestAnimationFrame(draw);
  }

  function draw() {
    frame = 0;
    const f = next;
    if (!renderer || !f) return;
    const imageChanged = f.image !== drawn?.image;
    const afterChanged = f.after !== drawn?.after;
    if (imageChanged) renderer.setImage(f.image);
    renderer.setParams(f.before, f.after);
    if (canvas.width !== f.w) canvas.width = f.w;
    if (canvas.height !== f.h) canvas.height = f.h;
    renderer.render(f.split, f.view);
    if (imageChanged || afterChanged) store.histogram = computeHistogram(f.image, f.after);
    drawn = f;
  }

  $effect(() => {
    if (!activeImage) return;
    next = {
      image: activeImage,
      before,
      after,
      w: size.w,
      h: size.h,
      split: effectiveSplit / 100,
      view: { fit: store.fitMode, zoom: store.zoom, panX: store.panX, panY: store.panY },
    };
    schedule();
  });

  onDestroy(() => {
    if (frame) cancelAnimationFrame(frame);
    decoding?.cancel();
    renderer?.dispose();
    renderer = null;
  });

  const VIEW_MODES: { id: ViewMode; label: string }[] = [
    { id: "after", label: "After" },
    { id: "split", label: "Split" },
    { id: "before", label: "Before" },
  ];
</script>

<section class="pane p-centre">
  <div class="stage">
    <div
      class="photo"
      class:can-pan={store.zoom > 1}
      class:panning={dragMode === "pan"}
      class:dragging={dragMode !== "none"}
      role="presentation"
      style:--split="{effectiveSplit}%"
      bind:this={photo}
      onpointerdown={photoDown}
      onpointermove={photoMove}
      onpointerup={photoUp}
      onpointercancel={photoUp}
      ondblclick={photoDblClick}
      ondragover={onDragOver}
      ondragleave={onDragLeave}
      ondrop={onDrop}
    >
      <canvas class="layer" bind:this={canvas}></canvas>

      {#if showDivider}
        <div
          class="div"
          role="slider"
          tabindex="0"
          aria-label="Before/after split"
          aria-valuemin="0"
          aria-valuemax="100"
          aria-valuenow={Math.round(store.split)}
          onpointerdown={dividerDown}
          onkeydown={dividerKey}
        ></div>
      {/if}

      {#if effectiveSplit > 8}<span class="tag b">Before</span>{/if}
      {#if effectiveSplit < 92}<span class="tag a">{store.activePreviewLook.name}</span>{/if}
      {#if store.previewLook}
        <span class="tag preview-banner">Previewing “{store.previewLook.name}”</span>
      {/if}

      {#if glError}
        <div class="gl-error" role="alert">{glError}</div>
      {/if}

      {#if dragOver}
        <div class="drop-veil">Drop E-M10 II .ORF or JPEG to preview</div>
      {/if}
    </div>

    <div class="stage-bar">
      <div class="stage-top">
        <div class="seg" role="group" aria-label="Preview mode">
          {#each VIEW_MODES as m (m.id)}
            <button
              type="button"
              aria-pressed={!store.peekingBefore && store.viewMode === m.id}
              onclick={() => (store.viewMode = m.id)}
            >{m.label}</button>
          {/each}
        </div>

        <div class="stage-tools">
          {#if activeOrf}
            <label class="wb-sel" title="RAW white balance">
              <span>WB</span>
              <select
                aria-label="White balance"
                value={store.wb}
                onchange={(e) => (store.wb = e.currentTarget.value as WbPreset)}
              >
                {#each WB_PRESETS as wb (wb)}
                  <option value={wb}>{wb}</option>
                {/each}
              </select>
            </label>
          {/if}
          <button
            type="button"
            class="ctl-btn"
            aria-pressed={store.fitMode === "contain"}
            title="Toggle whole-frame fit vs edge-to-edge fill"
            onclick={() => store.setFitMode(store.fitMode === "contain" ? "cover" : "contain")}
          >Fit</button>
        </div>
      </div>

      <div class="strip" role="group" aria-label="Sample photos">
        {#each SAMPLE_SCENES as scene, i (scene.id)}
          <button
            type="button"
            class="thumb"
            aria-label={scene.name}
            title={scene.camera ? `${scene.name} (${scene.camera} RAW)` : scene.name}
            aria-pressed={!picture && i === store.sample}
            style:background-image="url('{scene.thumb}')"
            onclick={() => {
              cancelOpen();
              picture = null;
              store.sample = i;
              store.setZoom(1);
            }}
          >
            {#if scene.kind === "orf"}<span class="t-raw">RAW</span>{/if}
          </button>
        {/each}
        <button
          type="button"
          class="thumb orf"
          aria-label="Open your own ORF or JPEG"
          title="Load an E-M10 II .ORF RAW or JPEG"
          aria-pressed={!!picture}
          onclick={() => fileInput.click()}
        >+ORF</button>
        <input bind:this={fileInput} type="file" accept=".orf,.ORF,image/jpeg" hidden onchange={picked} />
      </div>
    </div>
  </div>
</section>

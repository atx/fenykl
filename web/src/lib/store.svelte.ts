// Page state: the looks being edited, the selection, dialogs and the preview settings. The looks
// are kept in localStorage (persist.ts); files and share links go through the LKS parser and writer,
// and what they do to the set is decided in workset.ts.
import { DIAGS, FILE_MAX, LOOKS_MAX, PARAMS } from "./gen/schema";
import { type LksResult, parseLks } from "./lks/parse";
import { ShareError, isShareFragment, readShareFragment, shareFragment } from "./lks/share";
import { writeLks } from "./lks/write";
import type { FitResult } from "./fit/fit";
import { IMPORT_BYTES_MAX } from "./import/importer";
import { fitInWorker } from "./import/load";
import { type Look, lookProblems, moveItem, newLook, regenerateId, slugify, uniqueName } from "./looks";
import { LIBRARY, defaultLookSet, withFreshId } from "./library";
import * as persist from "./persist";
import type { FitMode } from "./preview/gl";
import type { Histogram } from "./preview/histogram";
import { blockers, isStarterSet, planLoad } from "./workset";

export type Tab = "list" | "centre" | "edit";
export type ViewMode = "after" | "split" | "before";

export const WB_PRESETS = ["Auto", "Daylight", "Shade", "Cloudy", "Tungsten", "Flash"] as const;
export type WbPreset = (typeof WB_PRESETS)[number];

export const EXPORT_NAME = "FENYKL.LKS";
const NOTICE_MS = 2500;
const HISTORY_MAX = 60;
const DIAG_TEXT = new Map(DIAGS.map((d) => [d.code, d.text]));
const PARAM_BY_KEY = new Map(PARAMS.map((p) => [p.key, p]));

interface EditSnapshot {
  lookId: string;
  values: Record<string, number>;
}

function sameValues(a: Record<string, number>, b: Record<string, number>): boolean {
  for (const p of PARAMS) if (a[p.key] !== b[p.key]) return false;
  return true;
}

function looksCount(n: number): string {
  return `${n} look${n === 1 ? "" : "s"}`;
}

// A list of problems for the user: parser diagnostics or looks that cannot be exported.
export interface Report {
  title: string;
  lines: string[];
}

// A set (from a link, or the default set) waiting for the user's yes before it replaces theirs.
export interface Pending {
  looks: Look[];
  lines: string[]; // the link's diagnostics, shown after loading
  source: string; // "the link"
}

// An import being fitted, or its result waiting for the user's yes.
export interface ImportState {
  file: string;
  stage: string; // the fit stage running
  done: number; // 0..1
  result: { look: Look; fit: FitResult; notes: string[] } | null;
  error: string;
}

export interface ShareState {
  link: string; // "" until made
  scope: "set" | "look";
}

// One line per diagnostic: where, the code and what it means, and the line's text.
export function diagLines(r: LksResult): string[] {
  return r.diags.map((d) => {
    const where = [d.line ? `line ${d.line}` : "file", d.look >= 0 ? `look ${d.look + 1}` : ""].filter(Boolean).join(", ");
    // The parser keeps one character per byte; shown as UTF-8, as an editor would show the file.
    const line = new TextDecoder().decode(Uint8Array.from(d.text, (c) => c.charCodeAt(0)));
    const text = line ? `: ${line}` : "";
    return `${where}: ${d.code} (${DIAG_TEXT.get(d.code) ?? ""})${text}`;
  });
}

class Store {
  looks = $state<Look[]>(defaultLookSet());
  selected = $state(0);
  tab = $state<Tab>("centre"); // phone layout only
  split = $state(50); // before/after divider, % from the left
  viewMode = $state<ViewMode>("split");
  peekingBefore = $state(false);
  fitMode = $state<FitMode>("cover");
  zoom = $state(1);
  panX = $state(0);
  panY = $state(0);
  sample = $state(0);
  wb = $state<WbPreset>("Auto");
  histogram = $state.raw<Histogram | null>(null);
  previewLook = $state<Look | null>(null); // temporary preview (e.g. library hover or import result)
  notice = $state("");
  report = $state<Report | null>(null);
  share = $state<ShareState | null>(null);
  pending = $state<Pending | null>(null);
  importing = $state<ImportState | null>(null);
  libraryOpen = $state(false);
  undo = $state<persist.Saved | null>(null); // the set before the last replace or delete
  #past = $state<EditSnapshot[]>([]);
  #future = $state<EditSnapshot[]>([]);
  #dragBase: EditSnapshot | null = null;
  #noticeTimer: ReturnType<typeof setTimeout> | undefined;
  #shareSeq = 0; // the share dialog opened last; a link made for an older one is dropped
  #linkSeq = 0; // the link loaded last; an older one still inflating is dropped
  #importSeq = 0; // the import dialog opened last; replies of an older fit are dropped
  #cancelImport = () => {};

  current = $derived(this.looks[this.selected]);
  activePreviewLook = $derived(this.previewLook ?? this.current);
  full = $derived(this.looks.length >= LOOKS_MAX);
  canUndoEdit = $derived(this.#past.length > 0);
  canRedoEdit = $derived(this.#future.length > 0);
  problems = $derived(this.looks.map((_, i) => lookProblems(this.looks, i)));
  modal = $derived(
    this.report !== null || this.share !== null || this.pending !== null || this.importing !== null || this.libraryOpen,
  );

  constructor() {
    const saved = persist.load(persist.SET_KEY);
    if (saved?.looks.length && !isStarterSet(saved.looks)) {
      this.looks = saved.looks;
      this.selected = saved.selected;
    }
    const left: string[] = [];
    if (saved?.skipped.length) {
      const names = saved.skipped.map((s) => `“${s.name}” (unknown ${s.key})`).join(", ");
      left.push(`Left out stored looks the camera would skip: ${names}`);
    }
    if (saved?.dropped) left.push(`Kept the first ${LOOKS_MAX} stored looks: ${saved.dropped} more did not fit`);
    if (left.length) this.say(left.join(". "));
    const undo = persist.load(persist.UNDO_KEY);
    this.undo = undo?.looks.length ? undo : null;
    $effect.root(() => {
      $effect(() => persist.save(persist.SET_KEY, { looks: $state.snapshot(this.looks), selected: this.selected }));
      $effect(() => persist.save(persist.UNDO_KEY, $state.snapshot(this.undo)));
    });
  }

  select(i: number) {
    if (i < 0 || i >= this.looks.length) return;
    this.commitEdit();
    this.selected = i;
  }

  add() {
    this.looks.push(newLook(this.looks));
    this.selected = this.looks.length - 1;
  }

  duplicate(i = this.selected) {
    if (i < 0 || i >= this.looks.length) return;
    if (this.full) {
      this.say(`All ${LOOKS_MAX} slots are used: delete a look to duplicate one`);
      return;
    }
    const src = this.looks[i];
    const name = uniqueName(`${src.name} copy`, new Set(this.looks.map((l) => l.name)));
    const dup = withFreshId({ ...src, name, values: { ...src.values } }, this.looks);
    this.looks.splice(i + 1, 0, dup);
    this.selected = i + 1;
    this.say(`Duplicated “${src.name}”`);
  }

  // Begins a continuous interaction (slider, curve knot, pad, wheel) so the whole drag is one undo step.
  beginEdit() {
    if (this.#dragBase) return;
    this.#dragBase = { lookId: this.current.id, values: { ...$state.snapshot(this.current.values) } };
  }

  // Ends a continuous interaction and pushes the pre-drag snapshot if any parameter changed.
  commitEdit() {
    const base = this.#dragBase;
    this.#dragBase = null;
    if (!base) return;
    const look = this.looks.find((l) => l.id === base.lookId);
    if (!look || sameValues(base.values, look.values)) return;
    this.#pushHistory(base);
  }

  #pushHistory(snap: EditSnapshot) {
    this.#past = [...this.#past.slice(-(HISTORY_MAX - 1)), snap];
    this.#future = [];
  }

  // Applies one or more parameter values (clamped to schema bounds), recording undo when not mid-drag.
  setParams(patch: Record<string, number>) {
    const cur = this.current;
    const before = this.#dragBase ? null : { lookId: cur.id, values: { ...$state.snapshot(cur.values) } };
    let changed = false;
    for (const [key, raw] of Object.entries(patch)) {
      const p = PARAM_BY_KEY.get(key);
      if (!p) continue;
      const v = Math.max(p.min, Math.min(p.max, Math.round(raw)));
      if (cur.values[key] !== v) {
        cur.values[key] = v;
        changed = true;
      }
    }
    if (changed && before) this.#pushHistory(before);
  }

  setParam(key: string, value: number) {
    this.setParams({ [key]: value });
  }

  resetParam(key: string) {
    const p = PARAM_BY_KEY.get(key);
    if (p) this.setParam(key, p.default);
  }

  resetEffect(effect: string) {
    const patch: Record<string, number> = {};
    for (const p of PARAMS) if (p.effect === effect && p.place === "panel") patch[p.key] = p.default;
    this.setParams(patch);
  }

  resetLook() {
    const patch: Record<string, number> = {};
    for (const p of PARAMS) if (p.place === "panel") patch[p.key] = p.default;
    this.setParams(patch);
  }

  undoEdit() {
    this.commitEdit();
    while (this.#past.length) {
      const snap = this.#past[this.#past.length - 1];
      this.#past = this.#past.slice(0, -1);
      const idx = this.looks.findIndex((l) => l.id === snap.lookId);
      if (idx < 0) continue;
      const curVals = { ...$state.snapshot(this.looks[idx].values) };
      this.#future = [...this.#future.slice(-(HISTORY_MAX - 1)), { lookId: snap.lookId, values: curVals }];
      this.looks[idx].values = { ...snap.values };
      this.selected = idx;
      return;
    }
  }

  redoEdit() {
    this.commitEdit();
    while (this.#future.length) {
      const snap = this.#future[this.#future.length - 1];
      this.#future = this.#future.slice(0, -1);
      const idx = this.looks.findIndex((l) => l.id === snap.lookId);
      if (idx < 0) continue;
      const curVals = { ...$state.snapshot(this.looks[idx].values) };
      this.#past = [...this.#past.slice(-(HISTORY_MAX - 1)), { lookId: snap.lookId, values: curVals }];
      this.looks[idx].values = { ...snap.values };
      this.selected = idx;
      return;
    }
  }

  clearEditHistory() {
    this.#past = [];
    this.#future = [];
    this.#dragBase = null;
  }

  setZoom(z: number) {
    this.zoom = Math.max(1, Math.min(4, z));
    if (this.zoom === 1) {
      this.panX = 0;
      this.panY = 0;
    }
  }

  setFitMode(mode: FitMode) {
    this.fitMode = mode;
    if (this.zoom === 1) {
      this.panX = 0;
      this.panY = 0;
    }
  }

  move(from: number, to: number) {
    if (to < 0 || to >= this.looks.length) return;
    const r = moveItem(this.looks, from, to, this.selected);
    this.looks = r.items;
    this.selected = r.selected;
  }

  // Replaces the set, keeping the old one for one undo. The edit history goes: its looks are gone,
  // and a new look may reuse one of their ids.
  #replace(looks: Look[], selected: number, what: string) {
    this.undo = { looks: $state.snapshot(this.looks), selected: this.selected, what };
    this.looks = looks;
    this.selected = selected;
    this.clearEditHistory();
  }

  // Replaces the set with the default set (undoable once), after asking unless it is untouched.
  loadDefaults() {
    if (isStarterSet(this.looks)) {
      this.say("These are the default looks");
      return;
    }
    this.pending = { looks: defaultLookSet(), lines: [], source: "the default set" };
  }

  // Deletes the selected look (never the last one); undo brings it back.
  remove() {
    if (this.looks.length < 2) return;
    const name = this.current.name;
    this.#replace(this.looks.filter((_, i) => i !== this.selected), Math.min(this.selected, this.looks.length - 2), `deleted “${name}”`);
  }

  undoLast() {
    if (!this.undo) return;
    this.looks = this.undo.looks;
    this.selected = this.undo.selected;
    this.undo = null;
    this.clearEditHistory();
  }

  // Adds a copy of `look` with a fresh id after the last look and selects it.
  #append(look: Look, from: string) {
    if (this.full) {
      this.report = { title: `All ${LOOKS_MAX} slots are used: delete a look to add “${look.name}”`, lines: [] };
      return;
    }
    this.looks.push(withFreshId(look, this.looks));
    this.selected = this.looks.length - 1;
    this.say(`Added “${look.name}” ${from}`);
  }

  addFromLibrary(i: number) {
    this.libraryOpen = false;
    this.#append(LIBRARY[i].look, "from the library");
  }

  // Fits a look to an imported LUT or preset in a worker; the dialog shows the progress and result.
  async importFile(file: File) {
    this.closeImport();
    const seq = this.#importSeq;
    this.importing = { file: file.name, stage: "reading", done: 0, result: null, error: "" };
    if (file.size > IMPORT_BYTES_MAX) {
      this.importing.error = `The file is larger than ${IMPORT_BYTES_MAX >> 20} MB`;
      return;
    }
    let bytes: ArrayBuffer;
    try {
      bytes = await file.arrayBuffer();
    } catch (err) {
      // The browser could not read the file (moved, deleted or not permitted).
      if (!(err instanceof DOMException)) throw err;
      if (seq === this.#importSeq && this.importing) this.importing.error = `The file could not be read: ${err.message}`;
      return;
    }
    if (seq !== this.#importSeq) return; // closed while reading
    this.#cancelImport = fitInWorker(file.name, bytes, (r) => {
      if (seq !== this.#importSeq || !this.importing) return;
      if (r.kind === "progress") {
        this.importing.stage = r.stage;
        this.importing.done = r.done;
      } else if (r.kind === "error") this.importing.error = r.error;
      else {
        const look = { id: slugify(r.name), name: r.name, values: r.fit.values };
        this.importing.result = { look, fit: r.fit, notes: r.notes };
      }
    });
  }

  // Closes the import dialog, stopping a fit that is still running.
  closeImport() {
    this.#importSeq++;
    this.#cancelImport();
    this.#cancelImport = () => {};
    this.importing = null;
    this.previewLook = null;
  }

  acceptImport() {
    const result = this.importing?.result;
    this.closeImport();
    if (result) this.#append(result.look, "from the import");
  }

  regenerateId() {
    const old = this.current.id;
    const id = regenerateId(this.looks, this.selected);
    this.current.id = id;
    const rekey = (h: EditSnapshot[]) => h.map((snap) => (snap.lookId === old ? { ...snap, lookId: id } : snap));
    this.#past = rekey(this.#past);
    this.#future = rekey(this.#future);
    if (this.#dragBase?.lookId === old) this.#dragBase.lookId = id;
  }

  say(text: string) {
    this.notice = text;
    clearTimeout(this.#noticeTimer);
    this.#noticeTimer = setTimeout(() => (this.notice = ""), NOTICE_MS);
  }

  // Applies a parsed file or link to the set as planLoad decides; diagnostics are shown either way.
  load(r: LksResult, from: "file" | "link", source: string) {
    const lines = diagLines(r);
    const plan = planLoad(this.looks, r, from);
    if (plan.kind === "reject") {
      this.report = { title: `${source} ${plan.why}: nothing loaded`, lines };
      return;
    }
    if (plan.kind === "full") {
      this.report = { title: `All ${LOOKS_MAX} slots are used: delete a look to add the one from ${source}`, lines };
      return;
    }
    if (plan.kind === "append") {
      this.looks = plan.looks;
      this.selected = plan.selected;
      const id = plan.renamed ? ` (its id ${plan.renamed} was taken: now ${plan.looks[plan.selected].id})` : "";
      this.#loaded(`Added “${plan.looks[plan.selected].name}” from ${source}${id}`, lines);
      return;
    }
    const pending = { looks: plan.looks, lines, source };
    if (plan.ask) this.pending = pending;
    else this.#takePending(pending);
  }

  #loaded(what: string, lines: string[]) {
    if (lines.length) this.report = { title: `${what}, with problems`, lines };
    else this.say(what);
  }

  #takePending(p: Pending) {
    this.#replace(p.looks, 0, `the ${looksCount(this.looks.length)} before ${p.source}`);
    this.#loaded(`Loaded ${looksCount(p.looks.length)} from ${p.source}`, p.lines);
  }

  // The user's answer to a pending set.
  answer(replace: boolean) {
    const p = this.pending;
    this.pending = null;
    if (p && replace) this.#takePending(p);
  }

  async openFile(file: File) {
    // The parser rejects a file past FILE_MAX bytes from its first FILE_MAX + 1, so only those are read.
    let bytes: ArrayBuffer;
    try {
      bytes = await file.slice(0, FILE_MAX + 1).arrayBuffer();
    } catch (err) {
      // The browser could not read the file (moved, deleted or not permitted).
      if (!(err instanceof DOMException)) throw err;
      this.report = { title: `${file.name} could not be read`, lines: [err.message] };
      return;
    }
    this.load(parseLks(new Uint8Array(bytes)), "file", file.name);
  }

  // Loads the looks of a share link in the URL fragment. The fragment is cleared once the link
  // decodes, so that a reload keeps the stored set instead of loading the link again.
  async openFragment() {
    const hash = location.hash;
    if (!isShareFragment(hash)) return;
    const seq = ++this.#linkSeq;
    let bytes: Uint8Array;
    try {
      bytes = await readShareFragment(hash);
    } catch (e) {
      if (!(e instanceof ShareError)) throw e;
      if (seq === this.#linkSeq) this.report = { title: "The share link cannot be read", lines: [e.message] };
      return;
    }
    if (seq !== this.#linkSeq) return;
    history.replaceState(null, "", location.pathname + location.search);
    this.load(parseLks(bytes), "link", "the link");
  }

  // Reports what keeps `looks` from being written; true when there is anything.
  #blocked(looks: readonly Look[], what: string): boolean {
    const lines = blockers(looks);
    if (lines.length) this.report = { title: `Fix these before ${what}`, lines };
    return lines.length > 0;
  }

  export() {
    if (this.#blocked(this.looks, "exporting")) return;
    const url = URL.createObjectURL(new Blob([writeLks(this.looks)], { type: "text/plain" }));
    const a = document.createElement("a");
    a.href = url;
    a.download = EXPORT_NAME;
    a.click();
    setTimeout(() => URL.revokeObjectURL(url), 60_000); // some browsers start the save late
    this.say(`${EXPORT_NAME}: copy it to the root of the card`);
  }

  openShare() {
    this.#shareSeq++;
    this.share = { link: "", scope: "set" };
  }

  closeShare() {
    this.#shareSeq++;
    this.share = null;
  }

  // Makes the link for the whole set or the selected look and copies it when the browser lets us.
  async makeLink(scope: ShareState["scope"]) {
    const looks = scope === "set" ? this.looks : [this.current];
    if (this.#blocked(looks, "sharing")) {
      this.closeShare();
      return;
    }
    const seq = this.#shareSeq;
    const link = location.origin + location.pathname + (await shareFragment(writeLks(looks)));
    if (seq !== this.#shareSeq || !this.share) return; // the dialog was closed meanwhile
    this.share = { link, scope };
    if (!navigator.clipboard) return; // not a secure context: the link stays in the field
    try {
      await navigator.clipboard.writeText(link);
      this.say("Link copied");
    } catch (e) {
      if (!(e instanceof DOMException)) throw e; // clipboard refused: the link stays in the field
    }
  }
}

export const store = new Store();

// Web Worker: reads an imported file and fits a look to it off the main thread.
import { type FitProgress, type FitResult, fitLook, shortfalls } from "../fit/fit";
import { readImport } from "./importer";

export interface ImportRequest {
  file: string;
  bytes: ArrayBuffer;
}

export type ImportReply =
  | ({ kind: "progress" } & FitProgress)
  | { kind: "done"; name: string; fit: FitResult; notes: string[]; ms: number }
  | { kind: "error"; error: string };

const post = (r: ImportReply) => (self as unknown as Worker).postMessage(r);

self.onmessage = (e: MessageEvent<ImportRequest>) => {
  const t0 = performance.now();
  try {
    const imported = readImport(e.data.file, new Uint8Array(e.data.bytes));
    const fit = fitLook(imported.transform, (p) => post({ kind: "progress", ...p }));
    post({ kind: "done", name: imported.name, fit, notes: [...shortfalls(fit), ...imported.notes], ms: performance.now() - t0 });
  } catch (err) {
    // Every failure goes back to the page, which shows it.
    post({ kind: "error", error: err instanceof Error ? err.message : String(err) });
  }
};

// Main-thread entry: fits an imported file in a Web Worker (inlined, as the ORF decoder).
import FitWorker from "./worker?worker&inline";
import type { ImportReply, ImportRequest } from "./worker";

// Starts the fit; `onReply` gets the progress and then one final reply. Returns a cancel function.
export function fitInWorker(file: string, bytes: ArrayBuffer, onReply: (r: ImportReply) => void): () => void {
  const worker = new FitWorker();
  worker.onmessage = (e: MessageEvent<ImportReply>) => {
    if (e.data.kind !== "progress") worker.terminate();
    onReply(e.data);
  };
  worker.onerror = (e) => {
    worker.terminate();
    // A worker that fails to load fires a plain Event, without a message.
    onReply({ kind: "error", error: e.message || "the import worker failed to start" });
  };
  const request: ImportRequest = { file, bytes };
  worker.postMessage(request, [bytes]);
  return () => worker.terminate();
}

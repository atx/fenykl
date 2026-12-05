// Main-thread entry: decodes an ORF in a Web Worker. The worker is inlined (a blob: URL), so it
// also starts in sandboxed frames with an opaque origin.
import type { DecodedOrf } from "./decode";
import DecodeWorker from "./worker?worker&inline";
import type { WorkerReply } from "./worker";

export class DecodeCancelled extends Error {}

export interface OrfDecode {
  result: Promise<DecodedOrf & { ms: number }>;
  // Stops the worker; `result` then rejects with DecodeCancelled.
  cancel(): void;
}

export function decodeOrfInWorker(buf: ArrayBuffer): OrfDecode {
  const worker = new DecodeWorker();
  let cancel = () => {};
  const result = new Promise<DecodedOrf & { ms: number }>((resolve, reject) => {
    cancel = () => {
      worker.terminate();
      reject(new DecodeCancelled("decode cancelled"));
    };
    worker.onmessage = (e: MessageEvent<WorkerReply>) => {
      worker.terminate();
      if (e.data.ok) resolve({ ...e.data.result, ms: e.data.ms });
      else reject(new Error(e.data.error));
    };
    worker.onerror = (e) => {
      worker.terminate();
      reject(new Error(e.message));
    };
    worker.postMessage(buf, [buf]);
  });
  return { result, cancel };
}

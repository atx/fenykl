// Web Worker: decodes one ORF off the main thread and hands back the preview image.
import { decodeOrf } from "./decode";

export type WorkerReply = { ok: true; result: ReturnType<typeof decodeOrf>; ms: number } | { ok: false; error: string };

self.onmessage = (e: MessageEvent<ArrayBuffer>) => {
  const t0 = performance.now();
  let reply: WorkerReply;
  try {
    reply = { ok: true, result: decodeOrf(new Uint8Array(e.data)), ms: performance.now() - t0 };
  } catch (err) {
    // Every decode failure goes back to the page, which shows it.
    reply = { ok: false, error: err instanceof Error ? err.message : String(err) };
  }
  const transfer = reply.ok ? [reply.result.image.rgb.buffer] : [];
  (self as unknown as Worker).postMessage(reply, transfer);
};

// Share links: the FENYKL.LKS text, deflated (raw) and base64url-encoded, in the URL fragment
// as #lks=<payload>. Nothing leaves the browser.
import { FILE_MAX } from "../gen/schema";

const PREFIX = "#lks=";
const PACKED_MAX = FILE_MAX + 1024;

// The bytes through `stream`, stopping after `max` bytes (a link can carry a deflate bomb).
async function pipe(bytes: Uint8Array, stream: CompressionStream | DecompressionStream, max = Infinity): Promise<Uint8Array> {
  const reader = new Blob([bytes as BlobPart]).stream().pipeThrough(stream).getReader();
  const chunks: Uint8Array[] = [];
  let n = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    chunks.push(value);
    n += value.length;
    if (n > max) {
      await reader.cancel();
      break;
    }
  }
  const out = new Uint8Array(n);
  let at = 0;
  for (const c of chunks) {
    out.set(c, at);
    at += c.length;
  }
  return out;
}

function toBase64url(bytes: Uint8Array): string {
  let s = "";
  for (const b of bytes) s += String.fromCharCode(b);
  return btoa(s).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

// Throws a DOMException (InvalidCharacterError) for text that is not base64url.
function fromBase64url(text: string): Uint8Array {
  const s = atob(text.replace(/-/g, "+").replace(/_/g, "/"));
  return Uint8Array.from(s, (c) => c.charCodeAt(0));
}

// The fragment that carries `lks` (the text of a looks file).
export async function shareFragment(lks: string): Promise<string> {
  return PREFIX + toBase64url(await pipe(new TextEncoder().encode(lks), new CompressionStream("deflate-raw")));
}

export function isShareFragment(hash: string): boolean {
  return hash.startsWith(PREFIX);
}

export class ShareError extends Error {}

// The looks file bytes a share fragment carries, cut a little after FILE_MAX (the parser rejects
// those as too big). Throws ShareError for a damaged link.
export async function readShareFragment(hash: string): Promise<Uint8Array> {
  let packed: Uint8Array;
  try {
    packed = fromBase64url(hash.slice(PREFIX.length));
  } catch (e) {
    if (e instanceof DOMException) throw new ShareError("the link is damaged (not base64url)");
    throw e;
  }
  // Deflate never makes a file of FILE_MAX bytes much larger; anything bigger is not a looks file.
  if (packed.length > PACKED_MAX) throw new ShareError("the link is too long for a looks file");
  const inflate = new DecompressionStream("deflate-raw");
  try {
    return await pipe(packed, inflate, FILE_MAX);
  } catch (e) {
    if (e instanceof TypeError) throw new ShareError("the link is damaged (does not inflate)");
    throw e;
  }
}

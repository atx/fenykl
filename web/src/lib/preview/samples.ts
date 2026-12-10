// Bundled sample photos (public/samples/): E-M10 II and E-PL3 .ORF RAWs and CC0 1.0 JPEGs, decoded lazily
// into LinearImages so the WebGL preview and histogram work live on first load.
import type { LinearImage } from "../raw/bin";
import { decodeOrfInWorker } from "../raw/load";
import type { OrfInfo } from "../raw/orf";
import { decodeJpeg } from "./jpeg";

export interface SampleScene {
  id: string;
  name: string;
  file: string;
  thumbFile: string;
  kind: "jpeg" | "orf";
  camera: string; // the RAW's camera, "" for a JPEG
  url: string;
  thumb: string;
}

export interface LoadedSample {
  image: LinearImage;
  orf: OrfInfo | null;
}

const BASE = import.meta.env.BASE_URL ?? "./";

function jpegScene(id: string, name: string, file: string): SampleScene {
  return {
    id,
    name,
    file,
    thumbFile: file,
    kind: "jpeg",
    camera: "",
    url: `${BASE}samples/${file}`,
    thumb: `${BASE}samples/thumbs/${file}`,
  };
}

function orfScene(id: string, name: string, file: string, thumbFile: string, camera: string): SampleScene {
  return {
    id,
    name,
    file,
    thumbFile,
    kind: "orf",
    camera,
    url: `${BASE}samples/${file}`,
    thumb: `${BASE}samples/thumbs/${thumbFile}`,
  };
}

export const SAMPLE_SCENES: readonly SampleScene[] = [
  jpegScene("ocean", "Harbour", "ocean.jpg"),
  jpegScene("huts", "Colours", "huts.jpg"),
  jpegScene("taxi", "Vintage Car", "taxi.jpg"),
  jpegScene("valley", "Valley", "valley.jpg"),
  jpegScene("sunrise", "Sunrise", "sunrise.jpg"),
  jpegScene("dusk", "Dusk", "dusk.jpg"),
  jpegScene("paris", "Paris", "paris.jpg"),
  jpegScene("lanterns", "Lanterns", "lanterns.jpg"),
  jpegScene("bridge", "Blue Hour", "bridge.jpg"),
  orfScene("glass", "Glass Cells", "glass.orf", "glass.jpg", "E-M10 II"),
  orfScene("ir-park", "IR Park", "ir-park.orf", "ir-park.jpg", "E-PL3"),
];

const cache = new Map<number, Promise<LoadedSample>>();

// Fetches and decodes a bundled local sample (.ORF in worker or JPEG via approximate inverse),
// cached per sample index.
export function loadSample(index: number): Promise<LoadedSample> {
  const i = Math.max(0, Math.min(SAMPLE_SCENES.length - 1, index));
  const hit = cache.get(i);
  if (hit) return hit;
  const s = SAMPLE_SCENES[i];
  const p = (async (): Promise<LoadedSample> => {
    const res = await fetch(s.url);
    if (!res.ok) throw new Error(`sample ${s.file}: HTTP ${res.status}`);
    if (s.kind === "orf") {
      const r = await decodeOrfInWorker(await res.arrayBuffer()).result;
      return { image: r.image, orf: r.info };
    }
    return { image: await decodeJpeg(await res.blob()), orf: null };
  })().catch((err) => {
    cache.delete(i);
    throw err;
  });
  cache.set(i, p);
  return p;
}

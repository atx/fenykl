// Reads an imported file into what the fitter needs: the transform of the stock rendering it
// stands for, a name for the look and notes on what the file holds that the fit cannot carry.
import { NAME_MAX } from "../gen/schema";
import type { Transform } from "../fit/fit";
import { parseCostyle } from "./costyle";
import { CUBE_BYTES_MAX, applyCube, parseCube } from "./cube";
import { slidersTransform } from "./sliders";
import { PresetError, parseXmp } from "./xmp";

export interface Imported {
  name: string;
  transform: Transform;
  notes: string[];
}

export class ImportError extends Error {}

export const IMPORT_TYPES = [".cube", ".xmp", ".costyle"];
// Checked before the file is read: the largest type's cap (presets are far smaller).
export const IMPORT_BYTES_MAX = CUBE_BYTES_MAX;
const PRESET_BYTES_MAX = 1 << 20;
export const PRESET_NOTE =
  "Preset model: the editor's processing is not published; slider strengths are estimates and the ΔE is measured against this model.";

// A look name from free text: printable ASCII but "@", trimmed, at most NAME_MAX characters.
export function lookName(text: string): string {
  const s = text.replace(/[^\x20-\x3f\x41-\x7e]/g, "").trim().slice(0, NAME_MAX).trim();
  return s || "Imported";
}

function extension(file: string): string {
  const dot = file.lastIndexOf(".");
  return dot < 0 ? "" : file.slice(dot).toLowerCase();
}

function presetText(bytes: Uint8Array): string {
  if (bytes.length > PRESET_BYTES_MAX) throw new PresetError(`a preset larger than ${PRESET_BYTES_MAX >> 20} MB is not one`);
  return new TextDecoder("utf-8", { fatal: true }).decode(bytes);
}

export function readImport(file: string, bytes: Uint8Array): Imported {
  const ext = extension(file);
  const base = file.slice(0, file.length - ext.length);
  if (ext === ".cube") {
    const cube = parseCube(bytes);
    const notes = cube.size3d ? [] : ["1D LUT: per-channel curves only"];
    return { name: lookName(cube.title || base), transform: (rgb) => applyCube(cube, rgb), notes };
  }
  if (ext === ".xmp" || ext === ".costyle") {
    const p = ext === ".xmp" ? parseXmp(presetText(bytes), base) : parseCostyle(presetText(bytes), base);
    return { name: lookName(p.name), transform: slidersTransform(p.sliders), notes: [PRESET_NOTE, ...p.notes] };
  }
  if (ext === ".costylepack") throw new ImportError(`${file}: a style pack is a zip archive: unzip it and import its .costyle files`);
  throw new ImportError(`${file}: not a file type the page imports (${IMPORT_TYPES.join(", ")})`);
}

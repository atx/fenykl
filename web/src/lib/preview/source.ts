// Per-picture inputs of the preview: WB gains of an ORF for the page's WB presets.
import type { OrfInfo } from "../raw/orf";
import type { WbPreset } from "../store.svelte";
import type { Vec3 } from "./stock";

// Colour temperature of each preset, matched to the ORF's per-temperature WB table. Flash has no
// entry of its own there and uses daylight.
const PRESET_KELVIN: Record<Exclude<WbPreset, "Auto">, number> = {
  Daylight: 5300,
  Shade: 7500,
  Cloudy: 6000,
  Tungsten: 3000,
  Flash: 5300,
};

export function orfWb(info: OrfInfo, preset: WbPreset): Vec3 {
  const rb = preset === "Auto" ? info.wb : (info.wbKelvin.get(PRESET_KELVIN[preset]) ?? info.wb);
  return [rb[0], 1, rb[1]];
}

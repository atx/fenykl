// Pointer positions to parameter values for the editor's tone curve and six-axis wheel, and back.
// Each pair is exact inverses at the knots and vertices, so grabbing one without moving it keeps its
// value.
import { TONE_CLIP_STEP, TONE_END_STEP, TONE_MAP_N, TONE_STEP_MINUS, TONE_STEP_PLUS, toneStep } from "./compile/compile";

export const TONE_TOP = 4 * (TONE_MAP_N - 1); // levels
const CLIP_LEVELS = 4 * TONE_CLIP_STEP;
const KNOT_Y = [0, 256, 512, 768, TONE_TOP];
const SLACK = 4; // levels around a curve end before a drag there counts

export interface Point {
  x: number;
  y: number;
}

// Knot `k` (0 blacks, 1 shadows, 2 midtones, 3 highlights, 4 whites) for value `v`, in levels.
export function toneKnot(k: number, v: number, contrast: number): Point {
  const c = toneStep(contrast);
  if (k === 0) return { x: v < 0 ? -v * CLIP_LEVELS : 0, y: v > 0 ? v * TONE_END_STEP : 0 };
  if (k === 4) return { x: v > 0 ? TONE_TOP - v * CLIP_LEVELS : TONE_TOP, y: v < 0 ? TONE_TOP + v * TONE_END_STEP : TONE_TOP };
  return { x: KNOT_Y[k], y: KNOT_Y[k] + toneStep(v) + (k === 1 ? -c : k === 3 ? c : 0) };
}

// The value of knot `k` dragged to `p` (levels), unclamped. An end knot moves up or down its edge
// when dragged along it, and along the end otherwise.
export function toneValue(k: number, p: Point, contrast: number): number {
  const c = toneStep(contrast);
  let v: number;
  if (k === 0) {
    if (p.y > SLACK) v = Math.round(p.y / TONE_END_STEP);
    else if (p.y < -SLACK && p.x <= SLACK) v = Math.round(p.y / CLIP_LEVELS);
    else v = -Math.round(Math.max(0, p.x) / CLIP_LEVELS);
  } else if (k === 4) {
    if (p.y < TONE_TOP - SLACK) v = Math.round((p.y - TONE_TOP) / TONE_END_STEP);
    else if (p.y > TONE_TOP + SLACK && p.x >= TONE_TOP - SLACK) v = Math.round((p.y - TONE_TOP) / CLIP_LEVELS);
    else v = Math.round((TONE_TOP - Math.min(TONE_TOP, p.x)) / CLIP_LEVELS);
  } else {
    const d = p.y - KNOT_Y[k] + (k === 1 ? c : k === 3 ? -c : 0);
    v = Math.round(d / (d > 0 ? TONE_STEP_PLUS : TONE_STEP_MINUS));
  }
  return v + 0; // no -0
}

export const WHEEL_R_MID = 58; // radius of a zero saturation
export const WHEEL_R_SPAN = 28; // radius from zero to full saturation
export const WHEEL_HUE_DEG = 2.6; // degrees per hue step

// The wheel's angle 0 is up, clockwise; y grows down.
function polar(deg: number, r: number): Point {
  const rad = ((deg - 90) * Math.PI) / 180;
  return { x: Math.cos(rad) * r, y: Math.sin(rad) * r };
}

// The vertex of a sector at `angle` with these hue and saturation values.
export function wheelVertex(angle: number, hue: number, sat: number, satMax: number): Point {
  return polar(angle + hue * WHEEL_HUE_DEG, WHEEL_R_MID + (sat / satMax) * WHEEL_R_SPAN);
}

// The hue and saturation of the sector at `angle` dragged to `p`, unclamped.
export function wheelValues(angle: number, p: Point, satMax: number): { hue: number; sat: number } {
  let delta = (Math.atan2(p.y, p.x) * 180) / Math.PI + 90 - angle;
  delta -= 360 * Math.round(delta / 360);
  const r = Math.hypot(p.x, p.y);
  return { hue: Math.round(delta / WHEEL_HUE_DEG) + 0, sat: Math.round(((r - WHEEL_R_MID) / WHEEL_R_SPAN) * satMax) + 0 };
}

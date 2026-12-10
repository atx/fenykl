// The "after" side: a look's parameters through the look compiler, against the placeholder stock
// tables, in the shapes the stage pipeline takes.
import { cbcrTable, mixMatrix, sixaxis, toneCompose, toneMap, wb } from "../compile/compile";
import type { Look } from "../looks";
import type { LookParams } from "./stages";
import { CBCR_STEP0, STOCK_CBCR_TABLE, STOCK_SIX_A1, STOCK_SIX_D0, STOCK_TONE } from "./stock";

const STOCK_TONE_ARRAY = Array.from(STOCK_TONE);

// The user's own WB fine-tune and saturation step are 0 in the preview. The matrix is not shrunk
// by the camera's per-light bound (no per-light products in the preview).
export function lookParams(look: Look): LookParams {
  const v = look.values;
  const six = sixaxis(v, STOCK_SIX_A1, STOCK_SIX_D0);
  return {
    wbFine: wb(v, 0, 0),
    matrix: mixMatrix(v),
    sixA1: six.a1,
    sixD0: six.d0,
    cbcr: cbcrTable(v, STOCK_CBCR_TABLE)[CBCR_STEP0],
    tone: toneCompose(toneMap(v), STOCK_TONE_ARRAY),
  };
}

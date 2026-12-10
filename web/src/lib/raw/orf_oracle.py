"""Writes the ORF decoder's test oracle: raw rows/columns and metadata of a local ORF, decoded by rawpy.

Usage: uv run --no-project --with rawpy python3 web/src/lib/raw/orf_oracle.py PATH.ORF
The output goes to web/src/lib/raw/testdata/oracle.json (gitignored: it is derived from the photo).
rawpy is a local test oracle only; nothing from it ships in the page.
"""

import json
import sys
from pathlib import Path

import rawpy

OUT = Path(__file__).resolve().parent / "testdata/oracle.json"


def main() -> None:
    orf = Path(sys.argv[1]).resolve()
    with rawpy.imread(str(orf)) as r:
        raw = r.raw_image
        h, w = raw.shape
        rows = sorted({0, 1, 2, 3, h // 2, h // 2 + 1, h - 2, h - 1})
        cols = sorted({0, 1, 2, 3, w // 2, w - 1})
        data = {
            "orf": str(orf),
            "width": w,
            "height": h,
            "black": [int(v) for v in r.black_level_per_channel],
            "white": int(r.white_level),
            "wb": [float(v) for v in r.camera_whitebalance],
            "pattern": r.raw_pattern.tolist(),
            "colorDesc": r.color_desc.decode(),
            "rows": {str(y): raw[y].tolist() for y in rows},
            "cols": {str(x): raw[:, x].tolist() for x in cols},
        }
    OUT.write_text(json.dumps(data))
    print(f"wrote {OUT}")


if __name__ == "__main__":
    main()

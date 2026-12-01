"""The main plugin's pixel-art DSP kernels (docs/pixelart.md), written with `fenykl.dsp`.

`gen.generate(outdir)` writes their packed headers at build time (plugin.toml [generate.pixelart]):
- `lv`: the look kernels (Crisp, Arcade-32, Handheld-4), YUYV grid strips in, 4x4-block strips
  and the CPU's statistics rows out;
- `still`: the still pre-decimation (4608x3456 -> 640x480) and the final expansion back.

The integer reference the kernels compute byte for byte and the emulation harness live with the
tests (tests/pixelart_ref.py, tests/pixelart_emu.py, tests/test_pixelart_kernels.py).
"""

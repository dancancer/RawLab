# lutools

Core C++17 RAW/LUT engine (`include/sony2fuji/`). See [color-contract.md](docs/color-contract.md) for rendering math.

- Preserve the linear RAW -> F-Gamut/F-Log2 -> compatible display LUT pipeline; never apply Log-input LUTs directly to display-encoded RGB.
- Apply absolute RAW white balance before demosaic; preserve exposure baselines, highlight handling, active crop, and orientation.
- Keep interactive proxies separate from exact rendering and export.
- Keep `lutools_core` deterministic (color, math, pixel diagnostics); prompt engineering and grading prose belong in upper-layer MCP/agent tools.
- Never claim cross-camera calibration beyond the models actually verified; run real-RAW and CPU/Metal checks when changing RAW/WB/highlights, GPU shaders, or the C ABI, distinguishing skipped optional fixtures.

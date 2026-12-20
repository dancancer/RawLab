# Fujifilm LUT Compatibility

> **Implementation**: Dual-target F-Log/F-Log2/F-Log2C math in [photo_log_math.h](../../../lutools/src/domain/color/photo_log_math.h) and [photo_lut_contract.h](../../../lutools/src/domain/color/photo_lut_contract.h); offline preparation in [lutools/lutprep](../../../lutools/lutprep/__init__.py).

## Scope

Supports Fujifilm GFX ETERNA 55 v1.10 (33³) and GFX100S II v1.00 LUT packs (including technical Log-output transforms) through RawLab's shared PHOTO importer and renderer while preserving the existing F-Log2 display path, RAW development, strength blending, C ABI, and managed library storage.

## Color Contract

- **Supported inputs**: F-Log with F-Gamut, F-Log2 with F-Gamut, and F-Log2C with F-Gamut C.
- **Output primaries**: requires BT.709 output primaries and a non-empty output declaration.
- **Display vs. Log outputs**:
  - Named display outputs retain RawLab's application sRGB interpretation.
  - Explicit `F-Log` / `F-Log2` / `F-Log2C` outputs are scene-referred: decode the declared log curve, then apply RawLab's neutral display rendering in linear BT.709/sRGB.
- **Curve & matrix definitions**: F-Log uses its published curve; F-Log2C reuses the F-Log2 transfer curve with a matrix derived from published F-Gamut C primaries and D65 white.
- **Execution policy**: new input contracts and all Log outputs run on CPU (`Auto` falls back to CPU; `Force` fails explicitly). Existing F-Log2 display GPU paths remain unchanged.
- **`lutprep` handling**: distinguishes native compatibility contracts from canonical F-Log2 display inputs without silently relabeling or rebaking.

## Sources & Boundaries

- [F-Log v1.2](https://dl.fujifilm-x.com/technical-data/F-Log_DataSheet_E_Ver.1.2.pdf)
- [F-Log2C v1.0](https://dl.fujifilm-x.com/technical-data/F-Log2C_DataSheet_E_Ver.1.0.pdf)
- Published LUT overviews distinguish black-zero WDR display outputs from Log-output gamut conversions that preserve the Log pedestal.

This documents compatibility with declared LUT color transforms only, not camera-specific Fujifilm JPEG emulation or sensor calibration.

# Universal LUT Preparation (`lutools.lutprep`)

> **Implementation**: [lutools/lutprep](../../../lutools/lutprep/__main__.py), with tests in [test_lutprep_dcp.py](../../../lutools/tests/test_lutprep_dcp.py) and [test_dcp_compiler.py](../../../lutools/tests/test_dcp_compiler.py).

## Purpose & Architecture

`python3 -m lutools.lutprep` (`spaces`, `inspect`, `prepare`, `compile-dcp`, `attach-contract`, `verify-reference`) is an offline desktop preparation tool that composes documented source color transforms and LUTs into RawLab's canonical `F-Gamut / F-Log2 -> display-sRGB` `.cube` contract, or compiles supported DCP profiles into native `.rlook` assets. Keeping OpenColorIO (`>= 2.4, < 3`) and NumPy (`>= 1.26, < 3`) in an offline preparation step avoids embedding OCIO into native mobile or desktop apps.

- Generic LUTs require a versioned JSON manifest; canonical Fuji-style `.cube` files may pass through byte-for-byte. Untagged files are never silently assigned sRGB or a camera Log curve.
- Alternatively, authored CUBE/VLT files can keep their original table unmodified via `#RawLabColorContract:` under the [native color contract](lut-color-contract-v1.md).

## Color Contract (`version: 1`)

- `input` and `output` each declare `space`, `reference` (`scene` or `display`), and `range` (`full` or `legal10`, where `legal10` maps normalized 10-bit codes `64..940` independently of CUBE `DOMAIN`).
- `interpolation` is `linear` or `tetrahedral` for source evaluation; native `.cube` output uses trilinear interpolation.
- Display inputs receive RawLab's neutral display curve before input encoding; scene outputs receive neutral rendering after output decoding; scene-to-display LUTs receive neither. Display-to-scene contracts are rejected.
- Output is SDR display-sRGB (out-of-gamut values clip). Built-in spaces cover `F-Log2/F-Gamut`, linear `sRGB`/`Rec.2020`, `sRGB`, `Rec.709 gamma 2.4`, `Display P3`, `S-Log3/S-Gamut3(.Cine)`, `ACEScg`/`ACEScc`/`ACEScct`/`ACES2065-1`, `LogC3`/`LogC4`, `C-Log2`/`C-Log3`, `V-Log`, `RED Log3G10`, and custom OCIO configs with an explicit scene-linear-sRGB reference space.
- No white balance, camera matrix, RAW baseline exposure, or image-dependent adjustments are baked into prepared LUTs.

## DCP Boundary

DCP profiles are never flattened into an RGB LUT. `inspect` separates calibration, `LookTable`, `ToneCurve`, `ProfileHueSatMap`, and profile exposure. Supported `.rlook` compilation (see [native-dcp-look.md](native-dcp-look.md) and [dcp-hsm-metal.md](dcp-hsm-metal.md)) reconstructs a D65 white-relative virtual camera input using explicit D65 `ColorMatrix`/`ForwardMatrix` pairs without overriding the target RAW's own sensor calibration or white balance. Local Adobe profile tables remain in ignored directories and are not redistributed.

## Safety & Verification

- Requires Python 3.10+, NumPy `>= 1.26, < 3`, and OpenColorIO `>= 2.4, < 3`; imposes zero C ABI changes.
- Source files are read-only; destinations are never overwritten without `--force`, source/destination aliasing is rejected, and writes are atomic after validation.
- Grid sizes `2..129` (default `65`) are validated against direct composition over deterministic full-domain, gray-axis, and scene-color samples (default tolerance `0.02` unless `--allow-approximation` is set).

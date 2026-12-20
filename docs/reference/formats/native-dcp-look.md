# Native DCP Look Evaluation (`.rlook` v1)

> **Implementation**: [dcp_compiler.cpp](../../../lutools/src/domain/color/dcp_compiler.cpp), [dcp_look.cpp](../../../lutools/src/domain/color/dcp_look.cpp), [dcp_compiler_c.cpp](../../../lutools/src/ffi/dcp_compiler_c.cpp), and [lutools/lutprep/dcp.py](../../../lutools/lutprep/dcp.py); tests in [dcp_look_tests.cpp](../../../lutools/tests/dcp_look_tests.cpp) and [test_native_dcp.py](../../../lutools/tests/test_native_dcp.py).
>
> **Extension**: [DCP Calibration Stages and Metal](dcp-hsm-metal.md) adds `.rlook` v2 (`ProfileHueSatMap`) and native Metal execution while preserving the v1 format contract below.

## Rationale & Architecture

Sampling an arbitrary DCP profile into a uniform 3D `.cube` grid cannot reliably meet sampled error tolerances without massive tables or losing stage separation. Native `.rlook` evaluation instead serializes the exact D65 matrices, exposure multiplier, normalized HSV `LookTable`, and 4097-sample tone curve produced by `python3 -m lutools.lutprep compile-dcp` so native clients evaluate the stages directly in double precision on CPU (or `float32` on Metal for v2) without Python, OCIO, or intermediate F-Log2 round-trips.

## `.rlook` v1 Binary Contract

All integers and IEEE-754 floating-point values are little-endian:

1. 8-byte magic: `RLOOKDCP`.
2. Eight `uint32` fields: `version` (`1`), `flags` (`0`), `table_encoding` (`0`/`1`), `hue_count`, `saturation_count`, `value_count`, `tone_sample_count` (`4097`), and `metadata_bytes`.
3. Row-major 3×3 input matrix and 3×3 output matrix (9 `float64` values each).
4. One `float64` exposure multiplier in `[2^-16, 2^16]`.
5. `LookTable` HSV triples as `float32` in value/hue/saturation order.
6. Exactly `4097` `float64` tone curve samples.
7. UTF-8 JSON provenance/inspection metadata (`<= 65,536` bytes; ignored by rendering).

Validation enforces exact header/version/flags, payload length, finite values, non-negative saturation/value scales, combined cell count `<= 4,000,000`, file size `<= 64 MiB`, and matrix/tone magnitudes within finite `float32` bounds. Malformed or unknown-version files fail explicitly and never fall back to `.cube`. Atomic writes protect against source aliasing.

## Native Interface & Execution Rules

- `DcpLook::loadCached(path)` returns an immutable shared profile keyed by `(path, mtime, size)`.
- `DcpLook::apply(linearSrgb)` evaluates in `double`: input matrix → explicit profile exposure → SDR clamp → HSV interpolation → hue-preserving tone → output matrix → sRGB transfer → pre-encode gamut map (`TargetGamut::sRGB`).
- PHOTO requests reuse `lut_path` (with `.cube` vs `.rlook` dispatch after common linear WB/exposure, followed by strength blend and display adjustments). Strength `0` skips loading.
- For `.rlook` v1 without Metal acceleration (or on Windows/Android), GPU `Auto`/`Off` execute on CPU; `Force` returns a GPU failure status rather than reporting CPU execution as GPU success.

## Verification

Cross-language tests ([test_native_dcp.py](../../../lutools/tests/test_native_dcp.py), [dcp_look_tests.cpp](../../../lutools/tests/dcp_look_tests.cpp)) feed identical `float32` samples through Python and C++ against synthetic redistributable DCP fixtures, verifying hue wrapping, encoded value axes, middle-channel tone preservation, strength/exposure scaling, corruption rejection, and arithmetic parity within `<= 2e-6` display-channel error.

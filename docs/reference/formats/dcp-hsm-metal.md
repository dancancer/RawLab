# DCP Calibration Stages and Metal Execution

> **Implementation**: Compiler and CPU evaluator in [dcp_compiler.cpp](../../../lutools/src/domain/color/dcp_compiler.cpp) and [dcp_look.cpp](../../../lutools/src/domain/color/dcp_look.cpp); shared shader math in [dcp_look_shader.h](../../../lutools/src/backends/gpu/common/dcp_look_shader.h); Metal shader bindings in [metal_dcp_shader.h](../../../lutools/src/backends/gpu/metal/metal_dcp_shader.h); tests in [dcp_look_tests.cpp](../../../lutools/tests/dcp_look_tests.cpp) and [dcp_compiler_tests.cpp](../../../lutools/tests/dcp_compiler_tests.cpp).

## Scope

`.rlook` v2 extends [native DCP look evaluation](native-dcp-look.md) with single/dual-illuminant D65 `ProfileHueSatMap` (HSM) stages and native Metal execution while preserving `.rlook` v1 compatibility, target RAW calibration, PHOTO request v2, and existing CUBE paths. Windows D3D11 and Android GLES retain CPU `Auto` fallback and explicit `Force` failure for native `.rlook` looks.

## Stage Policy

1. **Evaluation order**: input matrix → optional HSM → explicit profile EV → optional `LookTable` → hue-preserving tone → output matrix → sRGB transfer. HSM uses the same HSV interpolation and encoding kernel as `LookTable`.
2. **Illuminant pairing**: a single `Data1` applies to both matrices; with two tables, select the table paired with the explicit D65 illuminant. Triple-illuminant HSM is rejected, and malformed or partially declared tables fail explicitly rather than being skipped.
3. **Tone & auto-black**: `LookTable` may be omitted. `ToneCurve` remains required unless JSON `[x, y]` pairs are supplied explicitly via `compile-dcp --tone-curve path.json` (an external curve cannot override an existing profile curve). HSM/external-tone profiles that request or default to auto-black require `--no-auto-black` (recorded in `.rlook` metadata); no implicit ACR3, identity tone, or black default is synthesized.

## `.rlook` v2 Format

Version 2 extends the 40-byte v1 header (see [native-dcp-look.md](native-dcp-look.md)) with four little-endian `uint32` fields: HSM encoding, hue count, saturation count, and value count:
- All-zero HSM dimensions with encoding `0` denote an absent HSM table; partially zero dimensions are rejected.
- `LookTable` may also be absent in v2.
- Payload order after matrices and profile exposure: HSM triples, `LookTable` triples, tone samples, and UTF-8 JSON metadata. Combined table cells remain bounded at `4,000,000` and total file size at `64 MiB`.
- `DcpLook` exposes an immutable typed stage payload shared by CPU and Metal evaluators (no intermediate RGB CUBE bake).

## Metal Execution

- A dedicated base-and-DCP Metal library uploads immutable matrices, controls, and packed HSM/look/tone buffers once per cached profile pointer identity, leaving the legacy `PhotoParams`/CUBE library unchanged.
- Metal evaluates in `float32` using `MTLMathModeSafe` on macOS 15+ / iOS 18+ so non-finite checks remain valid (earlier OS releases fall back to CPU).
- Non-finite intermediate stage outputs trigger `Auto` CPU fallback or `Force` failure rather than publishing corrupted colors; a render is marked Metal only after command buffer and stage checks succeed.

## Verification

- `dcp_compiler_tests` and `dcp_look_tests` cover non-commuting HSM/look order, profile exposure position, D65/shared `Data1` selection, optional `LookTable`, external-tone/`--no-auto-black` policies, v1 compatibility, and v2 corruption rejection.
- Cross-language parity requires CPU/Python `float32` sample agreement within `<= 2e-6`, and synthetic/real Metal vs CPU photo parity within `<= 2` DN (`lutools/tests/metal_*`). Local Adobe Standard calibration tables remain in ignored local artifacts and are not redistributed.

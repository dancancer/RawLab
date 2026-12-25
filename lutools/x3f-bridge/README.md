# `rawlab-x3f` Bridge Reference

Static Rust C-ABI bridge crate (`lutools/x3f-bridge/`) exposing pinned Sigma Foveon X3F rendering (`normal-v1`) to `lutools`.

- Crate manifest & lockfile: [`Cargo.toml`](Cargo.toml), [`Cargo.lock`](Cargo.lock) (`rust-version = "1.88"`, GPL-3.0-or-later)
- C ABI header: [`rawlab_x3f.h`](rawlab_x3f.h)
- CMake build & cross-target rules: [`lutools/cmake/x3f.cmake`](../cmake/x3f.cmake)
- Rendering semantics: [`lutools/docs/x3f-rendering.md`](../docs/x3f-rendering.md)

## 1. Pinned Upstream & Patched Crates

| Crate | Source / Pin | Purpose |
| :--- | :--- | :--- |
| `x3f-core` | `https://github.com/sagwaco/x3fuse-core` @ `00f9ef206a2d629bca35ceead4b3951833b85d3d` | X3F container, Huffman/Quattro/Merrill/DP1S decoding |
| `x3f-sys` | Overridden via `[patch."https://github.com/sagwaco/x3fuse-core"]` -> `vendor/x3f-sys` | Native C/C++ Merrill/Quattro SPP bindings + deterministic parallel patch |

## 2. C ABI (`rawlab_x3f.h`)

| Symbol | Contract |
| :--- | :--- |
| `rawlab_x3f_create()` / `rawlab_x3f_free()` | Allocates/frees handle; `pixels` and `rawlab_x3f_error()` string stay handle-owned until the next decode or free |
| `rawlab_x3f_set_max_threads(uint32_t max_threads)` | Configures `bounded_rayon_pool` budget (default `clamp(threads, 1, 8)`, or `SONY2FUJI_MAX_THREADS` up to `64`) |
| `rawlab_x3f_cancel_create()` / `rawlab_x3f_cancel()` / `rawlab_x3f_cancel_free()` | Atomic cooperative cancellation token shared across decode threads |
| `rawlab_x3f_decode(handle, path, pipeline, orientation, cancel, output)` | `pipeline`: `0` = Classic scene-linear calibrated, `1` = native Quattro AsShot (with CAMF sRGB fallback), `2` = Merrill SPP (incl. `SD1`, with native/CAMF fallback). Returns `0` OK, `1` invalid args, `3` decode error, `4` cancelled (`output.pixels == NULL`) |
| `rawlab_x3f_error(handle)` | Failure reason; after a success empty, or which white balance replaced a Merrill/Quattro setting that has no calibration in the file |

`rawlab_x3f_image::encoding` is strictly disambiguated:
- `1`: display-encoded sRGB (`f32`)
- `2`: extended-linear sRGB (`f32`, `[0, 16]` with C¹-smooth highlight headroom via `highlight_extend.rs`)

## 3. Bundled Calibration Profiles & Integrity Hashes

| Profile File | Pipeline | Expected SHA-256 |
| :--- | :--- | :--- |
| [`profiles/dp1s-v1.json`](profiles/dp1s-v1.json) | `0` (Classic) | `58e8a18434fb62173948df987f9c6d164604fb73fb2156a9e10b5aa6c3341fbb` |

## 4. Build, Packaging & Tests

- CMake integrates via `-DSONY2FUJI_ENABLE_X3F=ON` (default `ON` on macOS, `OFF` elsewhere). Cross builds must pass `-DRAWLAB_X3F_RUST_TARGET=<triple>` (e.g., `aarch64-apple-ios`, `aarch64-apple-ios-sim`, `x86_64-apple-ios`, `aarch64-linux-android`, `x86_64-linux-android`, `x86_64-pc-windows-msvc`).
- Notice generation: [`collect_licenses.py`](collect_licenses.py) aggregates locked Cargo dependency licenses (using `licenses/zune-*-LICENSE.md` where needed) and Rust toolchain runtime notices (`rust-docs` component required) into the build directory.

```bash
# Run bridge contract and decoder unit tests via CTest (when built with SONY2FUJI_ENABLE_X3F=ON)
ctest --test-dir lutools/build-macos --output-on-failure -R "x3f_bridge_contracts|x3f_parallel_contracts|x3f_decoder_contracts"

# Manual real-RAW Merrill performance / cancellation benchmark (ignored by default)
RAWLAB_X3F_BENCH_RAW=/path/to/neutral_merrill.X3F \
  cargo test --manifest-path lutools/x3f-bridge/Cargo.toml --release \
  --lib benchmark::merrill_render -- --ignored --nocapture
```

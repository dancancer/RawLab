# `lutools/tests/hdr_codec` Feasibility Harness Reference

Host/device probe and numeric acceptance suite (`hdr_codec`) validating HDR container decoding (`HDR JPEG` / `HDR HEIF`) and `libultrahdr` round-trips against public fixtures.

- Build target & runners: [`CMakeLists.txt`](CMakeLists.txt), [`run.py`](run.py), [`public_fixtures.py`](public_fixtures.py), [`public-fixtures.json`](public-fixtures.json)
- Probes & acceptance contract: [`numeric_acceptance.h`](numeric_acceptance.h), [`hdr_codec_probe.mm`](hdr_codec_probe.mm), [`hdr_native_probe.mm`](hdr_native_probe.mm), [`hdr_codec_anchor.cpp`](hdr_codec_anchor.cpp), [`ultrahdr_probe.mm`](ultrahdr_probe.mm)

---

## 1. Components

| File | Role |
| :--- | :--- |
| [`CMakeLists.txt`](CMakeLists.txt) | Defines Apple probe executable `hdr_codec_probe` (compiles `hdr_device_main.mm` into an iOS bundle when `-DHDR_DEVICE_APP=ON`) linking `libultrahdr` |
| [`numeric_acceptance.h`](numeric_acceptance.h) | Numeric bounds and headroom/colorimetric acceptance predicates shared across probe binaries |
| [`hdr_codec_probe.mm`](hdr_codec_probe.mm), [`hdr_native_probe.mm`](hdr_native_probe.mm), [`ultrahdr_probe.mm`](ultrahdr_probe.mm) | Exercise Apple ImageIO gain-map / adaptive HDR decoding alongside `libultrahdr` |
| [`hdr_codec_anchor.cpp`](hdr_codec_anchor.cpp) | Deterministic CPU anchor metrics for HDR decode parity |
| [`public_fixtures.py`](public_fixtures.py), [`public-fixtures.json`](public-fixtures.json) | Downloads and checksum-verifies public HDR JPEG/HEIF feasibility fixtures |
| [`run.py`](run.py) | Orchestrates macOS host runs and optional physical iOS device execution via `devicectl` |

---

## 2. Usage

```bash
# macOS host probe
python3 lutools/tests/hdr_codec/run.py

# Include physical iOS device execution
python3 lutools/tests/hdr_codec/run.py --device <device_id>
```

> Public fixtures cached by `public_fixtures.py` live outside git tracking; run `run.py` on macOS with Xcode toolchain and network access (or pre-populated fixture cache).

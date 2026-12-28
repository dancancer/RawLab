# RawLab iOS Native Framework

The shared DCP compiler uses JSON for Modern C++ (Niels Lohmann), under MIT.
Its original notice is included as `Licenses/nlohmann-JSON-MIT.txt`.

Adobe XMP read-only import statically compiles unmodified pugixml 1.15 (MIT,
https://github.com/zeux/pugixml/releases/download/v1.15/pugixml-1.15.tar.gz,
SHA-256 `655ade57fa703fb421c2eb9a0113b5064bddb145d415dd1f88c79353d90d511a`).
Its original notice is included as `Licenses/pugixml/LICENSE.md`.

Local edit and preset WAL persistence statically compiles the vendored SQLite
3.54.1 amalgamation (`3540100`, Public Domain Dedication,
https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip, SHA-256
`0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9`). Source
provenance and dedication are retained in `lutools/third_party/sqlite3/NOTICE`.

OpenCV 4.12.0 (core, imgproc, and ximgproc from opencv_contrib 4.12.0, with their
calib3d, features2d, flann, imgcodecs and video dependencies) and wavelib are
statically linked for linear-light wavelet and chroma denoising. OpenCV uses
Apache 2.0; wavelib uses BSD 3-Clause. See the included `OpenCV-LICENSE` and
`wavelib-COPYRIGHT`. Third-party code compiled into these modules keeps its own
notices in `OpenCV/`: SoftFloat, the MSCR chi table, the opencv_contrib license
and the guided filter's BSD notice.
Sources: https://github.com/opencv/opencv/tree/4.12.0 and
https://github.com/rafat/wavelib. Exact revisions and archive hashes are pinned
in `lutools/cmake/denoise-dependencies.cmake`. Local stationary-wavelet column
and inverse-transform optimizations are in `lutools/cmake/wavelib-swt-columns.c.inc`
and `wavelib-iswt2.c.inc`.

libtiff 4.7.1 is statically linked for the structured rendered-DNG writer. The
writer stores baked display-sRGB output as 16-bit unsigned LinearRaw and does not embed
original sensor data or claim reversible RAW edits. See `libtiff-LICENSE.md`.
Source: https://download.osgeo.org/libtiff/tiff-4.7.1.tar.gz

LibRaw 0.22.2 is statically linked into sony2fuji.framework under its LGPL 2.1
option. Copyright and both upstream license texts accompany the framework.
Base source: https://www.libraw.org/data/LibRaw-0.22.2.tar.gz

The Nikon HE decoder is a local C++ adaptation of Nicolai Buchwitz's dnglab
commit 0f044c2c30d78c4ed5fcede6ab4e8db893d566f6 and Dmitri Sotnikov's LibRaw
PR 826, with RdWing's reconstruction/transfer corrections. It is LGPL 2.1, not
CDDL. See nikon-he/README.md for source links and changes, and
nikon-he/LICENSE.LGPL-2.1 for the full license.

The corresponding local modifications and build instructions are in the RawLab
source repository: https://github.com/dancancer/RawLab
See `lutools/cmake/patch-libraw.cmake` and `lutools/platform/ios/build-framework.sh`.
Changes cover X2D II crop, X-Trans tile concurrency, Nikon HE recognition and
R6 III ColorData v12. R6 III layout/matrix evidence comes from ErikCJohansson's
contribution: https://github.com/LibRaw/LibRaw/issues/821

Four camera matrices are adapted from RawSpeed contributors' cameras.xml:
https://github.com/darktable-org/rawspeed/blob/c835b05aecfacb7343f7c424abd620aa12116c3f/data/cameras.xml
The extracted data remains under CC BY-SA 3.0:
https://creativecommons.org/licenses/by-sa/3.0/
See `rawspeed-camera-calibration.inc`. Changes are extraction into LibRaw table
syntax while retaining metadata-derived black/white levels. No RawSpeed decoder
code is linked.

Lens correction statically links Lensfun 0.3.4, GLib 2.84.4, PCRE2 10.44 and
proxy-libintl. Their license texts and the offline DB1 (2026-10-12) database
attribution are in `Licenses/lensfun`. Lensfun is LGPL-3.0-or-later; GLib is
LGPL-2.1-or-later; PCRE2 uses its BSD license; proxy-libintl uses LGPL-2.0-or-later.
The database is CC BY-SA 3.0, not the library license. Pinned source URLs/hashes
are in `lutools/cmake/lens-dependencies.json`. The source-build script adjusts
GLib's pipe2 declaration probe for the iOS 18 deployment target; the lens library
and database are unmodified. PCRE2 JIT is disabled. No extra runtime dylibs ship.

Adobe DNG SDK 1.7.1 Build 2724 is statically linked through the shared DNG decoder wrapper to
support DNG 1.7 JPEG XL-compressed images. Its source archive and checksum are
pinned by `lutools/cmake/dng-sdk.cmake`; the SDK license and upstream notices are
copied into the framework's `Licenses/dng-sdk/` directory, including JPEG XL,
Brotli, Highway and skcms notices (the bundled Google Highway library is also
statically linked into the shared core for runtime dynamic-dispatch SIMD via
`lutools/cmake/highway.cmake`). A local extracted SDK
source may be supplied with
`-DFETCHCONTENT_SOURCE_DIR_RAWLAB_DNG_SOURCE=/path/to/dng_sdk_1_7_1` when
building, without changing the production script's source pin.
The SDK validator and XMP editing are disabled. The local adapter adds missing
`qDNGUseXMP` guards to `dng_jxl.cpp`; image decoding is unchanged.
This product includes DNG technology under license by Adobe.

The white-balance temperature model includes Adobe DNG SDK-derived code;
see Adobe-DNG-SDK-LICENSE.txt. System zlib,
Metal and Foundation are supplied by iOS. No OpenMP, LCMS, JasPer or
commercial Nikon/TicoRAW SDK is linked into LibRaw in this build.

JPEG-compressed DNG uses static libjpeg-turbo 3.1.3 (JPEG8 ABI); IJG/BSD/zlib
notices are in Licenses/libjpeg-turbo/LICENSE.md and README.ijg. Sigma X3F tools
are enabled; see LibRaw-X3F-BSD.txt. Sony ARW6 decoding and A7 V metadata are
backported from LibRaw e419de0; A1 II, R50 V and PowerShot V1 metadata come
from upstream PRs 775/846, 784 and 856. These backports retain LibRaw LGPL/CDDL
terms. Source pins and boundaries: docs/reference/raw-format-support.md.

Gain-map HDR JPEG support statically links libultrahdr 2.0.2 (Apache-2.0 OR MIT):
https://github.com/google/libultrahdr/tree/v2.0.2. Its LICENSE, LICENSE-APACHE
and LICENSE-MIT are in Licenses/libultrahdr/, together with the licenses of its
bundled image_io (Apache-2.0, image_io-LICENSE) and modp_b64 (BSD 3-Clause,
modp_b64-LICENSE) and its Adobe notice: This product includes Gain Map technology
under license by Adobe. 16-bit PNG export statically links
libspng 0.7.4 (BSD-2-Clause AND libpng-2.0): https://github.com/randy408/libspng/tree/v0.7.4;
see libspng-LICENSE.txt. Archive pins: lutools/cmake/hdr-codec-dependencies.json
and lutools/cmake/raw-png.cmake.

The normal X3F renderer statically links x3fuse-core / x3f-tools at commit
00f9ef206a2d629bca35ceead4b3951833b85d3d (https://github.com/sagwaco/x3fuse-core),
its locked Rust crates and the Rust standard library. Their notices are in
X3F-Dependencies.txt (Apache-2.0 and upstream BSD notices) and x3f-rust/.
Pins: lutools/x3f-bridge/Cargo.toml and Cargo.lock.

The Select Object model is not part of the app. Users download it on request. It is a
Core ML conversion of SAM 2.1 Hiera small by Meta (Apache-2.0,
https://github.com/facebookresearch/sam2); the download contains the licence and
`SAM2-NOTICE.txt`, which lists what was changed.

## Swift Packages in the App

The RawLab app itself, not this framework, connects to cameras over SSH with these
packages from https://github.com/apple, built from unmodified source:

- swift-nio 2.105.2, swift-nio-ssh 0.15.2, swift-nio-transport-services 1.28.0 and
  swift-crypto 5.2.0: Apache-2.0, `Licenses/Apache-2.0.txt` in the app. Their notices are
  in `Licenses/swift-nio-NOTICE.txt` and `Licenses/swift-crypto-NOTICE.txt`; the other
  two packages have none.
- swift-atomics 1.3.1 and swift-collections 1.7.6: Apache-2.0 with the Swift Runtime
  Library Exception, `Licenses/Apache-2.0-with-Swift-exception.txt` in the app.

The exact revisions are in `Package.resolved` of the Xcode project.

## Analog Film & Optical Data Provenance

`sony2fuji.framework` bundles clean, open-source Analog spectral film and optical diffusion
assets (`AnalogAssets/film_pack_v4.rfilm` and `AnalogAssets/diffusion_catalog.roptics`)
built by `tools/film-data/` without extracting or distributing proprietary/commercial
LUT packs:

- **Digitized Open Spectral & Characteristic Datasets (`GPL-3.0-only`)**: Film and
  photographic paper spectral/characteristic curves digitized by RawLab from published
  technical datasheets (`tools/film-data/data/`, indexed in `tools/film-data/sources.json`),
  distributed under `GPL-3.0-only`.
- **`rawtoaces-training-spectra-2017` (`Apache-2.0`)**: Academy Software Foundation
  `rawtoaces-data` (`data/training/training_spectral.json`, commit
  `e9b8503cf8a0641f40e5345d9757bde60c15f423`, 190-patch measured spectral reflectance
  dataset), used to construct the `(u', v')` spectral reflectance prior table.
- **CIE Standard Colorimetric & Illuminant Datasets (`CC BY-SA 4.0`)**: International
  Commission on Illumination (CIE) datasets attributed under CC BY-SA 4.0
  (https://creativecommons.org/licenses/by-sa/4.0/):
  - CIE 1931 2° standard colorimetric observer (`CIE_xyz_1931_2deg.csv`, DOI `10.25039/CIE.DS.xvudnb9b`)
  - CIE standard illuminant D65 (`CIE_std_illum_D65.csv`, DOI `10.25039/CIE.DS.hjfjmt59`)
  - CIE standard illuminant A (`CIE_std_illum_A_1nm.csv`, DOI `10.25039/CIE.DS.8jsxjrsn`)
  - Components S0, S1, S2 of daylight (`CIE_illum_Dxx_comp.csv`, DOI `10.25039/CIE.DS.w7zunnny`)
- **`luce-develop` Status A / Status M Densitometry Spectral Weights (`MIT OR Apache-2.0`)**:
  ISO 5-3 Status A (Table 3) and Status M (Table 4) log10 spectral products
  (`src/densitometry.lucb`, commit `a7276fd348d8e3d65022a86fc3fd170d878ed250`),
  Copyright (c) 2026 Dy Mokomi (`https://github.com/dymokomi/luce-develop`),
  dual-licensed under MIT and Apache-2.0.
- **Optical Diffusion Catalog**: Parametric energy-conserving multi-Gaussian physical
  scatter presets across 5 descriptive families (`Shadow-Retaining Mist`, `Pure Veil Mist`,
  `Sparkle Highlight Veil`, `Classic Soft Focus`, `Warm Edge Soft`).

### Manufacturer Trademark & Non-Affiliation Disclaimer

Descriptive film stock and optical diffusion names (such as `800T Halation-Free`,
`400D Halation-Free`, and `Shadow-Retaining Mist`) describe photochemical and optical
rendering characteristics only. RawLab is not affiliated with, sponsored by, or endorsed
by any film, photographic paper, or optical filter manufacturer. All third-party product
names and trademarks remain the property of their respective owners.

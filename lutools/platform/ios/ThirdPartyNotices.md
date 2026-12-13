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

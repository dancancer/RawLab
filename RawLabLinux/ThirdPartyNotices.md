# Third-party components

RawLabLinux is released as an AppImage from 0.19.0 on. This file lists what the AppImage from
`Packaging/build-appimage.sh` carries. Its licence texts are inside the AppImage, in
`usr/share/doc/rawlab/licenses`; packaging stops when a bundled program or library has none:

- `qt-6.11.3/`: Qt, the third-party code inside Qt, and ICU 73
- `core/`: the libraries built into `libsony2fuji.so` and `sony2fuji`
- `built/`, `BUILT-SOURCES.txt`: upstream libraries (`libgphoto2`, `lensfun`) built from pinned source archives
- `ubuntu/`, `common-licenses/`: the libraries from Ubuntu 22.04 (`jammy-security`) packages
- `appimage-runtime-20251108.txt`: the launcher at the start of the AppImage

`./RawLab-Linux-*.AppImage --appimage-extract 'usr/share/doc/rawlab/*'` unpacks them. Each release has
the source of the LGPL, GPL and MPL parts in `RawLab-Linux-<version>-third-party-sources.tar`; the rest is
linked here and in `licenses/SOURCES.txt` and `licenses/BUILT-SOURCES.txt`. RawLab's own source:
https://github.com/dancancer/RawLab

## Bundled libraries

- Qt 6.11.3 (https://www.qt.io/), Copyright (C) The Qt Company Ltd. and other contributors:
  the Core, Gui, DBus, Network, OpenGL, Svg, WaylandClient, Qml and Quick libraries with their
  plugins, used under `LGPL-3.0-only`. The app links the unmodified official binaries dynamically
  (`libQt6*.so.6`), so users can replace them with their own build of the same Qt
  version. Corresponding source (qtbase, qtdeclarative, qtsvg and qtwayland):
  https://download.qt.io/archive/qt/6.11/6.11.3/submodules/
  Build-time tools (moc, rcc, qmlcachegen, qmltyperegistrar) run under the Qt GPL
  exception for generated code and are not redistributed.
  Modules offered only under GPL or a commercial license, such as QtCharts and
  QtDataVisualization, are not used.
- ICU 73.2, unmodified from the Qt binaries, used under the Unicode License Agreement for data files
  and software (`Unicode-DFS-2016`): https://github.com/unicode-org/icu/tree/release-73-2
- libgphoto2 2.5.31 (http://www.gphoto.org/): USB tethering and card import, used under
  `LGPL-2.1-or-later`; some camera drivers are GPL-2.0-or-later or GPL-3.0-or-later. RawLab compiles
  against `libgphoto2` headers and loads `libgphoto2.so.6` at run time with `dlopen`; it is not
  linked, and RawLab starts without it. The release AppImage builds `libgphoto2 2.5.31` from the unmodified
  official archive (`https://github.com/gphoto/libgphoto2/releases/download/v2.5.31/libgphoto2-2.5.31.tar.xz`,
  recorded in `licenses/BUILT-SOURCES.txt` with texts in `licenses/built/libgphoto2/`) without the
  `lumix`, `ax203`, `tp6801`, `st2205` and `docupen` drivers, which no supported camera uses.
- Lensfun 0.3.4 (https://lensfun.github.io/, `LGPL-3.0-only`): lens distortion, vignetting and TCA
  correction, built from the unmodified upstream archive
  (`https://github.com/lensfun/lensfun/archive/refs/tags/v0.3.4.tar.gz`, recorded in
  `licenses/BUILT-SOURCES.txt` with texts in `licenses/built/lensfun/`).
- OpenSSL 3 (`Apache-2.0`): HTTPS for the AI model download, updated from Ubuntu 22.04 `jammy-security`
  at package build time. Security fixes need a new AppImage.
- GLib, libusb, libexif, libgomp, Kerberos, xcb, Wayland and the other libraries that these load
  come from Ubuntu 22.04 (`jammy-security`) packages. `licenses/SOURCES.txt` lists every file with its package,
  version and source link. Packaging changes only their library search path (RUNPATH).
- ONNX Runtime 1.28.3 (https://github.com/microsoft/onnxruntime) and its WebGPU plugin
  0.2.1 (`onnxruntime-ep-webgpu`, which contains Dawn): run AI denoise, Select Subject and Select Object on the GPU through
  Vulkan, used under the MIT License. An AppImage built with AI denoise carries the
  official Linux binaries, checked by SHA-256 in `Packaging/fetch-ai-runtime.sh`, and
  their license and third-party notice files in `usr/share/doc/rawlab`. Packaging only
  changes the library search path of the plugin. Both contain Eigen (`MPL-2.0`). These versions do not contain the usage
  reporting to Microsoft that newer official builds turn on by default. The models are not
  included; users download them in the app under the terms in `docs/reference/licensing.md`.
- The Select Subject models are not included either. They are downloaded on request and are ONNX
  conversions of BiRefNet_lite by ZhengPeng (MIT, https://huggingface.co/ZhengPeng7/BiRefNet_lite). Each
  download contains the licence and `BiRefNet-NOTICE.txt`, which records that part of the training data
  (DIS5K, ImageNet) is limited to non-commercial use.
- The Select Object model is not included either. It is downloaded on request and is an ONNX conversion of
  SAM 2.1 Hiera small by Meta (Apache-2.0, https://github.com/facebookresearch/sam2). The download contains
  the licence and `SAM2-NOTICE.txt`, which lists what was changed.
- AppImage launcher (https://github.com/AppImage/type2-runtime/tree/20251108, MIT): an unmodified static
  binary that also contains libfuse 3.15.0 (`LGPL-2.1`), squashfuse, musl, zstd, zlib and mimalloc.
  The link holds its source, patches and build scripts.

zlib (https://zlib.net/) unpacks the AI model archive. Like the C library, the graphics drivers, X11,
Wayland's client library and the font libraries, it comes from the user's system.

## Built into the core

`libsony2fuji.so` and `sony2fuji` are RawLab's own core (`GPL-3.0-only` with the exceptions listed in
`docs/reference/licensing.md`). Pinned archives, checksums and local patches are in `lutools/cmake`.

| Component | Licence | Source |
| --- | --- | --- |
| LibRaw 0.22.2 with the patches in `lutools/cmake` | LGPL-2.1 | https://www.libraw.org/data/LibRaw-0.22.2.tar.gz |
| Nikon HE decoder | LGPL-2.1 | `core/nikon-he/README.md` |
| x3fuse-core / x3f-tools 00f9ef2 | Apache-2.0, BSD | https://github.com/sagwaco/x3fuse-core |
| Rust crates used by x3fuse-core, Rust standard library | mostly MIT OR Apache-2.0; each one is listed in `core/X3F-Dependencies.txt` and `core/x3f-rust/` | https://crates.io/, https://github.com/rust-lang/rust |
| Adobe DNG SDK 1.7.1 Build 2724 with JPEG XL, Brotli, Highway, skcms | `core/dng-sdk/` | https://download.adobe.com/pub/adobe/dng/dng_sdk_1_7_1_2724_20260908.zip |
| libjpeg-turbo 3.1.3 | IJG, BSD, zlib | https://github.com/libjpeg-turbo/libjpeg-turbo/tree/3.1.3 |
| libultrahdr 2.0.2 with image_io, modp_b64 | Apache-2.0 OR MIT; Apache-2.0; BSD | https://github.com/google/libultrahdr/tree/v2.0.2 |
| libheif 1.23.7 | LGPL-3.0-or-later | https://github.com/strukturag/libheif/tree/v1.23.7 |
| libde265 1.1.3 | LGPL-3.0-or-later | https://github.com/strukturag/libde265/tree/v1.1.3 |
| Little CMS 2.19.1 | MIT | https://github.com/mm2/Little-CMS/tree/lcms2.19.1 |
| libtiff 4.7.1 | libtiff | https://download.osgeo.org/libtiff/tiff-4.7.1.tar.gz |
| libspng 0.7.4 | BSD-2-Clause AND libpng-2.0 | https://github.com/randy408/libspng/tree/v0.7.4 |
| OpenCV and opencv_contrib 4.12.0 | Apache-2.0 | https://github.com/opencv/opencv/tree/4.12.0, https://github.com/opencv/opencv_contrib/tree/4.12.0 |
| wavelib 7f61bf5 | BSD-3-Clause | https://github.com/rafat/wavelib |
| pugixml 1.15, SQLite 3.54.1, JSON for Modern C++ 3.12.0 | MIT; public domain; MIT | `lutools/third_party` |

Four camera matrices in the core come from the RawSpeed contributors' `cameras.xml`:
https://github.com/darktable-org/rawspeed/blob/c835b05aecfacb7343f7c424abd620aa12116c3f/data/cameras.xml
They were extracted into LibRaw table syntax and stay under CC BY-SA 3.0:
https://creativecommons.org/licenses/by-sa/3.0/

This product includes DNG technology under license by Adobe.
This product includes Gain Map technology under license by Adobe.
This software is based in part on the work of the Independent JPEG Group.

## Bundled data

- Lensfun database (CC BY-SA 3.0): `usr/lutools/third_party/lensfun/README.md` in the AppImage.
- Bundled looks and their artwork: `usr/Shared/BundledLooks/NOTICE.md`.
- Film and optical data (`usr/Shared/AnalogAssets`, `GPL-3.0-only`), built by `tools/film-data` from published
  data sheets and:
  - CIE data sets under CC BY-SA 4.0 (https://creativecommons.org/licenses/by-sa/4.0/): 1931 2° observer
    (DOI 10.25039/CIE.DS.xvudnb9b), illuminants D65 (10.25039/CIE.DS.hjfjmt59) and A (10.25039/CIE.DS.8jsxjrsn),
    daylight components (10.25039/CIE.DS.w7zunnny)
  - `rawtoaces-data` training spectra, Academy Software Foundation, Apache-2.0, commit e9b8503
  - Status A and M densitometry weights from https://github.com/dymokomi/luce-develop,
    Copyright (c) 2026 Dy Mokomi, MIT OR Apache-2.0

RawLab is not affiliated with or endorsed by any film, paper or filter manufacturer. Product names
belong to their owners and only describe a look.

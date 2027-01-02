# Third-party components

- Velopack 1.2.161 (MIT), Copyright 2021 Caelan Sayler and 2024 Velopack Ltd.
  https://github.com/velopack/velopack; original notice: `Licenses/Velopack-MIT.txt`.
  The net8.0 dependency graph has no additional NuGet dependencies.

- AI denoise runtime and external on-demand models: Windows release packages ship
  ONNX Runtime DirectML 1.23.0 (MIT) and DirectML 1.15.4 (Microsoft's package
  license), with their original notices under `Licenses/DualDn`, plus
  `ai-model-catalog.json`. ONNX Runtime contains Eigen (MPL-2.0); its source is in
  `dependency-sources/onnxruntime-1.23` of `RawLab-<version>-source.tar.gz`, from
  RawLab 0.19.0 on. Release packages do not distribute the AI denoise
  model weights; users trigger an explicit one-time in-app download when they
  enable AI denoise. The externally downloaded v2 model package contains Ansel
  MSUNet (https://github.com/aurelienpierreeng/ansel, GPL-3.0), NAFNet
  (https://github.com/megvii-research/NAFNet, MIT, Megvii Research 2022), and
  DualDn by OpenImagingLab (https://github.com/OpenImagingLab/DualDn, CC BY-NC
  4.0, OpenImagingLab 2024), together with their upstream license texts
  (`Ansel-LICENSE.txt`, `NAFNet-LICENSE.txt`, `DualDn-LICENSE.txt`) and
  model/checkpoint provenance (legacy v1 packages contain DualDn and Restormer
  real denoising, https://github.com/swz30/Restormer, Academic Public License
  for noncommercial use, with `Restormer-LICENSE.txt`). No upstream Ansel
  C/Python source code is bundled or statically linked into RawLab; RawLab
  implements its own clean-room tiled CFA pre/post-processing and runtime
  execution, and only the externally downloaded Ansel MSUNet pretrained weights
  carry Ansel's GPL-3.0 license. Non-release builds that
  opt in to `-DualDnModel` bundle those models and place their notices under
  `Licenses/DualDn`; development builds without `-AIDenoise` or `-DualDnModel`
  omit the AI runtime as well.

- Selection models: release packages do not contain them; users download them in the
  app on request. Select Subject uses ONNX conversions of BiRefNet_lite by ZhengPeng
  (https://huggingface.co/ZhengPeng7/BiRefNet_lite, MIT; part of the training data is
  limited to non-commercial use, see `BiRefNet-NOTICE.txt` in the download). Select
  Object uses an ONNX conversion of SAM 2.1 Hiera small by Meta
  (https://github.com/facebookresearch/sam2, Apache-2.0). Each download contains the
  licence and a notice of the changes.

- Lens correction: Lensfun 0.3.4 (LGPL-3.0-or-later), GLib 2.84.4
  (LGPL-2.1-or-later), PCRE2 10.44 (BSD), proxy-libintl (LGPL-2.0-or-later)
  and upstream bundled TRE. Statically linked into sony2fuji.dll.
  Sources and SHA256 pins: `lutools/cmake/lens-dependencies.json`; build script:
  `lutools/cmake/build-lens-dependencies.py`. Original texts/attribution are in
  `Licenses/lensfun`. The unmodified offline DB1 snapshot (2026-10-12) uses
  CC BY-SA 3.0; it is separately licensed from the library and stored in `Lensfun`.
  https://lensfun.github.io/ and https://gitlab.gnome.org/GNOME/glib
  https://github.com/PCRE2Project/pcre2 and https://github.com/frida/proxy-libintl


- Lucide Film icon: https://lucide.dev/icons/film, ISC license. Converted from
  the upstream SVG to WPF vector geometry; notice in `Licenses/Lucide-LICENSE.txt`.

- LibRaw 0.22.2: https://github.com/LibRaw/LibRaw/tree/0.22.2
  Built as a replaceable `raw.dll`; redistribution here uses the LGPL 2.1 option.
  Copyright and both upstream license options are in `Licenses/LibRaw-*`.
  Corresponding source: https://www.libraw.org/data/LibRaw-0.22.2.tar.gz
  The exact source archive and SHA-256 are pinned in `native/CMakeLists.txt`.
  Local crop, X-Trans concurrency and Nikon recognition changes are applied by
  `lutools/cmake/patch-libraw.cmake` in the RawLab source repository.
  R6 III layout/matrix evidence is from ErikCJohansson's contribution at
  https://github.com/LibRaw/LibRaw/issues/821; the parser reuses LibRaw v12 offsets.
  This local correction does not imply upstream R6 III support.
- Nikon HE decoder: local C++ adaptation of Nicolai Buchwitz's dnglab commit
  0f044c2c30d78c4ed5fcede6ab4e8db893d566f6 and LibRaw PR 826 by Dmitri Sotnikov,
  with RdWing's reconstruction/transfer corrections. LGPL 2.1, not CDDL.
  Attribution, source links and modification details: `Licenses/nikon-he/README.md`;
  full license: `Licenses/nikon-he/LICENSE.LGPL-2.1`.
- Additional camera matrix data: adapted from RawSpeed contributors' cameras.xml,
  https://github.com/darktable-org/rawspeed/blob/c835b05aecfacb7343f7c424abd620aa12116c3f/data/cameras.xml
  CC BY-SA 3.0, https://creativecommons.org/licenses/by-sa/3.0/.
  The adapted data remains under that license in
  `lutools/third_party/rawspeed-camera-calibration.inc`. Changes: four exact-model
  matrices extracted into LibRaw table syntax; black/white levels remain metadata-driven.
- zlib 1.3.1: https://github.com/madler/zlib/tree/v1.3.1, zlib license.
- libjpeg-turbo 3.1.3: https://github.com/libjpeg-turbo/libjpeg-turbo/tree/3.1.3.
  Static JPEG8 support for JPEG-compressed lossy DNG. IJG/BSD/zlib license notices
  are included in `Licenses/libjpeg-turbo/`.
- LibRaw's Sigma X3F tools are enabled; Roland Karlsson's BSD-style notice is
  included in `Licenses/LibRaw-X3F-BSD.txt`.
- x3fuse-core / x3f-tools: https://github.com/sagwaco/x3fuse-core, commit
  00f9ef206a2d629bca35ceead4b3951833b85d3d, with its locked Rust crates and the Rust
  standard library. Statically linked into sony2fuji.dll for normal X3F rendering;
  pins in `lutools/x3f-bridge/Cargo.toml` and `Cargo.lock`. Notices (Apache-2.0 and
  upstream BSD) are in `Licenses/X3F-Dependencies.txt` and `Licenses/x3f-rust/`.
- libultrahdr 2.0.2: https://github.com/google/libultrahdr/tree/v2.0.2, Apache-2.0 OR MIT.
  Statically linked for gain-map HDR JPEG. Licenses in `Licenses/libultrahdr/`, including
  its bundled image_io (Apache-2.0, `image_io-LICENSE`) and modp_b64 (BSD 3-Clause,
  `modp_b64-LICENSE`). This product includes Gain Map technology under license by Adobe.
- libheif 1.23.7: https://github.com/strukturag/libheif/tree/v1.23.7, LGPL-3.0-or-later,
  with libde265 1.1.3: https://github.com/strukturag/libde265/tree/v1.1.3, LGPL-3.0-or-later.
  Statically linked into sony2fuji.dll for HDR HEIF input; plugins and encoders are disabled.
  Full license texts are in `Licenses/libheif/COPYING` and `Licenses/libde265/COPYING`.
- Little CMS 2.19.1: https://github.com/mm2/Little-CMS/tree/lcms2.19.1, MIT.
  Statically linked for ICC color conversion; license in `Licenses/lcms2/LICENSE`.
  Archive URLs and SHA-256 for these three are pinned in `lutools/cmake/hdr-codec-dependencies.json`.
- libspng 0.7.4: https://github.com/randy408/libspng/tree/v0.7.4, BSD-2-Clause AND libpng-2.0.
  Statically linked for 16-bit PNG export; archive pinned in `lutools/cmake/raw-png.cmake`.
  See `Licenses/libspng-LICENSE.txt`.
- OpenCV 4.12.0: https://github.com/opencv/opencv/tree/4.12.0, Apache 2.0.
  Static core, imgproc and ximgproc (opencv_contrib 4.12.0) libraries, with their
  calib3d, features2d, flann, imgcodecs and video dependencies, support wavelet and
  chroma denoising. See `Licenses/OpenCV-LICENSE`; notices of the third-party code
  compiled into these modules (SoftFloat, MSCR chi table, opencv_contrib, guided filter)
  are in `Licenses/OpenCV/`.
- libtiff 4.7.1: https://gitlab.com/libtiff/libtiff, libtiff license.
  The static Windows build supports rendered-DNG and 16-bit Deflate/LZW TIFF export
  (with zlib and `tif_lzw` enabled). The exact
  source archive and SHA-256 are pinned in `lutools/cmake/tiff-dependencies.cmake`;
  its `LICENSE.md` is included in `Licenses/libtiff/`.
- wavelib: https://github.com/rafat/wavelib/tree/7f61bf592f3c470b2a7d8199431fde821d7253ac, BSD 3-Clause.
  The exact revision and source hash are pinned in `lutools/cmake/denoise-dependencies.cmake`.
  Local stationary-wavelet column and inverse-transform optimizations are in
  `lutools/cmake/wavelib-swt-columns.c.inc` and `wavelib-iswt2.c.inc`.
  See `Licenses/wavelib-COPYRIGHT`.
- ExifTool 13.59: https://exiftool.org/, copyright Phil Harvey, distributed under
  the same terms as Perl (Artistic License or GNU GPL). The Windows x64 package
  is from the Windows packager linked by ExifTool:
  https://oliverbetz.de/pages/Artikel/ExifTool-for-Windows.
  The runtime files, Perl scripts and runtime notices are retained
  under `ExifTool/exiftool_files/`, including `LICENSE` and `Licenses_Strawberry_Perl.zip`.
  The documentation and test files of that package are left out.
  From RawLab 0.19.0 on, the source of the compiled Perl, GNU MP and GCC runtime files is
  in `dependency-sources/exiftool-13.59` of `RawLab-<version>-source.tar.gz`.
  The Windows launcher is CC0; see `readme_windows.txt` in that directory.
  Archive URL and SHA-256 are pinned in `build-exiftool.ps1`.
- Adobe DNG SDK temperature conversion: retained notice in
  `Licenses/Adobe-DNG-SDK-LICENSE.txt`.
- Adobe DNG SDK 1.7.1 Build 2724 and its bundled JPEG XL, Brotli, Highway and
  skcms sources: version and archive hash in `lutools/cmake/dng-sdk.cmake`.
  Source: https://download.adobe.com/pub/adobe/dng/dng_sdk_1_7_1_2724_20260908.zip
  Statically linked for JPEG XL DNG decoding; the bundled Google Highway library
  (Apache-2.0 / BSD-3-Clause) is also statically linked by `lutools` for runtime
  dynamic-dispatch SIMD (`lutools/cmake/highway.cmake`). XMP editing and the validator are
  disabled; the local adapter adds missing XMP guards to `dng_jxl.cpp`.
  Full original licenses are included in `Licenses/dng-sdk/`.
  This product includes DNG technology under license by Adobe.
- SQLite 3.54.1 (amalgamation `3540100`, vendored in `lutools/third_party/sqlite3/`):
  https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip
  SHA-256: `0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9`.
  Statically compiled into the shared core for local edit/preset WAL persistence.
  Dedicated to the public domain by its authors; source provenance and dedication
  are retained in `lutools/third_party/sqlite3/NOTICE`.
- Fujifilm F-Log2 LUTs: existing repository assets, copied unchanged. See the
  included `LUTs/F-Log2_LUT_overview_Ver.2.0E.pdf`. Names identify simulations;
  this client is not affiliated with Fujifilm.
- Film artwork and app icon reuse the Mac client's generated assets. Provenance
  is recorded in `RawLabMac/Resources/AppIcon.md` and `FilmIcons/generated-set-*.md`.
- Microsoft .NET, WPF and Windows Forms: https://github.com/dotnet, MIT except for the
  files below.
  Framework-dependent builds require the .NET 8 Desktop Runtime. Self-contained
  packages include the runtime. Its licenses and third-party notices are in
  `Licenses/dotnet`, copied from the runtime packages that the build used.
  The third-party notices of WPF and Windows Forms are not in those packages; they
  are in `Licenses/wpf-THIRD-PARTY-NOTICES.txt` and
  `Licenses/winforms-THIRD-PARTY-NOTICES.txt`.
  `coreclr.dll`, `Microsoft.DiaSymReader.Native.amd64.dll`, `PresentationNative_cor3.dll`,
  `vcruntime140_cor3.dll` and `wpfgfx_cor3.dll` are under the .NET Library License, and
  `D3DCompiler_47_cor3.dll` is under the Windows SDK License. Microsoft's list:
  https://github.com/dotnet/core/blob/main/license-information-windows.md
- Microsoft Visual C++ runtime: app-local redistributable DLLs supplied by the
  installed Visual Studio Build Tools, under Microsoft's distribution terms.
- Alibaba Cloud RUM PC SDK 0.4.4 for Windows (`alibabacloud_rum.dll`, x64 Release),
  used only for opt-out usage analytics. Unmodified vendor binary from
  https://rum-sdk.oss-cn-hangzhou.aliyuncs.com/native/AlibabaCloud_RUM_Windows_0.4.4.zip
  (the vendor guide https://help.aliyun.com/zh/cms/cloudmonitor-2-0/access-pc-platform-application
  links the same bytes as `AlibabaCloud_RUM_Windows.zip`). The archive and DLL SHA-256
  are pinned in `RawLabWindows.csproj`. The archive ships no license text; the SDK's
  license and redistribution terms are pending written confirmation from the vendor.
  RawLab's own code is combined with it under `Licenses/RawLab-Aliyun-RUM-Exception.txt`,
  which grants no rights in the SDK itself. Only custom usage events are enabled;
  automatic crash, network and CEF collection are turned off. Offline packages built
  with `build.ps1 -NoRumSdk` omit the DLL.

The shared DCP compiler uses JSON for Modern C++ (Niels Lohmann), under MIT.
Its original notice is included as `Licenses/nlohmann-JSON-MIT.txt`.

Adobe XMP read-only import statically compiles unmodified pugixml 1.15 (Arseny Kapoulkine), under MIT
(https://github.com/zeux/pugixml/releases/download/v1.15/pugixml-1.15.tar.gz, SHA-256
`655ade57fa703fb421c2eb9a0113b5064bddb145d415dd1f88c79353d90d511a`).
Its original notice is included as `Licenses/pugixml-LICENSE.md`.

No binaries are checked into source control. The build downloads version-pinned
LibRaw, zlib, libtiff, DNG SDK/JPEG XL, OpenCV and wavelib source archives and verifies their hashes before compilation.
The ExifTool runtime archive and the RUM SDK archive are also version-pinned and hash-verified.

Sony ARW6 decoding and A7 V metadata are backported from LibRaw e419de0;
A1 II, EOS R50 V and PowerShot V1 metadata come from upstream PRs 775/846,
784 and 856 under the original LibRaw LGPL/CDDL terms. Pinned sources and
format boundaries: docs/reference/raw-format-support.md.

## Analog Film & Optical Data Provenance

RawLab Windows bundles clean, open-source Analog spectral film and optical diffusion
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

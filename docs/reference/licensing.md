# Licensing and Attribution

Copyright (c) 2026 RawLab contributors.

## RawLab v0.5.0 and Later

Unless an individual file or resource specifies otherwise, original RawLab
project code in this release is distributed under version 3 of the GNU General
Public License only (base SPDX identifier: `GPL-3.0-only`), with the additional
permission described below. The full GPL terms are in [LICENSE](../../LICENSE),
using the unmodified [GNU GPLv3 text](https://www.gnu.org/licenses/gpl-3.0.txt).

RawLab is free software: you can redistribute it and/or modify it under the
terms of version 3 of the GNU General Public License as published by the Free
Software Foundation. It is distributed without any warranty, including the
implied warranties of merchantability or fitness for a particular purpose.

Release packages include `RawLab-GPL-3.0.txt`,
`RawLab-Aliyun-RUM-Exception.txt`, `RawLab-Analog-Exception.txt` and this notice. The release tag identifies
the corresponding project source; from 0.19.0 on, the release source archive also
includes pinned native dependency sources in `dependency-sources/`, next to the
scripts needed to rebuild them, subject to the narrow exception below. It also
holds the source of GPL, LGPL and MPL parts of ready-made programs. Its README
links to the Adobe DNG SDK, which is not in the archive.
`scripts/release/source_archive.py` writes that archive. Signing keys,
build-machine credentials and personal RAW files are not distributed.

The Linux AppImage is a public download from 0.19.0 on. It carries `LICENSE`,
`LICENSE-RAWLAB-ANALOG-EXCEPTION`, this notice and the Linux dependency notices
in `usr/share/doc/rawlab`. The `licenses` folder there holds the texts for Qt and
its ICU, the libraries built into the core, the Ubuntu libraries and the AppImage
launcher. `RawLab-Linux-<version>-third-party-sources.tar`, released next to it,
holds the source of its LGPL, GPL and MPL parts; its README lists them.
`RawLabLinux/Packaging/collect_sources.py` writes that archive and stops at a part
it does not know. The notices and `licenses/SOURCES.txt` link to the other sources.

## Alibaba Cloud RUM Linking Exception

On 16 October 2026, the owner of the original RawLab project code authorized
the [RawLab Alibaba Cloud RUM SDK Linking Exception](../../LICENSE-ALIYUN-RUM-EXCEPTION)
as an additional permission under GPLv3 section 7. GPLv3 remains the base
license; this is not a change to MIT or a general permission to link with
arbitrary non-GPL libraries.

Version 1.0 covers the native macOS/Windows SDK 0.4.4, Android SDK 2.3.2,
and iOS AlibabaCloudRUM/AlibabaCloudRUMSDK 2.4.2. It permits linking and
conveying combinations with those SDKs without requiring their source solely
under RawLab's GPL terms. RawLab's own code, modifications, integration code
and required build/install scripts remain subject to GPLv3 source obligations.
Other SDK releases are not automatically covered; see the exception's exact
scope for bundled runtime components and permitted SDK modifications.

The exception grants no rights in the SDKs or other third-party components.
Their own licenses, redistribution permissions, source obligations and
notices still apply. It does not establish that the SDKs may be redistributed
or that a combined package is ready for release.

Since 2026-10-17 release builds of all four clients include the listed SDK
versions by the copyright holder's decision; debug builds do not, and an
explicit opt-out produces a release package without them. The copyright holder
has taken responsibility for confirming each vendor SDK's redistribution terms;
until written confirmation exists, the packaged notices state that those terms
are pending. The exception itself still grants no rights in the SDKs.

The Linux client contains no usage-statistics SDK, so this exception does not
apply to it and the AppImage does not include its text.

## RawLab Official Modules Linking Exception

The [RawLab Official Modules Linking Exception](../../LICENSE-RAWLAB-ANALOG-EXCEPTION)
is an additional permission under GPLv3 section 7, version 1.0 dated
11 December 2026. GPLv3 remains the base license. It covers only RawLab's
original code, and continues to cover linking with the Google Play Billing
Library used by Android builds distributed through Google Play as well as any
external module registered through the public extension interface. It does not
cover third-party code.

The RawLab Analog film & optics engine (`lutools/src/analog/`) is open-source
(`GPL-3.0-only`) and statically linked directly into `lutools`. The core, the
Analog engine, and its LGPL libraries are built entirely from open-source code,
so users can replace an LGPL library and rebuild with no closed-source module.
The exception grants no rights in the Covered Components, and their own licenses,
notices and source obligations still apply. Packages include the exception text
as `RawLab-Analog-Exception.txt`.

## Third-Party Code and Resources

This change does not relicense third-party components or bundled resources.
Keep their license texts and attribution with redistributed copies:

- [macOS dependency notices](../../RawLabMac/Resources/ThirdPartyNotices.md)
- [Windows dependency notices](../../RawLabWindows/ThirdPartyNotices.md)
- [Android dependency notices](../../RawLabAndroid/app/src/main/notices/ThirdPartyNotices.txt)
- [iOS dependency notices](../../lutools/platform/ios/ThirdPartyNotices.md)
- [Linux dependency notices](../../RawLabLinux/ThirdPartyNotices.md)

LibRaw is used under its LGPL option, with its CDDL alternative and copyright
notice also retained. Its corresponding patched source is supplied with the
release. OpenCV, wavelib, Adobe-derived code, calibration data, ExifTool,
runtime libraries and LUTs retain their respective notices.

The local Nikon HE decoder is LGPL 2.1, adapted from dnglab and LibRaw PR 826;
it is not covered by LibRaw's alternative CDDL license. Its provenance and
modifications are recorded in [the decoder notice](../../lutools/third_party/nikon_he/README.md).
The notice and full license accompany all native clients and patched LibRaw
source packages. Adobe DNG Converter is a development reference only, not a
distributed component or runtime dependency.

Sony ARW6 decoding is backported from pinned LibRaw source under its original
LGPL/CDDL terms. Sigma X3F tools retain Roland Karlsson's BSD-style notice.
JPEG-compressed DNG uses libjpeg-turbo 3.1.3 with its IJG/BSD/zlib notices.
PNG export uses libspng 0.7.4 (`BSD-2-Clause AND libpng-2.0`), with its BSD-2-Clause and libpng-2.0 notices retained.
Source revisions and format boundaries are recorded in
[RAW format support](raw-format-support.md). Their notices accompany all native clients.

Profile-based lens correction uses unmodified Lensfun 0.3.4 (LGPL-3.0).
The vendored DB1 snapshot is separately licensed under CC BY-SA 3.0, with its
provenance, attribution and original license retained in
[the Lensfun dependency directory](../../lutools/third_party/lensfun/README.md).
macOS packages also retain the GLib, proxy-libintl and PCRE2 runtime notices.
iOS, Android and Windows statically link target-built Lensfun/GLib/PCRE2 and
proxy-libintl; Android also links GNU libiconv/libcharset, Windows bundled TRE.
The Linux AppImage carries Ubuntu's Lensfun, GLib and PCRE2 packages.
Their original license texts accompany the clients. Pinned source URLs, hashes,
the iOS GLib availability-probe adjustment and complete rebuild commands live in
`lutools/cmake/lens-dependencies.json`, `build-lens-dependencies.py` and
[the native platform notes](platforms/lens-correction.md). Preserve those sources
and the application's corresponding source when redistributing a binary.

The optional edit JSON CLI adapter uses unmodified nlohmann JSON 3.12.0 (MIT).
Its source and license are retained in
[the dependency directory](../../lutools/third_party/nlohmann/README.md).
CLI installations include its MIT license; native clients do not link this adapter.

Unified edit and preset WAL persistence statically compiles the vendored SQLite
3.54.1 amalgamation (`3540100`, Public Domain Dedication, SHA-256
`0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9`). Source
provenance and author dedication are retained in
[the SQLite dependency directory](../../lutools/third_party/sqlite3/README.md)
and [NOTICE](../../lutools/third_party/sqlite3/NOTICE). Runtime dynamic-dispatch
SIMD kernels reuse Google Highway (`Apache-2.0` / `BSD-3-Clause`) from the
already-pinned Adobe DNG SDK 1.7.1 Build 2724 source archive
(`lutools/cmake/highway.cmake`), retaining `Highway-LICENSE.txt` and
`Highway-LICENSE-BSD3.txt` alongside the DNG SDK notices.

Adobe XMP read-only import statically compiles unmodified vendored pugixml
1.15 (MIT, source tarball SHA-256
`655ade57fa703fb421c2eb9a0113b5064bddb145d415dd1f88c79353d90d511a`). Source
provenance and license text are retained in
[the pugixml dependency directory](../../lutools/third_party/pugixml/README.md)
and [LICENSE.md](../../lutools/third_party/pugixml/LICENSE.md), and client
packages include its MIT notice (`pugixml/LICENSE.md` or `pugixml-LICENSE.md`).

The 14 master recipe tables (`RawLabMac/Resources/MasterRecipes/*.cube`; 13
active plus 1 retired table retained for existing legacy edits) are
RawLab's existing authored looks, refined with the script in
[master-recipes-v2](../archive/experiments/master-recipes-v2/README.md) and the
[CanonCGT](https://github.com/Jinwon-Ko/CanonCGT) model (Apache-2.0). Only the
tables are shipped, not the model, its weights or reference photographs. They do
not recover the original recipes of the photographers named in some file names.

## DualDn Models and Desktop Inference Runtimes

Apple Silicon macOS and Windows release packages include the inference runtimes
(ONNX Runtime 1.23.2 on macOS; ONNX Runtime DirectML 1.23.0 and DirectML 1.15.4
on Windows) and `ai-model-catalog.json`, but **do not distribute DualDn or
Restormer model weights**. Intel macOS packages contain no AI runtime or models.
A Linux AppImage built with AI denoise carries ONNX Runtime 1.28.3 and its WebGPU
plugin 0.2.1, and never model weights.
Users who enable AI denoise trigger an explicit on-demand in-app download
(including users updating from an earlier version that bundled the models). The
original DualDn weights and converted ONNX/Core ML resources retain
[CC BY-NC 4.0](https://creativecommons.org/licenses/by-nc/4.0/). The separate
Restormer generic RGB model retains its upstream Academic Public License for
noncommercial use. Neither becomes GPL-licensed when downloaded for or used with
RawLab. Redistribution of the external model packages must preserve the supplied
attribution, license link, source and conversion notices, and remain within the
model license's noncommercial terms. Free availability of RawLab does not grant
commercial model rights to downstream users.

Model revision, original weight SHA-256, conversion protocol and packaging
boundaries are recorded in [the DualDn contract](../architecture/dualdn-inline-denoise.md).
The catalog pins the exact converted package checksums, and each downloadable
model archive retains its upstream license files. The separate CI numerical
replay tensor archive (`scripts/ci/ai-replay-tensors.json`, hosted on `assets-v1`
and not shipped inside release applications) holds deterministic seeded random
inputs and expected model outputs produced from the DualDn and Restormer
checkpoints by `lutools/tools/dualdn/export.py` and `export_restormer.py`; those
model outputs carry the same upstream noncommercial terms (DualDn CC BY-NC 4.0
and Restormer Academic Public License) and are assembled only alongside the
verified model archive and its license files. ONNX Runtime, DirectML, Restormer
source, Sparkle and Velopack keep their separate component licenses in the
desktop dependency notices.

## Subject Selection Model and Runtime

Subject selection on Android, Linux and Windows uses ONNX conversions of
[BiRefNet_lite](https://huggingface.co/ZhengPeng7/BiRefNet_lite), revision
`2ae66b9b0d60c56f52edeb37328a1fa5e425bfcc`. Applications do not include the
model. The catalog pins one download per platform and quality level, and each
download contains the MIT licence and `BiRefNet-NOTICE.txt`. The conversion is
reproducible with `lutools/tools/subject_mask/export.py`.

The author publishes the code and the weights under MIT and has written that, in
his view, this covers commercial use. The model card names DIS-TR, a part of
DIS5K, as the training data. The
[DIS5K terms](https://github.com/xuebinqin/DIS/blob/main/DIS5K-Dataset-Terms-of-Use.pdf)
allow non-commercial research and education only, the ImageNet weights that the
backbone starts from have a similar limit, and the author has no commercial
permission for DIS5K
([issue 331](https://github.com/ZhengPeng7/BiRefNet/issues/331),
[issue 306](https://github.com/ZhengPeng7/BiRefNet/issues/306)). Whether data set
terms bind trained weights is not settled. This section records the facts and is
not legal advice.

Android builds that support subject selection include ONNX Runtime 1.31.1 (MIT)
with Dawn (BSD 3-Clause), built from unmodified source by
`RawLabAndroid/scripts/build-onnxruntime.sh`. Their notices are in the
application under `licenses/onnxruntime`.

## Object Selection Model

Object selection uses conversions of the SAM 2.1 Hiera small checkpoint from
[facebookresearch/sam2](https://github.com/facebookresearch/sam2), revision
`2b90b9f5ceec907a1c18123530e92e794ad901a4`: Core ML for macOS and iOS, ONNX for
Android, Linux and Windows. The project states that its Apache License 2.0
covers the checkpoints. Applications do not include the model. The catalog pins
one download for each form, and each download contains the full licence and
`SAM2-NOTICE.txt`, which lists what was changed. The conversions come from
`lutools/tools/object_mask/export.py` and `coreml.py`; the ONNX files are
reproducible byte for byte, the compiled Core ML files are not.

On Android, Linux and Windows the edges of a selection are refined with the
BiRefNet_lite models described above, macOS and iOS use the Vision framework.

## Historical MIT Notice

Earlier RawLab releases were published under MIT. Their published license is
not retroactively replaced. The following original notice is retained for
pre-v0.5.0 code incorporated into this GPLv3 distribution:

```text
MIT License

Copyright (c) 2026 RawLab contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

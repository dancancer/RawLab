# Manual & Mirror Installation Guide for AI Models

[English](ai-model-installation.md) | [简体中文](ai-model-installation.zh-CN.md)

Official RawLab release packages ship only the inference runtimes and `ai-model-catalog.json` — **model weights are not bundled**. By default, RawLab downloads weights on demand in-app from GitHub Releases on first use:

- **AI Denoise** (`rawlab-ai-denoise-v2`: `Fast` Ansel + `Quality` DualDn RAW + NAFNet)
- **Select Subject** (`BiRefNet lite` on Windows, Linux beta, and Android; Mac, iPhone, and iPad use Apple's built-in Vision framework with no download)
- **Select Object** (`SAM 2.1 small`: Core ML on Apple platforms, ONNX on Windows, Linux beta, and Android)

If GitHub Releases is slow, blocked, or offline on your network, desktop users (**Apple Silicon macOS**, **Windows x64**, and **Linux x86_64 beta**) can install all of these models via the **cloud mirrors / GitHub Release proxies** and **offline installation steps** below (AI Denoise on macOS and Windows supports the one-click scripts in [section 2](#2-recommended-one-click-downloader--offline-installer); all models support manual extraction in [section 3](#3-manual-installation-without-scripts)). Mobile apps (iPhone, iPad, and Android) store models inside private app sandboxes and download them inside the app.

> **Platform Scope & Licenses**:
> - **AI Denoise**: Supported on **Apple Silicon (`arm64`) Macs (macOS 14.4+, Core ML GPU)**, **Windows x64 (hardware D3D12 GPU with DirectML)**, and **Linux x86_64 beta (hardware GPU with a Vulkan driver; see [section 5](#5-linux-beta))** with no CPU neural fallback. Intel macOS, iOS, and Android do not include AI denoise.
> - **Select Subject**: Built-in Apple Vision on Mac, iPhone, and iPad (no download). Windows x64, Linux beta, and Android (ARM64 only) use **BiRefNet lite** (three detail levels, downloaded per level); see [section 6](#6-models-for-select-subject--select-object).
> - **Select Object**: **SAM 2.1 small (Core ML)** on Apple Silicon Macs (macOS 14.4+), iPhone, and iPad (not supported on Intel Macs); **SAM 2.1 small (ONNX)** on Windows x64, Linux beta, and Android (ARM64 only). Hardware acceleration only, no CPU fallback; see [section 6](#6-models-for-select-subject--select-object).
> - **Strict Verification**: RawLab enforces **SHA-256 verification** on every archive, `manifest.json`, weight file, and license file against `ai-model-catalog.json`; arbitrary third-party weights cannot be substituted.
> - **Upstream Licenses**: **Ansel (GPL-3.0)**, **NAFNet (MIT)**, **DualDn (CC BY-NC 4.0, noncommercial use only)**, **BiRefNet lite (MIT)**, and **SAM 2.1 (Apache-2.0)**. See [Licensing & Attribution](../reference/licensing.md).

---

## 1. Download Sources & Checksums

Canonical package metadata is pinned in [Shared/ai-models/catalog.json](../../Shared/ai-models/catalog.json):

### Mainland China Cloud Mirrors (Offline Download)

The shared folders below host the `.tar.gz` archives for **AI Denoise**, **Select Object**, and **Select Subject** (keep the original `.tar.gz` files intact — do not let your browser or file manager auto-extract them before installing):

- **Baidu Pan (百度网盘)**: https://pan.baidu.com/s/1sV6jlxFMW4RbIhZdmLTX5g?pwd=rwlb (passcode: `rwlb`)
- **Quark Pan (夸克网盘)**: https://pan.quark.cn/s/694a35db02f7

Archives to pick for your platform:

- **macOS (Apple Silicon)**: `rawlab-ai-macos-arm64-...tar.gz` (AI Denoise) + `rawlab-ai-object-mask-coreml-...tar.gz` (Select Object). Select Subject uses built-in macOS Vision and needs no download.
- **Windows (x64)**: `rawlab-ai-windows-x64-...tar.gz` (AI Denoise) + `rawlab-ai-object-mask-onnx-mixed-...tar.gz` (Select Object) + `rawlab-ai-subject-mask-directml-1024-...tar.gz` (Select Subject default Detailed tier; `768` and `512` are optional low-VRAM fallback tiers).
- **Linux (x86_64 beta)**: `rawlab-ai-windows-x64-...tar.gz` (AI Denoise, shared with Windows) + `rawlab-ai-object-mask-onnx-mixed-...tar.gz` (Select Object) + `rawlab-ai-subject-mask-webgpu-1024-...tar.gz` (Select Subject default Detailed tier; `768` and `512` are optional low-VRAM fallback tiers).

### Official GitHub Releases & Checksums

#### AI Denoise (`rawlab-ai-denoise-v2`)

| Platform (Catalog Key) | Archive | Archive Size | Unpacked Size | `archiveSha256` | `manifestSha256` (Standard Folder Name) |
| --- | --- | --- | --- | --- | --- |
| **macOS (Apple Silicon)** (`macos-arm64`) | [`rawlab-ai-macos-arm64-03eb83b91343.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-macos-arm64-03eb83b91343.tar.gz) | ~124 MB (`123823298` B) | ~135 MB | `03eb83b9134304f0795d9b6ac5ddf970f0cea20c7dbd4f6378a166574e0516ec` | `01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4` |
| **Windows (x64) / Linux beta** (`windows-x64`) | [`rawlab-ai-windows-x64-1b821f236e91.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-windows-x64-1b821f236e91.tar.gz) | ~249 MB (`248803849` B) | ~269 MB | `1b821f236e91122b6abdbe7e67d860a73735cb36b31789c35b58ab0d7475dbdd` | `2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a` |

#### Select Object (`SAM 2.1 small`)

| Platform (Catalog Key) | Archive | Archive Size | Unpacked Size | `archiveSha256` | `manifestSha256` (Standard Folder Name) |
| --- | --- | --- | --- | --- | --- |
| **macOS (Apple Silicon) / iOS / iPadOS** (`object-mask-coreml`) | [`rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz) | ~85 MB (`84502314` B) | ~92 MB | `c5877e89e4109b20bbcca459c44879781ca6231c40325f700912345f9f35579e` | `2590a84ad2532dc53d4230cce70379e04ad8ff9f7f882ca5d90bc61c1c65e893` |
| **Windows (x64) / Linux beta / Android ARM64** (`object-mask-onnx-mixed`) | [`rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz) | ~73 MB (`73439778` B) | ~80 MB | `18eb3d2d600815bf7fa75bf6c0b041d3ef6d7d53e5535a8bc632899094714117` | `b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd` |

#### Select Subject (`BiRefNet lite` — no download on macOS / iOS / iPadOS)

Windows and Linux start with the **Detailed (`1024`)** tier by default and step down to **Balanced (`768`)** or **Fast (`512`)** only when graphics memory is short. Most GPUs only need the `1024` tier.

| Platform & Tier (Catalog Key) | Archive | Archive Size | Unpacked Size | `archiveSha256` | `manifestSha256` (Standard Folder Name) |
| --- | --- | --- | --- | --- | --- |
| **Windows — Detailed / Default** (`subject-mask-directml-1024`) | [`rawlab-ai-subject-mask-directml-1024-0ccd8d9c202b.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-directml-1024-0ccd8d9c202b.tar.gz) | ~82 MB (`81908012` B) | ~103 MB | `0ccd8d9c202bfec9e1c272793bb3294c72b314aece3a20adb2a46c412c1d43c4` | `722f009b906004ae076b6cd4a50a8a1a50572afb9648ebae904a734629b33b28` |
| **Windows — Balanced (low-VRAM fallback)** (`subject-mask-directml-768`) | [`rawlab-ai-subject-mask-directml-768-62eda36a8ef3.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-directml-768-62eda36a8ef3.tar.gz) | ~82 MB (`81902106` B) | ~98 MB | `62eda36a8ef37581a5ae8b6f6ad809fbeaad22e338a24c13948d5d2d75cde1c0` | `97f5705b36829f7f0d4448b244e29997d7d6c7c5501665eb8093ffad80ccd022` |
| **Windows — Fast (low-VRAM fallback)** (`subject-mask-directml-512`) | [`rawlab-ai-subject-mask-directml-512-5107ab72a566.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-directml-512-5107ab72a566.tar.gz) | ~82 MB (`81895661` B) | ~94 MB | `5107ab72a566b0f5b1cb86db27e71469cddab8a7f641372ff936cf53c7bacf61` | `6600411a7068c61e6b77507584023e2c34b1c169ad70c22c17d984cf67f5e3ec` |
| **Linux beta / Android — Detailed / Default** (`subject-mask-webgpu-1024`) | [`rawlab-ai-subject-mask-webgpu-1024-eb12ebaa5e8b.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-webgpu-1024-eb12ebaa5e8b.tar.gz) | ~82 MB (`81862212` B) | ~102 MB | `eb12ebaa5e8b0b65d68482bab62521a9c563fdddd4b7f8ee949c97c278ecff22` | `720355b0bd757f02764c19ec4426bd260f95dca7557a46eb5904b51918d3878a` |
| **Linux beta / Android — Balanced (low-VRAM fallback)** (`subject-mask-webgpu-768`) | [`rawlab-ai-subject-mask-webgpu-768-cd555cd0a04a.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-webgpu-768-cd555cd0a04a.tar.gz) | ~82 MB (`81853078` B) | ~97 MB | `cd555cd0a04aba58bcac802bb4268cdf123031983fced03dc0aeeab06e4188a1` | `97141abcd90e4536f0e80b3a995cd7d0c2e54f68711e5e5ee4bc21a8ebed8e8c` |
| **Linux beta / Android — Fast (low-VRAM fallback)** (`subject-mask-webgpu-512`) | [`rawlab-ai-subject-mask-webgpu-512-c0c3bfd82c56.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-webgpu-512-c0c3bfd82c56.tar.gz) | ~82 MB (`81848257` B) | ~93 MB | `c0c3bfd82c560efa3cb18f9793bcc832c3846b370caa6deb304f01fa933936ae` | `5e4a741e1026f4a0fdf5249d6349f35b2c683bc8d19bd3f0237b44d260532f44` |

### About GitHub Release Mirrors

RawLab ships pre-converted Core ML (`.mlmodelc`) and ONNX/DirectML/WebGPU (`.onnx`) archives pinned by exact SHA-256 rather than raw upstream `.pth` checkpoints, so generic ModelScope / HF-Mirror checkpoints cannot be dropped in directly.

The verified GitHub Release proxy prefixes below are built into the AI Denoise installer scripts in section 2, and can also be prepended to any GitHub Releases URL above for direct `curl` or browser download (for example `curl -fL "https://gh-proxy.org/<GitHub-Release-URL>" -o <archive>.tar.gz`):

1. `https://gh-proxy.org/`
2. `https://hk.gh-proxy.org/`
3. `https://gh-proxy.com/`
4. `https://ghproxy.net/`
5. Direct `https://github.com/dancancer/RawLab/releases/download/assets-v1/...`

> **Security**: Mirrors are used strictly as transport. Always verify the exact byte length and `archiveSha256` from the tables above before extracting (the AI Denoise scripts verify both the archive and every unpacked file automatically). If all public mirrors are unreachable, download the `.tar.gz` archives from Baidu Pan / Quark Pan above.

---

## 2. Recommended: One-Click Downloader & Offline Installer

> **Scope**: The one-click scripts below currently install the **AI Denoise (`rawlab-ai-denoise-v2`)** package on **macOS (Apple Silicon)** and **Windows (x64)**. For **Select Object**, **Select Subject**, or **Linux**, download the `.tar.gz` archives from section 1 and extract them using the commands in [section 3](#3-manual-installation-without-scripts).

Zero-dependency scripts (no Python required):

- macOS: [scripts/assets/install-ai-models.sh](../../scripts/assets/install-ai-models.sh)
- Windows: [scripts/assets/install-ai-models.ps1](../../scripts/assets/install-ai-models.ps1)

Both scripts automatically detect `ai-model-catalog.json` from an installed RawLab app or repository checkout (falling back to embedded defaults).

### macOS (Apple Silicon)

```bash
# Auto-download AI Denoise via mirrors (with direct GitHub fallback) and install to the standard folder:
bash scripts/assets/install-ai-models.sh

# Without a repository clone, fetch the script first:
curl -fsSL https://gh-proxy.org/https://raw.githubusercontent.com/dancancer/RawLab/main/scripts/assets/install-ai-models.sh -o install-ai-models.sh
bash install-ai-models.sh

# Or install offline from a locally downloaded .tar.gz (Baidu Pan / Quark Pan):
bash scripts/assets/install-ai-models.sh \
  --archive ~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz

# Useful options:
bash scripts/assets/install-ai-models.sh --direct                       # GitHub Releases only
bash scripts/assets/install-ai-models.sh --mirror https://gh-proxy.org/ # Prefer custom mirror prefix
bash scripts/assets/install-ai-models.sh --url https://host/archive.tar.gz
bash scripts/assets/install-ai-models.sh --dest ~/Models/RawLabAI       # Custom folder (Method 2)
bash scripts/assets/install-ai-models.sh --check                        # Check install status only
bash scripts/assets/install-ai-models.sh --dry-run                      # Preview URLs and paths without writing
```

### Windows (x64 PowerShell)

```powershell
# Auto-download AI Denoise via mirrors (with direct GitHub fallback) and install to the standard folder:
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1

# Without a repository clone, fetch the script first:
curl.exe -fsSL https://gh-proxy.org/https://raw.githubusercontent.com/dancancer/RawLab/main/scripts/assets/install-ai-models.ps1 -o install-ai-models.ps1
powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1

# Or install offline from a locally downloaded .tar.gz (Baidu Pan / Quark Pan):
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 `
  -Archive "$env:USERPROFILE\Downloads\rawlab-ai-windows-x64-1b821f236e91.tar.gz"

# Useful options:
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Direct
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Mirror "https://gh-proxy.org/"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Url "https://host/archive.tar.gz"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Dest "D:\Models\RawLabAI"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Check
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -DryRun
```

---

## 3. Manual Installation (Without Scripts)

> **Important Directory Layout**:
> - **AI Denoise**: `<AIRoot>/DualDn/<manifestSha256>/`
> - **Select Object**: `<AIRoot>/ObjectMask/<manifestSha256>/`
> - **Select Subject** (Windows / Linux): `<AIRoot>/SubjectMask/<catalogKey>/<manifestSha256>/` (**includes** an intermediate `<catalogKey>` folder such as `subject-mask-directml-1024` or `subject-mask-webgpu-1024`)
> - `manifest.json` must sit **directly inside `<manifestSha256>/`** with no extra wrapper folder.

### Method 1: Extract to the Standard Model Directory (Recommended — All Models)

Behaves identically to in-app download and supports viewing disk usage or removing models from Settings. The commands below assume you downloaded the `.tar.gz` archives into your `Downloads` folder (from Baidu Pan / Quark Pan, GitHub Releases, or via `curl -fL "https://gh-proxy.org/<GitHub-Release-URL>" -o ~/Downloads/<archive>.tar.gz`).

#### macOS (Apple Silicon)

`<AIRoot>` is `~/Library/Application Support/RawLab/AI` (**Select Subject** uses built-in Vision and requires no files):

- **AI Denoise**: `~/Library/Application Support/RawLab/AI/DualDn/01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4/`
- **Select Object**: `~/Library/Application Support/RawLab/AI/ObjectMask/2590a84ad2532dc53d4230cce70379e04ad8ff9f7f882ca5d90bc61c1c65e893/`

```bash
# 1) AI Denoise (expected SHA-256: 03eb83b9134304f0795d9b6ac5ddf970f0cea20c7dbd4f6378a166574e0516ec)
DENOISE_ARCHIVE=~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz
shasum -a 256 "$DENOISE_ARCHIVE"
DENOISE_DST="$HOME/Library/Application Support/RawLab/AI/DualDn/01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4"
mkdir -p "$DENOISE_DST"
COPYFILE_DISABLE=1 /usr/bin/tar -xzf "$DENOISE_ARCHIVE" -C "$DENOISE_DST" \
  --no-same-permissions --no-same-owner --no-xattrs --no-acls --no-fflags --no-mac-metadata

# 2) Select Object (optional mirror download:
#    curl -fL "https://gh-proxy.org/https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz" -o ~/Downloads/rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz )
#    Expected SHA-256: c5877e89e4109b20bbcca459c44879781ca6231c40325f700912345f9f35579e
OBJ_ARCHIVE=~/Downloads/rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz
shasum -a 256 "$OBJ_ARCHIVE"
OBJ_DST="$HOME/Library/Application Support/RawLab/AI/ObjectMask/2590a84ad2532dc53d4230cce70379e04ad8ff9f7f882ca5d90bc61c1c65e893"
mkdir -p "$OBJ_DST"
COPYFILE_DISABLE=1 /usr/bin/tar -xzf "$OBJ_ARCHIVE" -C "$OBJ_DST" \
  --no-same-permissions --no-same-owner --no-xattrs --no-acls --no-fflags --no-mac-metadata
```

Expected unpacked structure:

```text
DualDn/01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4/
├── manifest.json / Ansel-LICENSE.txt / DualDn-LICENSE.txt / NAFNet-LICENSE.txt
└── ansel_coarse_bayer.mlmodelc/ ... raw.mlmodelc/

ObjectMask/2590a84ad2532dc53d4230cce70379e04ad8ff9f7f882ca5d90bc61c1c65e893/
├── manifest.json
├── SAM2-LICENSE.txt
├── SAM2-NOTICE.txt
├── encoder.mlmodelc/
└── decoder.mlmodelc/
```

#### Windows (x64)

`<AIRoot>` is `%LOCALAPPDATA%\RawLab\AI` *(if `RAWLAB_APPDATA_ROOT` is set, replace `%LOCALAPPDATA%\RawLab` with `%RAWLAB_APPDATA_ROOT%`)*:

- **AI Denoise**: `%LOCALAPPDATA%\RawLab\AI\DualDn\2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a\`
- **Select Object**: `%LOCALAPPDATA%\RawLab\AI\ObjectMask\b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd\`
- **Select Subject — Detailed / Default (`1024`)**: `%LOCALAPPDATA%\RawLab\AI\SubjectMask\subject-mask-directml-1024\722f009b906004ae076b6cd4a50a8a1a50572afb9648ebae904a734629b33b28\`
- **Select Subject — Balanced (`768`, optional)**: `%LOCALAPPDATA%\RawLab\AI\SubjectMask\subject-mask-directml-768\97f5705b36829f7f0d4448b244e29997d7d6c7c5501665eb8093ffad80ccd022\`
- **Select Subject — Fast (`512`, optional)**: `%LOCALAPPDATA%\RawLab\AI\SubjectMask\subject-mask-directml-512\6600411a7068c61e6b77507584023e2c34b1c169ad70c22c17d984cf67f5e3ec\`

```powershell
# 1) AI Denoise (expected SHA-256: 1b821f236e91122b6abdbe7e67d860a73735cb36b31789c35b58ab0d7475dbdd)
$denoiseArchive = "$env:USERPROFILE\Downloads\rawlab-ai-windows-x64-1b821f236e91.tar.gz"
(Get-FileHash -Algorithm SHA256 $denoiseArchive).Hash.ToLower()
$denoiseDst = "$env:LOCALAPPDATA\RawLab\AI\DualDn\2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a"
New-Item -ItemType Directory -Force -Path $denoiseDst | Out-Null
tar.exe -xzf $denoiseArchive -C $denoiseDst

# 2) Select Object (expected SHA-256: 18eb3d2d600815bf7fa75bf6c0b041d3ef6d7d53e5535a8bc632899094714117)
$objArchive = "$env:USERPROFILE\Downloads\rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz"
(Get-FileHash -Algorithm SHA256 $objArchive).Hash.ToLower()
$objDst = "$env:LOCALAPPDATA\RawLab\AI\ObjectMask\b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd"
New-Item -ItemType Directory -Force -Path $objDst | Out-Null
tar.exe -xzf $objArchive -C $objDst

# 3) Select Subject (default 1024 Detailed tier; expected SHA-256: 0ccd8d9c202bfec9e1c272793bb3294c72b314aece3a20adb2a46c412c1d43c4)
$subjArchive = "$env:USERPROFILE\Downloads\rawlab-ai-subject-mask-directml-1024-0ccd8d9c202b.tar.gz"
(Get-FileHash -Algorithm SHA256 $subjArchive).Hash.ToLower()
$subjDst = "$env:LOCALAPPDATA\RawLab\AI\SubjectMask\subject-mask-directml-1024\722f009b906004ae076b6cd4a50a8a1a50572afb9648ebae904a734629b33b28"
New-Item -ItemType Directory -Force -Path $subjDst | Out-Null
tar.exe -xzf $subjArchive -C $subjDst
```

#### Linux (x86_64 Beta)

`<AIRoot>` defaults to `~/.local/share/RawLab/AI` *(or `$RAWLAB_DATA_DIR/AI` if `RAWLAB_DATA_DIR` is set, or `$XDG_DATA_HOME/RawLab/AI` if `XDG_DATA_HOME` is set)*:

- **AI Denoise**: `~/.local/share/RawLab/AI/DualDn/2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a/`
- **Select Object**: `~/.local/share/RawLab/AI/ObjectMask/b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd/`
- **Select Subject — Detailed / Default (`1024`)**: `~/.local/share/RawLab/AI/SubjectMask/subject-mask-webgpu-1024/720355b0bd757f02764c19ec4426bd260f95dca7557a46eb5904b51918d3878a/`
- **Select Subject — Balanced (`768`, optional)**: `~/.local/share/RawLab/AI/SubjectMask/subject-mask-webgpu-768/97141abcd90e4536f0e80b3a995cd7d0c2e54f68711e5e5ee4bc21a8ebed8e8c/`
- **Select Subject — Fast (`512`, optional)**: `~/.local/share/RawLab/AI/SubjectMask/subject-mask-webgpu-512/5e4a741e1026f4a0fdf5249d6349f35b2c683bc8d19bd3f0237b44d260532f44/`

```bash
AI_ROOT="$HOME/.local/share/RawLab/AI"

# 1) AI Denoise (can also be imported directly via View -> AI Denoise Model Package... -> Import Model Package...)
sha256sum ~/Downloads/rawlab-ai-windows-x64-1b821f236e91.tar.gz
mkdir -p "$AI_ROOT/DualDn/2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a"
tar -xzf ~/Downloads/rawlab-ai-windows-x64-1b821f236e91.tar.gz \
  -C "$AI_ROOT/DualDn/2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a" \
  --no-same-permissions --no-same-owner

# 2) Select Object
sha256sum ~/Downloads/rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz
mkdir -p "$AI_ROOT/ObjectMask/b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd"
tar -xzf ~/Downloads/rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz \
  -C "$AI_ROOT/ObjectMask/b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd" \
  --no-same-permissions --no-same-owner

# 3) Select Subject (default 1024 Detailed tier; substitute 768/512 keys and manifestSha256 if needed)
sha256sum ~/Downloads/rawlab-ai-subject-mask-webgpu-1024-eb12ebaa5e8b.tar.gz
mkdir -p "$AI_ROOT/SubjectMask/subject-mask-webgpu-1024/720355b0bd757f02764c19ec4426bd260f95dca7557a46eb5904b51918d3878a"
tar -xzf ~/Downloads/rawlab-ai-subject-mask-webgpu-1024-eb12ebaa5e8b.tar.gz \
  -C "$AI_ROOT/SubjectMask/subject-mask-webgpu-1024/720355b0bd757f02764c19ec4426bd260f95dca7557a46eb5904b51918d3878a" \
  --no-same-permissions --no-same-owner
```

### Method 2: Custom Directory via `RAWLAB_AI_MODEL_OVERRIDE` (AI Denoise Only)

> **Scope**: `RAWLAB_AI_MODEL_OVERRIDE` applies **only to AI Denoise (`DualDn`)** on macOS, Windows, and Linux. Select Subject and Select Object always resolve from their standard directories in Method 1.

For AI Denoise, RawLab resolves the directory in this order: **Environment Override (Method 2) → Standard Downloaded Folder (Method 1) → App-Bundled Folder**. The directory name does not need to be `manifestSha256`, but `manifest.json` must still sit directly at its root.

#### macOS (Apple Silicon)

```bash
DST=~/Models/RawLabAI
mkdir -p "$DST"
COPYFILE_DISABLE=1 /usr/bin/tar -xzf ~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz -C "$DST" \
  --no-same-permissions --no-same-owner --no-xattrs --no-acls --no-fflags --no-mac-metadata

RAWLAB_AI_MODEL_OVERRIDE="$DST" open -a "RawLab Mac"
```

#### Windows (x64)

```powershell
$dst = "D:\Models\RawLabAI"
New-Item -ItemType Directory -Force -Path $dst | Out-Null
tar.exe -xzf "$env:USERPROFILE\Downloads\rawlab-ai-windows-x64-1b821f236e91.tar.gz" -C $dst

# Persist for your Windows user account (takes effect for newly launched RawLab instances):
setx RAWLAB_AI_MODEL_OVERRIDE "$dst"

# Or for the current PowerShell session only:
$env:RAWLAB_AI_MODEL_OVERRIDE = "$dst"
```

> **Note**: In Method 2, Settings hides the **Delete downloaded model** button for AI Denoise. Full SHA-256 verification still runs inside the native C++ core when AI denoise executes, and extra untracked files inside `.mlmodelc` directories on macOS are still rejected.

---

## 4. Activation & Troubleshooting

Quit and **restart RawLab** after placing the files:

- **AI Denoise**: Confirm **Settings → Performance & AI** (**View → AI Denoise Model Package…** on Linux) or **Detail → Denoise** shows the model as installed.
- **Select Subject / Select Object**: Open the **Local Masks** panel and click **Select Subject** or **Select Object** — it should run immediately without prompting to download (and Settings shows the installed model size).

| Symptom | Likely Cause | Fix |
| --- | --- | --- |
| App still prompts to download a model | Wrong `manifestSha256` folder name, double-nested directory, missing `<catalogKey>` subfolder under `SubjectMask/` (e.g. `SubjectMask/subject-mask-directml-1024/<manifestSha256>/`), or OS junk files (`.DS_Store`, `._*`, `Thumbs.db`, `desktop.ini`) | Verify the standard path in section 3 (note `SubjectMask` has `<catalogKey>` before `<manifestSha256>`), remove hidden OS files, or re-extract (for AI Denoise you can run `--archive` / `-Archive`) |
| First use of Select Object reports incomplete/corrupted files and deletes the folder, or AI Denoise fails with `Untracked Core ML resource` / SHA-256 error | Select Object performs full SHA-256 verification on first use per launch and removes damaged folders automatically; Finder wrote `.DS_Store` or xattrs inside `.mlmodelc`, or archive is corrupted | Do not browse `.mlmodelc` in Finder; re-verify archive SHA-256 and extract with `COPYFILE_DISABLE=1 /usr/bin/tar --no-xattrs --no-mac-metadata` |
| Symlinked model folder is ignored | RawLab rejects symlinks and multi-link hard links | Store regular files directly in the destination folder |
| Models stop working after upgrading RawLab | Newer release updated `ai-model-catalog.json` and `manifestSha256` | Download the updated archives and inspect the new `manifestSha256` in `ai-model-catalog.json` (for AI Denoise you can re-run the installer script) |
| Feature unavailable on this machine | Intel Mac (no AI Denoise or Select Object), non-DirectML GPU, missing Vulkan driver, or mobile platform limits | Check platform requirements in [section 5](#5-linux-beta), [section 6](#6-models-for-select-subject--select-object), [Installation Guide](installation.md), and [User Manual](user-manual.md) |

---

## 5. Linux Beta

The Linux beta is first published with 0.19.0. Its download can run AI denoise, Select Subject, and Select Object, but does not contain the models. AI denoise uses the same `windows-x64` package as Windows; Select Object uses `object-mask-onnx-mixed`; Select Subject uses `subject-mask-webgpu-{1024,768,512}`.

Installation and offline import:

1. **In-app download**: For AI denoise, open **View → AI Denoise Model Package…** and click **Download Models** (~249 MB). For Select Subject and Select Object, click the download button in the **Local Masks** panel on first use.
2. **In-app offline import (AI denoise only)**: Get the **Windows (x64)** archive from [section 1](#1-download-sources--checksums) and choose it via **View → AI Denoise Model Package… → Import Model Package…**. Do not extract it first.
3. **Offline manual extraction (all models)**: For **AI denoise**, **Select Object**, and **Select Subject**, download the `.tar.gz` archives from [section 1](#1-download-sources--checksums) (Baidu Pan / Quark Pan, GitHub Release mirrors, or GitHub Releases) and extract them into `~/.local/share/RawLab/AI/` as shown in [section 3](#3-manual-installation-without-scripts). The scripts in section 2 are for macOS and Windows AI denoise only and do not support Linux.

Models are stored under `~/.local/share/RawLab/AI/` (`DualDn/`, `ObjectMask/`, and `SubjectMask/<catalogKey>/`). To delete them, click the corresponding **Remove Downloaded Models** button in **View → AI Denoise Model Package…**.

Limits:

- AI denoise, Select Subject, and Select Object all require a hardware graphics card with a Vulkan driver and do not fall back to the processor. The rest of RawLab works without it.
- It has been tested only on one NVIDIA card (Tesla T10), not on AMD or Intel graphics.
- When the computer has two graphics cards, AI features stay off unless you choose one. Quit RawLab and start it from a terminal with the command below. If you added RawLab to the application menu, use `~/Applications/RawLab.AppImage` as the file name. For another card, replace `*nvidia*` with `*radeon*` (AMD) or `*intel*` (Intel). This has not been tested on a computer with two cards, and it does not help when both cards use the same driver, such as two AMD cards.

```bash
VK_LOADER_DRIVERS_SELECT='*nvidia*' ./RawLab-Linux-*-x86_64.AppImage
```

---

## 6. Models for Select Subject & Select Object

Both features are available from 0.19.0 on; to use them, see [section 8.2 of the User Manual](user-manual.md#82-select-subject--select-object-automatic-masks). The models are not in the installers. They can be downloaded in the masks panel on first use (once each), or installed offline on desktop platforms using the archives and manual extraction steps in this guide.

| Feature | Platforms | Model | Download | On Disk |
| --- | --- | --- | --- | --- |
| **Select Subject** | Mac, iPhone, iPad | Vision, built into the system, no download | — | — |
| **Select Subject** | Windows, Linux beta, Android (ARM64 only) | BiRefNet lite, three levels (default `1024`; low-VRAM fallbacks `768` / `512`), each a separate download | ~82 MB per level | ~93–103 MB per level |
| **Select Object** | Apple Silicon Mac (macOS 14.4+), iPhone, iPad | SAM 2.1 small (Core ML) | ~85 MB | ~92 MB |
| **Select Object** | Windows, Linux beta, Android (ARM64 only) | SAM 2.1 small (ONNX) | ~73 MB | ~80 MB |

- **Edges**: On Apple platforms, Select Object refines edges with Vision. On Windows, Linux, and Android it uses the Select Subject model if you have downloaded it; otherwise the Select Object model refines the edges itself and no other download is asked for.
- **Interrupted downloads**: Click download again inside the app to continue where it stopped. A file that fails verification is deleted and has to be downloaded again. iPhone, iPad, and Android tell you first when the network may charge for data.
- **Offline & mirror installation**:
  - **macOS (Apple Silicon), Windows, and Linux beta**: Download the `.tar.gz` archives from Baidu Pan / Quark Pan, GitHub Release mirrors, or GitHub Releases in [section 1](#1-download-sources--checksums), verify `archiveSha256`, and extract them into the standard directories in [section 3](#3-manual-installation-without-scripts). Note that the scripts in section 2 and Linux's **Import Model Package…** button are for AI denoise only.
  - **iPhone, iPad, and Android**: Models live inside private mobile app storage sandboxes and must be downloaded inside the app.
- **Graphics card**: The models run on hardware acceleration only, never on the processor. Windows and Linux use the graphics card you chose for AI denoise; on a Linux computer with two graphics cards, choose one as described in [section 5](#5-linux-beta).
- **Removal**: On Mac and Windows in **Settings → Performance & AI**, on iPhone and iPad in **Settings**, on Android in **Settings → Storage & Cache**, on Linux in **View → AI Denoise Model Package…**. Masks you have already made keep working.
- **Licenses**: BiRefNet lite is under the MIT license and SAM 2.1 under the Apache License 2.0. See [Licensing & Attribution](../reference/licensing.md#subject-selection-model-and-runtime).

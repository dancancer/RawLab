# Manual & Mirror Installation Guide for AI Denoise Models

[English](ai-model-installation.md) | [简体中文](ai-model-installation.zh-CN.md)

Official desktop release packages (Apple Silicon macOS and Windows x64) ship only the inference runtime and `ai-model-catalog.json` — **model weights are not bundled**. By default, RawLab downloads the `rawlab-ai-denoise-v2` package (`Fast` Ansel + `Quality` DualDn RAW + NAFNet) on demand from GitHub Releases when you enable AI denoise.

If GitHub Releases is slow, blocked, or offline on your network, use the **one-click downloader / offline installer scripts** or the **manual placement methods** below.

> **Platform Scope & Licenses**:
> - Supported on **Apple Silicon (`arm64`) Macs (macOS 14.4+, Core ML GPU)** and **Windows x64 (hardware D3D12 GPU with DirectML)** with no CPU neural fallback. Intel macOS, iOS, and Android do not include AI denoise.
> - The **Linux beta** (first published with 0.19.0) needs a hardware GPU with a Vulkan driver. Models are installed inside the app, not with the scripts below; see [section 5](#5-linux-beta).
> - **Select Subject** and **Select Object** use other models. They are downloaded inside the app, not with the scripts below; see [section 6](#6-models-for-select-subject--select-object).
> - RawLab enforces strict **SHA-256 verification** on every model and license file against `ai-model-catalog.json`; arbitrary third-party weights cannot be substituted.
> - Models keep their upstream licenses: **Ansel (GPL-3.0)**, **NAFNet (MIT)**, and **DualDn (CC BY-NC 4.0, noncommercial use only)**. See [Licensing & Attribution](../reference/licensing.md).

---

## 1. Download Sources & Checksums

Canonical package metadata is pinned in [Shared/ai-models/catalog.json](../../Shared/ai-models/catalog.json) (`rawlab-ai-denoise-v2`):

### Mainland China Cloud Mirrors (Offline Download)

- **Baidu Pan (百度网盘)**: https://pan.baidu.com/s/1sV6jlxFMW4RbIhZdmLTX5g?pwd=rwlb (passcode: `rwlb`)
- **Quark Pan (夸克网盘)**: https://pan.quark.cn/s/694a35db02f7

Download the `.tar.gz` archive matching your platform without letting your browser or Finder auto-extract it.

### Official GitHub Releases & Checksums

| Platform | Archive | Archive Size | Unpacked Size | `archiveSha256` | `manifestSha256` (Standard Folder Name) |
| --- | --- | --- | --- | --- | --- |
| **macOS (Apple Silicon)** | [`rawlab-ai-macos-arm64-03eb83b91343.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-macos-arm64-03eb83b91343.tar.gz) | ~124 MB (`123823298` B) | ~135 MB | `03eb83b9134304f0795d9b6ac5ddf970f0cea20c7dbd4f6378a166574e0516ec` | `01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4` |
| **Windows (x64)** | [`rawlab-ai-windows-x64-1b821f236e91.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-windows-x64-1b821f236e91.tar.gz) | ~249 MB (`248803849` B) | ~269 MB | `1b821f236e91122b6abdbe7e67d860a73735cb36b31789c35b58ab0d7475dbdd` | `2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a` |

### About GitHub Release Mirrors

RawLab ships pre-converted Core ML (`.mlmodelc`) and DirectML float16 (`.onnx`) archives pinned by exact SHA-256 rather than raw upstream `.pth` checkpoints, so generic ModelScope / HF-Mirror checkpoints cannot be dropped in directly.

The one-click installer scripts try verified GitHub Release proxy prefixes in order and fall back to direct GitHub Releases:

1. `https://gh-proxy.org/`
2. `https://hk.gh-proxy.org/`
3. `https://gh-proxy.com/`
4. `https://ghproxy.net/`
5. Direct `https://github.com/dancancer/RawLab/releases/download/assets-v1/...`

> **Security**: Mirrors are used strictly as transport. Both scripts verify the exact byte length and `archiveSha256` **before** extracting, and verify every unpacked file's SHA-256 **before** atomically committing the install directory. Any tampered or HTML error response is rejected automatically. If all public mirrors are unreachable, download the `.tar.gz` from Baidu Pan / Quark Pan above and pass `--archive` / `-Archive`.

---

## 2. Recommended: One-Click Downloader & Offline Installer

Zero-dependency scripts (no Python required):

- macOS: [scripts/assets/install-ai-models.sh](../../scripts/assets/install-ai-models.sh)
- Windows: [scripts/assets/install-ai-models.ps1](../../scripts/assets/install-ai-models.ps1)

Both scripts automatically detect `ai-model-catalog.json` from an installed RawLab app or repository checkout (falling back to embedded defaults).

### macOS (Apple Silicon)

```bash
# Auto-download via mirrors (with direct GitHub fallback) and install to the standard folder:
bash scripts/assets/install-ai-models.sh

# Or install offline from a locally downloaded .tar.gz (Baidu Pan / Quark Pan):
bash scripts/assets/install-ai-models.sh \
  --archive ~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz

# Useful options:
bash scripts/assets/install-ai-models.sh --direct                       # GitHub Releases only
bash scripts/assets/install-ai-models.sh --mirror https://gh-proxy.org/ # Prefer custom mirror prefix
bash scripts/assets/install-ai-models.sh --url https://host/archive.tar.gz
bash scripts/assets/install-ai-models.sh --dest ~/Models/RawLabAI       # Custom folder (Method 2)
bash scripts/assets/install-ai-models.sh --check                        # Check install status only
```

### Windows (x64 PowerShell)

```powershell
# Auto-download via mirrors (with direct GitHub fallback) and install to the standard folder:
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1

# Or install offline from a locally downloaded .tar.gz (Baidu Pan / Quark Pan):
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 `
  -Archive "$env:USERPROFILE\Downloads\rawlab-ai-windows-x64-1b821f236e91.tar.gz"

# Useful options:
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Direct
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Mirror "https://gh-proxy.org/"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Url "https://host/archive.tar.gz"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Dest "D:\Models\RawLabAI"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Check
```

---

## 3. Manual Installation (Without Scripts)

RawLab resolves the AI model directory in this priority order: **Environment Override (Method 2) → Standard Downloaded Folder (Method 1) → App-Bundled Folder**.

### Method 1: Extract to the Standard Model Directory (Recommended)

Path pattern: `<StorageRoot>/<manifestSha256>/` with `manifest.json` **directly inside** that folder (no extra wrapper folder). Behaves identically to in-app download and supports removing the model from **Settings → Performance & AI**.

#### macOS (Apple Silicon)

```bash
ARCHIVE=~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz
shasum -a 256 "$ARCHIVE"

DST="$HOME/Library/Application Support/RawLab/AI/DualDn/01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4"
mkdir -p "$DST"
/usr/bin/tar -xzf "$ARCHIVE" -C "$DST" \
  --no-same-permissions --no-same-owner --no-xattrs --no-acls --no-fflags --no-mac-metadata
```

#### Windows (x64)

*(If `RAWLAB_APPDATA_ROOT` is set, replace `%LOCALAPPDATA%\RawLab` with `%RAWLAB_APPDATA_ROOT%`.)*

```powershell
$archive = "$env:USERPROFILE\Downloads\rawlab-ai-windows-x64-1b821f236e91.tar.gz"
(Get-FileHash -Algorithm SHA256 $archive).Hash.ToLower()

$dst = "$env:LOCALAPPDATA\RawLab\AI\DualDn\2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a"
New-Item -ItemType Directory -Force -Path $dst | Out-Null
tar.exe -xzf $archive -C $dst
```

### Method 2: Custom Directory via `RAWLAB_AI_MODEL_OVERRIDE`

Useful when storing weights on another drive (e.g. `D:\`) or sharing one folder across builds. This takes **highest priority** and does not require naming the directory after `manifestSha256` (`manifest.json` must still sit directly at the root of the directory).

#### macOS (Apple Silicon)

```bash
DST=~/Models/RawLabAI
mkdir -p "$DST"
/usr/bin/tar -xzf ~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz -C "$DST" \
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

> **Note**: In Method 2, Settings hides the **Delete downloaded model** button. Full SHA-256 verification still runs inside the native C++ core when AI denoise executes, and extra untracked files inside `.mlmodelc` directories on macOS are still rejected.

---

## 4. Activation & Troubleshooting

Quit and **restart RawLab** after placing the files, then confirm **Settings → Performance & AI** (or **Detail → Denoise**) shows the AI denoise model as installed.

| Symptom | Likely Cause | Fix |
| --- | --- | --- |
| Still shows "AI denoise model not downloaded" | Wrong `manifestSha256` folder name, double-nested directory, or OS junk files (`.DS_Store`, `._*`, `Thumbs.db`, `desktop.ini`) | Ensure `manifest.json` is directly inside `<manifestSha256>/`, remove hidden OS metadata files, or run the installer with `--archive` / `-Archive` |
| `Untracked Core ML resource` or SHA-256 error when running AI denoise | Finder wrote `.DS_Store` or xattrs inside `.mlmodelc`, or archive is corrupted | Do not browse `.mlmodelc` in Finder; re-verify archive SHA-256 and extract with `tar --no-xattrs --no-mac-metadata` |
| Symlinked model folder is ignored | RawLab rejects symlinks and multi-link hard links | Store regular files directly in the destination folder |
| Model stops working after upgrading RawLab | Newer release updated `ai-model-catalog.json` and `manifestSha256` | Re-run the installer script (auto-reads the new `ai-model-catalog.json`) or inspect the new `manifestSha256` |
| AI denoise unavailable on this machine | Intel Mac, non-DirectML GPU, or mobile platform | Requires Apple Silicon Mac (macOS 14.4+) or Windows x64 hardware DirectML GPU (for the Linux beta, see [section 5](#5-linux-beta)); see [Installation Guide](installation.md) and [User Manual](user-manual.md) |

---

## 5. Linux Beta

The Linux beta is first published with 0.19.0. Its download can run AI denoise but does not contain the models. It uses the same model package as Windows.

1. Open **View → AI Denoise Model Package…** and click **Download Models** (~249 MB).
2. If GitHub is slow or the computer is offline, get the **Windows (x64)** archive from [section 1](#1-download-sources--checksums) and choose it with **Import Model Package…**. Do not extract it first.

The models are stored in `~/.local/share/RawLab/AI/`. To delete them, click **Remove Downloaded Models** in the same window. The scripts in section 2 do not support Linux.

Limits:

- AI denoise needs a graphics card with a Vulkan driver. It does not run on the processor instead. The rest of RawLab works without it.
- It has been tested only on one NVIDIA card (Tesla T10), not on AMD or Intel graphics.
- When the computer has two graphics cards, AI denoise stays off unless you choose one. Quit RawLab and start it from a terminal with the command below. If you added RawLab to the application menu, use `~/Applications/RawLab.AppImage` as the file name. For another card, replace `*nvidia*` with `*radeon*` (AMD) or `*intel*` (Intel). This has not been tested on a computer with two cards, and it does not help when both cards use the same driver, such as two AMD cards.

```bash
VK_LOADER_DRIVERS_SELECT='*nvidia*' ./RawLab-Linux-*-x86_64.AppImage
```

---

## 6. Models for Select Subject & Select Object

Both features are available from 0.19.0 on; to use them, see [section 8.2 of the User Manual](user-manual.md#82-select-subject--select-object-automatic-masks). The models are not in the installers. They are downloaded in the masks panel on first use, once each.

| Feature | Platforms | Model | Download | On Disk |
| --- | --- | --- | --- | --- |
| **Select Subject** | Mac, iPhone, iPad | Vision, built into the system, no download | — | — |
| **Select Subject** | Windows, Linux beta, Android (ARM64 only) | BiRefNet lite, three levels, each a separate download | ~82 MB per level | ~93–103 MB per level |
| **Select Object** | Apple Silicon Mac (macOS 14.4+), iPhone, iPad | SAM 2.1 small (Core ML) | ~85 MB | ~92 MB |
| **Select Object** | Windows, Linux beta, Android (ARM64 only) | SAM 2.1 small (ONNX) | ~73 MB | ~80 MB |

- **Edges**: On Apple platforms, Select Object refines edges with Vision. On Windows, Linux, and Android it uses the Select Subject model if you have downloaded it; otherwise the Select Object model refines the edges itself and no other download is asked for.
- **Interrupted downloads**: Click download again to continue where it stopped. A file that fails the check is deleted and has to be downloaded again. iPhone, iPad, and Android tell you first when the network may charge for data.
- **No offline installation**: The scripts in section 2, the archives on the cloud drives, and **Import Model Package…** on Linux are for AI denoise only. These models can only be downloaded inside the app from GitHub.
- **Graphics card**: The models run on hardware acceleration only, never on the processor. Windows and Linux use the graphics card you chose for AI denoise; on a Linux computer with two graphics cards, choose one as described in [section 5](#5-linux-beta).
- **Removal**: On Mac and Windows in **Settings → Performance & AI**, on iPhone and iPad in **Settings**, on Android in **Settings → Storage & Cache**, on Linux in **View → AI Denoise Model Package…**. Masks you have already made keep working.
- **Licenses**: BiRefNet lite is under the MIT license and SAM 2.1 under the Apache License 2.0. See [Licensing & Attribution](../reference/licensing.md#subject-selection-model-and-runtime).

# AI 模型手动下载与国内镜像一键安装指南

[English](ai-model-installation.md) | [简体中文](ai-model-installation.zh-CN.md)

RawLab 正式发布包仅内置推理运行时与模型清单 `ai-model-catalog.json`，**不随安装包打包模型权重**。默认情况下，首次使用以下功能时会在应用内自动从 GitHub Releases 按需下载对应模型包：

- **AI 降噪**（`rawlab-ai-denoise-v2`：`Fast` Ansel + `Quality` DualDn RAW + NAFNet）
- **选择主体**（Windows / Linux 测试版 / Android 使用 `BiRefNet lite`；Mac、iPhone 与 iPad 使用系统自带 Vision，免下载）
- **选择物体**（`SAM 2.1 small`：Apple 平台使用 Core ML，Windows / Linux 测试版 / Android 使用 ONNX）

如果应用内直连 GitHub 下载较慢、中断或处于离线环境，桌面端（**Apple Silicon macOS**、**Windows x64**、**Linux x86_64 测试版**）均可通过本文档提供的 **一键下载 / 离线安装脚本** 或 **手动放置方法** 安装全部上述模型。移动端（iPhone / iPad / Android）因系统应用沙盒限制，请在应用内下载。

> **支持范围与许可提醒**：
> - **AI 降噪**：支持 **Apple Silicon (`arm64`) Mac（macOS 14.4+，Core ML GPU）**、**Windows x64（支持 DirectML 的 D3D12 硬件显卡）**与 **Linux x86_64 测试版（装有 Vulkan 驱动的硬件显卡，见[第五部分](#五linux-测试版)）**；无 CPU 神经网络回退。Intel Mac、iOS 与 Android 不含 AI 降噪功能。
> - **选择主体**：Mac、iPhone 和 iPad 使用系统自带 Vision，无需下载；Windows x64、Linux 测试版与 Android（仅 ARM64）使用 **BiRefNet lite**（分三档，按需下载），详见[第六部分](#六选择主体与选择物体的模型)。
> - **选择物体**：Apple Silicon Mac（macOS 14.4+）、iPhone 与 iPad 使用 **SAM 2.1 small（Core ML）**（Intel Mac 不支持）；Windows x64、Linux 测试版与 Android（仅 ARM64）使用 **SAM 2.1 small（ONNX）**，仅硬件加速运行，无 CPU 回退，详见[第六部分](#六选择主体与选择物体的模型)。
> - **严格校验**：RawLab 会对每个模型包和所有权重/许可文件执行 **SHA-256 校验**，仅接受与当前版本 `ai-model-catalog.json` 匹配的官方模型包，不支持自行替换第三方权重。
> - **上游许可**：**Ansel（GPL-3.0）**、**NAFNet（MIT）**、**DualDn（CC BY-NC 4.0，仅限非商业用途）**、**BiRefNet lite（MIT）**、**SAM 2.1（Apache 2.0）**，详见 [许可与归属](../reference/licensing.md)。

---

## 一、模型包下载地址与校验信息

模型元数据以 [Shared/ai-models/catalog.json](../../Shared/ai-models/catalog.json) 为准：

### 1. 国内网盘（推荐离线下载）

以下网盘共享目录已包含 **AI 降噪**、**选择物体** 与 **选择主体** 所需的 `.tar.gz` 压缩包（下载后请保持原 `.tar.gz` 文件，不要用浏览器或系统解压工具提前解压后再搬运）：

- **百度网盘**：https://pan.baidu.com/s/1sV6jlxFMW4RbIhZdmLTX5g?pwd=rwlb （提取码：`rwlb`）
- **夸克网盘**：https://pan.quark.cn/s/694a35db02f7

按你的系统挑选需要下载的压缩包：

- **macOS (Apple Silicon)**：`rawlab-ai-macos-arm64-...tar.gz`（AI 降噪）+ `rawlab-ai-object-mask-coreml-...tar.gz`（选择物体）；选择主体使用系统 Vision，免下载。
- **Windows (x64)**：`rawlab-ai-windows-x64-...tar.gz`（AI 降噪）+ `rawlab-ai-object-mask-onnx-mixed-...tar.gz`（选择物体）+ `rawlab-ai-subject-mask-directml-1024-...tar.gz`（选择主体默认细致档；低显存可再补下 `768` / `512` 档）。
- **Linux (x86_64 测试版)**：`rawlab-ai-windows-x64-...tar.gz`（AI 降噪，与 Windows 共用）+ `rawlab-ai-object-mask-onnx-mixed-...tar.gz`（选择物体）+ `rawlab-ai-subject-mask-webgpu-1024-...tar.gz`（选择主体默认细致档；低显存可再补下 `768` / `512` 档）。

### 2. 官方 GitHub Releases 与校验值

#### AI 降噪（`rawlab-ai-denoise-v2`）

| 平台（Catalog 键） | 文件名 | 压缩包大小 | 解压后大小 | `archiveSha256`（压缩包校验） | `manifestSha256`（标准目录名） |
| --- | --- | --- | --- | --- | --- |
| **macOS (Apple Silicon)** (`macos-arm64`) | [`rawlab-ai-macos-arm64-03eb83b91343.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-macos-arm64-03eb83b91343.tar.gz) | ~124 MB (`123823298` B) | ~135 MB | `03eb83b9134304f0795d9b6ac5ddf970f0cea20c7dbd4f6378a166574e0516ec` | `01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4` |
| **Windows (x64) / Linux 测试版** (`windows-x64`) | [`rawlab-ai-windows-x64-1b821f236e91.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-windows-x64-1b821f236e91.tar.gz) | ~249 MB (`248803849` B) | ~269 MB | `1b821f236e91122b6abdbe7e67d860a73735cb36b31789c35b58ab0d7475dbdd` | `2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a` |

#### 选择物体（`SAM 2.1 small`）

| 平台（Catalog 键） | 文件名 | 压缩包大小 | 解压后大小 | `archiveSha256`（压缩包校验） | `manifestSha256`（标准目录名） |
| --- | --- | --- | --- | --- | --- |
| **macOS (Apple Silicon) / iOS / iPadOS** (`object-mask-coreml`) | [`rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz) | ~85 MB (`84502314` B) | ~92 MB | `c5877e89e4109b20bbcca459c44879781ca6231c40325f700912345f9f35579e` | `2590a84ad2532dc53d4230cce70379e04ad8ff9f7f882ca5d90bc61c1c65e893` |
| **Windows (x64) / Linux 测试版 / Android ARM64** (`object-mask-onnx-mixed`) | [`rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz) | ~73 MB (`73439778` B) | ~80 MB | `18eb3d2d600815bf7fa75bf6c0b041d3ef6d7d53e5535a8bc632899094714117` | `b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd` |

#### 选择主体（`BiRefNet lite`，macOS / iOS / iPadOS 免下载）

Windows 与 Linux 桌面端默认优先使用 **细致（1024）** 档，显存紧张时会自动降档至 **均衡（768）** 或 **快速（512）**；常规显卡只需安装 `1024` 档即可。

| 平台与档位（Catalog 键） | 文件名 | 压缩包大小 | 解压后大小 | `archiveSha256`（压缩包校验） | `manifestSha256`（标准目录名） |
| --- | --- | --- | --- | --- | --- |
| **Windows — 细致 / 默认** (`subject-mask-directml-1024`) | [`rawlab-ai-subject-mask-directml-1024-0ccd8d9c202b.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-directml-1024-0ccd8d9c202b.tar.gz) | ~82 MB (`81908012` B) | ~103 MB | `0ccd8d9c202bfec9e1c272793bb3294c72b314aece3a20adb2a46c412c1d43c4` | `722f009b906004ae076b6cd4a50a8a1a50572afb9648ebae904a734629b33b28` |
| **Windows — 均衡（低显存回退）** (`subject-mask-directml-768`) | [`rawlab-ai-subject-mask-directml-768-62eda36a8ef3.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-directml-768-62eda36a8ef3.tar.gz) | ~82 MB (`81902106` B) | ~98 MB | `62eda36a8ef37581a5ae8b6f6ad809fbeaad22e338a24c13948d5d2d75cde1c0` | `97f5705b36829f7f0d4448b244e29997d7d6c7c5501665eb8093ffad80ccd022` |
| **Windows — 快速（低显存回退）** (`subject-mask-directml-512`) | [`rawlab-ai-subject-mask-directml-512-5107ab72a566.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-directml-512-5107ab72a566.tar.gz) | ~82 MB (`81895661` B) | ~94 MB | `5107ab72a566b0f5b1cb86db27e71469cddab8a7f641372ff936cf53c7bacf61` | `6600411a7068c61e6b77507584023e2c34b1c169ad70c22c17d984cf67f5e3ec` |
| **Linux 测试版 / Android — 细致 / 默认** (`subject-mask-webgpu-1024`) | [`rawlab-ai-subject-mask-webgpu-1024-eb12ebaa5e8b.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-webgpu-1024-eb12ebaa5e8b.tar.gz) | ~82 MB (`81862212` B) | ~102 MB | `eb12ebaa5e8b0b65d68482bab62521a9c563fdddd4b7f8ee949c97c278ecff22` | `720355b0bd757f02764c19ec4426bd260f95dca7557a46eb5904b51918d3878a` |
| **Linux 测试版 / Android — 均衡（低显存回退）** (`subject-mask-webgpu-768`) | [`rawlab-ai-subject-mask-webgpu-768-cd555cd0a04a.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-webgpu-768-cd555cd0a04a.tar.gz) | ~82 MB (`81853078` B) | ~97 MB | `cd555cd0a04aba58bcac802bb4268cdf123031983fced03dc0aeeab06e4188a1` | `97141abcd90e4536f0e80b3a995cd7d0c2e54f68711e5e5ee4bc21a8ebed8e8c` |
| **Linux 测试版 / Android — 快速（低显存回退）** (`subject-mask-webgpu-512`) | [`rawlab-ai-subject-mask-webgpu-512-c0c3bfd82c56.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-webgpu-512-c0c3bfd82c56.tar.gz) | ~82 MB (`81848257` B) | ~93 MB | `c0c3bfd82c560efa3cb18f9793bcc832c3846b370caa6deb304f01fa933936ae` | `5e4a741e1026f4a0fdf5249d6349f35b2c683bc8d19bd3f0237b44d260532f44` |

### 3. 关于国内镜像站点

RawLab 使用的模型包是针对 Core ML（`.mlmodelc`）与 DirectML / WebGPU ONNX（`.onnx`）预转换并按精确 SHA-256 固化的专用归档，并非上游原始 PyTorch `.pth` 权重，因此无法直接用 ModelScope / HF-Mirror 上的原始权重替代。

一键安装脚本内置了实测可用的 **GitHub Releases 国内加速代理**（自动按顺序探测并故障回退，全部校验通过后才原子安装）：

1. `https://gh-proxy.org/`
2. `https://hk.gh-proxy.org/`
3. `https://gh-proxy.com/`
4. `https://ghproxy.net/`
5. 直连官方 `https://github.com/dancancer/RawLab/releases/download/assets-v1/...`

> **安全说明**：第三方加速代理仅作传输通道；脚本会在**解压前**严格核对压缩包字节数与 `archiveSha256`，并在**解压后**核对目录结构与全部文件 SHA-256。若任何代理返回错误页面或内容不符，会自动跳过并切换下一个源。如全部公共代理波动，请直接使用上方 **百度网盘 / 夸克网盘** 下载 `.tar.gz` 后配合 `--archive` / `-Archive` 一键离线安装。

---

## 二、推荐：使用一键下载 / 离线安装工具

仓库提供零额外依赖的一键安装脚本（无需安装 Python），已同时支持 **AI 降噪**、**选择物体** 与 **选择主体**：

- macOS (Apple Silicon) & Linux (x86_64)：[scripts/assets/install-ai-models.sh](../../scripts/assets/install-ai-models.sh)
- Windows (x64)：[scripts/assets/install-ai-models.ps1](../../scripts/assets/install-ai-models.ps1)

脚本会自动读取本机已安装 RawLab 应用或源码仓库内的 `ai-model-catalog.json`（未找到时使用内置默认值），自动完成下载 / 校验 / 纯净解压 / 原子替换；已安装完整的模型会自动跳过。

### macOS (Apple Silicon) & Linux (x86_64)

**场景 A：自动通过国内镜像一键下载并安装当前平台默认全套模型（推荐）**

- 在 macOS 上默认安装 **AI 降噪 + 选择物体**（约 209 MB；选择主体用系统 Vision，免下载）。
- 在 Linux 上默认安装 **AI 降噪 + 选择物体 + 选择主体 1024 细致档**（约 404 MB）。

```bash
# 若已克隆仓库，直接在仓库根目录运行：
bash scripts/assets/install-ai-models.sh

# 若未克隆仓库，可先下载脚本后运行：
curl -fsSL https://gh-proxy.org/https://raw.githubusercontent.com/dancancer/RawLab/main/scripts/assets/install-ai-models.sh -o install-ai-models.sh
bash install-ai-models.sh
```

**场景 B：仅安装指定模型（通过 `--model` 指定）**

```bash
bash scripts/assets/install-ai-models.sh --model object          # 仅安装「选择物体」
bash scripts/assets/install-ai-models.sh --model denoise         # 仅安装「AI 降噪」
bash scripts/assets/install-ai-models.sh --model subject         # Linux 仅安装「选择主体」默认 1024 档
bash scripts/assets/install-ai-models.sh --model subject-all     # Linux 安装「选择主体」全部 3 档 (1024/768/512)
bash scripts/assets/install-ai-models.sh --model all-tiers       # 安装包含全部低显存回退档在内的所有模型
```

**场景 C：已从百度网盘 / 夸克网盘下载 `.tar.gz`，一键校验并离线安装**

```bash
# 指向单个 .tar.gz 时会自动识别是 AI 降噪、选择物体还是选择主体：
bash scripts/assets/install-ai-models.sh \
  --archive ~/Downloads/rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz

# 指向包含多个 .tar.gz 的目录时，一次性安装目录内所有匹配当前系统的模型包：
bash scripts/assets/install-ai-models.sh \
  --archive ~/Downloads/RawLabModels
```

**常用进阶选项**：

```bash
bash scripts/assets/install-ai-models.sh --direct                                   # 跳过国内镜像，直连 GitHub
bash scripts/assets/install-ai-models.sh --mirror https://gh-proxy.org/             # 优先使用指定镜像前缀
bash scripts/assets/install-ai-models.sh --model object --url https://你的直链/包.tar.gz
bash scripts/assets/install-ai-models.sh --model denoise --dest ~/Models/RawLabAI   # 仅 AI 降噪支持自定义目录（方法二）
bash scripts/assets/install-ai-models.sh --check                                    # 仅检查当前默认全套是否已安装完整
bash scripts/assets/install-ai-models.sh --dry-run                                  # 仅预览路径与下载源，不写入磁盘
```

### Windows (x64 PowerShell)

打开 **PowerShell**（Windows 10 1803+ / Windows 11 内置 `curl.exe` 与 `tar.exe`）：

**场景 A：自动通过国内镜像一键下载并安装默认全套模型（AI 降噪 + 选择物体 + 选择主体 1024 细致档，约 404 MB）**

```powershell
# 若已克隆仓库，直接在仓库根目录运行：
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1

# 若未克隆仓库，可先下载脚本后运行：
curl.exe -fsSL https://gh-proxy.org/https://raw.githubusercontent.com/dancancer/RawLab/main/scripts/assets/install-ai-models.ps1 -o install-ai-models.ps1
powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1
```

**场景 B：仅安装指定模型（通过 `-Model` 指定）**

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Model object
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Model subject
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Model subject-all
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Model denoise,object
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Model all-tiers
```

**场景 C：已从百度网盘 / 夸克网盘下载 `.tar.gz`，一键校验并离线安装**

```powershell
# 单个 .tar.gz（自动识别模型类型）：
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 `
  -Archive "$env:USERPROFILE\Downloads\rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz"

# 整个目录（批量安装目录内所有 Windows 模型包）：
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 `
  -Archive "$env:USERPROFILE\Downloads\RawLabModels"
```

**常用进阶选项**：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Direct
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Mirror "https://gh-proxy.org/"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Model object -Url "https://你的直链/包.tar.gz"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Model denoise -Dest "D:\Models\RawLabAI"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Check
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -DryRun
```

---

## 三、手动安装（无需脚本）

> **目录层级注意**：
> - **AI 降噪** 放在 `<AI根目录>/DualDn/<manifestSha256>/`
> - **选择物体** 放在 `<AI根目录>/ObjectMask/<manifestSha256>/`
> - **选择主体**（Windows / Linux）放在 `<AI根目录>/SubjectMask/<catalogKey>/<manifestSha256>/`（中间**多一层** `<catalogKey>` 目录，如 `subject-mask-directml-1024` 或 `subject-mask-webgpu-1024`！）
> - 解压后 `manifest.json` 必须**直接位于 `<manifestSha256>/` 目录下**，切勿多套一层文件夹。

### 方法一：解压到标准模型目录（推荐，适用于全部模型）

与应用内下载行为完全一致，支持在应用设置中直接查看占用空间或一键删除。

#### macOS (Apple Silicon)

`<AI根目录>` 为 `~/Library/Application Support/RawLab/AI`（**选择主体**使用系统 Vision，无需手动放置任何文件）：

- **AI 降噪**：`~/Library/Application Support/RawLab/AI/DualDn/01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4/`
- **选择物体**：`~/Library/Application Support/RawLab/AI/ObjectMask/2590a84ad2532dc53d4230cce70379e04ad8ff9f7f882ca5d90bc61c1c65e893/`

先校验压缩包 SHA-256，再用终端纯净解压：

```bash
# 1) AI 降噪（SHA-256 应为 03eb83b9134304f0795d9b6ac5ddf970f0cea20c7dbd4f6378a166574e0516ec）
DENOISE_ARCHIVE=~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz
shasum -a 256 "$DENOISE_ARCHIVE"
DENOISE_DST="$HOME/Library/Application Support/RawLab/AI/DualDn/01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4"
mkdir -p "$DENOISE_DST"
COPYFILE_DISABLE=1 /usr/bin/tar -xzf "$DENOISE_ARCHIVE" -C "$DENOISE_DST" \
  --no-same-permissions --no-same-owner --no-xattrs --no-acls --no-fflags --no-mac-metadata

# 2) 选择物体（SHA-256 应为 c5877e89e4109b20bbcca459c44879781ca6231c40325f700912345f9f35579e）
OBJ_ARCHIVE=~/Downloads/rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz
shasum -a 256 "$OBJ_ARCHIVE"
OBJ_DST="$HOME/Library/Application Support/RawLab/AI/ObjectMask/2590a84ad2532dc53d4230cce70379e04ad8ff9f7f882ca5d90bc61c1c65e893"
mkdir -p "$OBJ_DST"
COPYFILE_DISABLE=1 /usr/bin/tar -xzf "$OBJ_ARCHIVE" -C "$OBJ_DST" \
  --no-same-permissions --no-same-owner --no-xattrs --no-acls --no-fflags --no-mac-metadata
```

解压完成后，目录内应**直接**包含：

```text
DualDn/01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4/
├── manifest.json
├── Ansel-LICENSE.txt / DualDn-LICENSE.txt / NAFNet-LICENSE.txt
├── ansel_coarse_bayer.mlmodelc/
├── ansel_coarse_xtrans.mlmodelc/
├── ansel_fine.mlmodelc/
├── blind_rgb.mlmodelc/
└── raw.mlmodelc/

ObjectMask/2590a84ad2532dc53d4230cce70379e04ad8ff9f7f882ca5d90bc61c1c65e893/
├── manifest.json
├── SAM2-LICENSE.txt
├── SAM2-NOTICE.txt
├── encoder.mlmodelc/
└── decoder.mlmodelc/
```

#### Windows (x64)

`<AI根目录>` 为 `%LOCALAPPDATA%\RawLab\AI`（若设置了环境变量 `RAWLAB_APPDATA_ROOT`，则替换为 `%RAWLAB_APPDATA_ROOT%\AI`）：

- **AI 降噪**：`%LOCALAPPDATA%\RawLab\AI\DualDn\2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a\`
- **选择物体**：`%LOCALAPPDATA%\RawLab\AI\ObjectMask\b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd\`
- **选择主体 — 细致 / 默认（1024）**：`%LOCALAPPDATA%\RawLab\AI\SubjectMask\subject-mask-directml-1024\722f009b906004ae076b6cd4a50a8a1a50572afb9648ebae904a734629b33b28\`
- **选择主体 — 均衡（768，可选）**：`%LOCALAPPDATA%\RawLab\AI\SubjectMask\subject-mask-directml-768\97f5705b36829f7f0d4448b244e29997d7d6c7c5501665eb8093ffad80ccd022\`
- **选择主体 — 快速（512，可选）**：`%LOCALAPPDATA%\RawLab\AI\SubjectMask\subject-mask-directml-512\6600411a7068c61e6b77507584023e2c34b1c169ad70c22c17d984cf67f5e3ec\`

在 PowerShell 中校验 SHA-256 并解压：

```powershell
# 1) AI 降噪
$denoiseDst = "$env:LOCALAPPDATA\RawLab\AI\DualDn\2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a"
New-Item -ItemType Directory -Force -Path $denoiseDst | Out-Null
tar.exe -xzf "$env:USERPROFILE\Downloads\rawlab-ai-windows-x64-1b821f236e91.tar.gz" -C $denoiseDst

# 2) 选择物体
$objDst = "$env:LOCALAPPDATA\RawLab\AI\ObjectMask\b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd"
New-Item -ItemType Directory -Force -Path $objDst | Out-Null
tar.exe -xzf "$env:USERPROFILE\Downloads\rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz" -C $objDst

# 3) 选择主体（默认 1024 细致档；如需 768/512，将目录名与文件名替换为上表对应值）
$subjDst = "$env:LOCALAPPDATA\RawLab\AI\SubjectMask\subject-mask-directml-1024\722f009b906004ae076b6cd4a50a8a1a50572afb9648ebae904a734629b33b28"
New-Item -ItemType Directory -Force -Path $subjDst | Out-Null
tar.exe -xzf "$env:USERPROFILE\Downloads\rawlab-ai-subject-mask-directml-1024-0ccd8d9c202b.tar.gz" -C $subjDst
```

解压完成后，各目录内应**直接**包含：

```text
DualDn\2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a\
├── manifest.json / Ansel-LICENSE.txt / DualDn-LICENSE.txt / NAFNet-LICENSE.txt
└── ansel_coarse_bayer.onnx / ansel_coarse_xtrans.onnx / ansel_fine.onnx / blind_rgb.onnx / raw.onnx

ObjectMask\b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd\
├── manifest.json / SAM2-LICENSE.txt / SAM2-NOTICE.txt
└── encoder.onnx / decoder.onnx

SubjectMask\subject-mask-directml-1024\722f009b906004ae076b6cd4a50a8a1a50572afb9648ebae904a734629b33b28\
├── manifest.json / BiRefNet-LICENSE.txt / BiRefNet-NOTICE.txt
└── model.onnx
```

#### Linux (x86_64 测试版)

`<AI根目录>` 默认为 `~/.local/share/RawLab/AI`（若设置了 `RAWLAB_DATA_DIR`，为 `$RAWLAB_DATA_DIR/AI`；若设置了 `XDG_DATA_HOME`，为 `$XDG_DATA_HOME/RawLab/AI`）：

- **AI 降噪**：`~/.local/share/RawLab/AI/DualDn/2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a/`
- **选择物体**：`~/.local/share/RawLab/AI/ObjectMask/b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd/`
- **选择主体 — 细致 / 默认（1024）**：`~/.local/share/RawLab/AI/SubjectMask/subject-mask-webgpu-1024/720355b0bd757f02764c19ec4426bd260f95dca7557a46eb5904b51918d3878a/`
- **选择主体 — 均衡（768，可选）**：`~/.local/share/RawLab/AI/SubjectMask/subject-mask-webgpu-768/97141abcd90e4536f0e80b3a995cd7d0c2e54f68711e5e5ee4bc21a8ebed8e8c/`
- **选择主体 — 快速（512，可选）**：`~/.local/share/RawLab/AI/SubjectMask/subject-mask-webgpu-512/5e4a741e1026f4a0fdf5249d6349f35b2c683bc8d19bd3f0237b44d260532f44/`

```bash
AI_ROOT="$HOME/.local/share/RawLab/AI"

# 1) AI 降噪
mkdir -p "$AI_ROOT/DualDn/2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a"
tar -xzf ~/Downloads/rawlab-ai-windows-x64-1b821f236e91.tar.gz \
  -C "$AI_ROOT/DualDn/2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a" \
  --no-same-permissions --no-same-owner

# 2) 选择物体
mkdir -p "$AI_ROOT/ObjectMask/b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd"
tar -xzf ~/Downloads/rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz \
  -C "$AI_ROOT/ObjectMask/b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd" \
  --no-same-permissions --no-same-owner

# 3) 选择主体（默认 1024 细致档）
mkdir -p "$AI_ROOT/SubjectMask/subject-mask-webgpu-1024/720355b0bd757f02764c19ec4426bd260f95dca7557a46eb5904b51918d3878a"
tar -xzf ~/Downloads/rawlab-ai-subject-mask-webgpu-1024-eb12ebaa5e8b.tar.gz \
  -C "$AI_ROOT/SubjectMask/subject-mask-webgpu-1024/720355b0bd757f02764c19ec4426bd260f95dca7557a46eb5904b51918d3878a" \
  --no-same-permissions --no-same-owner
```

---

### 方法二：通过环境变量 `RAWLAB_AI_MODEL_OVERRIDE` 指定自定义目录（仅限 AI 降噪）

> **适用范围**：`RAWLAB_AI_MODEL_OVERRIDE` **仅对 AI 降噪模型（`DualDn`）生效**（macOS / Windows / Linux 均支持），**不适用于选择主体和选择物体**。选择主体与选择物体必须放在上方方法一的标准目录中。

AI 降噪解析目录优先级为：**环境变量覆盖（方法二） → 标准已下载目录（方法一） → 应用内置目录**。目录名不必是 `manifestSha256`，但目录下仍须直接包含 `manifest.json` 和全部模型文件。

#### macOS (Apple Silicon)

```bash
DST=~/Models/RawLabAI
mkdir -p "$DST"
COPYFILE_DISABLE=1 /usr/bin/tar -xzf ~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz -C "$DST" \
  --no-same-permissions --no-same-owner --no-xattrs --no-acls --no-fflags --no-mac-metadata

# 指定环境变量启动 RawLab Mac
RAWLAB_AI_MODEL_OVERRIDE="$DST" open -a "RawLab Mac"
```

#### Windows (x64)

```powershell
$dst = "D:\Models\RawLabAI"
New-Item -ItemType Directory -Force -Path $dst | Out-Null
tar.exe -xzf "$env:USERPROFILE\Downloads\rawlab-ai-windows-x64-1b821f236e91.tar.gz" -C $dst

# 永久写入当前用户环境变量（新启动的 RawLab 自动生效）：
setx RAWLAB_AI_MODEL_OVERRIDE "$dst"

# 或仅在当前 PowerShell 会话临时生效：
$env:RAWLAB_AI_MODEL_OVERRIDE = "$dst"
```

> **方法二提示**：
> - 设置界面将显示 AI 降噪模型已就绪，但不显示“删除已下载模型”按钮（需自行管理该目录）。
> - 运行 AI 降噪时，C++ 核心仍会完整校验 `manifest.json`、每个 `.onnx` / `.mlmodelc` 内部文件及许可文件的 SHA-256；macOS 的 `.mlmodelc` 目录内同样不允许出现 `.DS_Store` 等多余文件。

---

## 四、生效方式与常见问题排查

放置完成后，请**完全退出并重启 RawLab**：

- **AI 降噪**：在 **设置 → 性能与 AI**（Linux 为 **查看 → AI 降噪模型管理…**）或编辑器右侧 **细节 → 降噪** 中确认已就绪。
- **选择主体 / 选择物体**：打开编辑器右侧 **局部蒙版** 面板直接点击 **选择主体** 或 **选择物体**，不再弹出下载提示即生效（也可在 **设置 → 性能与 AI** / Linux **查看 → AI 降噪模型管理…** 查看已占用的模型空间）。

| 现象 | 常见原因 | 解决方法 |
| --- | --- | --- |
| 放好了文件，但界面仍提示需要下载模型 | ① 目录名不是当前版本的 `manifestSha256`；② 多套了一层文件夹；③ **选择主体**漏掉了中间的 `<catalogKey>` 层（如 `SubjectMask/subject-mask-directml-1024/<manifestSha256>/`）；④ 存在 `.DS_Store` / `._*` / `Thumbs.db` / `desktop.ini` | 核对第三部分的标准路径（特别注意 `SubjectMask` 比 `ObjectMask` 多一层 `<catalogKey>`），清理隐藏系统文件，或直接用一键脚本 `--archive` / `-Archive` 重新安装 |
| 首次使用「选择物体」时提示“下载的文件不完整，已删除”或报 SHA-256 校验失败 | 每次启动后首次使用「选择物体」时会全量校验全部文件 SHA-256，若 `.mlmodelc` 内被 Finder 写入 `.DS_Store` / 扩展属性或文件受损，应用会自动删掉坏包 | 切勿用 Finder 浏览 `.mlmodelc` 子目录；重新校验 `.tar.gz` 的 SHA-256 后使用一键脚本或 `COPYFILE_DISABLE=1 /usr/bin/tar --no-xattrs --no-mac-metadata` 解压 |
| 符号链接 / 硬链接导致不识别 | 将模型目录做成了软链接或硬链接 | RawLab 显式拒绝符号链接与多硬链接文件，请直接放置真实文件副本 |
| 升级 RawLab 新版本后模型失效 | 新版本更新了 `ai-model-catalog.json` 中的模型包与 `manifestSha256` | 重新运行一键脚本（会自动读取新版 `ai-model-catalog.json`），或核对新版目录名与校验值 |
| 在线一键脚本所有镜像都超时 | 公共 GitHub 代理线路临时波动 | 从本文第一部分的 **百度网盘 / 夸克网盘** 手动下载 `.tar.gz`，再用 `--archive`（macOS / Linux）或 `-Archive`（Windows）离线安装 |
| 找不到功能入口或提示不支持硬件 | Intel Mac（不含 AI 降噪与选择物体）、无支持 DirectML 的 D3D12 硬件显卡、无 Vulkan 驱动，或移动端 | 核对各平台要求（Linux 见[第五部分](#五linux-测试版)，选择主体/物体见[第六部分](#六选择主体与选择物体的模型)），详见 [安装说明](installation.md) 与 [用户操作手册](user-manual.zh-CN.md) |

---

## 五、Linux 测试版

Linux 测试版从 0.19.0 开始发布。安装包内置推理运行时但不包含模型权重；**AI 降噪**与 Windows 共用 `windows-x64` 包，**选择物体**使用 `object-mask-onnx-mixed`，**选择主体**使用 `subject-mask-webgpu-{1024,768,512}`。

安装与离线导入方式：

1. **应用内下载**：AI 降噪在 **查看 → AI 降噪模型管理…** 中点击 **下载模型**（约 249 MB）；选择主体与选择物体在首次使用蒙版面板对应按钮时下载。
2. **应用内离线导入（仅 AI 降噪）**：从[第一部分](#一模型包下载地址与校验信息)下载 **Windows (x64)** 的 AI 降噪压缩包，在 **查看 → AI 降噪模型管理…** 中点击 **导入模型包…** 选中它（不要提前解压）。
3. **命令行一键下载 / 离线安装（全部模型）**：对 **AI 降噪**、**选择主体** 与 **选择物体** 均支持使用[第二部分](#二推荐使用一键下载--离线安装工具)的 `bash scripts/assets/install-ai-models.sh`（自动走国内镜像，或配合 `--archive` 导入网盘下载的 `.tar.gz` / 文件夹），或按[第三部分](#三手动安装无需脚本)直接解压到 `~/.local/share/RawLab/AI/` 下对应目录。

模型存放在 `~/.local/share/RawLab/AI/`（分别为 `DualDn/`、`ObjectMask/`、`SubjectMask/<catalogKey>/`）。想删除时，在 **查看 → AI 降噪模型管理…** 窗口里分别点击对应的 **删除已下载模型**。

限制：

- AI 降噪、选择主体和选择物体都需要装有 Vulkan 驱动的硬件显卡，没有时不会改用处理器运算。RawLab 的其他功能不受影响。
- 只在一块 NVIDIA 显卡（Tesla T10）上实测过，AMD 和 Intel 显卡还没有测过。
- 电脑有两块显卡时，AI 功能不会启用，除非你指定其中一块。先退出 RawLab，再在终端里用下面的命令启动。已经添加到应用菜单时，文件名改用 `~/Applications/RawLab.AppImage`。要用另一块显卡时，把 `*nvidia*` 换成 `*radeon*`（AMD）或 `*intel*`（Intel）。这个方法还没有在有两块显卡的电脑上试过；两块显卡用同一个驱动时（例如都是 AMD）也不起作用。

```bash
VK_LOADER_DRIVERS_SELECT='*nvidia*' ./RawLab-Linux-*-x86_64.AppImage
```

---

## 六、选择主体与选择物体的模型

这两项功能从 0.19.0 开始提供，用法见 [用户操作手册 8.2](user-manual.zh-CN.md#82-选择主体与选择物体自动生成蒙版)。模型不在安装包里，第一次使用时可在蒙版面板里下载（每个只需下载一次），桌面端也可以通过本文档的镜像脚本、网盘压缩包或手动解压离线安装。

| 功能 | 平台 | 模型 | 下载大小 | 安装后占用 |
| --- | --- | --- | --- | --- |
| **选择主体** | Mac、iPhone、iPad | 系统自带的 Vision，不用下载 | — | — |
| **选择主体** | Windows、Linux 测试版、Android（仅 ARM64） | BiRefNet lite，分三档（默认 `1024`，低显存回退 `768` / `512`），每档单独下载 | 每档约 82 MB | 每档约 93–103 MB |
| **选择物体** | Apple 芯片 Mac（macOS 14.4+）、iPhone、iPad | SAM 2.1 small（Core ML） | 约 85 MB | 约 92 MB |
| **选择物体** | Windows、Linux 测试版、Android（仅 ARM64） | SAM 2.1 small（ONNX） | 约 73 MB | 约 80 MB |

- **边缘**：选择物体在 Apple 平台上用 Vision 细化边缘。在 Windows、Linux 和 Android 上，如果已经下载过选择主体的模型，就用它来细化边缘；没有时由选择物体的模型自己细化，不会另外要求下载。
- **下载中断**：在应用内再点一次下载，会从中断的地方继续。文件校验不通过时会自动删除，需要重新下载。iPhone、iPad 和 Android 在可能按流量计费的网络上会先提示。
- **离线与镜像安装**：
  - **macOS (Apple Silicon)、Windows 与 Linux 测试版**：均支持通过[第一部分](#一模型包下载地址与校验信息)的百度网盘 / 夸克网盘或 GitHub Releases 下载 `.tar.gz`，并使用[第二部分](#二推荐使用一键下载--离线安装工具)的一键脚本（`--model object` / `--model subject` / `--archive` / `-Archive`）或[第三部分](#三手动安装无需脚本)的方法一手动解压到标准目录。注意 Linux 界面中的 **导入模型包…** 仅支持 AI 降噪包，选择主体和选择物体请使用脚本或手动解压。
  - **iPhone、iPad 与 Android**：模型存放在移动端应用私有沙盒中，只能在应用内下载。
- **显卡**：只用硬件加速运行，不会改用处理器。Windows 和 Linux 使用你为 AI 降噪选的那块显卡；Linux 电脑有两块显卡时，要按[第五部分](#五linux-测试版)指定一块。
- **删除**：Mac 和 Windows 在 **设置 → 性能与 AI**，iPhone 和 iPad 在 **设置**，Android 在 **设置 → 存储与缓存**，Linux 在 **查看 → AI 降噪模型管理…**。删除后，已经做好的蒙版仍然有效。
- **许可**：BiRefNet lite 使用 MIT 许可，SAM 2.1 使用 Apache 2.0 许可，详见 [许可与归属](../reference/licensing.md#subject-selection-model-and-runtime)。

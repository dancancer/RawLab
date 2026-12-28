# AI 降噪模型手动下载与国内镜像一键安装指南

[English](ai-model-installation.md) | [简体中文](ai-model-installation.zh-CN.md)

RawLab 桌面正式发布包（Apple Silicon macOS 与 Windows x64）仅内置推理运行时与模型清单 `ai-model-catalog.json`，**不随安装包打包模型权重**。默认情况下，用户在应用内开启 AI 降噪时会自动从 GitHub Releases 按需下载模型包（`rawlab-ai-denoise-v2`：`Fast` Ansel + `Quality` DualDn RAW + NAFNet）。

如果应用内直连 GitHub 下载较慢或中断，可通过本文档提供的 **一键下载 / 离线安装脚本** 或 **手动放置方法** 完成安装。

> **支持范围与许可提醒**：
> - 仅支持 **Apple Silicon (arm64) Mac（macOS 14.4+，Core ML GPU）** 与 **Windows x64（支持 DirectML 的 D3D12 硬件显卡）**；无 CPU 神经网络回退。Intel Mac、iOS 与 Android 不含 AI 降噪功能。
> - **Linux 测试版**（从 0.19.0 开始发布）需要装有 Vulkan 驱动的硬件显卡。模型在应用里安装，不用下面的脚本，见[第五部分](#五linux-测试版)。
> - **选择主体** 和 **选择物体** 用的是另外的模型，在应用里下载，不用下面的脚本，见[第六部分](#六选择主体与选择物体的模型)。
> - RawLab 会对模型包和所有文件执行严格的 **SHA-256 校验**，仅接受与当前版本 `ai-model-catalog.json` 匹配的官方模型包，不支持自行替换第三方权重。
> - 模型沿用各自上游许可：**Ansel（GPL-3.0）**、**NAFNet（MIT）**、**DualDn（CC BY-NC 4.0，仅限非商业用途）**，详见 [许可与归属](../reference/licensing.md)。

---

## 一、模型包下载地址与校验信息

模型元数据以 [Shared/ai-models/catalog.json](../../Shared/ai-models/catalog.json) 为准（对应 `rawlab-ai-denoise-v2`）：

### 1. 国内网盘（推荐离线下载）

- **百度网盘**：https://pan.baidu.com/s/1sV6jlxFMW4RbIhZdmLTX5g?pwd=rwlb （提取码：`rwlb`）
- **夸克网盘**：https://pan.quark.cn/s/694a35db02f7

请根据你的系统下载对应的 `.tar.gz` 压缩包（不要用浏览器或系统解压工具提前解压后再搬运）：

### 2. 官方 GitHub Releases 与校验值

| 平台 | 文件名 | 压缩包大小 | 解压后大小 | `archiveSha256`（压缩包校验） | `manifestSha256`（标准目录名） |
| --- | --- | --- | --- | --- | --- |
| **macOS (Apple Silicon)** | [`rawlab-ai-macos-arm64-03eb83b91343.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-macos-arm64-03eb83b91343.tar.gz) | ~124 MB (`123823298` B) | ~135 MB | `03eb83b9134304f0795d9b6ac5ddf970f0cea20c7dbd4f6378a166574e0516ec` | `01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4` |
| **Windows (x64)** | [`rawlab-ai-windows-x64-1b821f236e91.tar.gz`](https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-windows-x64-1b821f236e91.tar.gz) | ~249 MB (`248803849` B) | ~269 MB | `1b821f236e91122b6abdbe7e67d860a73735cb36b31789c35b58ab0d7475dbdd` | `2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a` |

### 3. 关于国内镜像站点

RawLab 使用的模型包是针对 Core ML（`.mlmodelc`）与 DirectML（float16 `.onnx`）预转换并按精确 SHA-256 固化的专用归档，并非上游原始 PyTorch `.pth` 权重，因此无法直接用 ModelScope / HF-Mirror 上的原始权重替代。

一键安装脚本内置了实测可用的 **GitHub Releases 国内加速代理**（自动按顺序探测并故障回退，全部通过后才原子安装）：

1. `https://gh-proxy.org/`
2. `https://hk.gh-proxy.org/`
3. `https://gh-proxy.com/`
4. `https://ghproxy.net/`
5. 直连官方 `https://github.com/dancancer/RawLab/releases/download/assets-v1/...`

> **安全说明**：第三方加速代理仅作传输通道；脚本会在**解压前**严格核对压缩包字节数与 `archiveSha256`，并在**解压后**核对目录结构与全部文件 SHA-256。若任何代理返回错误页面或内容不符，会自动跳过并切换下一个源。如全部公共代理波动，请直接使用上方 **百度网盘 / 夸克网盘** 下载 `.tar.gz` 后配合 `--archive` / `-Archive` 一键离线安装。

---

## 二、推荐：使用一键下载 / 离线安装工具

仓库提供零额外依赖的一键安装脚本（无需安装 Python）：

- macOS：[scripts/assets/install-ai-models.sh](../../scripts/assets/install-ai-models.sh)
- Windows：[scripts/assets/install-ai-models.ps1](../../scripts/assets/install-ai-models.ps1)

脚本会自动读取本机已安装 RawLab 应用或源码仓库内的 `ai-model-catalog.json`（未找到时使用内置默认值），自动完成下载/校验/纯净解压/原子替换。

### macOS (Apple Silicon)

**场景 A：自动通过国内镜像一键下载并安装（推荐）**

```bash
# 若已克隆仓库，直接在仓库根目录运行：
bash scripts/assets/install-ai-models.sh

# 若未克隆仓库，可先下载脚本后运行：
curl -fsSL https://gh-proxy.org/https://raw.githubusercontent.com/dancancer/RawLab/main/scripts/assets/install-ai-models.sh -o install-ai-models.sh
bash install-ai-models.sh
```

**场景 B：已从百度网盘 / 夸克网盘下载 `.tar.gz`，一键校验并离线安装**

```bash
bash scripts/assets/install-ai-models.sh \
  --archive ~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz
```

**常用进阶选项**：

```bash
bash scripts/assets/install-ai-models.sh --direct                       # 跳过国内镜像，直连 GitHub
bash scripts/assets/install-ai-models.sh --mirror https://gh-proxy.org/ # 优先使用指定镜像前缀
bash scripts/assets/install-ai-models.sh --url https://你的直链/包.tar.gz # 使用自建 OSS / R2 直链
bash scripts/assets/install-ai-models.sh --dest ~/Models/RawLabAI       # 安装到自定义目录（方法二）
bash scripts/assets/install-ai-models.sh --check                        # 仅检查当前是否已安装完整
bash scripts/assets/install-ai-models.sh --dry-run                      # 仅预览路径与下载源，不写入磁盘
```

### Windows (x64 PowerShell)

打开 **PowerShell**（Windows 10 1803+ / Windows 11 内置 `curl.exe` 与 `tar.exe`）：

**场景 A：自动通过国内镜像一键下载并安装（推荐）**

```powershell
# 若已克隆仓库，直接在仓库根目录运行：
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1

# 若未克隆仓库，可先下载脚本后运行：
curl.exe -fsSL https://gh-proxy.org/https://raw.githubusercontent.com/dancancer/RawLab/main/scripts/assets/install-ai-models.ps1 -o install-ai-models.ps1
powershell -ExecutionPolicy Bypass -File .\install-ai-models.ps1
```

**场景 B：已从百度网盘 / 夸克网盘下载 `.tar.gz`，一键校验并离线安装**

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 `
  -Archive "$env:USERPROFILE\Downloads\rawlab-ai-windows-x64-1b821f236e91.tar.gz"
```

**常用进阶选项**：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Direct
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Mirror "https://gh-proxy.org/"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Url "https://你的直链/包.tar.gz"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Dest "D:\Models\RawLabAI"
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -Check
powershell -ExecutionPolicy Bypass -File .\scripts\assets\install-ai-models.ps1 -DryRun
```

---

## 三、手动安装（无需脚本）

RawLab 解析模型目录的优先级为：**环境变量覆盖（方法二） → 标准已下载目录（方法一） → 应用内置目录**。

### 方法一：解压到标准模型目录（推荐，与应用内下载完全一致）

标准目录格式为 `<存储根目录>/<manifestSha256>/`，解压后 `manifest.json` 必须**直接位于该目录下**（切勿多套一层文件夹）。安装后与应用内下载行为完全一致，支持在 **设置 → 性能与 AI** 中一键删除模型。

#### macOS (Apple Silicon)

目标路径：

```text
~/Library/Application Support/RawLab/AI/DualDn/01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4/
```

先校验下载好的压缩包 SHA-256（应等于 `03eb83b9134304f0795d9b6ac5ddf970f0cea20c7dbd4f6378a166574e0516ec`），再用终端纯净解压：

```bash
ARCHIVE=~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz
shasum -a 256 "$ARCHIVE"

DST="$HOME/Library/Application Support/RawLab/AI/DualDn/01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4"
mkdir -p "$DST"
/usr/bin/tar -xzf "$ARCHIVE" -C "$DST" \
  --no-same-permissions --no-same-owner --no-xattrs --no-acls --no-fflags --no-mac-metadata
```

解压完成后，该目录内应**直接**包含：

```text
01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4/
├── manifest.json
├── Ansel-LICENSE.txt
├── DualDn-LICENSE.txt
├── NAFNet-LICENSE.txt
├── ansel_coarse_bayer.mlmodelc/
├── ansel_coarse_xtrans.mlmodelc/
├── ansel_fine.mlmodelc/
├── blind_rgb.mlmodelc/
└── raw.mlmodelc/
```

#### Windows (x64)

目标路径（若设置了环境变量 `RAWLAB_APPDATA_ROOT`，则将 `%LOCALAPPDATA%\RawLab` 替换为 `%RAWLAB_APPDATA_ROOT%`）：

```text
%LOCALAPPDATA%\RawLab\AI\DualDn\2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a\
```

先校验压缩包 SHA-256（应等于 `1b821f236e91122b6abdbe7e67d860a73735cb36b31789c35b58ab0d7475dbdd`），再用 PowerShell 解压：

```powershell
$archive = "$env:USERPROFILE\Downloads\rawlab-ai-windows-x64-1b821f236e91.tar.gz"
(Get-FileHash -Algorithm SHA256 $archive).Hash.ToLower()

$dst = "$env:LOCALAPPDATA\RawLab\AI\DualDn\2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a"
New-Item -ItemType Directory -Force -Path $dst | Out-Null
tar.exe -xzf $archive -C $dst
```

解压完成后，该目录内应**直接**包含：

```text
2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a\
├── manifest.json
├── Ansel-LICENSE.txt
├── DualDn-LICENSE.txt
├── NAFNet-LICENSE.txt
├── ansel_coarse_bayer.onnx
├── ansel_coarse_xtrans.onnx
├── ansel_fine.onnx
├── blind_rgb.onnx
└── raw.onnx
```

---

### 方法二：放到自定义目录并通过环境变量 `RAWLAB_AI_MODEL_OVERRIDE` 指定

适合需要将模型放在其他磁盘（如 Windows `D:\` 盘）或多版本共享同一份模型的用户。此方式**优先级最高**，目录名不必是 `manifestSha256`，但目录下仍须直接包含 `manifest.json` 和所有模型文件。

#### macOS (Apple Silicon)

```bash
DST=~/Models/RawLabAI
mkdir -p "$DST"
/usr/bin/tar -xzf ~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz -C "$DST" \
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
> - 设置界面将显示模型已就绪，但不显示“删除已下载模型”按钮（需自行管理该目录）。
> - 运行 AI 降噪时，C++ 核心仍会完整校验 `manifest.json`、每个 `.onnx` / `.mlmodelc` 内部文件及许可文件的 SHA-256；macOS 的 `.mlmodelc` 目录内同样不允许出现 `.DS_Store` 等多余文件。

---

## 四、生效方式与常见问题排查

放置完成后，请**完全退出并重启 RawLab**，然后在 **设置 → 性能与 AI**（或编辑器右侧 **细节 → 降噪**）确认已显示“已下载 AI 降噪模型”。

| 现象 | 常见原因 | 解决方法 |
| --- | --- | --- |
| 放好了文件，但界面仍显示“尚未下载 AI 降噪模型” | ① 目录名不是当前版本的 `manifestSha256`；② 多套了一层文件夹；③ macOS Finder 生成了 `.DS_Store` / `._*` 或 Windows 生成了 `Thumbs.db` / `desktop.ini` | 确保 `manifest.json` 直接位于 `<manifestSha256>` 目录下，清理隐藏系统文件，或直接用一键脚本 `--archive` / `-Archive` 重新安装 |
| 点击 AI 降噪后报错 `Untracked Core ML resource` 或 SHA-256 校验失败 | `.mlmodelc` 目录内被写入了 `.DS_Store` / 扩展属性，或下载文件损坏 | 切勿用 Finder 浏览 `.mlmodelc` 子目录；重新校验 `.tar.gz` SHA-256 并用终端 `tar --no-xattrs --no-mac-metadata` 解压 |
| 符号链接 / 硬链接导致不识别 | 将模型目录做成了软链接或硬链接 | RawLab 显式拒绝符号链接与多硬链接文件，请直接放置真实文件副本 |
| 未来升级 RawLab 新版本后模型失效 | 新版本更新了 `ai-model-catalog.json` 中的模型包与 `manifestSha256` | 重新运行一键脚本（会自动读取新版 `ai-model-catalog.json`），或查看应用内 `ai-model-catalog.json` 获取新版目录名与下载地址 |
| 在线一键脚本所有镜像都超时 | 公共 GitHub 代理线路临时波动 | 从本文第一部分的 **百度网盘 / 夸克网盘** 手动下载 `.tar.gz`，再用 `--archive`（macOS）或 `-Archive`（Windows）离线安装 |
| 找不到 AI 降噪开关或提示不支持硬件 | Intel Mac、无支持 DirectML 的 D3D12 硬件显卡，或移动端 | AI 降噪仅支持 Apple Silicon Mac（macOS 14.4+）与 Windows x64 DirectML 硬件 GPU（Linux 测试版见[第五部分](#五linux-测试版)），详见 [安装说明](installation.md) 与 [用户操作手册](user-manual.zh-CN.md) |

---

## 五、Linux 测试版

Linux 测试版从 0.19.0 开始发布。下载的文件可以运行 AI 降噪，但不包含模型。它和 Windows 使用同一个模型包。

1. 打开 **查看 → AI 降噪模型管理…**，点击 **下载模型**（约 249 MB）。
2. GitHub 下载慢或电脑不能联网时，从[第一部分](#一模型包下载地址与校验信息)下载 **Windows (x64)** 的压缩包，再用 **导入模型包…** 选中它，不要提前解压。

模型存放在 `~/.local/share/RawLab/AI/`。想删除时，在同一个窗口里点击 **删除已下载模型**。第二部分的一键安装脚本不支持 Linux。

限制：

- AI 降噪需要装有 Vulkan 驱动的显卡，没有时不会改用处理器运算。RawLab 的其他功能不受影响。
- 只在一块 NVIDIA 显卡（Tesla T10）上实测过，AMD 和 Intel 显卡还没有测过。
- 电脑有两块显卡时，AI 降噪不会启用，除非你指定其中一块。先退出 RawLab，再在终端里用下面的命令启动。已经添加到应用菜单时，文件名改用 `~/Applications/RawLab.AppImage`。要用另一块显卡时，把 `*nvidia*` 换成 `*radeon*`（AMD）或 `*intel*`（Intel）。这个方法还没有在有两块显卡的电脑上试过；两块显卡用同一个驱动时（例如都是 AMD）也不起作用。

```bash
VK_LOADER_DRIVERS_SELECT='*nvidia*' ./RawLab-Linux-*-x86_64.AppImage
```

---

## 六、选择主体与选择物体的模型

这两项功能从 0.19.0 开始提供，用法见 [用户操作手册 8.2](user-manual.zh-CN.md#82-选择主体与选择物体自动生成蒙版)。模型不在安装包里，第一次使用时在蒙版面板里下载，每个只需下载一次。

| 功能 | 平台 | 模型 | 下载大小 | 安装后占用 |
| --- | --- | --- | --- | --- |
| **选择主体** | Mac、iPhone、iPad | 系统自带的 Vision，不用下载 | — | — |
| **选择主体** | Windows、Linux 测试版、Android（仅 ARM64） | BiRefNet lite，分三档，每档单独下载 | 每档约 82 MB | 每档约 93–103 MB |
| **选择物体** | Apple 芯片 Mac（macOS 14.4+）、iPhone、iPad | SAM 2.1 small（Core ML） | 约 85 MB | 约 92 MB |
| **选择物体** | Windows、Linux 测试版、Android（仅 ARM64） | SAM 2.1 small（ONNX） | 约 73 MB | 约 80 MB |

- **边缘**：选择物体在 Apple 平台上用 Vision 细化边缘。在 Windows、Linux 和 Android 上，如果已经下载过选择主体的模型，就用它来细化边缘；没有时由选择物体的模型自己细化，不会另外要求下载。
- **下载中断**：再点一次下载，会从中断的地方继续。文件校验不通过时会自动删除，需要重新下载。iPhone、iPad 和 Android 在可能按流量计费的网络上会先提示。
- **不能离线安装**：第二部分的脚本、网盘里的压缩包和 Linux 的 **导入模型包…** 只用于 AI 降噪。这些模型只能在应用里从 GitHub 下载。
- **显卡**：只用硬件加速运行，不会改用处理器。Windows 和 Linux 使用你为 AI 降噪选的那块显卡；Linux 电脑有两块显卡时，要按[第五部分](#五linux-测试版)指定一块。
- **删除**：Mac 和 Windows 在 **设置 → 性能与 AI**，iPhone 和 iPad 在 **设置**，Android 在 **设置 → 存储与缓存**，Linux 在 **查看 → AI 降噪模型管理…**。删除后，已经做好的蒙版仍然有效。
- **许可**：BiRefNet lite 使用 MIT 许可，SAM 2.1 使用 Apache 2.0 许可，详见 [许可与归属](../reference/licensing.md#subject-selection-model-and-runtime)。

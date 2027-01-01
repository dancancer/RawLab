# RawLab 用户操作手册（v0.19.0）

[简体中文](user-manual.zh-CN.md) | [English](user-manual.md) | [在线交互式手册（GitHub Pages）](https://dancancer.github.io/RawLab/zh/) | [官方网站](https://raw-lab.io/zh/)

> 面向 **RawLab v0.19.0（Build 41）** 用户，覆盖 macOS、Windows、iPhone / iPad 与 Android 原生客户端，以及 Linux 测试版：快速上手、支持格式、处理版本 v5、胶片外观、RawLab Analog 暗房与负片扫描、色彩分级、专业示波器、AI 降噪 v2、局部蒙版、命名快照、导出隐私、广色域导出、Sony 无线联机、实战案例、设置排错、快捷键及 CLI/MCP 自动化。

---

## 目录

1. [快速上手：5 分钟完成第一张 RAW 修图](#1-快速上手5-分钟完成第一张-raw-修图)
2. [支持的格式与四端能力对照](#2-支持的格式与四端能力对照)
3. [下载、安装与首次启动放行](#3-下载安装与首次启动放行)
4. [认识工作区、高效选片与视图控制](#4-认识工作区高效选片与视图控制)
5. [胶片外观、大师配方与自定义 LUT/配置导入](#5-胶片外观大师配方与自定义-lut配置导入)
6. [光线与色彩：曝光、曲线与精细调色](#6-光线与色彩曝光曲线与精细调色)
7. [胶片光学、空间细节与硬件 GPU AI 降噪 v2](#7-胶片光学空间细节与硬件-gpu-ai-降噪-v2)
8. [局部蒙版与污点修复：精准修饰局部画面](#8-局部蒙版与污点修复精准修饰局部画面)
9. [几何裁切、镜头校正与 HDR 双轨编辑](#9-几何裁切镜头校正与-hdr-双轨编辑)
10. [命名快照、参考对照、量化采样与视觉检视](#10-命名快照参考对照量化采样与视觉检视)
11. [预设管理、批量同步与广色域安全导出](#11-预设管理批量同步与广色域安全导出)
12. [Sony 相机无线扫码导图与实时联机实拍](#12-sony-相机无线扫码导图与实时联机实拍)
13. [分层修图实战案例（入门 · 进阶 · 高级）](#13-分层修图实战案例入门--进阶--高级)
14. [全局设置、本机数据、隐私与故障排查](#14-全局设置本机数据隐私与故障排查)
15. [桌面端快捷键速查表](#15-桌面端快捷键速查表)
16. [进阶参考：CLI 与 MCP 自动化工作流](#16-进阶参考cli-与-mcp-自动化工作流)

---

## 1. 快速上手：5 分钟完成第一张 RAW 修图

<!-- manual-meta: id="quick-start" tag="入门指南" difficulty="beginner" -->

RawLab 是全离线跨平台原生 RAW 与 HDR 暗房软件，原片始终只读，绝不上传云端。

### 五步完成你的第一张成片

1. **打开照片或目录**：按 `Cmd+O`（macOS）/ `Ctrl+O`（Windows）或拖入文件夹。没有编辑过的照片默认启用 **处理版本 v5（`rawlab/5/standard`）**，基础滑块在相同数值下贴近 Lightroom；编辑过的照片保持原来的版本和效果。
2. **先定基础风格**：在 **外观 → 胶片** 或 **大师配方** 选择外观，并用 **强度（0–200%）** 滑块微调浓淡。
3. **平衡明暗与白平衡**：按 `Cmd/Ctrl+U` 自动曝光，在 **光线** 微调高光与阴影；按 `W` 点击中性灰采样白平衡。
4. **随时对比原片**：长按 `\` 瞬时看原图，或按 `Shift+Y` 拖动实时分割线。
5. **安全导出成片**：按 `Cmd/Ctrl+Shift+E` 导出内嵌色彩配置的 JPEG（HDR 模式下导出 HDR JPEG）。

![RawLab for Mac 主编辑工作区：左侧文件浏览器、居中画布与右侧分类调整栏](../images/readme/hero-mac-zh.jpg)
*图 1-1：RawLab for Mac 编辑模式界面——左侧文件浏览器，居中画布与直方图，右侧分类调整栏。*

> **提示**：所有调整自动保存至本机 SQLite 编辑库（`edits.db`），切换照片或退出软件均不丢失进度。

---

## 2. 支持的格式与四端能力对照

<!-- manual-meta: id="overview-capabilities" tag="入门指南" difficulty="beginner" -->

### 支持的输入格式

- **主流相机 RAW**：Sony（含 ARW6 / α7 V / α1 II）、Fujifilm、Canon（含 EOS R50 V / PowerShot V1 / R6 III）、Nikon（含 Nikon HE）、Panasonic、Pentax、Hasselblad、DJI DNG、Apple ProRAW、有损/JXL DNG 及 LibRaw 0.22.2 支持机型（[RAW 格式支持清单](../reference/raw-format-support.md)）。
- **Sigma Foveon X3F**：Sigma Classic（`DP1`/`DP1S`/`DP1X`/`DP2`/`DP2S`/`DP2X`/`SD9`/`SD10`/`SD14`/`SD15`）、Merrill（含初代 `SD1`）与 Quattro 全系常规显影（含扩展线性高光余量与 macOS 一键旧版重试；非 Sigma Foveon 如 `Polaroid x530` 默认旧版模式）及内嵌缩略图快速浏览（[X3F 显影说明](../../lutools/docs/x3f-rendering.md)）。
- **手机 HDR 与日常照片**：手机增益图 HDR JPEG / HEIF，及普通 JPEG、16 位 PNG、TIFF、HEIF / HEIC。

### 四端原生能力对照

| 核心能力 | macOS（Apple Silicon） | macOS（Intel） | Windows（x64） | Android | iPhone / iPad |
| --- | --- | --- | --- | --- | --- |
| 处理版本 v5（`rawlab/5/standard`）、DCP 校准、色彩科学与曲线 | 支持 | 支持 | 支持 | 支持 | 支持 |
| **RawLab Analog** 物理胶片暗房（20 款乳剂、22 档柔光、带 8 套预设的负片直扫） | 支持（Metal） | 支持 | 支持（D3D11） | 支持（GLES 3.1） | 支持（Metal） |
| 局部蒙版 `Mask Stack v1` 与 `Spot Heal v1`（SDR） | 支持（Metal） | 支持 | 支持（D3D11） | 支持（GLES 3.1） | 支持（Metal） |
| **选择主体**（自动生成图像蒙版，需要硬件加速） | 支持 | 未实测 | 支持（模型约 82 MB） | 支持（仅 ARM64，模型约 82 MB） | 支持 |
| **选择物体**（画框或点击，生成图像蒙版，需要硬件加速） | macOS 14.4+（模型约 85 MB） | **不含** | 支持（模型约 73 MB） | 支持（仅 ARM64，模型约 73 MB） | 支持（模型约 85 MB） |
| 桌面专业示波器（波形图 / RGB 分量图 / 矢量示波器 + 4 点曲线探针） | 支持 | 支持 | 支持 | 不含 | 不含 |
| 暗房助手（本机 VLM / 可选 BYOK）与本地 IPC 窗口接管 | 支持（`0600` UDS） | 支持（`0600` UDS） | 支持（Named Pipe） | 预留 | 预留 |
| 硬件 GPU 加速（分层显存规划与 CPU 回退；最高 200 MP，Android 位图 128 MP） | Metal | Metal | Direct3D 11 | OpenGL ES 3.1 | Metal |
| 硬件 GPU AI 降噪 v2（按需下载） | 支持（Core ML，约 124 MB） | **不含** | 支持（DirectML，约 249 MB） | 不含 | 不含 |
| 导入 `.cube` / `.rlook` / `.dcp` / `.xmp` | 支持 | 支持 | 支持 | 支持 | 暂未开放文件入口 |
| 广色域 ICC 导出（`sRGB`/`P3`/`Adobe RGB`/`ProPhoto`）、16 位 TIFF、导出隐私开关与 JPEG 体积预估 | 支持 | 支持 | 支持 | 支持 | 支持 |
| HDR 编辑与兼容导出 | macOS 15+（HDR JPEG / HEIF） | macOS 15+（HDR JPEG / HEIF） | 支持（HDR JPEG） | 支持（HDR JPEG） | iOS 18+（HDR JPEG / HEIF） |
| Sony 无线导图与联机实拍 | 实验 CLI | 实验 CLI | 不含 | **正式支持** | **预览状态** |
| 应用内自动更新 | Sparkle（EdDSA） | Sparkle（EdDSA） | Velopack 安装版（P-256） | 手动 APK | 手动重签名 IPA |

### Linux 测试版的差异

Linux 测试版从 0.19.0 开始发布，本手册的表格不包含它。安装方法和还没测过的内容见[第三部分](#3-下载安装与首次启动放行)。

- **手机 HDR 照片**：带增益图的照片会当作普通 SDR 照片打开、编辑和导出，状态栏显示“HDR → SDR”。PQ 和 HLG 格式的 HEIF 还打不开。
- **还没有的功能**：HDR 编辑和导出；白平衡吸管、自动曝光、相机校准、点颜色、可选颜色和黑白混合器；在照片上拖动来调整 HSL 和色调曲线；DCP 相机配置；专业示波器、取色采样、并排对比、参考对照和五种视觉检视层；命名快照和操作历史；暗房助手；导入 `.cube` / `.rlook` / `.dcp` / `.xmp` 文件；导入或导出调整 JSON；导出 PNG 和 DNG；继续中断的批量导出、重试单张照片；诊断日志；设置窗口。Linux 版不收集使用统计。
- **选择主体和选择物体**：已经包含，用法见[第八部分](#82-选择主体与选择物体自动生成蒙版)，需要装有 Vulkan 驱动的显卡。
- **星级**：按 `Alt+0` 到 `Alt+5`。`1` 是 100% 显示，与 macOS、Windows 相同。按 `?` 查看全部快捷键。
- **数据位置**：编辑记录、预设和标记（星级、留用/淘汰、颜色标签）存在 `~/.local/share/RawLab/`；设了 `XDG_DATA_HOME` 时存在 `$XDG_DATA_HOME/RawLab/`。标记在其中的 `Marks` 文件夹。
- **`.xmp` 文件**：默认不在照片旁边写标记，但会读取已有 `.xmp` 里的标记。想把新标记也写进 `.xmp`，打开 **文件 → 新的星级和标记也写入 .xmp 文件**。

---

## 3. 下载、安装与首次启动放行

<!-- manual-meta: id="installation" tag="入门指南" difficulty="beginner" -->

从 [官网下载页](https://raw-lab.io/zh/download/) 或 [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest) 获取官方 `0.19.0` 安装包与 `SHA256SUMS.txt` 校验文件。详情见 [安装与分发说明](installation.md)。

### macOS（macOS 14+，HDR 编辑需 macOS 15+）

1. 下载 `RawLab-Mac-0.19.0-arm64.zip`（Apple Silicon）或 `RawLab-Mac-0.19.0-x86_64.zip`（Intel）。
2. 解压后将 `RawLab Mac.app` 移至用户可写目录（如 `/Applications`）。
3. 首次启动若被拦截，前往 **系统设置 → 隐私与安全性** 点击 **仍要打开**。

> **注意**：macOS 正式包使用固定自签名证书与 Sparkle EdDSA 验签，未做 Apple 公证，首次打开需手动放行一次。

### Windows（Windows 10 / 11 x64）

1. **推荐**：运行 `RawLab.Desktop-stable-Setup.exe`，支持 P-256 验签自动更新。
2. **便携版**：解压 `RawLab-Windows-0.19.0-x64.zip` 并保持目录完整，运行 `RawLab.exe`（需手动更新）。
3. 若弹出 SmartScreen 提示，点击 **更多信息 → 仍要运行**。

### Android（Android 8.0+，ARM64 / x86_64）

1. 下载安装正式签名 `RawLab-Android-0.19.0.apk`。
2. 后续正式 APK 沿用同一签名，可直接覆盖升级。

> **警告**：正式 APK 无法覆盖本地编译的 Debug 包；请先导出重要成片与配方，卸载 Debug 包后再安装正式版。

### iPhone / iPad（iOS 18+）

官方发布未签名包 `RawLab-iOS-0.19.0-unsigned.ipa`，请按 [iPhone / iPad 自签名安装指南](ios-installation.zh-CN.md) 用个人账号签名安装。

### Linux 测试版（x86_64）

Linux 测试版从 0.19.0 开始发布，更早的版本没有 Linux 下载。

**系统要求**：使用 64 位 Intel 或 AMD 处理器（x86_64）的电脑，glibc 2.39 或更新。已在 Ubuntu 24.04 和 26.04、Debian 13、Fedora 43 上启动过。运行 `ldd --version` 可以查看 glibc 版本。

**还没有测过的内容**：

- 应用窗口目前只在软件渲染下试过，还没有在真实显卡上试过。AI 降噪、选择主体和选择物体只在一块 NVIDIA 显卡（Tesla T10）上实测过。AMD 显卡、Intel 显卡和装有两块显卡的电脑都没有测过。
- 选择物体还没有在 Wayland 桌面上试过。
- 电脑有两块显卡时，AI 降噪、选择主体和选择物体都不能用，除非你指定其中一块。方法见 [AI 降噪模型安装指南](ai-model-installation.zh-CN.md#五linux-测试版)。
- 从相机导入照片和联机拍摄（USB 和 Sony Wi-Fi）都没有用真实相机试过。

**下载并校验**：从[最新版本](https://github.com/dancancer/RawLab/releases/latest)下载 `RawLab-Linux-<版本>-x86_64.AppImage` 和 `SHA256SUMS.txt`，放在同一个文件夹里。在这个文件夹里打开终端，运行下面的命令。AppImage 那一行的结尾应该是 `OK`（中文系统显示“成功”）。

```bash
sha256sum --check --ignore-missing SHA256SUMS.txt
```

**启动**：第一条命令允许这个文件运行，只需要做一次。

```bash
chmod +x RawLab-Linux-*-x86_64.AppImage
./RawLab-Linux-*-x86_64.AppImage
```

如果提示里出现 FUSE，请安装 `fuse3` 软件包。也可以在启动命令后面加上 `--appimage-extract-and-run`，这样会在 `/tmp` 里留下约 450 MB 解压后的文件。

**添加到应用菜单**（可选）：在下载文件夹里运行下面的命令。它们会把 RawLab 移到个人文件夹下的 `Applications`，并添加带图标的菜单项。几秒后菜单里还没有出现时，请注销后重新登录。

```bash
mkdir -p ~/Applications ~/.local/share/applications ~/.local/share/icons/hicolor/256x256/apps
mv RawLab-Linux-*-x86_64.AppImage ~/Applications/RawLab.AppImage
~/Applications/RawLab.AppImage --appimage-extract 'io.raw_lab.RawLab.*'
sed "s|^Exec=rawlab|Exec=\"$HOME/Applications/RawLab.AppImage\"|" squashfs-root/io.raw_lab.RawLab.desktop > ~/.local/share/applications/io.raw_lab.RawLab.desktop
cp squashfs-root/io.raw_lab.RawLab.png ~/.local/share/icons/hicolor/256x256/apps/
rm -r squashfs-root
```

如果你用 `--appimage-extract-and-run` 启动，还要把它加到 `~/.local/share/applications/io.raw_lab.RawLab.desktop` 的 `Exec=` 一行里，紧跟在路径的后引号之后。

**更新**：RawLab 会自动向 GitHub 查询新版本，24 小时内最多一次。GitHub 会看到你的 IP 地址，但不会收到照片、编辑或文件名。有新版本时，菜单栏右侧会出现提示，点击后打开下载页面。RawLab 不会自己下载或替换文件：请先删除旧的 `SHA256SUMS.txt`，再下载新的 AppImage 和新的 `SHA256SUMS.txt`，按上面的方法校验，结尾是 `OK` 或“成功”的那一行应该是新版本的文件名。然后运行上面的 `chmod` 命令，用新文件替换旧文件。已经添加到应用菜单时，文件名要保持 `RawLab.AppImage`，菜单项才能继续使用。没有添加时，请先删除旧的 AppImage；两个版本放在同一个文件夹里，上面的启动命令打开的是旧版。不想自动查询时，打开 **帮助 → 关于 RawLab**，关闭 **自动检查更新**。

**数据位置**：编辑记录、预设、标记和下载的 AI 模型在 `~/.local/share/RawLab/`。缓存在 `~/.cache/RawLab/` 和 `~/.cache/rawlab/`。设了 `XDG_DATA_HOME` 或 `XDG_CACHE_HOME` 时，这些文件夹在你指定的位置。从相机导入的照片默认存到图片文件夹下的 `RawLab Imports`，也可以另选文件夹。

**卸载**：先退出 RawLab，再删除程序、菜单项和缓存。没有添加到菜单时，直接删除你存放的 AppImage 文件。如果用过 `--appimage-extract-and-run`，还要删除 `/tmp` 里名字以 `appimage_extracted_` 开头的文件夹；别的 AppImage 也用同样的名字，请先退出它们。

```bash
rm ~/Applications/RawLab.AppImage
rm ~/.local/share/applications/io.raw_lab.RawLab.desktop
rm ~/.local/share/icons/hicolor/256x256/apps/io.raw_lab.RawLab.png
rm -rf ~/.cache/RawLab ~/.cache/rawlab
```

> **警告**：上面的命令不会删除 `~/.local/share/RawLab/`，因为你的全部编辑记录和预设都在里面。确定不再需要时才删除它。你的照片不在这个文件夹里。

---

## 4. 认识工作区、高效选片与视图控制

<!-- manual-meta: id="workspaces-ui" tag="界面操作" difficulty="beginner" -->

桌面端通过单键在 **选片**、**编辑** 与 **纯预览** 三种工作区之间即时切换。

### 桌面端三大工作区

1. **选片模式（`G`）**：缩略图网格带**「已编辑」铅笔标记**与调色效果预览（Windows 配备有界 LRU 缓存与 SMB 快速预读）。
2. **编辑模式（`D`）**：左栏切图、居中画布、右栏调色；`←` / `→` 切图，`Tab` 同时开关两侧栏。
3. **纯预览模式（`F`）**：隐藏全部侧栏与工具条；再按 `F` 或 `Esc` 返回。

![RawLab for Mac 选片工作区与已编辑标记](../images/readme/mac-select-zh.jpg)
*图 4-1：选片视图清晰标出已编辑照片并实时显示效果缩略图。*

![RawLab Windows 原生编辑工作区与实时直方图](../images/readme/windows-editor-zh.jpg)
*图 4-2：Windows 原生桌面工作区支持大容量 LRU 缩略图缓存与快速 SMB 网络目录预览。*

### 画布缩放、平移与面板展开习惯

- **一击贴边缩放**：画布左键单击或按 `Z` 在 **适合窗口 ↔ 100%** 间切换，以点击处为锚点紧贴边缘。
- **抓手与步进**：按住 **`Space`** 或鼠标中键拖动平移；`Cmd/Ctrl+0` 适合窗口，`1` 为 100%，`+` / `-` 逐级缩放。
- **三种面板展开模式**（**设置 → 通用 → 面板展开模式**）：**全部互斥**、**仅大类互斥** 或 **并行**。
- **右键菜单**：在画布、胶片带或网格右键可复制/粘贴调整、应用当前设置、导出或定位原图。

> **注意**：进入 **几何与镜头**、**局部蒙版**、**污点修复** 或 **快速预设** 时面板保持独占，且画布同时仅激活一个吸管或绘制工具。

### 平板与手机端工作区

- **iPad 横屏**：自动启用左右分栏桌面式布局。
- **iPhone 与 Android**：可双指缩放画布 + 两级工具栏；进入具体工具后启用带 **取消 / 应用** 底栏的专注模式与防丢弃确认。

![RawLab for iPad 横屏分栏工作区](../images/readme/ipad-editor-zh.jpg)
*图 4-3：iPad 横屏采用左右分栏布局，完整保留调色控制。*

![RawLab iPhone 紧凑移动端编辑界面](../images/readme/iphone-editor-zh.jpg)
*图 4-4：iPhone 紧凑移动端工作区针对单手触控优化滑块精度，并保留实时对比与直方图。*

![RawLab Android 端原生编辑界面](../images/manual/android-editor-zh.jpg)
*图 4-5：Android 原生 Compose 界面共享一致的分类结构与实时色彩引擎。*

---

## 5. 胶片外观、大师配方与自定义 LUT/配置导入

<!-- manual-meta: id="looks-luts" tag="显影调色" difficulty="beginner" -->

在管线前端先定胶片外观或大师配方，能用更少步数获得一致影调。

### 使用 24 款内置胶片模拟与 13 款大师配方

1. 打开 **外观**，浏览 **24 款纯原创开源胶片模拟**（`EKTAR 100 RawLab edition` 与 23 款纯净 Kodak 胶片外观，如 Kodachrome、Portra、Ektar、Ektachrome、TRI-X、T-MAX）或 **13 款可选参数化大师配方**（已为处理版本 5 重新调校；**CineStill 800T** 配方已从可选列表中移除，之前套过它的照片打开、复制、重置和导出仍保持原样，**胶片模拟** 里的 `800T` 胶片不受影响）。
2. 按分类、关键词搜索或 **最近使用** 快速筛选。
3. **大师配方保留你的基础调整**：套用或切换大师配方时，你的 **曝光、色温、色调、高光、阴影** 五个基础滑块保持不动，配方把自己的明暗与色调叠加上去，其余风格项（如曲线、HSL、色彩分级、柔光或胶片模拟）由配方决定；连续换配方不会越叠越重，强度拉到 `0%` 时画面等于你的基础调整本身，取消配方也不会动这五个滑块。
4. **从原片套用**：大师配方区域顶部的 **从原片套用** 按钮会把上述五个基础滑块恢复到原片，再套用当前配方，记为一步撤销；未选配方或五项基础滑块本来就在原片状态时置灰。
5. 调节 **强度（0–200%）**：`40%–80%` 克制自然，`100%–200%` 强化风格张力；含柔光或胶片模拟的配方也会随强度等比缩放。

> **普通照片（JPEG / TIFF 等）**：套着大师配方时同样可以直接调节 **色温** 与 **色调**。

![RawLab for Mac 胶片模拟面板、关键词搜索、强度滑块与自定义 LUT 导入入口](../images/manual/mac-look-zh.jpg)
*图 5-1：外观面板集中提供内置胶片模拟、分类筛选、搜索、0–200% 强度滑块与 `+` 自定义导入入口。*

### RawLab Analog 物理胶片暗房与窄带负片直扫

RawLab 从 `0.18.0` 起将以 `GPL-3.0-only` 开源的 **RawLab Analog** 物理胶片暗房直接静态编入四端原生应用、`sony2fuji` CLI 与 `rawlab_mcp`，全部离线光谱数据由 **23 份厂商技术手册**重新数字化构建：

1. **20 款光谱乳剂与 10 套相纸/观片特性**：
   - **8 款彩色负片**：`Portra 160`、`Portra 400`、`Portra 800`、`Gold 200`、`Ektar 100`、`ColorPlus 200`、`800T 无防光晕层`、`400D 无防光晕层`。
   - **4 款电影负片**：`50D`、`200T`、`250D`、`500T`。
   - **4 款彩色反转片**：`Velvia 50`、`Velvia 100`、`Provia 100F`、`Ektachrome 100`（按 D50 标准灯箱观察模型校准）。
   - **4 款银盐黑白胶片**：`Tri-X 400`、`HP5 400`、`Delta 400`、`Acros 100II`（搭配 Ilford Multigrade FB Classic 黑白相纸）。
   - 全曝光量程保持单调染料密度响应，直面太阳圆盘或强烈水面反光时高光肩部平滑收束，不会出现通道反转引起的品红或粉色杂边。
2. **输出模式切换：光学相纸印片 vs 窄带负片直扫**：
   - **暗房印片（Paper Print）**：让彩色与电影负片经过光学相纸特性曲线（如 Kodak Endura Premier、Fujifilm Crystal Archive、Vision 2383、Premier 2393），保留扎实反差与深厚趾部。
   - **负片直扫（Negative Scan）**：模拟红 `650 nm`、绿 `545 nm`、蓝 `450 nm` 窄带扫描光源读取负片染料密度，配备**自动去色罩平衡**、**扫描曝光**、**扫描反差**与**青 / 品红 / 黄色滤色**滑块。
   - 内置 **8 套负片直扫快捷预设**作为起点；选定预设后只要手动微调任意滑块，预设状态就会自动切换为**自定义**而不丢失当前调节。

### 导入 `.cube`、`.rlook`、`.dcp` 与只读 `.xmp`

1. 通过 **文件 → 导入外观…**（或移动端导入按钮）加载 `.cube`、`.rlook`（[通用 LUT 契约](../reference/formats/universal-lut.md)、[原生 DCP 外观](../reference/formats/native-dcp-look.md)）或场景线性 **`.dcp` 相机输入配置**（[DCP 契约](../../lutools/docs/camera-input-profile.md)，适用于 RAW 处理 v4+）。
2. 支持 **Adobe `.xmp` 预设与 Enhanced Profile 单向只读导入**至 `presets.db` / 外观库：参数预设按处理版本 5 导入，映射基础滑块（曝光、对比度、高光、阴影、白场、黑场、清晰度、去雾、纹理、鲜艳度、饱和度）、RAW 色温/色调、普通图相对白平衡 `IncrementalTemperature`/`IncrementalTint`（套用到 RAW 时仅略过白平衡并提示，其余照常生效；同一文件同时含 `Temperature` 与 `Incremental*` 时保留 `Temperature` 并跳过后者）、HSL、色调曲线、颜色分级、相机校准、暗角、颗粒、锐化与去紫边；跳过 Adobe 相机配置文件、Adobe 降噪（`LuminanceSmoothing`/`ColorNoiseReduction`）、镜头配置/几何裁切、蒙版与点颜色，透明列明近似映射与跳过字段，零 sidecar 回写。

> **提示（外部外观缺失保护）**：若引用的外部 `.cube`、`.rlook` 或 `.dcp` 被移动或删除，RawLab 会提示并进入降级保护模式而不清空已有调色，并暂停可能引发覆盖偏差的预设保存或复制。

---

## 6. 光线与色彩：曝光、曲线与精细调色

<!-- manual-meta: id="light-color" tag="显影调色" difficulty="intermediate" -->

**处理版本 v5（`rawlab/5/standard`）** 是没有编辑记录的新照片（RAW、JPEG、TIFF）的默认版本。它在沿用 v4 RAW 前端（并行分条 AAHD+VNG 混合去马赛克、前端捕获锐化 `raw_detail` 与场景端 `OkLCh_LMSReg` 保色相软压缩）的基础上，更新了基础滑块算法：

- **相同数值更贴近 Lightroom**：**对比度、高光、阴影、去雾、自然饱和度、纹理、清晰度** 在同样数值下得到更接近 Lightroom 的画面（白色与黑色色阶保持不变），局部蒙版里的同名滑块同步采用新算法。
- **普通照片（JPEG / TIFF）**：**曝光、色温、色调** 也同步更新，色温滑块改为 **`-100` 到 `100`**，且套用大师配方时仍可调整白平衡。
- **DNG 自带亮度校正与新 RAW 默认值**：处理版本 5 会读取无人机、手机、便携相机 DNG 文件自带的镜头亮度校正（`GainMap`），让四角亮度与色彩更自然（部分无人机 DNG 打开时会更亮）；新 RAW（X3F 除外）默认带有轻度彩色降噪（可按「轻度」预设恢复），小尺寸导出采用面积平均缩图以减少颗粒。已编辑过的旧照片保留原来的处理版本（`v1`–`v4`），画面不变。

### 光线控制与色调曲线 v2

1. **基础动态范围**：**曝光（SDR ±5 EV / HDR ±4 EV）**（`Cmd/Ctrl+U` 自动曝光）、自适应 **高光 / 阴影**、**白色 / 黑色色阶 / 对比度**，及适用 Bayer/X-Trans RAW 的 **捕获锐化（`raw_detail`）**。
2. **色调曲线 v2**：切换 **RGB 主曲线**、独立 **R / G / B 通道**、**明度（Luminosity）曲线** 与可调分界点的 **4 段参数曲线**；支持**自由拖动黑/白端点 X/Y 坐标**与画布直接拖拽调点。

![RawLab for Mac 光线与色调曲线 v2 控制面板](../images/manual/mac-light-curve-zh.jpg)
*图 6-1：桌面端光线分类与自由端点色调曲线 v2，支持 RGB / 分通道 / 明度曲线、4 段参数曲线与画布目标拖拽。*

![iPhone 端 RGB 分通道色调曲线精细调节](../images/readme/iphone-curve-zh.jpg)
*图 6-2：移动端同样完整支持自由端点与 RGB 分通道色调曲线 v2。*

### 色彩科学工具箱

- **白平衡与吸管（`W`）**：RAW 为线性相机空间温/调，SDR 光栅图为相对 WB；按 `W` 点击中性灰快速校色。
- **自然饱和度 / 饱和度**：自然饱和度优先提升低饱和色彩并保护肤色。
- **HSL（8 色域）**：分色域精调色相、饱和度、明度，支持画布取样拖拽。
- **点颜色（最多 8 组色板）**：在 3D HSB 容差内精准隔离并偏移指定局部色彩。
- **可选颜色**：9 组色彩通道 CMYK 相对/绝对调节。
- **相机校准**：管线底层调节阴影色调与 RGB 三原色倾向。
- **颜色分级 v2**：阴影、中间调、高光与全局四色轮，带分区明度、**混合**与**平衡**。
- **经典黑白 8 通道混合器**：8 色通道黑白层次分离。

![RawLab for Mac 点颜色、相机校准与可选颜色对比](../images/readme/mac-point-color-zh.jpg)
*图 6-3：点颜色（8 色板）、相机校准与可选颜色精准收束局部色彩而不影响建筑中性石材。*

![RawLab for Mac 经典黑白 8 通道混合器对比](../images/readme/mac-bw-mixer-zh.jpg)
*图 6-4：经典黑白 8 通道混合器配合分割线实时对比明暗层次。*

---

## 7. 胶片光学、空间细节与硬件 GPU AI 降噪 v2

<!-- manual-meta: id="optics-detail-ai" tag="显影调色" difficulty="intermediate" -->

### 效果与胶片光学

1. **微反差**：**纹理**（表面肌理）、**清晰度**（中频反差）、**去雾**（大气薄雾）。
2. **比例一致的片基红光晕（Film-Base Halation）**：模拟无防光晕背层电影卷中强光穿透乳剂并从片基背面反射回红敏层的空间扩散效应。多尺度光晕半径按整幅画面相对比例归一化，确保实时预览与 2400 万至 6000 万像素全尺寸导出在 Metal、Direct3D 11、OpenGL ES 3.1 与 CPU 上呈现一致的光环尺度。
3. **五族参数化光学柔光镜（共 22 档预设）**：提供无商标参数化光学散射，涵盖**暗部保留柔光**（柔化点光源并锁住深黑层次）、**纯纱柔光**（克制空气感漫射）、**星芒高光柔光**（聚拢极亮高光点星状弥散）、**经典柔焦**（轻微复古球差柔焦）与**暖边柔焦**（高光边缘微暖漫射），同时保留经典 **柔光（Bloom）**。
4. **实测银盐颗粒（8 种画幅等比缩放）**：依据厂商手册 `48 μm` 孔径实测颗粒度标定强度，亮度、色度与密度三向联动，覆盖 **`8mm`**、**`16mm`**、**`35mm`**、**`120`**、**`645`**、**`65mm`**、**`6×7`** 与 **`4×5`** 八种画幅比例，并保留经典 `135`/`120` 非对称颗粒调节。

![RawLab for Mac 胶片光学光晕、柔光与负片非对称颗粒对比](../images/readme/mac-film-optics-zh.jpg)
*图 7-1：胶片光学（光晕、柔光与非对称颗粒）为高反差光源带来真实胶片质感。*

### 细节：锐化、去边与降噪

- **亮度锐化 USM v2**：仅锐化亮度通道；提高 **边缘蒙版** 可避免放大天空与皮肤噪点。
- **紫 / 绿去边（Defringe）**：消除高反差边缘色散（RAW 与光栅图均适用）。
- **线性光域小波降噪**：全端支持亮度/色度/粗层色斑抑制；1:1 放大视口复用全局噪声模型。

![RawLab for Mac 亮度锐化 USM v2 与边缘蒙版对比](../images/readme/mac-spatial-detail-zh.jpg)
*图 7-2：GPU 空间细节与 USM v2 边缘蒙版让建筑纹理锐利而不放大天空噪点。*

### 硬件 GPU AI 降噪 v2（`Fast` Ansel + `Quality` DualDn RAW + NAFNet）

针对高感暗光场景，Apple Silicon Mac（Core ML）与 Windows x64（DirectML/D3D12）提供双模式 **AI 降噪 v2**：

1. 展开 **细节 → 降噪**（或 **设置 → 性能与 AI**）。
2. 首次使用时点击 **下载模型**（macOS 约 **124 MB**，Windows 约 **249 MB**），等待 SHA-256 校验。若直连 GitHub 较慢或需离线安装，参见 [AI 模型手动下载与国内镜像一键安装指南](ai-model-installation.zh-CN.md)。
3. 选择 **`Fast`**（Ansel，高速低显存）或 **`Quality`**（DualDn RAW + NAFNet，极致细节），调节 **0–100%** 混合强度。噪声很低的照片（全画幅相机大约在 ISO 1400 以下）在两种模式下都使用 `Fast` 模型，因为几乎没有噪声时，`Quality` 模型会让天空等平滑区域变色。

![RawLab for Mac 细节降噪面板：硬件 GPU AI 降噪与线性光域小波降噪](../images/manual/mac-denoise-zh.jpg)
*图 7-3：细节降噪面板集成按需下载的硬件 GPU AI 降噪 v2 与线性光域小波降噪。*

> **注意**：
> - 模型按需下载，可在 **设置 → 性能与 AI** 随时删除以释放磁盘空间。
> - AI 降噪 v2 **仅在硬件 GPU 上运行**，无 CPU 神经网络回退（Intel Mac 与移动端不含此功能）。
> - **Linux 测试版**使用 Windows 的模型包，在 **查看 → AI 降噪模型管理…** 里下载或删除；使用限制见 [AI 降噪模型安装指南](ai-model-installation.zh-CN.md#五linux-测试版)。
> - **Ansel / DualDn / NAFNet** 模型受独立**仅限非商业用途**许可约束，详见 [许可与归属说明](../reference/licensing.md)。

---

## 8. 局部蒙版与污点修复：精准修饰局部画面

<!-- manual-meta: id="local-edits" tag="局部精修" difficulty="intermediate" -->

> **注意**：**局部蒙版（Mask Stack v1）** 与 **污点修复（Spot Heal / Clone v1）** 仅适用于 **SDR 编辑**，HDR 目标不接收局部编辑参数。

### 8.1 非破坏性局部蒙版（Mask Stack v1）

1. 在 **局部** 大类按 **`M`**（线性渐变）、**`Shift+M`**（径向渐变）或 **`K`**（边缘感知画笔，支持 `Auto Mask`、浓度、流量与橡皮擦），或添加 **亮度范围**、**颜色范围** 与 **低饱和保护**（单张最多 **16 层 × 16 子组件**）。
2. 使用 **加 / 减 / 交 / 反转** 布尔组合选区。
3. 按 **`O`** 开关只读**洋红遮罩检视层**（绝不写入导出）。
4. 按 `[` / `]` 调整半径，`Shift+[` / `Shift+]` 以 5% 步进调整羽化。
5. 调节 **16 项局部算子**（曝光、色温、色调、去雾、高光、阴影、白/黑场、对比度、自由端点局部色调曲线、色相偏移、饱和度、局部降噪、清晰度、纹理与锐化）。

![RawLab for Mac 局部蒙版 Mask Stack v1：线性渐变手柄、真实洋红遮罩与多层布尔堆栈](../images/manual/mac-local-masks-zh.jpg)
*图 8-1：Mask Stack v1 实机界面——画布显示线性渐变手柄与洋红遮罩，右侧支持最多 16×16 布尔堆栈与 16 项局部算子。*

> **提示**：蒙版基于未裁切原始归一化画幅存储，后续旋转、拉直、透视校正或二次裁切仍能精准跟随。

### 8.2 选择主体与选择物体：自动生成蒙版

这两个按钮在 **局部蒙版** 面板的顶部。识别在本机完成，照片不会上传。结果是一个普通的蒙版图层，撤销一次就能去掉。

**选择主体**：一键选中照片里最明显的主体。

1. 点击 **选择主体**。Windows、Linux 测试版和 Android 第一次使用时会提示下载识别模型（约 82 MB），点击 **下载并选择**。Mac、iPhone 和 iPad 使用系统自带的识别，不用下载。
2. 完成后会多出一个名为「主体」的图层，洋红色区域就是选中的部分。接着用局部调整滑块修改它。
3. Android 可以在按钮旁选择识别档位：**快速**、**均衡**（默认）或 **细致**。越细致边缘越好，但更慢、更占内存；每一档要单独下载。Windows 和 Linux 先用最细的一档，显存不够时自动改用低一档，这时可能要再下载一个模型。

**选择物体**：自己指定要选什么。

1. 点击 **选择物体**。第一次使用时先点击 **下载模型**（Mac、iPhone 和 iPad 约 85 MB，Windows、Linux 测试版和 Android 约 73 MB）。
2. 贴着物体拖一个框，把它整个圈进去；也可以直接点物体。
3. 继续点击来修改：点没选上的地方会加上，点多选的地方会去掉。点一下已有的标记会删除它；重新画框就是从头再选。
4. 改错了就点击 **退一步**，桌面端也可以按 `Cmd/Ctrl+Z`。
5. 停下来后，RawLab 会自动把边缘处理得更细。点击 **完成**（桌面端也可以按回车）生成名为「物体」的图层；**取消**（桌面端 `Esc`）放弃这次选择。在 Android 上处理边缘可能要十几秒。

> **放大后移动照片**：选择物体时，单指或左键用来画框和点击。桌面端按住空格键或鼠标中键拖动照片，Mac 触控板也可以双指滑动；手机和平板用两根手指拖动。打开工具时照片上方会显示这条提示，点击 **不再提醒** 后不再出现。

**用画笔修改选区**

1. 选中图层里的 **图像蒙版** 组件，直接在照片上涂抹：**绘制** 会加入，**擦除** 会去掉。Windows 上只有 **擦除** 复选框，不勾选就是绘制。
2. 调节 **边缘羽化**（0–100%）让边缘变柔和。
3. 笔画存在单独的画笔组件里，识别出来的选区不会被改掉。选中画笔组件时，擦除只影响这支画笔画过的区域。

> **注意**：
> - 识别只用硬件加速，不会改用处理器运算。选择物体在 Mac 上需要 Apple 芯片和 macOS 14.4 或更新版本；Windows 需要支持 Direct3D 12 的硬件显卡；Linux 需要 Vulkan 驱动；Android 需要 ARM64 设备，显卡也要支持。设备不支持时，Android 不显示按钮，其他平台会提示不支持。
> - 做好蒙版后又改了镜头校正，蒙版可能对不准。看到“照片设置已变化”时，请重新选择。
> - 0.18.5 及更早版本读不了含有图像蒙版的编辑。
> - 模型的大小和删除方法见 [AI 模型安装指南第六部分](ai-model-installation.zh-CN.md#六选择主体与选择物体的模型)。

### 8.3 污点修复与仿制图章（Spot Heal / Clone v1）

1. 按 **`Q`** 或进入 **局部 → 污点修复**（单张最多 **128 项**）。
2. `[` / `]` 调半径，`Shift+[` / `Shift+]` 调羽化。
3. **单击**放置圆形修复点，或**按住拖拽**绘制胶囊涂抹路径。
4. 选择 **修复（Heal）**（融合周围亮度与渐变）或 **仿制（Clone）**（直接复制纹理）；后台 **自动（Auto）** 寻源后也可随时拖动源点圆圈切为 **手动（Manual）**。

![RawLab for Mac 污点修复与仿制图章 Spot Heal v1：胶囊涂抹路径、圆形修复点与源点锚圈](../images/manual/mac-spot-heal-zh.jpg)
*图 8-2：Spot Heal / Clone v1 实机界面——支持胶囊路径与圆形修复点，虚线连接源点锚圈可手动拖拽校正。*

> **提示**：污点修复在色调、外观与蒙版之前执行，修补区域会自动继承后续全部调色与颗粒。

---

## 9. 几何裁切、镜头校正与 HDR 双轨编辑

<!-- manual-meta: id="geometry-hdr" tag="局部精修" difficulty="intermediate" -->

### 9.1 裁切、拉直、透视与镜头校正

1. 按 **`R`** 或打开 **几何与镜头** 进入独占几何草稿模式。
2. 锁定比例（`3:2`、`4:3`、`16:9`、`1:1`）或自由裁切，拉直地平线（`±45°`）、翻转或校正梯形透视。
3. 开启 **镜头校正**（Lensfun 畸变、倍率色差、暗角与自动裁切；桌面 SDR 仅限 RAW，移动端支持 RAW + 光栅图；见 [镜头校正参考](../reference/platforms/lens-correction.md)）。
4. 点击 **应用** 提交，或 **取消**（`Esc`）放弃草稿。

![RawLab for Mac 几何裁切、水平拉直、透视与镜头校正独占草稿工作区](../images/manual/mac-geometry-zh.jpg)
*图 9-1：按 `R` 进入几何与镜头独占草稿模式，画布叠加三分构图网格与旋转预览，底部提供「取消 / 应用」提交栏。*

### 9.2 HDR 双轨编辑与 SDR 回退

在支持系统（macOS 15+、iOS 18+、Windows FP16、Android API 34+）打开增益图 HDR JPEG/HEIF、相机 RAW HDR v4 或 Apple ProRAW 时：

1. 开启 **HDR 模式** 后，系统为同一照片**独立保存 HDR 与 SDR 两套调整**。
2. **HDR 输出** 面板解锁 **HDR 亮度上限（0–6 EV）** 与 **SDR 底图曝光 / 对比度 / 饱和度**。
3. 按 `Cmd/Ctrl+Shift+E` 导出增益图 **HDR JPEG**、**HDR HEIF**（macOS/iOS）或显式 SDR 成片。

---

## 10. 命名快照、参考对照、量化采样与视觉检视

<!-- manual-meta: id="inspection-compare" tag="界面操作" difficulty="intermediate" -->

所有对比视图、命名快照、对焦点叠层与视觉检视均为**纯只读辅助**，绝不写入导出像素。

![RawLab for Mac 调整前后分割线对比](../images/readme/mac-compare-zh.jpg)
*图 10-1：按 `Shift+Y` 开启实时分割线对比，直观核对色彩与质感变化。*

![RawLab for Mac 量化采样监视与固定对比锚点 RGB/HSB 读数](../images/manual/mac-inspect-zh.jpg)
*图 10-2：开启「取样监视」并固定 #1、#2 锚点后，右侧实时对照调整前后精确 RGB / HSB 数值，直方图同步显示亮度游标。*

### 对比、快照与对焦点检视工具

| 检视工具 | 桌面快捷键 / 入口 | 用途 |
| --- | --- | --- |
| **按住看原图** | 长按 `\` | 瞬时对照未修原片，松手恢复 |
| **并排 / 分割线对比** | `Y` / `Shift+Y` | 并排对照整体反差或拖动标尺贴近比对细节 |
| **命名编辑快照** | 快照面板（`edits.db` v2） | 保存不限数量的 SDR/HDR 命名检查点并支持单步撤销恢复 |
| **参考样片对照** | 对比 → 参考样片 | 与快照、同目录照片或只读外部样片并排/卷帘对照，带双直方图与 `RGB + HSB` 矢量准星 |
| **RAW 对焦点叠加** | 视图 / 工具栏对焦点开关 | 基于 LibRaw `0.22.2` 的只读 AF 框叠加（随几何变换对齐，手动对焦诚实提示不可用） |
| **高光 / 阴影溢出警示** | `J` | 标出死白过曝与死黑欠曝区域 |
| **50% 中性灰视觉休整层** | `Shift+G` | 长时间调色后切至中性灰 3 秒重置眼部白平衡适应 |
| **照片信息叠层** | `I` | 循环显示机身、镜头、曝光参数与尺寸 |
| **实时直方图与 RGB/HSB 采样** | 视图 → 直方图 / 画布采样 | 实时读取 `RGB + HSB` 与亮度游标，最多固定 **4 个跟随几何变换的锚点** |
| **桌面专业示波器（macOS 与 Windows）** | 专业示波器面板 | 实时 **波形图（Waveform）**、**RGB 分量图（RGB Parade）** 与 **矢量示波器（Vectorscope）**，与最多 **4 个色调曲线探针**联动追踪通道分离与高光滚降 |
| **五种视觉检视层** | 检视菜单 | 素描明度、冷暖黑白反差、过饱和热力图、肤色色相放大、50% 中性灰 |

### 桌面专业示波器与四点色调曲线探针

在 **macOS** 与 **Windows** 上打开 **专业示波器** 面板，即可实时观察**波形图**（画面横向亮度分布）、**RGB 分量图**（红绿蓝三通道独立平衡）与**矢量示波器**（色相角与饱和度分布）。在画布上钉入最多 **4 个采样锚点**后，拖动 **色调曲线 v2** 时四枚探针会同步更新亮度与三通道分离读数，方便在大光比场景下量化核验高光过渡与中性灰准度。

---

## 11. 预设管理、批量同步与广色域安全导出

<!-- manual-meta: id="presets-batch-export" tag="联机与导出" difficulty="beginner" -->

### 预设与跨照片选择性同步

1. **快速 / 我的预设**：保存常用配色（或导入的 `.xmp` 预设）一键复用。
2. **选择性复制 / 粘贴**：按 `Cmd/Ctrl+Shift+C` 预览各分类字段数量后复制，切到目标照片按 `Cmd/Ctrl+Shift+V` 粘贴。`local_masks` 与 `spot_heal` **默认不勾选**，防止局部涂抹误同步。
3. **JSON 与历史**：支持 **导出 / 导入调整参数 JSON…**、撤销（`Cmd/Ctrl+Z`）、重做（`Cmd/Ctrl+Shift+Z`）、**本次会话历史**与确认重置（`Cmd/Ctrl+Shift+R`）。

![RawLab for Mac 选择性复制调整对话框与局部蒙版/污点修复默认保护开关](../images/manual/mac-copy-adjustments-zh.jpg)
*图 11-1：按 `Cmd/Ctrl+Shift+C` 预览各分类字段数量，「局部蒙版」与「污点修复」默认保持未勾选。*

### 可恢复批量导出与广色域输出格式

1. 在选片模式（`G`）多选，或使用 **文件 → 批量编辑… / 批量导出…**。
2. 启动批量导出时 RawLab 自动**冻结每张照片的参数与外观快照**，后台并发出图，支持随时取消或单张失败重试。

| 导出格式 | 适用场景与色彩保证 |
| --- | --- |
| **JPEG（8 位）** | 确定性 8 位抖动消色带，支持嵌入 `sRGB`、`Display P3`、`Adobe RGB (1998)` 或 `ProPhoto RGB` 真 ICC 配置 |
| **16 位整数 RGB PNG** | 无损 16 位高精度并嵌入 ICC 配置（`iCCP`） |
| **16 位无损压缩 TIFF** | 16 位归档无损 TIFF，支持 **`Deflate`（ZIP）** 与 **`旧版` LZW** 压缩（`< 4 GiB` 防溢出校验）及真 ICC 嵌入 |
| **16 位渲染型 DNG** | 带内嵌预览图（[色彩与渲染契约](../../lutools/docs/color-contract.md#rendered-dng)） |
| **HDR JPEG / HDR HEIF** | 保留高动态范围增益图（HDR HEIF 适用于支持的 macOS/iOS），普通屏自动回退 SDR |

> **提示**：支持原尺寸或指定长边配合 **输出锐化**（关 / 低 / 标准 / 高），保留 EXIF/XMP，并先写临时文件再原子替换目标文件。

### 导出隐私开关与 JPEG 体积实时预估

四端均已默认启用导出隐私保护与实时文件体积估算：

1. **默认剥离 GPS 定位与机身/镜头序列号**：导出 JPEG、PNG 与 TIFF 时默认去除拍摄 GPS 坐标及机身、镜头序列号和所有者标签；如需保留，可在导出面板显式开启**包含位置信息**或**包含序列号**（Android 开启后同步保留 EXIF `0xA435` 镜头序列号）。
2. **JPEG 画质（`1–100`）与异步体积预估**：拖动 JPEG 画质滑块（`1–100`）即可异步实时预估最终成片体积再决定是否落盘；Android 端同时升级为紧凑统一的导出格式选择器。

---

## 12. Sony 相机无线扫码导图与实时联机实拍

<!-- manual-meta: id="sony-wifi" tag="联机与导出" difficulty="intermediate" -->

无需读卡器，手机通过 Wi-Fi 直连 Sony 相机选片导图或实时联机取景。

> **平台状态说明**：**Android 端正式支持**（已实测 α7C II 固件 2.00 与 ZV-E10）；**iOS 端为预览状态**（尚无真机实测，详见 [0.18.0 发布说明](../releases/v0.18/v0.18.0.md) 与 [0.17.0 发布说明](../releases/v0.17/v0.17.0.md)）。

### 步骤一：扫码无线连接

1. 在 Sony 相机菜单打开智能手机连接二维码。
2. 在 RawLab 移动端进入 **相机导图 / 无线联机** 扫码连入相机热点。
3. 需 **SSH 访问认证**的新款机身（如 α7C II / α7 V）按提示输入一次凭据（Android 内置单次尝试防锁定保护）。

### 步骤二：双卡槽增量选片导入

1. 在 **卡槽 1 / 卡槽 2** 浏览 RAW 与 JPEG 缩略图。
2. 已导入文件自动追踪，断线重连可**增量续传**；可选 JPEG 缩放提升分享速度。

![Android 端 Sony 相机无线扫码选片导入界面](../images/readme/android-camera-import-zh.jpg)
*图 12-1：Android 端支持双卡槽浏览、增量续传与批量选片直传。*

### 步骤三：实时联机实拍（Tethering）

1. 切换至 **联机实拍** 预览实时取景。
2. **点击画面任意位置触摸对焦**，切换对焦区域并远程触发快门，成片直接拉入 RawLab 审片调色。

![Android 端 Sony 相机实时无线联机取景与点按对焦](../images/readme/android-tether-zh.jpg)
*图 12-2：现场联机实时取景、点按对焦与远程快门控制。*

---

## 13. 分层修图实战案例（入门 · 进阶 · 高级）

<!-- manual-meta: id="workflows-examples" tag="实战案例" difficulty="intermediate" -->

以下 8 个端到端实战案例按难度分级，可直接照步骤练习。

### 入门案例 1：5 分钟完成旅行 RAW 胶片出片（入门）

**场景**：阴天平淡街头 RAW 快速出片。

1. 按 `D` 打开照片，在 **外观 → 胶片** 选 `Kodak Ektar 100` 或 `Kodak Kodachrome 64`，强度 `85%`。
2. `Cmd/Ctrl+U` 自动曝光，**高光** `-35`、**阴影** `+25`。
3. **效果 → 颗粒** 选 `135` 预设，强度 `18%`。
4. 长按 `\` 核对后按 `Cmd/Ctrl+Shift+E` 导出。

### 入门案例 2：30 秒批量同步连拍色调并导出（入门）

**场景**：统一同场景 20 张照片，不误同步局部涂抹。

1. 在第 1 张按 `Cmd/Ctrl+Shift+C`，保留 **外观 / 光线 / 颜色 / 效果** 勾选（`局部蒙版` 与 `污点修复` 保持未勾选）并复制。
2. 按 `G` 选中其余 19 张，右键 **粘贴调整**。
3. 全选 20 张，**文件 → 批量导出…**，长边 `2560 px` + **标准** 输出锐化，后台并发出图。

### 进阶案例 3：局部蒙版 + 污点修复联合精修（进阶）

**场景**：消除远景塔吊、压暗亮天空并突出前景植被而不染灰白云。

1. **去杂物**：按 `Q`（**污点修复** `修复` 模式），`[` / `]` 调尺寸并沿塔吊拖出胶囊路径（必要时拖动源点圆圈至纯净天空）。
2. **压暗天空**：按 `M` 拉下**线性渐变**，按 `O` 确认洋红遮罩，用开启 `自动蒙版` 的画笔（`K`）减去塔楼，调局部曝光 `-0.6 EV`、去雾 `+15`。
3. **局部提色植被**：新建 **颜色范围** 蒙版吸取前景草木并勾选 **低饱和保护** 守住白云，微调局部色相与饱和度。
4. 按 `Shift+Y` 检查边界后导出。

![局部蒙版 Mask Stack v1 实拍前后对照：关闭局部蒙版 vs 开启天空渐变与局部压暗](../images/manual/workflow-mask-zh.jpg)
*图 13-1：案例 3 局部蒙版前后实拍对照——压回天空高光并平衡教堂石材影调。*

![污点修复 Spot Heal v1 2.2× 局部放大实拍前后对照：无痕消除古桥对岸现代塔吊](../images/manual/workflow-heal-zh.jpg)
*图 13-2：案例 3 污点修复 2.2× 放大实拍对照——无痕消除远景塔吊且保留桥身与云层纹理。*

### 进阶案例 4：夜景氛围暗房——光晕或 8 通道黑白（进阶）

**场景**：去除数码夜景生硬感，营造胶片光晕或经典银盐黑白。

- **彩色电影感**：
  1. 选用负片外观或大师配方，压低高光至 `-45`。
  2. 开启 **光晕**（`40–65`）、**柔光**（`20–30`）与 `135` 颗粒。
  3. **颜色分级 v2** 给阴影加冷青、高光加暖琥珀。
- **经典黑白**：
  1. 开启 **经典黑白 8 通道混合器**。
  2. 压低 **蓝色 / 青色**（`-40`）加深夜空，拉高 **橙色 / 黄色**（`+30`）提亮灯笼与石墙。
  3. 在 **色调曲线 v2** 略抬黑场左端点做出柔和银盐暗部。

### 进阶案例 5：外拍现场 Android 无线导图直出（进阶）

**场景**：现场无电脑，快速交付 3 张成片。

1. 在 Android 端 RawLab 扫码连入 Sony 相机 Wi-Fi。
2. 切至 RAW 卡槽导入 3 张精选（支持断点续传）。
3. 套用大师配方并用白平衡吸管与色调曲线微调，导出高质量 JPEG。

### 高级案例 6：ISO 6400 夜景 AI 降噪 v2 与点颜色（高级）

**场景**：清除 ISO 6400 夜空彩噪并保住建筑窗格与收束杂色偏。

1. **AI 降噪 v2**：在 Apple Silicon Mac 或 Windows DirectML 启用 `Quality`（DualDn RAW + NAFNet）或 `Fast`（Ansel），混合度 `75%`；按 `1` 配合 `Space` 核对夜空与窗格。
2. **边缘蒙版锐化**：开启 **USM v2** 并将 **边缘蒙版** 调至 ~`70%`，避免拉回天空噪点。
3. **点颜色去偏色**：用 **点颜色** 吸取偏紫/偏绿高光并收束为深蓝与暖金；按 `Shift+G` 用 50% 中性灰休整视觉 3 秒。
4. 导出 **16 位无损压缩 TIFF**（Deflate）或 **Display P3 / sRGB** 成片。

![ISO 6400 夜景 2.2× 局部放大实拍对照：关闭降噪 vs Core ML 硬件 AI 降噪](../images/manual/workflow-denoise-zh.jpg)
*图 13-3：案例 6 ISO 6400 夜景 2.2× 放大对照——硬件 GPU AI 降噪清除夜空彩噪并保持窗格锐利。*

### 高级案例 7：HDR 双轨精修与 CLI 批量流水线（高级）

**场景**：兼顾 HDR 屏幕高光与普通 SDR 观感，或命令行批处理上百张 RAW。

- **HDR 双轨**：
  1. 在 **HDR 模式** 完成主调色。
  2. 在 **HDR 输出** 调节 **HDR 亮度上限** 与 **SDR 底图曝光/对比度**。
  3. 导出 **HDR JPEG**（或 macOS/iOS **HDR HEIF**）。
- **CLI 批处理**：从桌面导出 Edit JSON，交由 `sony2fuji` 批量出图（第 16 节）。

### 进阶案例 8：物理胶片暗房、负片直扫与暗房助手分步调色（进阶）

**场景**：在同一张已校准 RAW 上切换对比相纸印片与窄带负片直扫，或从未调 `0 EV` 原片启动桌面暗房助手执行受控分步调色。

- **物理胶片暗房与负片直扫**：
  1. 先校准基础曝光、白平衡与水平垂直构图，确保胶片密度与色罩反演处于稳定区间。
  2. 启用 **RawLab Analog**，选用 `Portra 400` 或 `800T 无防光晕层` 并设定画幅（如 `35mm` 或 `120`）。
  3. 切换**输出模式**对比**暗房印片**（如 `Endura Premier`）与**负片直扫**，挑选 **8 套快捷预设**之一再微调**扫描曝光**、**反差**或**青品黄滤色**（面板状态自动切为**自定义**）。
  4. 夜景可按需开启**片基红光晕**或**暗部保留柔光 / 星芒高光柔光**，并在桌面端结合**专业示波器**检查高光收束。
- **桌面暗房助手（macOS 与 Windows）**：
  1. 从未调 `0 EV` 原片起步，在关键高光、主体与暗部钉入 3–4 个采样锚点。
  2. 打开**暗房助手**，描述修图意图后点击**生成建议**；系统会在写入任何参数前自动保存一份 **`0 EV` 基准撤销快照**。
  3. 在零落盘预览中按明暗 → 色彩 → 胶片质感顺序观察推演步骤与直方图变化；较大幅度曝光/阴影变动会弹出二次确认，冲突滑块自动锁定，点击**停止**可随时取回控制权。
  4. 通过 `50/50` 分割线核验满意后点击**应用**，随时可一键撤销回到 `0 EV` 原片。

---

## 14. 全局设置、本机数据、隐私与故障排查

<!-- manual-meta: id="settings-troubleshooting" tag="设置与排错" difficulty="beginner" -->

### 全局设置五大分类（`Cmd+,` / `Ctrl+,`）

1. **通用**：6 种语言（简体中文、English、日本語、Deutsch、Español、Français）、桌面 **面板展开模式**、**照片四周留白**（默认关闭）。
2. **性能与 AI**：
   - **渲染加速**：**GPU 自动**（默认，安全回退 CPU）、**强制 GPU**（严格排障）或 **仅 CPU**。
   - **AI 降噪模型管理**：按需下载 `rawlab-ai-denoise-v2`、查看非商用许可，或点击 **删除已下载模型** 释放约 **124 MB**（macOS）/ **249 MB**（Windows）。
   - **选择主体的识别模型** / **选择物体的识别模型**：查看占用的空间，或点击 **删除已下载模型**。Mac 只有选择物体的模型。iPhone 和 iPad 直接在 **设置** 里，Android 在 **设置 → 存储与缓存** 里合成一项，Linux 测试版在 **查看 → AI 降噪模型管理…** 里。
3. **存储与缓存**：清理缩略图等临时缓存，**绝不删除原片、编辑参数、预设或已导入外观**。
4. **隐私与更新**：
   - **匿名使用统计（RUM）**：随时关闭，绝不包含像素、预览、文件名、路径或 EXIF（[使用统计契约](../reference/rum-analytics.md)）。
   - **故障诊断日志**：**默认关闭**，开启后按 30 分钟租约录制并脱敏本地路径与文件名（[故障诊断日志契约](../reference/diagnostic-logging.md)）。
   - **软件更新（桌面端）**：默认自动检查更新，可选退出时自动安装。
5. **智能助手（桌面端可用，移动端预留）**：
   - **暗房助手**：默认连接本机离线 VLM 服务（**Ollama** 或 **LM Studio**），原片与预览图全程不离开本机；如需接入自备云端模型（BYOK），须先通过显式上传授权，API 密钥加密保存于系统钥匙串。
   - **外部 Agent 接管（`agent-ipc-v1`）**：仅通过本机 `0600` 权限 Unix 域套接字（macOS）或当前用户 Named Pipe（Windows）通信，零 TCP 监听，首次接管弹窗确认，支持零落盘试看与一键停止/撤销（`user_revoked`）。

![RawLab for Mac 五大分类统一全局设置窗口：性能与 AI 渲染加速与模型管理](../images/manual/mac-settings-zh.jpg)
*图 14-1：按 `Cmd+,`（或 Windows `Ctrl+,`）打开统一全局设置窗口，管理通用、性能与 AI、存储与缓存、隐私与更新及智能助手。*

### 本机数据存储位置

编辑记录、命名快照与预设由本机 SQLite 3.54.1 WAL 数据库（`edits.db` `schema_version = 2` / `presets.db`）持久化：
- **macOS**：`~/Library/Application Support/RawLab/`
- **Windows**：`%LOCALAPPDATA%\RawLab\`
- **Android / iOS**：应用私有沙盒目录

**每日自动备份与损坏恢复**：RawLab 会在后台每天为编辑库与预设库各留一份备份，存放在对应数据目录下的 `Backups/` 文件夹中（`Edits/Backups/edits-YYYY-MM-DD.db` 与 `Presets/Backups/presets-YYYY-MM-DD.db`）。空库或自上次备份以来没有改动时不重复生成，每个库最多保留最近 10 份不同状态的备份，超出后自动清理最旧的备份。如果打开时发现 `edits.db` 损坏，软件会先把坏文件以 `edits.db.corrupt-*` 保留在同一文件夹中，再按日期从新到旧自动寻找第一份校验通过的备份复制恢复并给出提示（原备份文件保持不变）；若没有任何可用备份，则新建空库并提示。

> **注意**：Edit JSON 按实际启用的功能输出最低兼容 `schema_version`（`raw_detail` v23、广色域/TIFF v24、DCP `input_profile` v25、Analog 负片扫描 v26、捕获锐化 v2 为 v27、图像蒙版 v28、预览亮度对齐 v29）。`0.19.2` 及更早版本无法读取处理版本 5 的编辑、预设或格式 6 的大师配方；旧版 Linux 测试版（`0.19.0`–`0.19.2`）保存处理版本 5 的编辑时会把它写回版本 4，跨设备共用编辑库时请同步升级。

### 常见问题与故障排查

| 症状 | 常见原因 | 解决方案 |
| --- | --- | --- |
| macOS 首次提示“无法验证开发者” | 固定自签名证书，未做 Apple 公证 | **系统设置 → 隐私与安全性 → 仍要打开** |
| Windows SmartScreen 警告 | 未使用商业 Authenticode 证书 | **更多信息 → 仍要运行**（自动更新校验 P-256 签名） |
| 找不到 AI 降噪或提示不支持 | Intel Mac、移动端、未下载模型或缺少 DirectML 显卡 | 仅 Apple Silicon Mac 与 Windows x64 DirectML 独显支持；在 **设置 → 性能与 AI** 下载模型，或参考 [AI 模型手动/镜像安装指南](ai-model-installation.zh-CN.md)。Linux 见[该指南第五部分](ai-model-installation.zh-CN.md#五linux-测试版) |
| 提示“此设备不支持选择主体”（Mac 上是“这台 Mac 不支持选择主体”）或“此设备不支持选择物体”，或 Android 上没有这两个按钮 | 没有可用的硬件显卡，或系统版本太低；Intel Mac 不含选择物体 | 核对 [8.2](#82-选择主体与选择物体自动生成蒙版) 里的要求并更新显卡驱动；也可以改用画笔、渐变或范围蒙版。Linux 电脑有两块显卡时，按 [AI 模型安装指南第五部分](ai-model-installation.zh-CN.md#五linux-测试版)指定一块 |
| 识别模型下载没有完成 | 网络中断、连不上 GitHub，或存储空间不够 | 检查网络和空间后再点一次下载，会从中断的地方继续；提示暂时下载不到时，稍后再试或更新 RawLab |
| 选择主体或选择物体时提示“可用内存不够” | 内存或显存被其他应用占用 | 关掉一些应用后再试；Android 可以把选择主体改成 **均衡** 或 **快速** |
| 提示“照片设置已变化，请重新选择主体”或“…重新选择物体” | 做好蒙版后改了镜头校正 | 重新选择，或把镜头校正改回原来的设置 |
| 提示“这次的边缘没有修细” | 细化边缘没有成功，保留了较粗的选区 | 选中 **图像蒙版** 组件，用画笔修整，或调节 **边缘羽化** |
| 提示“所选 AI 显卡不可用” | 设置里指定的显卡已经拔掉或停用 | Windows 在 **设置 → 性能与 AI** 重新选择 **AI 降噪显卡**；Linux 点击提示旁的 **AI 降噪显卡…** |
| 导出大图或开蒙版报错渲染失败 | 手动设为 **强制 GPU** 且显存不足 | 在 **设置 → 性能与 AI** 改回 **GPU 自动**（或切至 `Fast` AI 降噪） |
| 提示“外部外观缺失” | `.cube` / `.rlook` / `.dcp` 文件被移动或删除 | 放回原位、重新导入或切换内置外观 |
| HDR 模式无法使用局部蒙版或污点修复 | `Mask Stack v1` 与 `Spot Heal v1` 仅支持 SDR | 切回 SDR 编辑轨道执行局部精修 |
| Android 无法直接覆盖安装新版 APK | 本机装有不同签名的 Debug 包 | 先导出成片与配方，卸载 Debug 包后再装正式版 |
| Android 连接 WPA3 相机热点弹出二次确认 | 扫描缓存未命中时的系统安全确认 | 点击 **连接 / 允许** 完成配对 |
| iOS 连接新款 Sony 相机（如 α7 V）SSH 认证失败 | iOS 无线联机处于 **预览状态** | 优先使用 Android 无线工作流，或读卡器导入 iOS |
| 老款 DP1 / DP1S X3F 高光或参数被拒 | 旧版高光范围差异 | 升级 `v0.18.0`（完整 `[-2.0, +2.0]` DP1S 范围与 Mac 一键 **使用旧版显影并重试**） |
| Sigma X3F 在 `-2 EV` 下比 SPP 同参数更亮、反差更柔和 | SPP 在陡峭反差 S 曲线前做曝光缩放（暗部/中间调约降 `-2.6 ~ -2.9 EV`）；RawLab 缓存 `EV 0` 扩展线性输出并在其后执行精确线性缩放（`-2.00 EV = 0.25x`）以实现免重解码实时编辑 | 属于预期行为，且溢出白点之上的高光细节仍由扩展线性余量保留；如需贴近 SPP 更重反差的 `-2 EV` 观感，可微增对比度（或配合高光/阴影将曝光再拉低 `~0.5–0.8 EV`） |
| 负片直扫的预设名自动切换为**自定义** | 手动微调了扫描曝光、反差、自动去色罩或青品黄滤色滑块 | 属于预期行为，随时可重新点选 8 套内置扫描预设恢复默认参数 |
| `100–200 MP` 超大图出现分条渲染或显存降档提示 | 共享 GPU 显存预算规划器自动切入 `T1`/`T2` 分条模式或降档以防止显存溢出 | **GPU 自动**模式下的正常保护行为；请保持**GPU 自动**（设为**强制 GPU**时超显存任务将直接报错） |

---

## 15. 桌面端快捷键速查表

<!-- manual-meta: id="shortcuts" tag="快捷键参考" difficulty="beginner" -->

> **提示**：光标在文字或数字输入框内时，单键快捷键自动暂停；按 `Esc` 可退出弹窗或草稿。

### 工作区与画布视图

| 操作 | macOS | Windows |
| --- | --- | --- |
| 选片 / 编辑 / 纯预览模式 | `G` / `D` / `F` | `G` / `D` / `F` |
| 开关左右两侧栏 | `Tab` | `Tab` |
| 单独开关文件树 / 调整栏 | `Cmd+Opt+L` / `Cmd+Opt+A` | 工具栏按钮 |
| 上一张 / 下一张 | `←` / `→` | `←` / `→` |
| 适合窗口 ↔ 100% | 画布单击 或 `Z` | 画布单击 或 `Z` |
| 适合窗口 / 100% / 缩放 | `Cmd+0` / `1` (`Cmd+1`) / `+` `-` | `Ctrl+0` / `1` (`Ctrl+1`) / `+` `-` |
| 临时抓手平移 | 按住 `Space` 或鼠标中键拖动 | 按住 `Space` 或鼠标中键拖动 |

### 对比、检视与修图工具

| 操作 | macOS | Windows |
| --- | --- | --- |
| 按住看原片（Before） | 长按 `\` | 长按 `\` |
| 并排 / 分割线对比 | `Y` / `Shift+Y` | `Y` / `Shift+Y` |
| 溢出警示 / 50% 中性灰 | `J` / `Shift+G` | `J` / `Shift+G` |
| 循环照片信息叠层 | `I` | `I` |
| 裁切与几何 / 白平衡吸管 / 污点修复 | `R` / `W` / `Q` | `R` / `W` / `Q` |
| 局部画笔 / 线性渐变 / 径向渐变 | `K` / `M` / `Shift+M` | `K` / `M` / `Shift+M` |
| 选择物体：完成 / 取消 / 退一步 | `Return` / `Esc` / `Cmd+Z` | `Enter` / `Esc` / `Ctrl+Z` |
| 洋红遮罩开关 | `O` | `O` |
| 画笔/修复点半径与羽化（±5%） | `[` `]` / `Shift+[` `Shift+]` | `[` `]` / `Shift+[` `Shift+]` |

### 文件、编辑与全局设置

| 操作 | macOS | Windows |
| --- | --- | --- |
| 打开照片 / 快速导出 | `Cmd+O` / `Cmd+Shift+E` | `Ctrl+O` / `Ctrl+Shift+E` |
| 自动曝光 | `Cmd+U` | `Ctrl+U` |
| 撤销 / 重做 | `Cmd+Z` / `Cmd+Shift+Z` (`Cmd+Y`) | `Ctrl+Z` / `Ctrl+Shift+Z` |
| 复制 / 粘贴 / 重置调整 | `Cmd+Shift+C` / `V` / `R` | `Ctrl+Shift+C` / `V` / `R` |
| 打开全局设置 | `Cmd+,` | `Ctrl+,` |

---

## 16. 进阶参考：CLI 与 MCP 自动化工作流

<!-- manual-meta: id="cli-mcp-appendix" tag="进阶自动化" difficulty="advanced" -->

批处理脚本与 AI 工作流可通过 `sony2fuji` 命令行与 `rawlab_mcp` 本地服务调用同一套 C++17 核心。

### 单张与批量显影示例

```bash
# 1. 输出中性 16 位参考 PNG（不套用 LUT）
sony2fuji input.ARW --no-lut -o output/neutral.png

# 2. 对目录下 ARW 批量套用 LUT 并导出 JPEG
mkdir -p output
for raw in photos/*.ARW; do
  [ -f "$raw" ] || continue
  name="$(basename "$raw" .ARW)"
  sony2fuji "$raw" -l /path/to/FLog2_to_ETERNA_65grid_V.1.00.cube -o "output/$name.jpg"
done
```

### 自动调整（`--auto-adjust`）、命令行 AI 降噪与量化诊断

```bash
# 按处理版本 5 的场景规则生成起步建议（不改照片和编辑记录）
sony2fuji --auto-adjust photo.ARW --json
sony2fuji --auto-adjust photo.ARW --scene night --preview auto.png --long-edge 1600 --json

# 校验 Edit JSON 配方（最高支持 v29）并可选启用硬件 GPU AI 降噪
sony2fuji --recipe recipe.json --print-recipe --json
sony2fuji --recipe recipe.json --ai-denoise quality --ai-strength 0.75 --json

# 执行 B->S->H 直方图诊断并在指定归一化坐标采样 RGB/HSB（无配方时按新照片处理版本 5 起步）
sony2fuji --recipe recipe.json --analyze --sample 0.50,0.22,sky --sample 0.45,0.68,subject --json
```

- **自动调整（处理版本 5 RAW）**：自动区分日光、平雾、阴影、亮天空、夜景、灯光等场景给出曝光、白平衡、高光与轻微对比度建议，并在高感光度（等效 ISO `>= 2500`）时提高彩色降噪；可用 `--scene` 传入 `night`、`sunset`、`silhouette`、`snow`、`stage`、`high_key`、`low_key`、`backlit` 提示。处理版本 1–4 与普通照片的结果保持不变。
- **默认起点**：无配方 `--analyze`、MCP `sync_photo_edit` 与 `save_preset` 均以处理版本 5 为新照片起点，关闭前端捕获锐化（`raw_detail: "off"`）在新 RAW 的处理版本 5 下同样可用。

### 本地 MCP 服务（`rawlab_mcp`）

`rawlab_mcp` 通过本地 stdio 运行，不开放任何网络端口：
- **10 个默认只读与沙盒渲染工具**：`capabilities`、`validate_recipe`、`image_info`、`render_preview`、`export_photo`、`diagnose_image`、`list_catalog_looks`、`inspect_xmp`、`probe_camera_input_profile`、`list_dng_embedded_profiles`。
- **8 个持久化同步工具（`--enable-gui-sync`）**：`save_preset`、`sync_photo_edit`、5 个命名快照管理 tool 与 `import_xmp_preset`。
- **8 个桌面接管工具（`--enable-takeover`）**：`takeover_*` IPC 会话控制与 `darkroom_assist`。

- CLI 参数与构建：[共享核心与 CLI 文档](../../lutools/README.md)
- Edit JSON 规范（`v1`–`v29`）：[Edit JSON 与 Agent 接口](../../lutools/docs/edit-json.md)
- MCP 安装与配置：[RawLab MCP 文档](../../tools/mcp/README.md)

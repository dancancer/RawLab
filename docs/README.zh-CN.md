<p align="center">
  <img src="../RawLabMac/Resources/AppIcon.png" width="128" height="128" alt="RawLab 应用图标">
</p>

<h1 align="center">RawLab</h1>

<p align="center">
  <strong>任何相机，任意色彩，随处显影。</strong><br>
  开源跨平台原生 RAW、适马 X3F 与 HDR 照片暗房——胶片模拟与物理光学、DCP 校准、局部蒙版、污点修复、广色域 16 位导出、硬件 AI 降噪、Sony 无线联机与 MCP 自动化。<br>
  同一套 C++17 GPU 核心（Metal · Direct3D 11 · OpenGL ES 3.1）驱动 macOS、Windows、iPhone、iPad 与 Android 原生客户端。
</p>

<p align="center">
  <a href="https://github.com/dancancer/RawLab/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/dancancer/RawLab?label=release&color=f5c518"></a>
  <a href="../LICENSE"><img alt="License: GPL-3.0-only" src="https://img.shields.io/badge/license-GPL--3.0--only-00b8d4"></a>
  <img alt="Platforms" src="https://img.shields.io/badge/platforms-macOS%20%7C%20Windows%20%7C%20iOS%20%7C%20Android-555">
  <a href="https://github.com/dancancer/RawLab/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/dancancer/RawLab/actions/workflows/ci.yml/badge.svg?branch=development"></a>
  <a href="https://github.com/dancancer/RawLab/stargazers"><img alt="GitHub stars" src="https://img.shields.io/github/stars/dancancer/RawLab?style=flat"></a>
</p>

<p align="center">
  <a href="https://raw-lab.io/zh/"><b>官网</b></a> ·
  <a href="https://raw-lab.io/zh/blog/rawlab-0-18/"><b>0.18 深度解析</b></a> ·
  <a href="https://github.com/dancancer/RawLab/releases/latest"><b>下载</b></a> ·
  <a href="guides/user-manual.zh-CN.md">用户操作手册</a> ·
  <a href="releases/v0.20/v0.20.0.md">0.20.0 发布说明</a> ·
  <a href="README.md">文档索引</a> ·
  <a href="../CHANGELOG.md">更新日志</a> ·
  <a href="../README.md">English</a>
</p>

<p align="center">
  <img src="images/readme/hero-mac-zh.jpg" width="900" alt="RawLab for Mac 编辑工作区：左侧文件浏览器、居中画布与右侧调整栏">
</p>

## 为什么选择 RawLab

- **四端原生应用，同一套同核同色引擎。** macOS（SwiftUI/AppKit）、Windows（WPF）、iOS/iPadOS（SwiftUI）与 Android（Jetpack Compose）共用 C++17 核心与 **Metal / Direct3D 11 / OpenGL ES 3.1** 硬件加速（保留 CPU 自动回退）。
- **RAW 处理 v5、HDR 与广色域色彩科学。** 非破坏显影相机 RAW、适马 X3F、Apple ProRAW、增益图 HDR 与 16 位 PNG/TIFF，默认处理版本 `v5`（`rawlab/5/standard`，基础滑杆在相同数值下贴近 Lightroom），配备场景线性 DCP 校准、色调曲线 v2、色彩分级 v2，及真 ICC 嵌入的 **`sRGB` / `Display P3` / `Adobe RGB (1998)` / `ProPhoto RGB`** 导出。
- **开源胶片美学与 RawLab Analog 暗房。** 内置 **24 款纯原创开源胶片模拟**（`GPL-3.0-only`）、**13 款可选 v6 白盒大师配方**（`0–200%` 强度缩放，套用时保留用户的曝光、色温、色调、高光与阴影；已套用 CineStill 800T 的旧照片保持原样）、**RawLab Analog**（`lutools/src/analog/`，`20` 款胶片、`10` 款相纸、`22` 款光学柔光与 `8` 种负片扫描快捷模式）、光晕（Halation）、柔光（Bloom）、负片非对称颗粒（`135`/`120`），支持 `.cube`/`.rlook`/`.dcp`/`.xmp` 导入（[演进路线图](architecture/roadmap.md) · [数据来源调研](architecture/film-simulation-data-survey-2026-12-16.md)）。
- **局部精修、示波器、暗房助手与 AI 降噪。** SDR **Mask Stack v1**（`16 × 16` 层/子组件、120fps 边缘感知画笔、16 项局部算子）、**选择主体** 与 **选择物体**、**Spot Heal / Clone v1**（`128` 处）、专业波形/分量/矢量示波器（macOS/Windows）、桌面 VLM 暗房助手与本地 IPC 接管、线性光域小波降噪，以及桌面端硬件 GPU **AI 降噪 v2**（`Fast` Ansel + `Quality` DualDn RAW + NAFNet）。
- **离线隐私与自动化就绪。** `GPL-3.0-only` 开源无账号无云上传，原片只读，导出默认剥离 GPS 与序列号并支持隐私开关，SQLite 3.54.1 WAL 持久化（`edits.db` v2 / `presets.db`），提供 `sony2fuji` CLI、Schema `v29` Edit JSON 与 `rawlab_mcp`（`10` 个默认 + `8` 个 gui-sync + `8` 个接管工具）。

## 0.20、0.19 与 0.18 新特性

| 模块 | 核心更新 |
| --- | --- |
| **处理版本 v5、大师配方 v6 与 CLI AI 降噪** | 处理版本 `v5` 基础滑杆贴近 Lightroom、内置 DNG `GainMap` 亮度校正、显示曲线后匹配相机预览的新 RAW 亮度（`edit-json-v29`）、新 RAW 默认轻度彩色降噪（「轻微」预设）、保留五项基础调整的格式 `6` 大师配方（配「从原片套用」与 `13` 款重调配方）、场景感知 `--auto-adjust` 及 `sony2fuji --ai-denoise` 硬件 GPU 降噪。 |
| **选择主体、选择物体与 Linux 测试版** | macOS、Windows、iOS/iPadOS、Android 与 Linux 都能在本机自动生成选区；图像蒙版可绘制、擦除和羽化（`edit-json-v28`）；首次公开发布 Linux AppImage（测试版）。 |
| **RawLab Analog 与负片扫描** | 静态并入 `GPL-3.0-only` 光谱胶片与光学柔光引擎（Metal/D3D11/GLES 3.1/CPU，`<= 2048 px` 统一空间画布，`20` 款基于厂商手册且全量程高光单调滚降的胶片乳剂、`10` 款相纸、`5` 族 `22` 档柔光与 `8` 种画幅颗粒）、物理 **负片扫描**（`edit-json-v26`）与四端 `8` 种快捷模式。 |
| **暗房助手与桌面 IPC 接管** | 内置 VLM 暗房助手（默认本地 Ollama/LM Studio + 可选 BYOK 云端）、`agent-ipc-v1` JSON-RPC 2.0 本地接管（UDS / Named Pipe）、知情弹窗、零落盘试看与一键停止/撤销（`user_revoked`）。 |
| **专业示波器与导出隐私** | `lutools` 单源波形图、RGB 分量图与矢量示波器（macOS/Windows 4 锚点曲线联动）；四端导出默认剥离 GPS/序列号并提供开关（含 Android `0xA435`）、紧凑 Android 格式选择、JPEG 质量（`1–100`）与异步体积估算。 |
| **200 MP、显存规划与格式** | 源图上限升至 `200 MP`，分层 GPU 显存预算规划（`T1`/`T2` 分条蒙版与污点修复、运行时 OOM 降档重试），核心内容探测、Android 8/16 位光栅 TIFF、松下 `DC-S1RM2`（`177 MP`）Format-8 解码、Sigma Classic/Merrill/Quattro 全系 X3F `normal-v1` 扩展线性高光余量及超大 RAW 有界原生元数据。 |
| **核心 DAG 与治理门禁** | `lutools` 8 层单向 DAG 与 GPU 后端对称拆分、`R-GOV-1` / `R-ROT-1/2/4` 棘轮、`R-PERF-1/2` 门禁及 Windows `8 GB` 显存 / Android 实体 GPU 发布门禁。 |

官方 `0.20.0` 为纯开源（OSS）构建并内置洁净室 `Shared/AnalogAssets/`；完整兼容边界与已知限制见 [v0.20.0](releases/v0.20/v0.20.0.md)、[v0.19.2](releases/v0.19/v0.19.2.md)、[v0.19.1](releases/v0.19/v0.19.1.md)、[v0.19.0](releases/v0.19/v0.19.0.md)、[v0.18.5](releases/v0.18/v0.18.5.md)、[v0.18.4](releases/v0.18/v0.18.4.md)、[v0.18.3](releases/v0.18/v0.18.3.md)、[v0.18.1](releases/v0.18/v0.18.1.md) 与 [v0.18.0](releases/v0.18/v0.18.0.md) 发布说明。

## 界面预览

### 局部精修、色彩科学与胶片光学

<table>
  <tr>
    <td width="50%"><img src="images/manual/mac-local-masks-zh.jpg" alt="RawLab for Mac 局部蒙版：渐变、边缘感知画笔与 16 项局部算子"></td>
    <td width="50%"><img src="images/manual/mac-spot-heal-zh.jpg" alt="RawLab for Mac 污点修复与仿制图章（自动纹理寻源）"></td>
  </tr>
  <tr>
    <td align="center">局部蒙版：渐变、边缘感知画笔与 16 项局部算子</td>
    <td align="center">污点修复与仿制图章（自动纹理寻源）</td>
  </tr>
  <tr>
    <td width="50%"><img src="images/readme/mac-point-color-zh.jpg" alt="RawLab for Mac 点颜色 3/8 色板、相机校准与可选颜色前后对比"></td>
    <td width="50%"><img src="images/readme/mac-bw-mixer-zh.jpg" alt="RawLab for Mac 经典黑白 8 通道混合器前后对比"></td>
  </tr>
  <tr>
    <td align="center">点颜色（8 色板）· 相机校准 · 可选颜色</td>
    <td align="center">经典黑白 8 通道混合器（前后分割线对比）</td>
  </tr>
  <tr>
    <td width="50%"><img src="images/readme/mac-film-optics-zh.jpg" alt="RawLab for Mac 胶片光学光晕、柔光与负片非对称颗粒对比"></td>
    <td width="50%"><img src="images/readme/mac-spatial-detail-zh.jpg" alt="RawLab for Mac 亮度锐化 USM v2 与边缘蒙版对比"></td>
  </tr>
  <tr>
    <td align="center">胶片光学：光晕 · 柔光 · 负片非对称颗粒</td>
    <td align="center">GPU 空间细节：亮度锐化 USM v2 与边缘蒙版</td>
  </tr>
</table>

### 移动端与无线相机工作流

<table>
  <tr>
    <td width="25%"><img src="images/readme/iphone-editor-zh.jpg" alt="iPhone 紧凑移动编辑界面"></td>
    <td width="25%"><img src="images/readme/iphone-curve-zh.jpg" alt="iPhone RGB 分通道色调曲线"></td>
    <td width="25%"><img src="images/readme/android-camera-import-zh.jpg" alt="Android Sony 相机无线选片导入"></td>
    <td width="25%"><img src="images/readme/android-tether-zh.jpg" alt="Android Sony 相机实时联机取景"></td>
  </tr>
  <tr>
    <td align="center">紧凑移动端编辑（iPhone）</td>
    <td align="center">RGB 分通道曲线（iPhone）</td>
    <td align="center">Sony 无线相机导图（Android）</td>
    <td align="center">无线联机实拍（Android）</td>
  </tr>
</table>

### 跨端工作区

<table>
  <tr>
    <td width="50%"><img src="images/readme/mac-compare-zh.jpg" alt="RawLab for Mac 调整前/后分割线对比"></td>
    <td width="50%"><img src="images/readme/windows-editor-zh.jpg" alt="RawLab Windows 大师配方编辑界面"></td>
  </tr>
  <tr>
    <td align="center">调整前后分割线对比（macOS）</td>
    <td align="center">大师配方与实时直方图（Windows）</td>
  </tr>
  <tr>
    <td width="50%"><img src="images/readme/mac-select-zh.jpg" alt="RawLab for Mac 选片工作区与已编辑标记"></td>
    <td width="50%"><img src="images/readme/ipad-editor-zh.jpg" alt="RawLab for iPad 横屏分栏工作区"></td>
  </tr>
  <tr>
    <td align="center">选片视图与已编辑标记（macOS）</td>
    <td align="center">分栏平板工作区（iPad）</td>
  </tr>
</table>

## 功能特性

<details open>
<summary><b>显影与调色</b></summary>

- **RAW v5 与 DCP 校准**：默认 `rawlab/5/standard`（沿用 v4 RAW 前端：AAHD+VNG 混合去马赛克、`raw_detail` 前端锐化、`OkLCh_LMSReg` 色域压缩）与场景线性 [DCP 相机输入配置](../lutools/docs/camera-input-profile.md)（双光源插值、DNG 内嵌配置）。
- **明暗与色彩**：曝光（SDR ±5 EV）、白平衡吸管与光栅图相对 WB、高光/阴影、对比度、黑白场、自然饱和度/饱和度、清晰度、去雾；**色调曲线 v2**（RGB/分通道、PCHIP、明度曲线、4 段参数曲线、自由端点、画布拖拽）；**相机校准**、**点颜色**（8 色板）、**可选颜色**（9 组 CMYK）、**经典黑白 8 通道混合器**、HSL 与**色彩分级 v2**。
- **细节与胶片光学**：纹理、亮度锐化 USM v2（边缘蒙版）、紫/绿去边、暗角、光晕、柔光与负片非对称颗粒（`135`/`120`）。
- **局部精修（SDR）**：**Mask Stack v1**（`16 × 16` 层/子组件、渐变、120fps 边缘画笔、亮度/颜色范围、低饱和保护、布尔合成、16 项局部算子）、**选择主体** 与 **选择物体**（画框或点击；在本机用硬件加速识别，生成可用画笔修改的图像蒙版）与 **Spot Heal / Clone v1**（`128` 处、自动纹理寻源与手动锚点）。
- **降噪**：全端线性光域小波降噪 + 桌面硬件 GPU **AI 降噪 v2**（`Fast` Ansel + `Quality` DualDn RAW + NAFNet，Apple Silicon Core ML 约 `124 MB` / Windows DirectML 约 `249 MB`，无 CPU 神经网络回退，Intel Mac 不含；[非商用模型许可](reference/licensing.md)）。
- **几何、镜头与 X3F**：畸变/色差/暗角校正、裁切/旋转/拉直/翻转/透视，以及 Sigma Classic（`DP1`/`DP1S`/`DP1X`/`DP2`/`DP2S`/`DP2X`/`SD9`/`SD10`/`SD14`/`SD15`）、Merrill（含初代 `SD1`）与 Quattro 全系带扩展线性高光余量的常规 X3F 显影（[范围说明](../lutools/docs/x3f-rendering.md)）。

</details>

<details>
<summary><b>外观、大师配方与预设</b></summary>

- **24 款纯原创开源胶片模拟**（`GPL-3.0-only`）与 **13 款可选 v6 白盒大师配方**（`0–200%` 强度缩放、套用时保留基础调整并提供「从原片套用」；已套用 CineStill 800T 的旧照片保持原样）。
- 支持 `.cube`/`.rlook`/`.dcp` 导入、**Adobe `.xmp` 预设与 Enhanced Profile 单向只读导入**（零 sidecar 回写）、分类搜索、最近使用及跨端差值预览同步。
- **RawLab Analog 光学暗房**：静态并入 `lutools` 的 `GPL-3.0-only` 物理胶片与光学柔光引擎（`20` 款胶片、`10` 款相纸、`22` 款柔光、暗房印片与物理负片扫描及 `8` 种快捷模式，[演进路线图](architecture/roadmap.md)）。

</details>

<details>
<summary><b>HDR 编辑与兼容导出</b></summary>

- 全端编辑手机增益图 HDR JPEG/HEIF、**相机 RAW HDR v4** 与 Apple ProRAW，独立保存 HDR 与 SDR 两套参数。
- 支持 HDR 外观（`HDR Silver` / `HDR Silver Master`、`.cube`）、HDR 亮度上限与独立 SDR 底图调节，导出增益图 HDR JPEG、SDR 或 HDR HEIF（macOS/iOS）；历史范围见 `docs/design/hdr-photos/camera-raw.md`（`079a60a7b`）。

</details>

<details>
<summary><b>工作流与无线联机</b></summary>

- **Sony 无线导图与联机**：二维码配对、SSH 认证、双卡槽增量续传、JPEG 缩放与点按对焦实时联机（Android 正式支持，iOS 预览）。
- **快照与量化检视**：无限命名快照（`edits.db` v2）、并排/卷帘参考对照、双直方图、`RGB + HSB` 探针（4 锚点）、5 种检视层与只读 RAW 对焦点叠加。
- **交互与存储**：「编辑 / 选片 / 纯预览」三模式、`适合窗口 ↔ 100%` 单击缩放、`Space` 抓手、SQLite WAL 编辑记忆、参数冻结批量导出、铅笔标记、6 种语言及默认关闭的脱敏诊断日志（[契约](reference/diagnostic-logging.md)）。

</details>

<details>
<summary><b>导出格式与保护</b></summary>

- 广色域 SDR 导出（`sRGB`、`Display P3`、`Adobe RGB (1998)`、`ProPhoto RGB` 真 ICC 嵌入）：8 位抖动 JPEG、无损 **16 位 PNG**、**16 位无损压缩 TIFF**（`Deflate`/`LZW`）与 **16 位渲染型 DNG**（[契约](../lutools/docs/color-contract.md#rendered-dng)）。
- 支持原尺寸/长边缩放、输出锐化、EXIF/XMP 保留及临时文件原子替换。

</details>

<details>
<summary><b>面向开发者与自动化</b></summary>

- 共享 C++17 核心（Metal / D3D11 / GLES 3.1 + CPU 回退）、冻结 C ABI（`RFB1` TLV）与 SQLite 3.54.1 WAL（`edits.db` / `presets.db`）。
- `sony2fuji` CLI（`--analyze`、`--sample`、`--print-transfer`、`gui_store`）、最高 **Schema `v29`** Edit JSON（[edit-json.md](../lutools/docs/edit-json.md)）、桌面热重载（`rawlab-transfer-v1.json`）与 [`rawlab_mcp`](../tools/mcp/README.md)（`10` 个默认只读/渲染工具、`8` 个 `--enable-gui-sync` 工具、`8` 个 `--enable-takeover` 工具）。
- 契约：[色彩与渲染契约](../lutools/docs/color-contract.md) · [DCP 输入校准契约](../lutools/docs/camera-input-profile.md)。

</details>

## 下载安装

| 平台 | 系统要求 | 获取方式 |
| --- | --- | --- |
| macOS | macOS 14+（HDR 需 macOS 15+），Apple Silicon 或 Intel | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest) · Sparkle 自动更新 |
| Windows | Windows 10/11，x64 | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest) · 安装版自动更新 |
| Android | Android 8.0+，ARM64 或 x86_64 | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest)（APK） |
| iPhone / iPad | iOS 18+ | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest)（未签名 IPA，[自签名指南](guides/ios-installation.zh-CN.md)） |
| Linux 测试版 | x86_64，glibc 2.39 或更新（Ubuntu 24.04、Debian 13、Fedora 43 及之后的版本） | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest)（AppImage） · [哪些还没测过](guides/user-manual.zh-CN.md#linux-测试版x86_64) |

Mac 包采用自签名证书且未公证，首次打开可能需在 **系统设置 → 隐私与安全性** 放行；详情见[安装说明](guides/installation.md)与[AI 降噪模型手动下载与国内镜像一键安装指南](guides/ai-model-installation.zh-CN.md)。

## 从源码构建

```bash
git clone https://github.com/dancancer/RawLab.git && cd RawLab
bash RawLabMac/build.sh                             # macOS
(cd RawLabAndroid && ./gradlew :app:assembleDebug)  # Android
bash lutools/build.sh ios                           # iOS 核心框架，随后用 Xcode 打开 RawLab/RawLab.xcodeproj
./RawLabWindows/build.ps1 -Test                     # Windows (PowerShell)
bash lutools/platform/linux/verify-headless.sh && bash RawLabLinux/build.sh  # Linux（测试版）
```

各端文档：[macOS](../RawLabMac/README.md) · [Windows](../RawLabWindows/README.md) · [Android](../RawLabAndroid/README.md) · [iOS 核心](../lutools/platform/ios/README.md) · [Linux](../RawLabLinux/README.md) · [共享核心与 CLI](../lutools/README.md)。Linux 测试版从 0.19.0 开始发布，更早的版本没有 Linux 下载。

## 相关文档与架构资料

- [用户操作手册（v0.20.0）](guides/user-manual.zh-CN.md)（[English](guides/user-manual.md)） · [RawLab 0.18 深度技术解析](https://raw-lab.io/zh/blog/rawlab-0-18/)（[English](https://raw-lab.io/blog/rawlab-0-18/)） · [架构基线（同步 `3904b70bd` / 0.18.0）](architecture/baseline.md) · [总文档索引](README.md) · [v0.20.0 发布说明（构建 44）](releases/v0.20/v0.20.0.md) · [更新日志](../CHANGELOG.md)
- [RAW 格式支持](reference/raw-format-support.md) · [格式契约](reference/formats/) · [镜头校正](reference/platforms/lens-correction.md) · [LUT 来源审计](luts/README.md)
- [产品路线图](architecture/roadmap.md) · [胶片模拟数据调研](architecture/film-simulation-data-survey-2026-12-16.md)（历史路线图与设计原型见 git 历史 `079a60a7b`）

## 参与贡献

采用 Gitflow：从最新 `development` 创建分支并向 `development` 提交 PR。提交前请阅读[仓库规范](../AGENTS.md)、[CI 与验证操作指南](process/ci.md)（Apple shell 清单见 `scripts/ci/apple-shell-manifest.json`）、[统一发版打包指南](process/release-packaging-guide.md)、[官网维护指南](process/website-release-guide.md)、[迭代协作规范](process/integration-workflow.md)及历史多语言指南（`docs/process/localization.md` at `079a60a7b`）。

## 隐私声明

照片显影完全在本地离线完成。默认匿名使用统计可随时关闭，绝不采集照片、预览图、文件名、路径或 EXIF（[使用统计契约](reference/rum-analytics.md)）。可选诊断日志默认关闭，30 分钟租约内脱敏本地路径与媒体文件名，仅在主动导出或上传时离开本机（[诊断日志契约](reference/diagnostic-logging.md)）。

## 开源许可

Copyright (c) 2026 RawLab contributors。原创代码采用 [GPL-3.0-only](../LICENSE)，并依据 GPLv3 第 7 节提供[阿里云 RUM SDK 链接例外](../LICENSE-ALIYUN-RUM-EXCEPTION)与 [RawLab 官方模块链接例外](../LICENSE-RAWLAB-ANALOG-EXCEPTION)（仅覆盖 RawLab 原创代码；后者继续覆盖 Google Play Billing Library）。**RawLab Analog** 作为 `GPL-3.0-only` 源码静态链接至 `lutools`，整体完全由开源组件构建。第三方依赖、LUT、AI 模型与附带资源保留各自许可（[许可与归属](reference/licensing.md)）。

RawLab 为独立开源项目，与富士、索尼或其他相机厂商均无关联；胶片外观不承诺与机身直出 JPEG 一致。

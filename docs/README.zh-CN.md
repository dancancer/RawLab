<p align="center">
  <img src="../RawLabMac/Resources/AppIcon.png" width="128" height="128" alt="RawLab 应用图标">
</p>

<h1 align="center">RawLab</h1>

<p align="center">
  <strong>暗房级 RAW 显影 · 色彩科学 · 胶片光学 · 相机无线直连，五端原生同色。</strong><br>
  点颜色、相机校准、可选颜色、经典 8 通道黑白、光晕与柔光、GPU 空间细节、多点/参数曲线、大师配方与 Sony Wi-Fi 联机——<br>
  由同一套 C++17 核心驱动 macOS、Windows、iPhone、iPad 与 Android 原生客户端。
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
  <a href="https://github.com/dancancer/RawLab/releases/latest"><b>下载</b></a> ·
  <a href="guides/user-manual.zh-CN.md">用户操作手册</a> ·
  <a href="releases/v0.17/v0.17.0.md">0.17.0 发布说明</a> ·
  <a href="README.md">文档索引</a> ·
  <a href="../CHANGELOG.md">更新日志</a> ·
  <a href="../README.md">English</a>
</p>

<p align="center">
  <img src="images/readme/hero-mac-zh.jpg" width="900" alt="RawLab for Mac 编辑工作区：左侧文件浏览器、居中画布与右侧调整栏">
</p>

## 为什么选择 RawLab

- **兼顾逆光层次与完整色彩科学的非破坏显影。** 支持 Sony、Fujifilm、Canon、Nikon、Panasonic、Pentax、Sigma X3F 等 LibRaw 覆盖机型，同时兼容手机增益图 HDR 照片、Apple ProRAW 及 JPEG、PNG、TIFF、HEIF；配备局部明暗自适应高光/阴影、自由端点与明度/参数曲线（Tone Curve v2）、相机校准、点颜色、可选颜色、经典 8 通道黑白与 GPU 空间细节，从不改写原始文件。
- **不受机身限制的胶片色彩与物理光学质感。** 内置胶片模拟与 14 款大师配方，支持 0–200% 强度平滑缩放，搭配光晕（Halation）、柔光（Bloom）与负片非对称颗粒（含 `135` / `120` 画幅预设）；可导入兼容的 CUBE / RLOOK LUT，并随时与中性显影效果分割线对比。
- **拍完无线直传，量化检视与全端同核同色。** Android 端**正式支持**（iOS 端为**预览**状态）通过二维码扫码 Wi-Fi、SSH 访问认证、双卡槽与增量导图以及实时联机取景直连 Sony 相机；内置量化 RGB/HSB 采样与 5 种非破坏视觉检视层，macOS、iOS/iPadOS、Android、Windows、CLI 与 MCP 共用同一套 C++17 核心。
- **本机离线运行，自由开源。** 项目源码采用 `GPL-3.0-only` 许可，无账号体系、无云端上传、无订阅门槛，所有显影、调色与导出均在本机完成；桌面端可选按需下载仅硬件 GPU 运行的 AI 降噪模型。

## 0.17 新特性

| | |
| --- | --- |
| 🔬 **RAW 前端处理 v4、工作色域与 DCP 输入校准** | 新增处理版本 `v4`（并行分条 AAHD + VNG 噪声自适应混合去马赛克、前端捕获锐化 `raw_detail`、四端相机 RAW HDR v4）、场景端 `OkLCh_LMSReg` 保色相软压缩与 9 处中间阶段去夹值，以及四端场景线性 **DCP 相机输入配置**（双光源色温插值、DNG 内嵌配置与 SHA-256 配置库）。 |
| 🌈 **广色域导出与 16 位无损压缩 TIFF** | 支持 **`sRGB`**、**`Display P3`**、**`Adobe RGB (1998)`** 与 **`ProPhoto RGB`** 真 ICC 嵌入导出，以及四端同期开放的 **`16-bit` 无损压缩 TIFF**（`默认` Deflate/ZIP 与 `旧版` LZW、Classic TIFF `< 4 GiB` 溢出预检、Android 分条流式写盘与原生内存预算校验）。 |
| 📌 **SQLite 命名快照与同屏样片对照** | 在 `edits.db`（`schema_version = 2` 无损幂等升级）中支持每张照片 SDR / HDR 独立的命名编辑快照与单步撤销恢复，并新增并排 / 卷帘**参考样片对照**（支持快照、文件夹照片或只读外部样片）、双直方图及跨图 `RGB + HSB` 矢量准星探针。 |
| 🎯 **RAW 对焦点只读叠加与 Adobe XMP 只读导入** | 基于 LibRaw `0.22.2` 解析主流品牌单点 / `AFInfo` / EXIF `SubjectArea`，经 `lutools` 几何投影对齐旋转裁切并诚实提示手动对焦不可用；引入 MIT `pugixml` v1.15 支持 `.xmp` 预设与 Enhanced Profile 单向导入（列明近似映射与跳过项、零 sidecar 回写）。 |
| ⚡ **AI 降噪 v2 与经典 DP1S X3F 补齐** | 桌面硬件 GPU AI 降噪升级为双模式 `Fast`（Ansel）+ `Quality`（DualDn RAW + NAFNet），按需下载体积降至 Mac 约 `124 MB` / Windows 约 `249 MB`；修复半尺寸 X-Trans 并发不确定性，补齐 DP1S X3F 全范围高光支持与 Mac 一键旧版重试。 |

SDR Edit JSON Schema 演进至 `25`（`v23` `raw_detail`、`v24` 广色域与 TIFF 导出、`v25` DCP 输入配置；未启用新字段时继续输出最低兼容版本），并由 SQLite 3.54.1 WAL 数据库（`edits.db` v2 / `presets.db`）持久化。官方 `0.17.0` 正式包为纯开源（OSS）构建。完整条目、兼容边界与已知限制请参阅 [v0.17.0 发布说明](releases/v0.17/v0.17.0.md)（前序版本见 [v0.16.1](releases/v0.16/v0.16.1.md) / [v0.16.0](releases/v0.16/v0.16.0.md)）。

## 界面预览

### 0.14 色彩科学、胶片光学与空间细节

<table>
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

- 曝光（SDR ±5 EV）、相机空间白平衡、画布**白平衡吸管**、**SDR 光栅图相对白平衡**、局部明暗自适应高光/阴影、对比度、黑白场、鲜艳度、清晰度与去雾。
- **色调曲线 v2**：主曲线与 R/G/B 分通道曲线支持自由移动首尾端点 X/Y、单调保形 PCHIP 插值、**明度（Luminosity）**曲线模式、带可调分界点的 4 段**参数曲线**，以及画布直接拖拽调点。
- **色彩科学**：**相机校准**（阴影色调与 RGB 三原色色相/饱和度）、**点颜色**（最多 8 组色板）、**可选颜色**（9 组 CMYK 相对/绝对调节）、**经典黑白 8 通道混合器**、画布取样 HSL 与**色彩分级 v2**（分区明度、全局色轮、混合与平衡）。
- **空间细节与胶片光学**：GPU 加速**纹理（Texture）**、**亮度锐化 USM v2**（半径 / 细节 / 边缘蒙版）、RAW 与普通图**紫/绿去边**、暗角、**光晕（Halation）**、**柔光（Bloom）**与**负片非对称颗粒**（`135` / `120` 画幅预设与自定义微粒）。
- 线性光域小波降噪（亮度、色度与粗层色斑）及 Apple Silicon macOS（Core ML）/ Windows x64（DirectML）**按需下载硬件 GPU AI 降噪**（支持 0–100% DualDn 连续混合；首次使用时应用内显式下载，无 CPU 神经网络回退，Intel Mac 不含此功能，模型保留[独立非商用许可](reference/licensing.md)）。
- 镜头畸变/色差/暗角校正、裁切、旋转、水平拉直、翻转与透视校正，以及 Sigma DP1S、Merrill 与 Quattro 范围 X3F 普通显影（详见 [X3F 显影说明](../lutools/docs/x3f-rendering.md)）。

</details>

<details>
<summary><b>外观、大师配方与预设</b></summary>

- 内置胶片模拟与 14 款大师配方，支持 0–200% 强度缩放当前参数、HSL 与 LUT。
- 支持导入 CUBE / RLOOK 外观，提供分类浏览、关键词搜索与「最近使用」列表。
- 自定义预设可直接应用，跨端选择性复制、粘贴与批量同步前预览实际即将覆盖的参数字段与数值。

</details>

<details>
<summary><b>HDR 编辑与兼容导出</b></summary>

- 全端支持手机增益图 HDR JPEG/HEIF、相机 RAW 与 Apple ProRAW 的 HDR 编辑，并独立保存 HDR 与 SDR 两组调整。
- 支持 HDR 外观、HDR 亮度上限设置与独立 SDR 底图调节；见 相机 RAW HDR 范围 (`docs/design/hdr-photos/camera-raw.md` in git history `079a60a7b`) 与 ProRAW 说明 (`docs/design/hdr-photos/proraw.md` in git history `079a60a7b`)。
- 可导出增益图 HDR JPEG 或明确的 SDR 成片；macOS/iOS 在系统支持时还可导出 HDR HEIF。

</details>

<details>
<summary><b>工作流与无线联机</b></summary>

- Sony Wi-Fi 相机导入（二维码扫码直连、SSH 访问认证、双卡槽导入、断线增量续传与 JPEG 缩放）与无线联机实拍（点按对焦、对焦区域切换、α7C II 实测与 ZV-E10 优化流程），Android 端**正式支持**，iOS 端处于**预览**状态。
- **量化取样与非破坏视觉检视套件**：实时局部 `RGB + HSB` 读数、直方图亮度游标、最多 4 个跟随几何变换的对比锚点，以及 5 种非破坏视口检视层（素描明度、冷暖黑白反差、过饱和热力图、肤色色相放大、50% 中性灰视觉休整层）。
- 逐照片本机编辑记忆、照片集合与参数冻结的可恢复批量导出（支持取消和失败重试）。
- 全平台「已编辑」铅笔标记与效果缩略图，1:1 视口分块缩放，桌面端「编辑 / 选片 / 纯预览」三模式工作区，以及默认关闭的脱敏故障诊断日志（[契约说明](reference/diagnostic-logging.md)）。
- 支持系统打开方式、文件拖放与系统分享（多选直接进入集合）。
- 内置六种界面语言：简体中文、English、日本語、Deutsch、Español、Français。

</details>

<details>
<summary><b>导出格式与保护</b></summary>

- 四端全平台均支持 JPEG（内嵌 `sRGB IEC61966-2.1` ICC 配置文件与确定性 8 位抖动消除色带）、无损 **16 位整数 RGB PNG** 以及 16 位渲染型 DNG（带内嵌预览图）；格式边界见 [色彩与渲染契约](../lutools/docs/color-contract.md#rendered-dng)。
- 支持原始尺寸或指定长边导出，内置缩放后**输出锐化**（关 / 低 / 标准 / 高），并保留可读 EXIF 拍摄元数据与方向信息。
- 导出过程先写入临时文件，成功完成且未被取消后才替换目标文件。

</details>

<details>
<summary><b>面向开发者与自动化</b></summary>

- 共享 C++17 核心集成 Metal、Direct3D 11 与 OpenGL ES 硬件加速，并在失败或降级环境自动保留 CPU 回退。
- 提供命令行工具 `sony2fuji`（支持 `--analyze`、`--sample`、`--print-transfer` 与统一 `gui_store` 同步）、Schema `20` Edit JSON、桌面热重载传输格式（`rawlab-transfer-v1.json`）及 [`rawlab_mcp`](../tools/mcp/README.md) MCP 服务（只读 B→S→H 诊断、内置外观查询与受控 `--enable-gui-sync` 桌面联动）；详见 [Edit JSON 与 Agent 接口](../lutools/docs/edit-json.md) 及 LUT 准备工具 (`lutools/docs/lut-preparation.md` in git history `079a60a7b`)。
- 全端共同遵循统一的 [色彩与渲染契约](../lutools/docs/color-contract.md)。

</details>

## 下载安装

| 平台 | 系统要求 | 获取方式 |
| --- | --- | --- |
| macOS | macOS 14+（HDR 编辑需 macOS 15+），Apple Silicon 或 Intel | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest) · 内置 Sparkle 自动更新 |
| Windows | Windows 10/11，x64 | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest) · 安装版支持自动更新 |
| Android | Android 8.0+，ARM64 或 x86_64 | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest)（APK） |
| iPhone / iPad | iOS 18+ | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest)（未签名 IPA，[自签名安装教程](guides/ios-installation.zh-CN.md)） |

Mac 分发包使用自签名证书且未经过 Apple 公证，首次打开时可能需要在系统设置中允许运行；详情请参阅[安装与分发说明](guides/installation.md)。

## 从源码构建

```bash
git clone https://github.com/dancancer/RawLab.git && cd RawLab

# macOS 客户端
bash RawLabMac/build.sh

# Android 客户端（于 RawLabAndroid/ 目录运行）
./gradlew :app:assembleDebug

# iOS 核心框架，完成后使用 Xcode 打开 RawLab/RawLab.xcodeproj
bash lutools/build.sh ios

# Windows 客户端（PowerShell）
./RawLabWindows/build.ps1 -Test
```

各端独立依赖与详细参数请参阅：[macOS](../RawLabMac/README.md)、[Windows](../RawLabWindows/README.md)、[Android](../RawLabAndroid/README.md)、[iOS 核心集成](../lutools/platform/ios/README.md) 以及 [共享核心与命令行](../lutools/README.md)。

## 相关文档与架构资料

- [用户操作手册（v0.16.0）](guides/user-manual.zh-CN.md)（[English](guides/user-manual.md)） · [架构基线（同步 `079a60a7b` / 0.15 切出基线）](architecture/baseline.md) · [总文档索引](README.md) · [v0.17.0 发布说明（构建 32）](releases/v0.17/v0.17.0.md) · [更新日志](../CHANGELOG.md)
- [RAW 格式支持清单](reference/raw-format-support.md) · [格式契约](reference/formats/) · [镜头校正](reference/platforms/lens-correction.md) · [LUT 来源审计](luts/README.md)
- [产品路线图](architecture/roadmap.md)（0.15 之前历史路线图见 `079a60a7b`） · 活动架构评审 (`docs/architecture/architecture-and-performance-review-2026-10-18.md` in git history `079a60a7b`) · 跨相机路线图 (`docs/architecture/cross-camera-presets-roadmap.md` in git history `079a60a7b`)
- 编辑迭代总需求 (`docs/design/editing-iteration/requirements.md` in git history `079a60a7b`)与技术方案 (`docs/design/editing-iteration/technical-design.md` in git history `079a60a7b`) · 四端设计资产 (`docs/design/README.md` in git history `079a60a7b`)
- 已编辑预览设计 (`docs/design/editor-workspace/edited-photo-previews.md` in git history `079a60a7b`) · HDR 照片技术方案 (`docs/design/hdr-photos/technical-design.md` in git history `079a60a7b`) · Android/Windows HDR 范围 (`docs/design/hdr-photos/android-windows.md` in git history `079a60a7b`)
- 过往发布与集成历史归档 (`docs/archive/README.md` in git history `079a60a7b`)

## 参与贡献

欢迎提交 Issue 与 Pull Request。仓库采用 Gitflow 工作流：请从最新 `development` 创建特性分支并将 PR 提交至 `development`。提交前请阅读[仓库规范](../AGENTS.md)、CI 与验证 SOP (`docs/process/ci.md` in git history `079a60a7b`; Apple shell registry in `scripts/ci/apple-shell-manifest.json`)、[统一发版打包指南](process/release-packaging-guide.md)、[官网维护与发布操作手册](process/website-release-guide.md)、[迭代协作规范](process/integration-workflow.md)和多语言维护指南 (`docs/process/localization.md` in git history `079a60a7b`)。

## 隐私声明

所有照片显影与编辑均在你的设备本地完成。应用默认启用匿名使用统计（可在设置中随时关闭），统计事件绝不包含照片内容、预览图、文件名、路径或 EXIF 信息；详见[使用统计契约](reference/rum-analytics.md)。可选的详细故障诊断日志录制默认关闭，开启后仅在 30 分钟租约内记录并自动擦除本地目录路径与媒体文件名，且仅在你主动导出或上传时离开本机；详见[故障诊断日志契约](reference/diagnostic-logging.md)。

## 开源许可

Copyright (c) 2026 RawLab contributors。本项目原创代码采用 [GNU General Public License v3.0 only](../LICENSE)（`GPL-3.0-only`），并依据 GPLv3 第 7 节提供范围明确的[阿里云 RUM SDK 链接例外](../LICENSE-ALIYUN-RUM-EXCEPTION)和 [RawLab 官方模块链接例外](../LICENSE-RAWLAB-ANALOG-EXCEPTION)。后者覆盖官方闭源模块（目前是 RawLab Analog 引擎）与 Google Play Billing Library，只涉及 RawLab 自有原创代码，不涉及第三方代码；引擎是单独的动态库，运行时加载，核心与 LGPL 库全部由开源代码构建，用户可以替换 LGPL 库后重新构建；开源构建不含任何闭源模块。第三方依赖库、胶片 LUT、AI 降噪模型与其他附带资源均保留其原有许可证与版权声明，详见[许可与归属说明](reference/licensing.md)。

RawLab 为独立开源项目，与富士（Fujifilm）、索尼（Sony）或其他任何相机厂商均无关联或授权关系，所提供的胶片外观不承诺与相机机身直出 JPEG 完全一致。

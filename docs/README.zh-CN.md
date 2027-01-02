<p align="center">
  <img src="../RawLabMac/Resources/AppIcon.png" width="128" height="128" alt="RawLab 应用图标">
</p>

<h1 align="center">RawLab</h1>

<p align="center">
  <strong>任何相机，任意色彩，随处显影。</strong><br>
  RawLab 是一款离线运行的照片暗房，面向拍摄相机 RAW、适马 X3F、HDR 和日常照片的摄影师，覆盖 macOS、Windows、iPhone、iPad、Android 与 Linux 测试版。<br>
  原片留在你自己的硬盘里不被修改，在不同设备上打开同一张照片，色彩和影调保持一致。<br>
  无需注册账号，不上传云端，打开文件夹就能开始修图。
</p>

<p align="center">
  <a href="https://github.com/dancancer/RawLab/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/dancancer/RawLab?label=release&color=f5c518"></a>
  <a href="../LICENSE"><img alt="License: GPL-3.0-only" src="https://img.shields.io/badge/license-GPL--3.0--only-00b8d4"></a>
  <img alt="Platforms" src="https://img.shields.io/badge/platforms-macOS%20%7C%20Windows%20%7C%20iOS%20%7C%20Android%20%7C%20Linux%20beta-555">
  <a href="https://github.com/dancancer/RawLab/actions/workflows/ci.yml"><img alt="CI" src="https://img.shields.io/github/actions/workflow/status/dancancer/RawLab/ci.yml?branch=development&label=CI"></a>
  <a href="https://github.com/dancancer/RawLab/stargazers"><img alt="GitHub stars" src="https://img.shields.io/github/stars/dancancer/RawLab?style=flat"></a>
</p>

<p align="center">
  <a href="https://raw-lab.io/zh/"><b>官网</b></a> ·
  <a href="https://github.com/dancancer/RawLab/releases/latest"><b>下载</b></a> ·
  <a href="guides/user-manual.zh-CN.md">用户操作手册</a> ·
  <a href="releases/v0.20/v0.20.0.md">0.20.0 发布说明</a> ·
  <a href="../CHANGELOG.md">更新日志</a> ·
  <a href="../README.md">English</a>
</p>

<p align="center">
  <img src="images/readme/mac-hero-020-zh.jpg" width="900" alt="RawLab 0.20 macOS 主界面：打开光线面板并已调节滑杆的风景 RAW 照片">
</p>

## 能做什么

1. **直接打开本地文件夹修图，也能无线从索尼相机导片。** 免建库直接浏览索尼、富士、佳能、尼康、松下、适马 X3F、大疆 DNG、Apple ProRAW 与手机 HDR 照片。在 Android（iOS 处于预览状态）上，扫码连入索尼相机 Wi-Fi 即可选片导图或联机实时取景、点按对焦。
2. **用胶片外观、大师配方或光学暗房定好底色。** 内置 24 款胶片外观、13 款可调大师配方，以及含 20 款胶片乳剂、10 种印片纸、物理柔光镜和负片扫描的光学暗房。也能导入自己的 `.cube` LUT、`.dcp` 相机配置文件和 Lightroom `.xmp` 预设。
3. **用顺手的工具精调明暗与色彩。** 涵盖曝光、白平衡、高光、阴影、曲线、HSL、点颜色、可选颜色、颜色分级色轮与 8 通道黑白混合器。在 Mac 和 Windows 上还能展开波形图、RGB 分量图与矢量示波器，或让可选的本机暗房助手给出分步调色建议。
4. **只修画面里的某一部分，顺手去掉杂物。** 点一下选中主体，画个框选中任意物体，或者组合渐变、亮度/颜色范围和画笔，再单独调这一块的亮度、颜色或细节。电线、灰尘和远处杂物用污点修复或仿制图章擦掉即可。
5. **压住高感噪点、校正构图，也能修 HDR。** 全平台自带小波降噪，受支持的 Mac、Windows 和 Linux 显卡可按需下载本机 AI 降噪。支持裁切、拉直、透视与镜头校正，以及带独立 SDR 回退控制的 HDR 照片编辑。
6. **成组同步调色，导出时默认保护隐私。** 支持命名快照、预设、选择性复制粘贴调整和后台批量导出，输出 sRGB、Display P3、Adobe RGB 或 ProPhoto RGB 的 JPEG、16 位 PNG、16 位无损 TIFF、渲染 DNG 与 HDR JPEG/HEIF。导出时默认清除 GPS 定位和机身、镜头序列号，需要时再手动勾选保留。

## 0.20 的新变化

- **基础滑杆重做，数值习惯能从 Lightroom 带过来。** 对比度、高光、阴影、去雾、自然饱和度、纹理和清晰度全部重新调过，包括局部蒙版里的同名滑杆，在同样的数值下能得到更接近 Lightroom 的效果；普通 JPEG/TIFF 照片的曝光、色调和 `-100` 到 `100` 色温滑杆也一并更新。以前修过的照片不会变。
- **套大师配方不再冲掉你的曝光和白平衡。** 套用或切换大师配方时，曝光、色温、色调、高光和阴影五项基础调整都会保留，只叠加配方自己的风格；想回到原片从头套用，点顶部的 **从原片套用** 即可，一步就能撤销。13 款可选配方全部重新调校，CineStill 800T 从列表中停用，但之前套过它的照片保持原样。
- **新 RAW 开图更省心。** 新打开的 RAW 更接近相机机身预览的亮度，夜景和暗光照片不再偏暗；部分无人机、手机和便携相机 DNG 自带的暗角和偏色校正会自动生效；新 RAW（适马 X3F 除外）默认带轻微的彩色降噪。
- **升级提醒。** 如果多台设备共用同一个编辑库或预设库，请一起升级到 0.20，不要再用 0.19.x 打开新编辑库；如果之后可能需要退回旧版，升级前请先备份。各端具体兼容情况见 [0.20.0 发布说明](releases/v0.20/v0.20.0.md#compatibility-and-upgrading)。

更早的 0.19 加入了**选择主体**、**选择物体**和 **Linux 测试版**，0.18 加入了**光学暗房与负片扫描**、**暗房助手**、**桌面示波器**与**导出隐私开关**。完整的版本历史见[更新日志](../CHANGELOG.md)。

## 界面预览

<table>
  <tr>
    <td width="50%"><img src="images/readme/mac-recipe-keep-base-zh.jpg" alt="大师配方面板：显示当前配方、强度滑杆与从原片套用按钮"></td>
    <td width="50%"><img src="images/readme/mac-select-subject-zh.jpg" alt="选择主体完成后的洋红选区与主体图层"></td>
  </tr>
  <tr>
    <td align="center">大师配方保留基础调整，并支持「从原片套用」</td>
    <td align="center">选择主体：点一下生成可用画笔修改的蒙版</td>
  </tr>
  <tr>
    <td width="50%"><img src="images/readme/mac-film-darkroom-zh.jpg" alt="光学暗房面板：塞维利亚大教堂画面搭配物理柔光镜、胶片显影与颗粒控制"></td>
    <td width="50%"><img src="images/manual/mac-spot-heal-zh.jpg" alt="污点修复与仿制图章消除背景杂物"></td>
  </tr>
  <tr>
    <td align="center">光学暗房：胶片显影、物理柔光镜与颗粒</td>
    <td align="center">污点修复与仿制图章</td>
  </tr>
  <tr>
    <td width="50%"><img src="images/readme/windows-editor-zh.jpg" alt="Windows 版 RawLab 主编辑界面"></td>
    <td width="50%"><img src="images/readme/linux-editor-zh.jpg" alt="Linux 测试版 0.20 主编辑界面"></td>
  </tr>
  <tr>
    <td align="center">Windows 桌面工作区</td>
    <td align="center">Linux 测试版工作区</td>
  </tr>
</table>

<table>
  <tr>
    <td width="25%"><img src="images/readme/iphone-editor-zh.jpg" alt="iPhone 编辑界面"></td>
    <td width="25%"><img src="images/readme/ipad-editor-zh.jpg" alt="iPad 横屏分栏工作区"></td>
    <td width="25%"><img src="images/readme/android-camera-import-zh.jpg" alt="Android 索尼相机无线导图"></td>
    <td width="25%"><img src="images/readme/android-tether-zh.jpg" alt="Android 索尼相机无线联机实拍"></td>
  </tr>
  <tr>
    <td align="center">iPhone 移动编辑</td>
    <td align="center">iPad 分栏工作区</td>
    <td align="center">索尼无线导图（Android）</td>
    <td align="center">无线联机实拍（Android）</td>
  </tr>
</table>

## 下载安装

| 平台 | 系统要求 | 获取方式 |
| --- | --- | --- |
| macOS | macOS 14+（HDR 需 macOS 15+），Apple 芯片或 Intel | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest) · 自动更新 |
| Windows | Windows 10 / 11，x64 | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest) · 安装版自动更新 |
| Android | Android 8.0+，ARM64 或 x86_64 | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest)（APK） |
| iPhone / iPad | iOS 18+ | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest)（未签名 IPA，[自签名安装指南](guides/ios-installation.zh-CN.md)） |
| Linux 测试版 | x86_64，glibc 2.39 或更新（Ubuntu 24.04、Debian 13、Fedora 43 及之后版本；下一版起为 glibc 2.35 或更新，支持 Ubuntu 22.04、Linux Mint 21、Debian 12+） | [GitHub Releases](https://github.com/dancancer/RawLab/releases/latest)（AppImage） · [已知限制](guides/user-manual.zh-CN.md#linux-测试版x86_64) |

Mac 包使用自签名证书且未公证，首次打开可能需要在 **系统设置 → 隐私与安全性** 点击 **仍要打开**。AI 降噪、选择主体（Windows/Linux/Android）和选择物体需要按需下载模型并在受支持的硬件显卡上运行，详情见[安装说明](guides/installation.md)与[AI 模型手动下载与国内镜像安装指南](guides/ai-model-installation.zh-CN.md)。

## 隐私声明

所有修图都在本机离线完成。默认开启的匿名使用统计可随时关闭，不采集照片、预览图、文件名、路径或 EXIF（[说明](reference/rum-analytics.md)）。可选诊断日志默认关闭，30 分钟自动到期，脱敏本地路径与文件名，只在你主动导出时离开电脑（[说明](reference/diagnostic-logging.md)）。带自动检查更新的客户端大约每天向 GitHub 查询一次新版本（可在设置里关闭），GitHub 只会看到 IP 地址，不会收到任何照片、编辑或文件名。

## 给开发者

五个客户端（macOS SwiftUI/AppKit、iOS/iPadOS SwiftUI、Windows WPF、Android Jetpack Compose、Linux Qt/QML）共用同一套 C++17 核心（`lutools`），底层使用 Metal、Direct3D 11、OpenGL ES 3.1 与 CPU 回退，通过版本化 C ABI（`RFB1` TLV）通信，数据保存在本地 SQLite WAL（`edits.db` / `presets.db`）。

- **命令行与 MCP**：macOS（`"/Applications/RawLab Mac.app/Contents/MacOS/sony2fuji"`）、Windows（`sony2fuji.exe`）和 Linux（`AppImage --cli`）桌面安装包均自带 `sony2fuji`，支持 `--recipe`、`--preview`、`--analyze`、`--auto-adjust`、`--ai-denoise` 及最高 schema `v29` 的 Edit JSON（[规范](../lutools/docs/edit-json.md)）；[`rawlab_mcp`](../tools/mcp/README.md) 通过本地 stdio 提供只读渲染、编辑库同步与桌面接管工具。
- **技术文档**：[总文档索引](README.md) · [用户手册](guides/user-manual.zh-CN.md) · [架构基线](architecture/baseline.md) · [色彩与渲染说明](../lutools/docs/color-contract.md) · [RAW 格式支持](reference/raw-format-support.md) · [产品路线图](architecture/roadmap.md)

```bash
git clone https://github.com/dancancer/RawLab.git && cd RawLab
bash RawLabMac/build.sh                                                    # macOS
(cd RawLabAndroid && ./gradlew :app:assembleDebug)                         # Android
bash lutools/build.sh ios                                                  # iOS 核心，随后用 Xcode 打开 RawLab/RawLab.xcodeproj
./RawLabWindows/build.ps1 -Test                                            # Windows (PowerShell)
bash lutools/platform/linux/verify-headless.sh && bash RawLabLinux/build.sh  # Linux（测试版）
```

各端构建文档：[macOS](../RawLabMac/README.md) · [Windows](../RawLabWindows/README.md) · [Android](../RawLabAndroid/README.md) · [iOS 核心](../lutools/platform/ios/README.md) · [Linux](../RawLabLinux/README.md) · [共享核心与 CLI](../lutools/README.md)。

**参与贡献**：采用 Gitflow，从 `development` 切分支并向 `development` 提 PR，提交前请先看 [AGENTS.md](../AGENTS.md) 和 [CI 指南](process/ci.md)。

## 开源许可

Copyright (c) 2026 RawLab contributors。原创代码采用 [GPL-3.0-only](../LICENSE)，并依据 GPLv3 第 7 节提供[阿里云 RUM SDK 链接例外](../LICENSE-ALIYUN-RUM-EXCEPTION)与 [RawLab 官方模块链接例外](../LICENSE-RAWLAB-ANALOG-EXCEPTION)（仅覆盖 RawLab 原创代码）。第三方库、LUT、AI 模型与附带资源保留各自许可（[许可与归属](reference/licensing.md)）。

RawLab 为独立开源项目，与富士、索尼或其他相机厂商均无关联；胶片外观不承诺与机身直出 JPEG 一致。

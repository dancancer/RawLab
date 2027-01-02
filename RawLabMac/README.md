# RawLab Mac

原生 SwiftUI/AppKit 桌面 RAW 与图片编辑器，与 CLI/iOS 共用 `lutools` C++ 核心。最低部署目标 **macOS 14**（Apple Silicon 与 Intel）；HDR 编辑与导出需 **macOS 15+**。预编译包下载、校验和与版本说明见 [v0.20.0 发布说明](../docs/releases/v0.20/v0.20.0.md) 与 [安装指南](../docs/guides/installation.md)。

![RawLab Mac：中性与 Velvia 效果对比](../docs/images/rawlab-mac-velvia.webp)

## 1. 发行包、更新与依赖边界

- **签名与更新**：使用固定自签名证书与 Sparkle EdDSA 签名（未公证，首次运行需在“系统设置 → 隐私与安全性”允许打开）。应用包在 `Contents/MacOS/sony2fuji` 随包附带同一次编译的命令行程序，并复用 `Contents/Frameworks` 动态库。应用需位于当前用户可写目录；自动检查默认开启，自动下载和退出时安装需手动开启（从 `0.8.2` 升级需先手动安装 `0.9.0+`）。
- **AI 降噪（`rawlab-ai-denoise-v2`）**：Apple Silicon 正式包内置 Core ML / ONNX Runtime 推理运行时与 `ai-model-catalog.json`，**不**内置模型权重；首次启用时在应用内按需下载（`Fast` Ansel + `Quality` DualDn RAW + NAFNet，约 `~124 MB`，仅非商业用途，仅限硬件 GPU）。Intel 发布包不含 AI；开发构建可通过 `RAWLAB_DUALDN_MODEL_DIR` 携带本地测试包。详见 [AI 降噪参考](../lutools/tools/dualdn/README.md) 与 [桌面发布流程](../docs/process/desktop-release.md)。
- **使用统计（RUM）**：`build.sh` 默认接入阿里云 RUM PC SDK `0.4.4`（`env=PROD`，可在“关于”关闭）；SDK 由 `scripts/rum/prepare-macos.sh` 下载至主工作区 `.cache/shared/aliyun-rum/` 并校验 SHA-256。传 `RAWLAB_RUM=0` 可构建离线无 SDK 包，由 `RawLabMac/tests/updates/bundle.sh` 校验。

## 2. 构建与启动

依赖：CMake 3.24+、pkg-config、Python 3.11+、Rust 1.88+（含 Cargo 与 `rust-docs`）、Apple Command Line Tools 或 Xcode（Intel 可选 NASM 加速 libjpeg SIMD）。脚本默认以 macOS `14.0` 编译固定源码版 LibRaw `0.22.2`（含 `lutools/cmake/patch-libraw.cmake` 补丁，如 Panasonic S5 II encoding-8 RW2 及 X-Trans 并发修复）、GLib、OpenCV、wavelib、libtiff 与 Lensfun，不混用 Homebrew 动态库；源码归档共享于主工作区 `.cache/shared/macos-sources`，依赖输出按目标系统与架构隔离在 `build/macos-deps/<target>/<arch>` 与 `build/lensfun/<target>/<arch>`。

辅助构建脚本位于 `RawLabMac/scripts/`，应用图标由 `RawLabMac/scripts/build-icon.sh` 从 `Resources/AppIcon.png` 生成 `.icns`（设计说明见 [`Resources/AppIcon.md`](Resources/AppIcon.md)，许可说明见 [`Resources/ThirdPartyNotices.md`](Resources/ThirdPartyNotices.md)）。

在仓库根目录执行：

```bash
python3 scripts/assets/prepare.py --group luts   # build.sh 亦会自动校验并拉取到 .cache/shared/assets/
bash RawLabMac/build.sh
open "build/RawLab Mac.app"
```

在各自架构宿主机独立构建 `macOS 14` 双架构产物（仍为本地 ad-hoc 签名）：

```bash
arch="$(uname -m)"
RAWLAB_ARCH="$arch" MACOSX_DEPLOYMENT_TARGET=14.0 \
  RAWLAB_BUILD_DIR="$PWD/lutools/build-macos14-$arch" \
  RAWLAB_APP_PATH="$PWD/build/macos14-$arch/RawLab Mac.app" \
  bash RawLabMac/build.sh
```

## 3. 核心能力与处理管线

- **处理版本与显影默认**：没有编辑记录的照片默认采用 **Processing v5**（`rawlab/5/standard`、`ProcessingVersion::BasicV5`：基础滑杆在相同数值下贴近 Lightroom），共用 v4 RAW 前端（噪声自适应 AAHD+VNG 双去马赛克、前段捕获锐化 `raw_detail`、`OkLCh_LMSReg` 色域压缩），并支持手动选回 **Processing v4**（`rawlab/4/standard`）；旧 `v1`–`v4` 记录保持位精确，`v2`/`v3` 使用分块 CPU C5 降噪（`Force` GPU 拒绝 C5 请求）。支持 X3F `normal-v1`（覆盖 Sigma Classic `DP1`/`DP1S`/`DP1X`/`DP2`/`DP2S`/`DP2X`/`SD9`/`SD10`/`SD14`/`SD15`、Merrill 含初代 `SD1` 与 Quattro 全系，并提供扩展线性高光余量；非 Sigma Foveon 如 `Polaroid x530` 默认旧版模式，见 [X3F 显影契约](../lutools/docs/x3f-rendering.md)）。
- **外观、DCP 与 XMP**：内置 **24 个自研清洁室胶片外观**（`GPL-3.0-only`，见 [`Shared/BundledLooks/NOTICE.md`](../Shared/BundledLooks/NOTICE.md)）与 **13 个可选大师配方**（`Shared/master-recipes.json`，格式 6，套用时保留用户曝光、色温、色调、高光与阴影并提供「从原片套用」；已套用 CineStill 800T 的旧照片保持原样），胶片强度 `0–200%`（默认 `100%`）。支持多选导入兼容 CUBE（含 BT.709 输出的 Fuji F-Log/F-Log2/F-Log2C）、RLOOK v1/v2 与单光源 D65 DCP（后台由共享 C++ 核心编译为托管 RLOOK，保存于 `~/Library/Application Support/RawLab/Looks`）；支持 [DCP 相机输入配置文件](../lutools/docs/camera-input-profile.md) 与只读 `.xmp` 预设 / Enhanced Profile 单向导入（无 sidecar 回写）。
- **色彩、白平衡与曝光基准**：曝光在线性域执行；白平衡默认“拍摄时设置”（由相机增益与校准矩阵反推 `2000–50000 K` / `±150` 色调，非固定 6500 K）。新照片默认“匹配内嵌预览”（出图后的亮度和相机内嵌预览一致），可切换“标准显影”（`+0.7 EV` + DNG `BaselineExposure`）、“传感器基准”或“匹配内嵌预览（旧版）”；已保存的编辑保持原来的基准。
- **编辑工作区与参考对比**：左侧目录树仅解码内嵌缩略图；底部圆形工具栏可调整高度并收起/恢复；支持中性/结果/参考照片并排与滑动对比（含命名编辑快照与双直方图）、视口内只读 RAW 对焦点叠层、局部蒙版与污点修复（SDR）、选择主体（Vision）与选择物体（SAM 2.1 small + Vision，按需下载约 85 MB，仅 Apple 芯片与 macOS 14.4+）、独立几何顺序（旋转 → 翻转 → 中心内接拉直 → 百分比裁切）与镜头畸变/色差矫正（见 [跨平台镜头说明](../docs/reference/platforms/lens-correction.md)）。
- **物理胶片暗房、专业示波器与暗房助手**：内置 `GPL-3.0-only` **RawLab Analog** 物理胶片暗房（`20` 款全量程高光单调的光谱乳剂、`10` 款相纸、`5` 族 `22` 档光学柔光与 `8` 种画幅银盐颗粒）、**相纸印片 / 窄带负片直扫**双输出与 `8` 套扫描预设（`edit-json-v26`）；提供实时 **波形图 / RGB 分量图 / 矢量示波器**并与最多 `4` 个色调曲线探针联动；内置 **VLM 暗房助手**（默认本机离线 Ollama / LM Studio，可选 BYOK 云端）与 `agent-ipc-v1` 本地 `0600` UDS 窗口接管。
- **导出与隐私元数据**：全分辨率支持 JPEG（质量 `1–100` 与异步原生体积预估）、16-bit PNG、**16-bit 无损压缩 TIFF**（Deflate / LZW）与 **16-bit 线性 sRGB 渲染型 DNG 1.4**；SDR 导出色域支持 `sRGB`、`Display P3`、`Adobe RGB (1998)` 与 `ProPhoto RGB`（含 ICC 嵌入），默认剥离 GPS 定位与机身/镜头序列号并提供显式保留开关。JPEG/PNG/TIFF 拍摄 EXIF 保留由 [`Shared/RawLabKit/Diagnostics/ExportMetadata.swift`](../Shared/RawLabKit/Diagnostics/ExportMetadata.swift) 实现（渲染型 DNG 不复制原相机 EXIF）。
- **GPU、200 MP 与缓存策略**：支持最高 `200 MP` 源图，配备共享 GPU 显存预算规划器（`T1` 部分常驻、`T2` 分条蒙版/污点修复、`32 MiB` 桌面 Metal SDR 分条上限与运行时 OOM 自动降档）。默认启用 Metal `Auto`（色彩矩阵、曝光、F-Log2、3D LUT、明暗/色彩、细节、暗角/颗粒、RawLab Analog 光学、小波/引导滤波及双线性缩放），失败回退 CPU；`Force` 直接暴露 GPU 错误。LibRaw 解包、去马赛克、高光重建、几何、直方图统计与文件编码在 CPU 执行。渲染串行（至多 1 个在途 + 1 个最新待处理），常规拖动使用 `64 px` 档位预览，AI 降噪在停止缩放 `200 ms` 后重建并受 `128 MiB` 预算控制。完整契约见 [色彩处理契约](../lutools/docs/color-contract.md)。

## 4. 验证

真实 RAW 不随仓库分发：运行真实 RAW 测试前请设置 `RAWLAB_TEST_RAW=/path/to/sample.ARW`（或向 CMake 传 `-DSONY2FUJI_TEST_RAW=/path/to/sample.ARW`）。`lutools/tests/fixtures/bayer-demosaic.dng` 与 `lutools/tests/fixtures/golden-flog2-look.cube` 已随库提供；`lutools/examples/DJI_20250602164503_0444_D.DNG` 与 `lutools/flog-2-new/FLog2_to_PROVIA_65grid_V.1.00.cube` 需先执行 `python3 scripts/assets/prepare.py --group all`（见 `Shared/assets-manifest.json`）拉取。

```bash
bash lutools/test.sh
SONY2FUJI_TEST_GPU=1 ctest --test-dir lutools/build-verify -R color_contracts --output-on-failure
ctest --test-dir lutools/build-macos --output-on-failure

bash RawLabMac/tests/workspace/smoke.sh
bash RawLabMac/tests/workspace/app-icon.sh
bash RawLabMac/tests/workspace/close-missing-photo.sh
bash RawLabMac/tests/updates/bundle.sh
bash RawLabMac/tests/editing/adjustments.sh
bash RawLabMac/tests/export/export-metadata.sh
bash RawLabMac/tests/ui/presentation.sh
bash RawLabMac/tests/ui/photo-effects-presentation.sh "$RAWLAB_TEST_RAW" /tmp/rawlab-review
bash RawLabMac/tests/rendering/photo-effects-render.sh "$RAWLAB_TEST_RAW" lutools/tests/fixtures/golden-flog2-look.cube wavelet
bash RawLabMac/tests/rendering/photo-effects-render.sh "$RAWLAB_TEST_RAW" lutools/tests/fixtures/golden-flog2-look.cube chroma
bash RawLabMac/tests/rendering/histogram.sh
bash RawLabMac/tests/rendering/render-scheduling.sh
RUN_PROGRESSIVE_RENDER=1 bash RawLabMac/tests/rendering/progressive-render.sh
bash RawLabMac/tests/rendering/viewport-preview.sh "$RAWLAB_TEST_RAW"
bash RawLabMac/tests/ai/ai-batch-native.sh "$MODEL_DIR" "$RAWLAB_TEST_RAW"
```

- **Agent 配方测试工具**：`RawLabMac/tests/agent/agent-recipe-render.sh` 通过 `RawLabMac/tests/agent/AgentRecipe.swift` 复用生产渲染映射（不编入正式应用）。
- **性能基准**（可选，无 CI 耗时阈值）：

```bash
cmake --build lutools/build-macos --target render_benchmark
lutools/build-macos/tests/pipeline/render_benchmark "$RAWLAB_TEST_RAW" lutools/tests/fixtures/golden-flog2-look.cube
```

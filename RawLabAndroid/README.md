# RawLab Android

原生 Kotlin / Jetpack Compose RAW 编辑器，通过 JNI 复用共享 `lutools` C++17 显影核心。预编译 APK 与发布说明见 [v0.20.0 发布说明](../docs/releases/v0.20/v0.20.0.md) 与 [安装指南](../docs/guides/installation.md)。

## 1. 核心能力与处理契约

- **处理版本、物理胶片暗房与色彩**：没有编辑记录的照片默认使用 **`rawlab/5/standard`**（`ProcessingVersion::BasicV5`，基础滑杆在相同数值下贴近 Lightroom），RAW 支持手动切回 **`rawlab/4/standard`**（`v4`），已有 `v1`–`v4` 记录保持原身份；HDR 曝光范围 `±4 EV`。支持 [DCP 相机输入配置文件](../lutools/docs/camera-input-profile.md)、Sigma Classic/Merrill/Quattro 全系带扩展线性高光余量的 X3F `normal-v1`/旧版切换（[X3F 契约](../lutools/docs/x3f-rendering.md)）、**RawLab Analog** 物理胶片暗房（`20` 款全量程高光单调的光谱乳剂、`10` 款相纸、`5` 族 `22` 档柔光、`8` 种画幅颗粒及带 `8` 套快捷预设的物理负片直扫，`edit-json-v26`）、**24 个自研清洁室胶片外观**（[`Shared/BundledLooks/NOTICE.md`](../Shared/BundledLooks/NOTICE.md)）与 **13 个可选大师配方**（格式 6，强度 `0–200%`，套用时保留曝光、白平衡、高光与阴影基础调整并提供「从原片套用」；已套用 CineStill 800T 的旧照片保持原样）。
- **外观管理与导入**：支持多选导入 CUBE（含 BT.709 输出 Fuji F-Log/F-Log2/F-Log2C）、RLOOK v1/v2 与 `.dcp`（JNI 前限 `128 MiB`，native 编译为托管 RLOOK 限 `64 MiB`，保存于 `filesDir/looks`；RLOOK 在 Android 走 CPU）；支持只读 `.xmp` 预设 / Enhanced Profile 单向导入（无 sidecar 回写）。
- **相机导入与无线联机**：基于 Sony 蓝牙发现/Wi-Fi 热点接入的「从相机导入」（支持按拍摄日期归档至 `Pictures/RawLab/Camera/YYYY-MM-DD/` 与内容去重）及共享相机会话的「联机拍摄」（实时取景、快门触发与 ARW/JPEG 接收；合约见 [无线联机拍摄设计](../docs/design/camera-transfer/wireless-tethering.md)）。已实测 Sony α7C II（2.00）与初代 ZV-E10（2.02）。
- **相册、编辑与手机 HDR**：应用内相册（支持 Android 14+ 部分照片授权与 1–6 列/方形或原比例切换）、选择性复制粘贴与会话撤销/重做、几何变换（旋转/翻转 → ±100% 透视 → ±45° 拉直 → 裁切）、镜头畸变/色差矫正（[跨平台说明](../docs/reference/platforms/lens-correction.md)）、参考照片分屏对比、只读 RAW 对焦点叠层、局部蒙版/污点修复（SDR）、选择主体与选择物体（仅 `arm64-v8a`，需带上推理运行库构建）、gain-map HDR JPEG/HEIF（API 34+ 硬件 FP16 显示，否则降级 SDR）与 Apple ProRAW 显式 HDR（DNG SDK 分块导出）。
- **导出隐私与硬件加速**：配备紧凑导出格式选择器，支持全分辨率 JPEG（质量 `1–100` 与异步原生体积预估）、16-bit PNG、**16-bit 无损压缩 TIFF**（Deflate/LZW，流式写出）与 **渲染型 DNG 1.4**；SDR 导出色域支持 `sRGB`、`Display P3`、`Adobe RGB (1998)` 与 `ProPhoto RGB`，默认剥离 GPS 定位与机身/镜头序列号并提供显式保留开关（含 EXIF `0xA435` `LensSerialNumber` 保留）。新增 8/16 位光栅 TIFF 解码、内容格式探测与超大 RAW 有界原生元数据读取。GLES 3.1 默认 `Auto`（色度降噪拆分为 `<= 256 KiB` SPIR-V 分阶段程序，支持 `T2` 分条蒙版/污点修复与 OOM 降档回退 CPU；`Force` 拒绝不支持的阶段如 C5/几何/HDR）。完整语义见 [色彩处理契约](../lutools/docs/color-contract.md)。

## 2. 构建与签名发布

要求：JDK 17 或 21、Android SDK 35、build-tools `35.0.0`、NDK `27.2.12479018`、CMake `3.22.1`（最低 Android 8.0 / API 26，打包 `arm64-v8a` 与 `x86_64`）；正常 X3F 需 Rust 1.88+（`aarch64-linux-android`、`x86_64-linux-android` 与 `rust-docs`）、Python 3.11+ 及宿主 `libclang`（`LIBCLANG_PATH`）。LibRaw `0.22.2`（含 Adobe DNG SDK `1.7.1` JPEG XL 解码与 Panasonic S5 II encoding-8 修复）按 ABI 由 NDK 从固定校验源码编译；源码依赖构建仅支持 macOS/Linux 主机。

```sh
export ANDROID_HOME="$HOME/Library/Android/sdk"
"$ANDROID_HOME/cmdline-tools/latest/bin/sdkmanager" \
  "platform-tools" "platforms;android-35" "build-tools;35.0.0" \
  "ndk;27.2.12479018" "cmake;3.22.1"

cd RawLabAndroid
./gradlew :app:assembleDebug
"$ANDROID_HOME/platform-tools/adb" install -r app/build/outputs/apk/debug/app-debug.apk
"$ANDROID_HOME/platform-tools/adb" shell am start -n com.rawlab.android/.MainActivity
```

- **阿里云 RUM SDK**：Release 包默认携带 `2.3.2`（`env=PROD`，可在“关于”关闭；版本与 SHA-256 见 `scripts/rum-sdk.env`），需先执行 `bash scripts/fetch-rum-sdk.sh` 缓存至主工作区 `.cache/shared/aliyun-rum/android/2.3.2/`（见 `../scripts/rum/shared-cache.sh`）。仅离线包设置 `RAWLAB_RUM_RELEASE=false`（`-PrawlabRumRelease=false`）；Debug 默认不带 SDK（`-PrawlabRumLocal=true` 为本地验证包）。开源声明见 `app/src/main/notices/ThirdPartyNotices.txt`。
- **选择主体和选择物体的推理运行库**：`scripts/build-release.sh` 打的正式包自带它。直接用 Gradle 构建时默认不含，面板里不显示这两个按钮；需要时先用 `bash scripts/build-onnxruntime.sh` 从官方源码编译 ONNX Runtime `1.31.1`（WebGPU，仅 `arm64-v8a`；版本与 SHA-256 见 `scripts/onnxruntime.properties`），再给 Gradle 加上脚本提示的 `-PrawlabOnnxRuntime=<目录>`。模型不在包里，由应用按 `Shared/ai-models/catalog.json` 下载，中断后留下 `partial-<校验值>`，下次接着下；导出与打包见 `lutools/tools/subject_mask/export.py`、`lutools/tools/object_mask/export.py`、`scripts/assets/package_subject_models.py` 和 `scripts/assets/package_object_models.py`。
- **签名发布与冷启动门禁**（Release 与 Debug 签名不同，不可覆盖安装）：

```sh
cd RawLabAndroid
bash scripts/fetch-rum-sdk.sh
export RAWLAB_RELEASE_KEYSTORE="/absolute/private/path/rawlab-android-release.p12"
export RAWLAB_RELEASE_PASSWORD_FILE="/absolute/private/path/store-password.txt"
export JAVA_HOME="/path/to/jdk-17-or-21"
export ANDROID_HOME="$HOME/Library/Android/sdk"
bash scripts/build-release.sh   # 输出 app/build/outputs/apk/release/RawLab-Android-release.apk 并校验 R8 JNI/签名/16KB 对齐

# 发布前必跑：模拟器两次干净冷启动门禁（严禁传入真机）
bash scripts/smoke-release-apk.sh app/build/outputs/apk/release/RawLab-Android-release.apk --avd <avd-name>
```

## 3. 验证

外部样片通过 `RAWLAB_TEST_RAW` 或 `-PrawlabTestRaw=/path/to/photo.ARW` 注入测试 APK（不进入正式 APK）。

```sh
# 仓库根目录：核心与 JNI 会话锁契约
bash lutools/test.sh
bash RawLabAndroid/tests/jni-session-lock.sh

# RawLabAndroid 目录：单测、Lint、连接设备测试与原生检查
./gradlew :app:testDebugUnitTest :app:lintDebug :app:assembleDebug
./gradlew :app:connectedDebugAndroidTest
bash scripts/check-native.sh

# CPU 降噪编译选项审计（禁止隐式 fast-math / -Xclang / -mllvm）
python3 -B -m unittest discover -s tests -p test_check_cpu_build.py
python3 -B tests/check-cpu-build.py \
  app/.cxx/Debug/<build-hash>/arm64-v8a/compile_commands.json \
  app/.cxx/Debug/<build-hash>/x86_64/compile_commands.json
```

专项回归（需按需显式触发）：

```sh
# 相机 MediaStore 进程死亡恢复（须用独立测试包名）
ANDROID_SERIAL=<device> ANDROID_ADB_SERVER_PORT=<port> \
RAWLAB_TEST_APP_ID=com.rawlab.android.cameramedia \
bash RawLabAndroid/tests/camera-media-recovery.sh /tmp/rawlab-camera-recovery

# ARM64 真机 GLES LUT 分块/回退回归（NDK 27.2.12479018）
ANDROID_HOME="$HOME/Library/Android/sdk" ANDROID_SERIAL=<serial> \
  bash RawLabAndroid/tests/gles-lut.sh

# 本机模拟器 JPEG XL DNG 原生回归（需先 :app:assembleDebug）
bash RawLabAndroid/tests/dng-jxl.sh \
  RawLabAndroid/app/.cxx/Debug/<build-id>/arm64-v8a emulator-5554 "$RAWLAB_TEST_JXL_DNG"

# 1 亿像素大图导入与导出（默认跳过以免普通设备 OOM）
./gradlew :app:connectedDebugAndroidTest \
  -PrawlabTestRaster=/path/to/100mp.jpg \
  '-Pandroid.testInstrumentationRunnerArguments.class=com.rawlab.android.raster.LargeRasterInstrumentedTest,com.rawlab.android.raster.RasterNativeInstrumentedTest#mediumFormatImportPreviewAndExportPreserveAdjustments' \
  -Pandroid.testInstrumentationRunnerArguments.largeRasterImport=true
```

另有 `rawlab_large_image_tests` 与 `wavelet_denoise_tests` 独立 CMake 目标用于设备上大尺寸及 SWT 像素对照验证（不打入 APK）。

## 4. 边界

- GLES 3.1 加速缩放、曝光/矩阵、中性映射、LUT/强度、明暗、细节、暗角/颗粒、小波与引导滤波；RAW 解码/去马赛克、噪声估计、OpenCV Lab 转换与文件编码在 CPU 执行。
- X-Trans 并发修复新增每像素 8 字节只读副本（40 MP 约增加 304 MiB 峰值内存）；Android 位图导入上限暂为 `1.28 亿像素`（`lutools` 与桌面端为 2 亿像素）。
- 相册仅列出已授权的 MediaStore 收录文件；未收录文件通过系统文件选择器打开。不承诺后台持续导出，导出期间请保持应用在前台。

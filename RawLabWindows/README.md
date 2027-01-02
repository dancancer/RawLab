# RawLab Windows

原生 WPF / .NET 8 Windows x64 客户端，复用共享 `lutools` C++17 / LibRaw 显影管线。支持 Windows 10/11 x64，默认启用 Direct3D 11 硬件加速（失败自动回退 CPU）。源码目录划分为 `RawLabWindows/{App,Features,MainWindow,Rendering,Core/*,scripts,tests}`；预编译安装程序与校验和见 [v0.20.1 发布说明](../docs/releases/v0.20/v0.20.1.md) 与 [安装指南](../docs/guides/installation.md)。

## 1. 发行包、更新与依赖边界

- **发布形式与签名**：提供基于 Velopack 的当前用户安装程序（支持签名清单自动更新，从 `0.8.2` 升级需先手动安装 `0.9.0+`）与便携 ZIP（需保留完整目录及随附 ExifTool 13.59、VC++ / OpenMP 运行库）。无 Authenticode 签名，SmartScreen 首次可能提示确认。
- **使用统计（RUM）**：Release 包默认携带阿里云 RUM PC SDK `0.4.4`（`alibabacloud_rum.dll`，`env=PROD`，可在“关于”关闭），缓存于主工作区 `.cache/shared/aliyun-rum/windows/0.4.4/sdk.zip` 并校验 SHA-256。可用 `-RumSdkZip <zip>` 或 `-NoRumSdk` 构建离线包；打包后可用 `docs/archive/experiments/rum-local/windows/verify-licenses.ps1 -Package build/RawLab-Windows` 校验。第三方声明见 [`ThirdPartyNotices.md`](ThirdPartyNotices.md)。

## 2. 构建

前置条件：.NET 8 SDK、VS 2022 Build Tools（“使用 C++ 的桌面开发”含 Windows SDK 与 CMake）、Python 3.11+、Rust 1.88+（`x86_64-pc-windows-msvc` 目标与 `rust-docs`）及宿主 `libclang`（必要时设 `LIBCLANG_PATH`）。新建专用编译机可使用 [`scripts/provision-build-tools.ps1`](scripts/provision-build-tools.ps1) 安装校验过的官方工具链。

```powershell
# 本地测试构建（不带独立 .NET 运行时）
./RawLabWindows/build.ps1 -Test
./RawLabWindows/build.ps1 -Test -RawPath 'Z:\Photo\2019\2019-02-02\_DSC0205.ARW'

# 自包含 x64 构建（输出至 build/RawLab-Windows）
./RawLabWindows/build.ps1 -SelfContained
./build/RawLab-Windows/RawLab.exe
```

支持 `-DotNet <dotnet.exe>`、`-CMake <cmake.exe>`（亦自动探测 `build/tools/dotnet`）。

### AI 降噪构建（`rawlab-ai-denoise-v2`）

Windows 使用 **float16** `rawlab-ai-denoise-v2`（`Fast` Ansel 480px + `Quality` DualDn RAW 320px + NAFNet 512px，ONNX Runtime DirectML `1.23.0` + DirectML `1.15.4`），依赖下载与校验位于 `RawLabWindows/scripts/build-ai-dependencies.ps1`。正式发布包（`-ReleasePackage`）内置 DirectML 运行时与 `ai-model-catalog.json`，**不**内置模型权重（首次启用由用户按需下载，约 `~249 MB`，仅限非商业用途与硬件 D3D12/DirectML GPU，无 CPU 神经网络回退）。详见 [桌面发布流程](../docs/process/desktop-release.md)、[AI 降噪导出工具](../lutools/tools/dualdn/README.md) 与 [接入架构契约](../docs/architecture/dualdn-inline-denoise.md)。

```powershell
# 仅编译 DirectML 运行时（与正式包结构一致）
./RawLabWindows/build.ps1 -SelfContained -AIDenoise

# 本地/CI 随包携带模型做验证（Windows 打包自动剔除 manifest 中的 coreml 字段）
./RawLabWindows/build.ps1 -SelfContained -DualDnModel 'C:/Models/DualDn'
./RawLabWindows/build.ps1 -SelfContained -DualDnModel 'C:/Models/DualDn' -OnnxRuntimeRoot 'C:/SDK/onnxruntime-directml'
```

- 缓存目录：`%LOCALAPPDATA%/RawLab/Cache/DualDn`；显卡偏好：`%LOCALAPPDATA%/RawLab/ai-gpu.json`（默认“自动（优先独显）”）；失败诊断（最近 20 份，过滤个人路径与照片内容）：`%LOCALAPPDATA%/RawLab/Diagnostics/AI`。

- 选择主体和选择物体用同一个 DirectML 运行时；构建时没有带上它，这两项会显示为不支持。模型在应用里下载，不随包提供，存放在 `%LOCALAPPDATA%/RawLab/AI/SubjectMask` 与 `ObjectMask`。

### 从 Mac 远程编译

通过 SSH 向配置好的 Windows x64 编译机同步当前未提交改动与共享 LUT，使用私有档案 `~/.config/rawlab/windows-verify-hosts.json`（或 `RAWLAB_WINDOWS_VERIFY_HOSTS`）：

```bash
python3 RawLabWindows/build-remote.py --profile <name>
python3 RawLabWindows/build-remote.py --profile <name> --workspace C:/RawLabBuild/<feature>
python3 RawLabWindows/build-remote.py --profile <name> --verify --models
python3 RawLabWindows/build-remote.py --profile <name> --verify --ctest-filter '^image_stats$' --raw sample.dng
python3 RawLabWindows/build-remote.py --profile <name> --verify --v08-only batch-selection --raw sample.dng
```

## 3. 功能与硬件加速

- **处理默认、物理胶片暗房与色彩**：没有编辑记录的照片默认使用 **Processing v5**（`rawlab/5/standard`，基础滑杆在相同数值下贴近 Lightroom），RAW 可手动切回 **Processing v4**（`rawlab/4/standard`），支持 [DCP 相机输入配置文件](../lutools/docs/camera-input-profile.md)、Sigma Classic/Merrill/Quattro 全系带扩展线性高光余量的 X3F `normal-v1` / 旧版切换（[X3F 契约](../lutools/docs/x3f-rendering.md)）、**RawLab Analog** 物理胶片暗房（`20` 款全量程高光单调的光谱乳剂、`10` 款相纸、`5` 族 `22` 档柔光、`8` 种画幅颗粒及带 `8` 套快捷预设的物理负片直扫，`edit-json-v26`）、**24 个自研清洁室胶片外观**（[`Shared/BundledLooks/NOTICE.md`](../Shared/BundledLooks/NOTICE.md)）与 **13 个可选大师配方**（`Shared/master-recipes.json`，格式 6，强度 `0–200%`，套用时保留曝光、白平衡、高光与阴影基础调整并提供「从原片套用」；已套用 CineStill 800T 的旧照片保持原样），支持 CUBE/RLOOK/DCP 多选导入、只读 `.xmp` 单向导入、实时 **专业示波器（波形图 / RGB 分量图 / 矢量示波器 + 4 点曲线探针）**、内置 **VLM 暗房助手**与 `agent-ipc-v1` 当前用户 Named Pipe 接管、参考照片分屏/滑动对比、命名编辑快照（SQLite WAL）、视口只读 RAW 对焦点叠层与镜头畸变/色差矫正（[跨平台说明](../docs/reference/platforms/lens-correction.md)）。
- **手机 HDR 与 ProRAW**：支持 gain-map HDR JPEG/HEIF（新原片默认 HDR 编辑，D3D11 FP16 scRGB 硬件显示需 HDR 显示器支持，SDR/RDP 自动降级）；Apple ProRAW 默认 SDR，显式开启 HDR 后使用 portable DNG 解码器。
- **输入、导出隐私与性能**：支持 RAW、8/16-bit SDR JPEG/PNG/经典 TIFF 及 SDR HEIF/HEIC（上限 2 亿像素，核心基于文件内容探测格式）。导出支持全分辨率 JPEG（质量 `1–100` 与异步原生体积预估）、16-bit PNG、**16-bit 无损压缩 TIFF**（Deflate/LZW）与 **渲染型 DNG 1.4**；SDR 色域支持 `sRGB`、`Display P3`、`Adobe RGB (1998)`、`ProPhoto RGB`，默认剥离 GPS 定位与机身/镜头序列号并提供显式保留开关。配备共享 D3D11 显存预算账本与 `T1`/`T2` 分条蒙版和污点修复；精确预览缓存上限 `256 MiB`；选中照片先复用内嵌预览，再补齐 `1000 px` 快速预览与视口/原尺寸精确图。
- **Direct3D 11 计算管线**：D3D11 加速矩阵、线性曝光、F-Log2、3D LUT（含 sRGB→sRGB CUBE）、强度、明暗/色彩、细节、暗角/颗粒、小波/引导滤波及双线性缩放（可用 `RAWLAB_DISABLE_D3D11=1` 测试 `Auto` 回退与 `Force` 拒绝）。RAW 解包、白平衡、去马赛克、高光重建、几何、直方图与文件编码保留在 CPU。完整语义见 [色彩处理契约](../lutools/docs/color-contract.md)。
- **快捷键**：`Ctrl+O` 打开、`F` 适合窗口、`1` 实际像素、`+/-` 缩放、双击画布切换适合/100%。

## 4. 验证

所有测试均通过隔离目录与 `%LOCALAPPDATA%/RawLab/Batch/job.json` 保护守卫运行（若存在活跃产品批量任务则拒绝启动）。默认套件由 `RawLabWindows/build.ps1 -Test`（执行核心 CTest 及 `Suite=about`、`Suite=ai-panel`、`Suite=default` 等）和 `RawLabWindows/tests/run-v08.ps1` 驱动。

```powershell
# 运行指定 xUnit 套件或单测类别
dotnet test RawLabWindows/tests/RawLabWindows.Tests.csproj -c Release --filter "Category=Model"
dotnet test RawLabWindows/tests/RawLabWindows.Tests.csproj -c Release --filter "Suite=geometry"

# 按套件运行 Windows 专项回归（输出至 build/windows-v08-results/summary.json）
./RawLabWindows/tests/run-v08.ps1 -RawPath 'C:/samples/photo.ARW' -NativeArtifacts 'build/RawLab-Windows' -Only 'raster,comparison,editor-shell,recipe-white-balance,entry-selection'

# 受控噪声 RAW 降噪验证（需先在含 NumPy/tifffile 的 Python 环境生成 fixture）
python lutools/tests/make_denoise_fixture.py build/windows-fixtures/denoise.dng
./RawLabWindows/tests/run-v08.ps1 -RawPath 'C:/samples/photo.ARW' -NativeArtifacts 'build/RawLab-Windows' -Only denoise

# 独立跨进程原生 UIA 交互回归（返回 0 通过 / 2 桌面不可达）
./RawLabWindows/tests/run-comparison-native.ps1 -RawPath 'C:/samples/photo.ARW' -NativeArtifacts 'build/RawLab-Windows'

# PowerShell Runner / 脚本语法检查
./RawLabWindows/tests/RunnerSelectionChecks.ps1 -Output 'build/windows-runner-selection'
./RawLabWindows/tests/CheckProcessChecks.ps1 -Output 'build/windows-process-checks'
./RawLabWindows/tests/BuildScriptChecks.ps1
```

- 隔离进程入口（由 `IsolatedChildRunner` 调度）：`RawLabWindows.Tests.dll --run-isolated <default-isolation|localization-admission|localization-ui|unhandled-ui|entry-selection>`。
- 翻转与边界裁框回归分别位于 `RawLabWindows/tests/batch/` 与 `RawLabWindows/tests/editing/`；Agent 配方生成器 [`RawLabWindows/tests/agent/AgentRecipe.cs`](tests/agent/AgentRecipe.cs) 仅用于测试，不编入正式应用。

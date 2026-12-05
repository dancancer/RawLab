# RawLab Windows
镜头校正与共享核心一致，支持畸变、横向色差、自动/手动匹配及自动裁边，配置接入逐照片记忆和批量任务。离线数据库、依赖和功能边界见跨平台说明 (`docs/reference/platforms/lens-correction.md` in git history `185f0fcc1`)。`build-remote.py --workspace C:/RawLabBuild/<feature>` 可隔离远程构建目录。


原生 WPF / .NET 8 Windows x64 客户端，复用 Mac 版的 C++ / LibRaw 显影管线。
支持 Windows 10/11 x64，默认使用 Direct3D 11 硬件加速，失败自动回退 CPU。

0.8 编辑器与 Agent 已合入集成源码。统一参数行、原生菜单、几何/镜头草稿及各轮验证边界见 Windows 0.8 验证记录 (`docs/archive/verification/windows/VERIFICATION-v08.md` in git history `185f0fcc1`)。实际发布状态、包版本和校验和以 GitHub Release 及随包 provenance 为准。

Agent v08 接入了共享 v4 JSON/CLI、普通 JPEG/PNG/经典 TIFF 和默认单张预览。
Windows 也可用随包 libheif 导入普通 SDR HEIF/HEIC。普通图像输入接受不透明的 8 位 SDR RGB 和 16 位整数 RGB PNG/经典 TIFF，
源图上限为 1.28 亿像素。导入应用图像方向，并将带色彩标记的图像转为 sRGB。
带增益图的 HDR HEIF 使用下述 HDR 入口。
新窗口、重新打开及历史恢复默认关闭对比；同图手动选择的并排/滑动会保留到切图。
Windows 各轮实测源码快照、限制及物理项目见 Agent v08 验证记录 (`docs/archive/verification/windows/VERIFICATION-agent-v08.md` in git history `185f0fcc1`)；历史源码验证不替代最终候选包验收。
配方生成器 `AgentRecipe` 按整改决策 Q9 定位为测试工具：仅 `tests/AgentRecipe.cs` 与托管回归使用，
不编译进应用，界面没有独立的复制配方入口。

v0.5.0 新增逐照片本机调整记忆和独立批量导出窗口。任务固定当前参数、降噪设置和外观，多选 RAW 后输出 JPEG/16-bit PNG；当前版本还支持渲染型 DNG，支持效果检查、逐项结果、取消、失败重试与启动恢复；不改写 RAW 或目标编辑记录。验证范围见[验收记录](https://github.com/dancancer/RawLab/blob/a38ac6065f747cc43ddbee1c8df232c049b288d2/docs/archive/verification/verification-edit-memory-batch-export-2026-10-10.md)。

## 手机 HDR 图片

支持手机 gain-map HDR JPEG/HEIF，新原片默认 HDR 编辑，旧 SDR 记录保持原模式。
提供七项基本调整及几何，预设、选择性同步、历史和批量快照保存独立 HDR 状态。
HDR JPEG 重新生成 ISO/XMP 增益图；显式 SDR JPEG、PNG16、渲染型 DNG 使用 SDR rendition。
切到 SDR 编辑后支持有界预览、自动曝光和 LUT 兼容向导。HDR 编辑阶段不开放 SDR 自动曝光。

HDR 处理使用 CPU 多核，GPU Force 明确拒绝。HDR 显示使用硬件 Direct3D 11 的 FP16
scRGB swap chain，需要当前显示器启用 HDR；RDP、虚拟显示器及能力不足时显示 SDR。
裁切和裁切警告叠层使用 SDR canvas 保留交互；真实 HDR 亮度需物理设备验收。
来源指纹、双图、缓存和格式边界见平台对齐设计 (`docs/design/hdr-photos/android-windows.md` in git history `185f0fcc1`)。

Apple ProRAW DNG 仍按普通 RAW 打开并使用既有 SDR 显影；只有用户显式开启 HDR 编辑时，
Windows 才要求严格的 ProRAW container4 探测并使用 portable decoder revision2。HDR 编辑中的
SDR rendition 和 SDR/HDR JPEG 使用共享 DNG profile/增益表后端及有界流式导出；未知 ProRAW
decoder revision 在恢复或进入 HDR 前拒绝。预设、同步和批量 HDR 仅对实际探测为 ProRAW 的
RAW 放行，不能因 `.dng` 扩展名把普通 Bayer RAW 提升到该路径。

## 下载 v0.11.0 Windows 包

[Windows x64 安装程序](https://github.com/dancancer/RawLab/releases/download/v0.11.0/RawLab.Desktop-stable-Setup.exe) · [手动安装 ZIP](https://github.com/dancancer/RawLab/releases/download/v0.11.0/RawLab-Windows-0.11.0-x64.zip) · [发布说明](../docs/releases/v0.11/v0.11.0.md) · [SHA-256](https://github.com/dancancer/RawLab/releases/download/v0.11.0/SHA256SUMS.txt)

版本 `0.11.0` / build `20`，self-contained .NET 8，包含原生核心、运行库、LUT、Lens DB、ExifTool、GPU AI 模型和许可文件。安装程序按当前用户安装，支持签名描述文件校验的自动更新；ZIP 解压后运行 `RawLab.exe`，必须保留完整目录并手动更新。程序没有 Authenticode 签名，首次安装可能需要在 SmartScreen 选择“更多信息 → 仍要运行”。

本次引入 Processing v3（±5 EV SDR 曝光及校验后可回滚升级）、已编辑铅笔标记与效果缩略图、Sony RAW 全传感器画幅显影、16 位渲染型 DNG 内嵌预览、移动端 RGB 分通道曲线与镜头暗角开关保留，并修复手动安装版更新检测、更新失败锁死、HDR 显示、D3D11 设备丢失恢复及大图分块渲染。正式包带阿里云 RUM SDK，默认开启使用统计，可在关于页关闭。构建、原生/WPF 检查、实际设备与更新覆盖见发布附件 `BUILD-PROVENANCE.json`。

## 构建

需要 .NET 8 SDK、Visual Studio 2022 Build Tools 的“使用 C++ 的桌面开发”组件
（含 Windows SDK 与 CMake），首次构建需要联网下载校验过的 LibRaw 0.22.2 / zlib 1.3.1 /
libtiff 4.7.1 源码。

正常 X3F 显影还需要 Rust 1.88+（CI 使用 1.99.1）、`x86_64-pc-windows-msvc`
目标、`rust-docs`、Python 3.11+ 和宿主 libclang。若 libclang 不在默认搜索路径，
通过 `LIBCLANG_PATH` 指向 DLL 所在目录。构建会打包 X3F 依赖与 Rust 运行库许可；
支持的机型、保存参数和旧版兼容边界见 X3F 契约 (`lutools/docs/x3f-rendering.md` in git history `185f0fcc1`)。

```powershell
./RawLabWindows/build.ps1 -Test
# 或显式指定外部样片：
./RawLabWindows/build.ps1 -Test -RawPath 'Z:\Photo\2019\2019-02-02\_DSC0205.ARW'
# 不要求目标机器安装 .NET 的独立发布：
./RawLabWindows/build.ps1 -SelfContained
./build/RawLab-Windows/RawLab.exe
```

构建默认输出 `build/RawLab-Windows`，必须保留整个目录；可将整个目录打包为 ZIP。
默认包需要 .NET 8 Desktop Runtime，`-SelfContained` 包含运行时。
支持 `-DotNet <dotnet.exe>` / `-CMake <cmake.exe>` 指定工具。
脚本也会使用仓库 `build/tools/dotnet` 下的本地 SDK（若存在）。

Release 包默认带阿里云 RUM PC SDK 0.4.4（`alibabacloud_rum.dll`），使用统计默认开启、以
`env=PROD` 上报。SDK 取主工作区 `.cache/shared/aliyun-rum/windows/0.4.4/sdk.zip`，缺失时从供应商
带版本号的地址下载；压缩包和 DLL 的 SHA-256 都固定，不符即停止。`-RumSdkZip <zip>` 指定自备的
压缩包，`-NoRumSdk` 出不带 SDK 的离线包。打包后可用
`experiments/rum-local/windows/verify-licenses.ps1 -Package build/RawLab-Windows` 核对 SDK 与许可文件。
Debug 构建不带 SDK。
未签名，不自动安装、不修改系统文件关联。第三方许可证与说明随程序复制。

### 实验性 AI 降噪

AI 降噪与 Mac 共用 float32 模型、640 分块、颜色桥接和缓存协议。普通 Bayer 使用
DualDn，噪声参数来自匹配标定或当前 RAW 的通用估计；X-Trans、线性/Stage3 DNG 及
不能可靠进入 DualDn 的输入使用 Restormer RGB 路径。支持范围依赖原生全尺寸解码，
预算上限为 128 MP，不等于所有机型均完成画质认证。
开发构建默认不含 AI，可用 `-AIDenoise` 仅编译运行时（不内置模型），或用 `-DualDnModel` 随包复制模型做本地/CI 验证；正式发布包（`-ReleasePackage`）内置 DirectML 运行时与 `ai-model-catalog.json`、不打包模型权重（首次使用由用户在应用内按需下载，从早期内置模型版本升级也需下载一次），见[桌面发布流程](../docs/process/desktop-release.md)。本地 GPU 验证使用
[模型导出工具](../lutools/tools/dualdn/README.md)生成基础 ONNX 包后构建：

```powershell
# 仅编译 AI 运行时（不内置模型，与正式发布包结构一致）：
./RawLabWindows/build.ps1 -SelfContained -AIDenoise
# 本地/CI 随包携带模型做验证：
./RawLabWindows/build.ps1 -SelfContained -DualDnModel 'C:/Models/DualDn'
# 已准备好固定版本运行库时，可避免重新下载：
./RawLabWindows/build.ps1 -SelfContained -DualDnModel 'C:/Models/DualDn' -OnnxRuntimeRoot 'C:/SDK/onnxruntime-directml'
```

脚本校验运行库（并在传入 `-DualDnModel` 时校验模型）；非发布构建随包复制模型、运行库及许可证，正式发布构建只复制运行库及运行库许可证并硬性校验不含 `AI\DualDn`。Windows 使用 ONNX Runtime
DirectML 1.23.0、DirectML 1.15.4；依赖下载和校验在 `build-ai-dependencies.ps1`。
模型源目录可以包含 Apple Core ML 资源；Windows 打包时移除相应 manifest 字段，
只交付 ONNX 图。可加 `-NoRumSdk` 构建离线测试包。

在“降噪”面板开启 AI 后，首次准备在后台执行，可取消或重试。成功后才保存启用状态，
预览与导出使用同一份全尺寸结果；曝光和外观调整复用缓存，白平衡改变重算 RGB 阶段，
镜头校正改变重算通用 RGB 路径。
普通降噪参数会保留，关闭 AI 后恢复。缓存位于 `%LOCALAPPDATA%/RawLab/Cache/DualDn`。
“设置 → AI 降噪显卡”默认使用“自动（优先独显）”：优先可用独显，再按 Windows 高性能顺序
和专用显存选择。也可指定一张显卡；此设置只影响 AI 降噪。选择按硬件身份保存，显卡消失或
无法唯一识别时明确报错，不静默改用其他设备。更换显卡会重新准备 AI 结果，正在运行的任务
保持原来的设备。设置保存在 `%LOCALAPPDATA%/RawLab/ai-gpu.json`。
批量与集合导出保留 AI 启用状态、请求后端和冻结参数。预检只检查 RAW 类型与 AI 可用性；
导出时自动准备缺失结果，显示进度并支持取消。取消准备后当前照片保留为待处理，已完成的输出保留。
批量任务同时保存所选 AI 显卡，恢复任务时沿用该选择。
Agent JSON v5 暂不表达 AI 降噪，Agent 配方测试工具会要求先关闭 AI。

AI 准备、预览和导出失败时自动保存本地诊断，最近 20 份存放在
`%LOCALAPPDATA%/RawLab/Diagnostics/AI`。降噪面板的失败状态可导出对应诊断，设置页可导出
最近一次诊断。ZIP 包含错误、失败阶段、应用与系统版本、请求及实际 GPU、驱动、显存信息、
模型摘要和有数量上限的运行库日志；排除照片内容并过滤个人文件路径，不自动上传。
取消任务不生成错误报告，诊断写入失败不替换原始错误。

AI 不支持 CPU 模式。普通显影选择 CPU 时，AI 仍请求硬件 DirectML；Auto 和 Force
的神经网络失败都直接报错，软件适配器和不可用硬件不能替代硬件 GPU。
官方 ISP 始终使用 CPU。DirectML 要求可用的 D3D12 硬件和驱动；普通显影的 D3D11
后端与 AI 推理后端分别记录。算法边界见接入契约 (`docs/architecture/dualdn-inline-denoise.md` in git history `185f0fcc1`)。

带模型构建的 `-Test` 会加入 DirectML 数值检查及 AI 窗口生命周期检查。
完整照片验证需要另行使用受支持样片运行 `dualdn_probe`，再执行测试程序的
`--ai-denoise <model> <raw> <cache> <Auto|DirectML>`；它检查缓存复用、实际后端、
普通降噪旁路、自动曝光、预览与导出一致性和白平衡失效。界面六语布局可单独运行
`--ai-panel <output>`；`--ai-gpu <output>` 检查六语显卡设置、不可用设备和诊断导出入口。
`--ai-batch <model> <raw> <output>` 检查真实批量窗口的预检、进度、取消与继续导出。
硬件检查通过范围以实际设备和日志为准。

### 从 Mac 远程编译

已准备好的 Windows x64 OpenSSH 编译机可直接构建当前工作区，不需要先提交或切换到 Windows 真机：

```bash
python3 RawLabWindows/build-remote.py --profile <name>              # 编译并取回安装包
python3 RawLabWindows/build-remote.py --profile <name> --verify --models
python3 RawLabWindows/build-remote.py --profile <name> --verify --ctest-filter '^image_stats$' [--raw sample.dng]
python3 RawLabWindows/build-remote.py --profile <name> --verify --v08-only batch-selection --raw sample.dng
```

主机地址、账户、跳板机、私钥路径和远端工具路径只写在本机私有档案 `~/.config/rawlab/windows-verify-hosts.json`
（或 `RAWLAB_WINDOWS_VERIFY_HOSTS` 指定的文件，权限 600），格式见脚本开头的说明；也可以用 `--host`、`--port`、
`--proxy-jump`、`--identity`、`--known-hosts`、`--pwsh`、`--dotnet-dir`、`--python`、`--env`、`--workspace` 逐项覆盖。
首次连接前，通过可信控制台核对 SSH 主机公钥并保存到 `known-hosts` 文件。脚本强制校验主机密钥，只使用指定私钥；不要提交私钥或关闭校验。

脚本同步当前已跟踪及未忽略的新源文件（含未提交改动）和本机共享缓存里的 LUT 素材，排除个人 RAW 样片和忽略的构建产物；仅白名单中的合成 DNG 回归 fixture 随源码发送。
远端工作目录（默认 `C:/RawLabBuild/workspace`，档案可改）保存 SHA-256 清单：只上传并改写内容变化的文件（改写时间设为当前时间，保证增量重编），删除本次源码已不存在的文件，未变化的文件不碰，依赖与编译缓存因此保留。同一工作目录同一时刻只允许一个运行，后来者等待；同步中断后下次运行自动全量比对。`--full-sync` 强制重传全部文件。

`--verify` 只跑指定检查：`--models`、`--ctest-filter`（依赖 RAW 的测试需加 `--raw`，ctest 出现未运行的测试即判失败）、`--v08-only`。它使用隔离的 `RAWLAB_APPDATA_ROOT`，不打包也不回传安装包，在 `finally` 中删除远端临时目录，并在 `%LOCALAPPDATA%\RawLab` 发生任何变化时判失败；本机只在系统临时目录中转。
不带 `--verify` 时编译自包含 x64 包并取回 `build/windows-remote/<timestamp>/RawLab-Windows.zip`，同目录保留完整 `remote.log`。

`--test --raw /path/to/sample.ARW` 会另外上传指定样片并执行原有完整测试。编译不要求 GPU，但完整 GPU 测试要求实际 Direct3D 11 执行；仅有虚拟机编译结果或显示适配器名称，不能据此声明 GPU 通过。未使用 `--test` 时不运行完整测试。

新建专用 Windows 编译机时，管理员可使用 [provision-build-tools.ps1](scripts/provision-build-tools.ps1) 安装校验过的 .NET 8.0.425 SDK 和 VS 2022 Build Tools 17.14.41。脚本需要预先下载的官方安装包，检查固定摘要和 Microsoft Authenticode 签名，安装 C++、Windows SDK、CMake 与托管桌面构建组件；不负责 Windows 授权或 SSH 配置。

```powershell
./RawLabWindows/scripts/provision-build-tools.ps1 -InstallerDirectory 'D:\'
```

平台实测范围见 RAW 兼容性验证记录 (`docs/archive/compatibility/raw-2026-10-09.md` in git history `185f0fcc1`)；虚拟机编译结果不替代真机 GPU 和交互性能验收。

## 功能与 Mac 对齐

| 功能 | Windows 实现 |
|---|---|
| 照片打开、拖放、多目录浏览 | 支持 RAW、JPEG、PNG、经典 TIFF 和普通 SDR HEIF/HEIC。文件夹树按需展开，顶部可一键收起。下方独立的照片列表可返回上一级并记住各目录的滚动位置。宽窗口停靠，窄窗口通过工具栏打开抽屉。 |
| 缩略图 | RAW 只提取内嵌预览，不解包/显影；普通图像复用严格 WIC 解码/方向/色彩入口后缩小，HEIF/HEIC 使用随包 libheif 解码并转换到 sRGB；最多两个后台读取任务 |
| 胶片 | 独立“胶片”类别，选中后显示胶片列表；同一套十种 LUT 与包装图；支持中性、多选导入兼容 CUBE/RLOOK/DCP；DCP 由共享核心转换为托管 RLOOK 并在重启后恢复，CUBE/RLOOK 仍使用本次会话的外部文件引用 |
| 调整 | 外观强度 0–200%（默认 100%），适用于胶片、导入外观和大师配方。另有曝光、白平衡、高光、阴影、HSL、颜色分级等调整。 |
| 几何 | 八手柄/移动裁切、比例预设、百分比精调、左右 90° 旋转、翻转、±45° 拉直及水平/垂直透视；独立草稿预览，应用后才保存并可冻结到批量任务 |
| 效果 | 独立暗角和颗粒工具；暗角强度/中点/圆度/羽化/高光保护，颗粒强度/大小/粗糙度；辅助参数可单项或分组重置，强度为零时保留编辑值 |
| 降噪 | 小波亮度/色彩/粗色斑参数与独立显示色彩降噪模式；所有模式按每次显影请求写入 native 会话 |
| 白平衡 | 拍摄时相机增益；校准后的 2000–50000 K / ±150 色调；倒色温滑杆 |
| 曝光基准 | 标准显影、匹配内嵌预览、传感器基准；显示实际基础偏移 |
| 数值输入和重置 | 五列参数行、精细网格、Enter/失焦提交、Esc 恢复当前输入；有效数值框内限速滚轮调整，单项/分组/全部重置 |
| 逐照片编辑 | 本机自动保存并恢复各照片参数和 LUT 身份；失败可重试，不写回 RAW |
| 对比 | 顶部菜单切换并排 / 左右滑动 / 关闭；中性与修改后共享缩放、平移；适合窗口、100% 实际物理像素 |
| 直方图 / 裁切提示 | 最终 sRGB 显示图统计；RGB 线性计数、重叠填色；可折叠 |
| 工作区 | 顶部可切换编辑、选片和纯预览。选片支持单击标记、Shift 范围选择、双击进入编辑，并可把标记的照片加入批量集合。纯预览收起两侧，Esc 恢复之前的工作区。 |
| 调整栏 | 右侧顶部显示直方图和调整分组，工具在下方纵向滚动。窄栏的参数名称和数值位于全宽滑条上方，HSL 八色同排，降噪预设使用下拉菜单。 |
| 交互预览 | 一个进行中请求和一个最新待处理请求；拖动 1000px，松手精确 2000px / 原尺寸 |
| 导出 | 精确预览完成后允许导出；原 RAW 全分辨率 JPEG / 真 16-bit PNG（保留拍摄 EXIF）以及渲染型 DNG；失败不替换目标文件 |
| 加速 | Direct3D 11 计算着色器；GPU 自动 / 仅 CPU / 强制 GPU；显示实际后端 |

`Ctrl+O` 打开，`F` 适合窗口，`1` 实际像素，`+/-` 缩放。
顶部图标悬停显示名称，导出菜单提供 JPEG / 16-bit PNG / 渲染型 DNG。
滑动对比时拖动中央分隔线；画布获得焦点后，左右方向键微调，`Home` 回到中央。
下拉框、右键菜单和滚动条使用统一深色样式；键盘焦点和选中项使用黄色标识。
拖动画布平移、滚轮缩放。双击照片画布在适合窗口与 100% 实际像素之间切换并复位平移；手动缩放后双击回到适合窗口。双击对比分隔线不会改变缩放。文件树右键移除只修改目录列表。
中文 RAW / LUT / 导出路径以 UTF-8 通过 C ABI，原生层转换为 Windows Unicode 路径。

JPEG 和 PNG 导出自动保留可读取的相机、镜头、拍摄时间、快门、光圈、ISO、GPS 等拍摄信息。
方向固定为正常，尺寸与 sRGB 标记按显影结果更新；不复制 RAW 传感器布局、旧缩略图
或不透明的 MakerNotes。JPEG 压缩图像数据保持不变，PNG 使用标准 `eXIf` 块并保留
16-bit 通道。无拍摄 EXIF 的输入仍可导出。元数据写入失败时不会替换已有目标文件。
渲染型 DNG 使用已应用全部调整的输出图像，不写入来源 RAW 的拍摄 EXIF；它的外观已烘焙，
不能从 DNG 恢复为原始 RAW 调整。DNG 不需要 ExifTool。

构建脚本会下载并校验 ExifTool 13.59 的 Windows x64 发行包，完整随附于 `ExifTool/`
目录（含 Perl、源码和许可证）；无需用户另行安装。请保留完整安装包目录。

不支持任意输入色彩空间的 CUBE；需声明兼容的 Fuji F-Log/F-Log2/F-Log2C
输入和 BT.709 显示或受支持的 Log 输出。RLOOK 使用 CPU 回退，不是 Direct3D 原生 DCP 加速；CUBE/RLOOK 导入仍逐文件验证并引用外部路径；DCP 由共享核心转换为托管 RLOOK、逐文件原生校验并报告失败，失败时保留共享编译器提供的具体原因。细节与色彩约定见 处理契约 (`lutools/docs/color-contract.md` in git history `185f0fcc1`)。
显示 Kelvin 是相机校准估计，不等同于 Lightroom 私有配置值。

## 打开、缩放与性能

选中照片立即复用已有缩略图，并优先读取相机内嵌预览；状态栏标识它尚未应用当前显影设置。
随后显示 1000px RAW 快速预览并补齐精确显影；只有精确结果完成后才允许导出。
双击立即按原图尺寸放大现有画面，再后台补齐原尺寸细节；平移仅更新图层变换，两侧对比共享视口。

当前照片的适合窗口/原尺寸精确图像缓存最多占用 256 MiB 像素数据，参数、对比/裁切提示、GPU 模式或 RAW/LUT 文件变化会失效。
这一上限不含正在显示的图像、原生显影数据和 GPU 纹理；导出始终单独生成全分辨率结果。
LibRaw 去马赛克和 RAW 颜色转换启用多核 CPU，发行目录随附 OpenMP 运行库。
关闭对比时只生成修改后图片；裁切提示关闭时不生成提示蒙版。

本机 Sony ARW 的前后测试中，首次出现画面从 1059 ms 降至 43 ms（相机内嵌预览），重复原尺寸放大从约 410 ms 降至 4 ms，拖动期间合成回调平均间隔从 60.7 ms 降至 31.5 ms。
首次原尺寸细节仍约需 0.4 秒；测试使用本地文件且未清空文件缓存，远程显示为约 32 Hz，不能据此推断网络盘冷读取速度或本地高刷新率表现。
测量方法、输出一致性与验证范围见 性能记录 (`docs/archive/verification/windows/performance.md` in git history `185f0fcc1`)。

## 硬件加速

RAW 显影的 Direct3D 11 计算与 WPF 画布绘制是独立的加速路径，状态栏的 GPU 后端表示前者。
应用通过 `Switch.System.Windows.Media.EnableHardwareAccelerationInRdp` 为支持的远程桌面会话启用 WPF 硬件绘制，不修改系统注册表。
实际流畅度仍受远程显示刷新率、连接和驱动影响。

需要支持 Direct3D feature level 11.0 的硬件显卡。优先选择独立显存较大的硬件
适配器，不将 WARP 软件渲染器标记为 GPU。矩阵、线性曝光、F-Log2、3D LUT、
强度、明暗/色彩、细节、暗角/颗粒、小波过滤、显示色度引导滤波和双线性缩放在 GPU 执行。
声明为 sRGB→sRGB / BT.709 的 CUBE（包括 Kodak 2383 RGB 等内置外观）也支持
Auto 和 Force GPU：先生成中性 sRGB 显示颜色，再采样 LUT 并按强度混合。
原生 DCP/RLOOK、带显式颜色契约且要求 CPU 的 LUT，以及其他 CPU 专用处理阶段
仍沿用各自的 Auto 回退和 Force 拒绝规则。
锐化、暗角/颗粒和显示色度均在原像素尺度处理。RAW 解包、白平衡、去马赛克、
高光重建、噪声估计、OpenCV Lab 转换、文件编码及直方图统计保留在 CPU。
每个会话复用 GPU 设备、LUT、线性 RAW 上传及中间缓冲；切换白平衡后更新上传。

“GPU 自动”在设备创建、资源分配或渲染失败后走 CPU，并在状态栏显示回退。
“强制 GPU”遇到错误直接失败，可用于确认 GPU 是否真正生效。全分辨率照片需要
较多显存，显存不足时自动模式仍能导出。诊断环境变量 `RAWLAB_DISABLE_D3D11=1`
用于验证自动回退及强制失败；正常运行不要设置。

跨平台接入的构建与运行范围见 [本轮验证记录](https://github.com/dancancer/RawLab/blob/a38ac6065f747cc43ddbee1c8df232c049b288d2/docs/archive/verification/verification-cross-platform-effects-gpu-denoise-2026-10-10.md)。
Windows 托管层交叉编译通过不代表新的 D3D11 着色器或硬件路径已运行。

## 验证

`build.ps1 -Test` 运行共享核心 CTest 和独立的 Windows 测试程序，测试参数映射、
调度、外部 Sony ARW、中文路径、缩略图、直方图、白平衡、曝光基准、PNG 位深和
全分辨率导出。托管测试覆盖暗角/颗粒默认值、范围、40 字节 versioned ABI、旧记录迁移、
编辑记忆和批量快照。GPU 测试还检查 CPU / Direct3D 11 像素差异、细节边界、LUT 域、
交互/精确/导出隔离，要求测试机器具有上述硬件。输出保存在忽略的 `build/windows-verification`。
可选 DJI / 高光样片未随仓库提供时，不把缺少样片算作已验证。
测试不再依赖仓库内置 RAW。`-Test` 默认从 `Z:\Photo\2019\2019-02-02` 按文件名
选择首张 ARW，也可使用 `-RawPath` 或 `-RawDirectory`。仅复制到忽略的 build 目录
执行测试，不在照片目录写入、重命名或删除文件。核心 CMake 可独立指定
`-DSONY2FUJI_TEST_RAW=/path/to/sample.ARW`；未指定时跳过真实 RAW 相关测试。
测试也生成 WPF 窗口截图供布局检查；人工使用时仍应检查不同显示缩放、多屏与大目录。

空编辑器主窗口的关于回归不需要 RAW 或 native DLL，可在 Windows 上单独运行：

```powershell
dotnet build RawLabWindows/tests/RawLabWindows.Tests.csproj -c Release
dotnet RawLabWindows/tests/bin/Release/net8.0-windows/RawLabWindows.Tests.dll --about
```

该入口覆盖打开、关闭、再次打开关于窗口，以及版本显示和六语刷新；使用临时更新设置，
不写用户语言偏好。测试账户须没有待恢复的批量任务，否则测试会停止以保留原任务。
`build.ps1 -Test` 也包含此回归。

相机白平衡中点舍入的纯托管回归不需要 RAW、native DLL 或窗口：

```powershell
dotnet RawLabWindows/tests/bin/Release/net8.0-windows/RawLabWindows.Tests.dll --white-balance
```

该入口在用户目录检查和 WPF 初始化前运行，只在系统临时目录创建并清理自己的编辑和批量记录。
它覆盖生产相机取整、配方强度、冻结导出请求及旧记录兼容；默认完整套件也会运行这些检查。
旧 Windows 记录中的相机取整值和显式白平衡不做迁移；重新渲染时，相机元数据按新规则刷新，
显式白平衡仍保留原值，相机模式仍使用原始增益，配方色调则使用重新解析的目标 RAW 相机 tint，
配方的显式色温仍保留原值。

当前 Windows 回归还覆盖内嵌预览尺寸与方向、精确缓存上限及失效、预览不能启用导出、原尺寸几何和不重绘图像的平移。
几何处理复用共享核心，依次执行旋转、翻转、居中内接拉直、归一化裁切，最后调整输出尺寸。
裁切百分比以旋转和拉直后的画布为基准；超出边界的数值收回画布内。中性对比图使用同一套几何参数，原 RAW 保持不变。
托管设置检查覆盖 40 字节几何 ABI、旧记录默认值、快照与批量恢复；Windows 原生定向入口为
`dotnet RawLabWindows/tests/bin/Release/net8.0-windows/RawLabWindows.Tests.dll --geometry <repo> <RAW>`。
macOS 上的 WPF 交叉编译及托管测试不代表 Windows 原生或 D3D11 运行验证。

`run-v08.ps1` 包含 `editor-review` 回归，也可直接运行
`RawLabWindows.Tests.dll --editor-review <repo> <RAW>`。它通过真实主窗口的批量接线，
控制单张导出/外观导入与预检的两种完成顺序，检查编辑、切图、延迟关闭及实际 PNG 发布；
并检查几何/镜头离开对话框在精确预览完成后启用“应用并离开”。还覆盖真实主窗口在
journal 清理失败后的恢复与重试、Running 批量的当前项完成后关闭，以及导入/单张导出与
批量两种完成顺序下的 viewport resize 恢复，包含降噪 debounce 和独立 CPU 视口像素比对。
测试通过 dispatcher 完成回调和批量首项 Running 进度 post 固定时序，仍执行真实 native
工作，不依赖机器速度或物理文件选择器，也不向产品代码增加测试控制入口。
边界裁框旋转的模型回归在 editing 中，水平/垂直翻转的真实控件回归在 transform-ui 中。

除上述纯托管 `--white-balance` 外，主测试程序的共同入口在分派默认或专项套件前检查 `%LOCALAPPDATA%/RawLab/Batch/job.json`，
存在即拒绝运行；默认套件完成 native 检查后、WPF 初始化前再检查一次。使用没有产品任务并发运行的独立测试账号，
不要为运行测试删除或移动已有 journal。默认窗口的 EditStore 仍使用每次运行独立的目录。
`run-v08.ps1` 的 `default-isolation` 回归也可通过
`dotnet test RawLabWindows/tests/RawLabWindows.Tests.csproj -c Release --filter "Suite=default-isolation"`
在子进程中以 `--run-isolated default-isolation <output>` 运行，不需要 RAW 或系统目录重定向。
它对同一共同入口传入任务私有的 journal 路径，覆盖 Running/Publishing、完整与 UI-only
参数、photo-features/interactions 分派、文件锁和损坏 JSON，检查拒绝后 journal、staging、成片的文件列表、字节和修改时间不变，
且不创建输出或 WPF Application。另一个私有对照调用真实恢复清理，证明 fixture 确实能触发风险。

同一测试工程中的 `localization-admission` 与 `localization-ui` 回归也通过子进程隔离
(`--run-isolated localization-admission` / `--run-isolated localization-ui`) 在任何偏好处理或 WPF 启动前执行同一保护。
其 `localization-admission` 回归使用私有 Running/Publishing、文件锁和损坏 JSON，
确认 journal/staging/源文件/成片的文件列表、字节、修改时间保持，且未进入启动或语言处理。
正常六语测试改用私有语言文件，不再备份、覆盖或恢复真实 `language.txt`。
测试保留真实 App.OnStartup、StartupUri 自动创建窗口和语言订阅；测试侧的 Loaded 类处理器
先于窗口的 Loaded 实例处理器注入私有状态，避免自动更新副作用。这仍不是物理桌面或真实 profile 重启验收。

直接构造 WPF 主窗口的测试在 Show 前通过 `TestWindowState` 使用私有 Edits、Batch、目录库和禁用自动更新的配置；
独立 StartupUri 路径在 Loaded 类处理器中完成同样隔离，先于产品的 Loaded 实例处理器。
防止 Loaded 写入默认 `updates.json` 或发起后台网络请求。窗口构造仍读取默认配置，所以入口保护和独立账号要求继续有效；
这不是跨进程锁或完整用户配置虚拟化。`run-v08.ps1` 构建统一测试工程 `RawLabWindows.Tests.csproj`，并包含
`localization-admission`、`profile-isolation`、`localization-ui`、`status-layout` 和 `updates` 检查。
状态栏布局回归覆盖六语言、两种窗口尺寸、普通/放大文字及保存/重试/导出/批量提示显隐，
不替代物理 DPI、辅助功能或 Explorer/OLE 验收。
`ui-details`（`RawLabWindows.Tests.dll --ui-details <output>`）不需要 RAW 或 native DLL，按六语检查发布前的界面细节：
工具栏与工具条图标不重复、几何操作图标形状不相近，中日文不夹英文原词、外观名称按语言显示，
语言下拉框与文件树显示名称而非类型名，相邻位置不重复同一名称或数值，重置按钮不多余且对齐，
色块与文字不被截断，工具说明不在词中间断行，选中状态、下拉菜单位置、启动目录提示与打开失败状态正确。

普通图像和单张预览的功能回归可通过同一入口选择：

```powershell
./RawLabWindows/tests/run-v08.ps1 -RawPath 'C:/samples/photo.ARW' -NativeArtifacts 'build/RawLab-Windows' -Only 'raster,comparison-default'
```

`raster` 比较 GUI renderer、CLI 和冻结 BatchRunner 的 FINAL 像素；`comparison-default`
覆盖主窗口的菜单、历史恢复、文件树/拖放处理器和实际混合批量导出。两者都不是物理输入验收。
独立原生交互入口另行构建无产品程序集引用的 UIA driver，通过真实 Windows 文件选择器和跨进程控件
执行 RAW/PNG/JPEG 打开、对比切换、调参及私有 profile 重启恢复：

```powershell
./RawLabWindows/tests/run-comparison-native.ps1 -RawPath 'C:/samples/photo.ARW' -NativeArtifacts 'build/RawLab-Windows'
```

该入口同样先保护默认 journal，运行前后核对默认 RawLab 配置文件字节及修改时间，并将所有写入放在私有目录。
退出码 `0` 表示实际原生交互通过，`2` 表示桌面不可达的 `NOT REACHED`，其他非零表示失败；
详细结果写入独立输出目录的 `summary.json` 和日志。`run-v08.ps1` 不隐式调用这个入口，不能替代其结果。
该验收默认仅 CPU；测试环境变量 `RAWLAB_COMPARISON_GPU=Cpu|Auto|Force` 可选择两次启动的加速模式，
运行后应恢复原环境变量。Force 会核对 RAW 实际 GPU backend，PNG/JPEG 必须显示 CPU，返回 RAW 后恢复原模式。
原生 UIA 本身仍不代表 Explorer/OLE 拖入、真实鼠标/触控笔、物理 GPU 或多显示器验收。
VM 和 125 真实主机的原生通过结果、独立 PID/LUID 显存采样及未覆盖项目见 验证记录 (`docs/archive/verification/windows/VERIFICATION-agent-v08.md` in git history `185f0fcc1`)。

`editor-review` 还覆盖空闲批量窗口同步关闭失败时的 pending viewport resize：锁住私有 journal，
分别保留和不保留前台导入，确认无需额外输入即可恢复精确预览，且独立 CPU 像素一致。
`appearance` 对已打开的真实窗口执行浅色、深色、浅色高对比度资源切换，检查输入、弹层、
选中/悬停/按下状态、进度和滑条的成对颜色及画布重绘，还检查已存在的滑动分隔线、裁切网格/控制点和
直方图轮廓。直方图保留 RGB 通道语义，高对比度时额外画清晰的包络线；照片及导出像素不变。
测试不更改系统配色，也不替代物理高对比度验收。

`run-v08.ps1 -Only` 接受逗号分隔的套件名，忽略首尾空格、大小写和重复项。省略或空字符串运行全部套件；
非空但仅含空格/逗号的值、未知名称或未实际运行的选择项都会失败。构建始终执行。
每次执行先清空旧 summary，提前失败也留下本轮非零结果，不会沿用上次 PASS。
每个构建、输出目录查询和子测试默认最多运行 600 秒，可用 `-CheckTimeoutSeconds` 调整。
stdout/stderr 实时写入终端和各自的检查日志；每个检查结束立即更新 summary，记录 PID、耗时和超时状态。
超时终止该检查的进程树，以退出码 124 记录失败。非构建子测试失败后继续收集后续独立结果；
构建或输出目录查询失败则停止，因为后续测试无法使用有效产物。summary 中的日志名相对于所在目录。
UI 测试在本地交互桌面通过后再提交，CI 只运行该入口中的模型和原生/CLI 套件。
可单独验证真实 PowerShell 入口（使用私有外部命令替身，不执行产品渲染）：

```powershell
./RawLabWindows/tests/RunnerSelectionChecks.ps1 -Output 'build/windows-runner-selection'
./RawLabWindows/tests/CheckProcessChecks.ps1 -Output 'build/windows-process-checks'
```

`--denoise` 专项同时使用外部真实 RAW 和受控 noisy RAW。真实照片可能不足共享算法要求的
八个平坦图块，不能假定每张照片在每个视口都一定改变像素；受控输入负责验证实际滤波效果。
先在安装了 NumPy、tifffile 的测试 Python 环境生成 fixture，再运行专项：

```powershell
python lutools/tests/make_denoise_fixture.py build/windows-fixtures/denoise.dng
./RawLabWindows/tests/run-v08.ps1 -RawPath 'C:/samples/photo.ARW' -NativeArtifacts 'build/RawLab-Windows' -Only denoise
# fixture 位于其他位置时，显式传入 -DenoiseRaw 'C:/samples/denoise.dng'
```

直接调用测试程序时，可使用 `--denoise <repo> <RAW> <controlled-DNG>`；省略最后一个参数时，
使用 `<repo>/build/windows-fixtures/denoise.dng`，缺少文件会报错，不会跳过滤波断言。
生成的 DNG 属于忽略的测试产物，不提交，也不会被 `build-remote.py` 自动发送；远程专项前须
单独生成或传送到任务自己的构建目录。`build.ps1` 保持 ASCII，以免 Windows PowerShell 5.1
按系统 ANSI 编码读取时吞掉命令；`tests/BuildScriptChecks.ps1` 检查这一约束及测试构建命令的 AST。

完成 `build.ps1 -Test` 后，可单独运行以下可见窗口测量；它会打开测试窗口并自动缩放、平移，输出首次画面、原尺寸细节和合成回调间隔：

```powershell
dotnet ./RawLabWindows/tests/bin/Release/net8.0-windows/RawLabWindows.Tests.dll --interactions $PWD.Path 'C:/samples/photo.ARW'
```

历史版本验证通过 119 项 Windows 检查；Sony/DJI 共 38 组输出像素哈希与优化前一致。共享核心当时 11 项 CTest 通过；这些结果不替代[本轮跨平台验证](https://github.com/dancancer/RawLab/blob/a38ac6065f747cc43ddbee1c8df232c049b288d2/docs/archive/verification/verification-cross-platform-effects-gpu-denoise-2026-10-10.md)。

本机样片、GPU 像素差异和性能结果见 验证记录 (`docs/archive/verification/windows/verification.md` in git history `185f0fcc1`)。

### 恢复、入口及资源回归

`--editor-review <repo> <RAW> [part]` 省略 part 时运行所有编辑器场景；子场景名忽略大小写和首尾空格，
未知或显式空值直接失败，不创建样片或窗口。主测试程序也拒绝未知模式、错误参数数量及错误的 `--ui-only`。
下列独立检查同样先保护已有默认 journal/staging，并使用私有窗口配置：

```powershell
dotnet <TargetDir>/RawLabWindows.Tests.dll --entry-selection <repo> <RAW>
dotnet <TargetDir>/RawLabWindows.Tests.dll --resources <repo> <RAW>
```

`--resources` 在一次预热后执行三轮真实 RAW 的 CPU 编辑、原尺寸/适合窗口、重新打开及关闭，
记录每 100ms 的进程私有内存、工作集、托管内存、CPU 时间和空闲时的预览缓存。
它检查窗口可回收、原生 session 释放、已有缓存预算及 RAW 字节保持不变，不用任意 RSS 上限代替泄漏判断。
结果写入任务目录 `build/windows-resource-checks/`；这是短时单 VM 验证，不是长期压力或物理 GPU 验收。
编辑器回归另检查关闭请求后的缩略图队列停止、失败后的文件树恢复、无变化时不重显影，
以及 1000 次格式检查式拖拽悬停；实际 Drop 仍验证路径，不改写源文件。

`editor-review` 的 `close-pending` 子场景覆盖活动渲染与排队预览并存时的关闭顺序，
以及渲染先结束、批量最后结束且 journal 清理失败后的预览恢复。测试锁定私有 journal，
并与独立 CPU 显影像素核对，不依赖 pending resize 来掩盖排队请求。
`usage-lifecycle` 通过真实主窗口、About 和批量窗口验证启动、导入、外观切换、导出、
部分失败重试及等待发送完成后的退出；只使用私有 consent 和假 transport，不发送网络事件。
所有通过 `TestWindowState.Isolate` 创建的窗口同时替换 analytics，避免保留默认同意状态或 SDK transport。

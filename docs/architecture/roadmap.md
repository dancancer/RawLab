# RawLab 产品与技术演进路线图（`v0.20.0` 之后）

> **同步基线**：`origin/development`（已发布基线 **`v0.20.0`，build `44`**，见 [version.json](../../Shared/version.json)、[v0.20.0.md](../releases/v0.20/v0.20.0.md)、[baseline.md](baseline.md)）。
>
> **版本称呼**：计划中的版本不预先编号，用主题称呼。
>
> **动态追踪**：实时任务状态与逐 PR 验收证据统一维护在 GitHub Milestones / Issues（`#776`–`#786` 及后续新增里程碑 Issue）。
>
> **定位提醒**：未交付的路线图与候选条目记录已确认的规划意图，**不代表已实现或已通过真机/GPU 验收**；已发布能力边界以对应版本 Release Notes 与 [PRODUCT.md](../../PRODUCT.md) 为准。

---

## 1. 演进总览与里程碑状态

```mermaid
flowchart LR
    V172["v0.15.0 – v0.17.2 已发布<br/>GPU全驻留 · Mask Stack v1 · FrontEndV4<br/>DCP输入 · 广色域/16-bit TIFF · 快照 · 对焦点/XMP · AI降噪v2"]
    V184["v0.18.0 – v0.18.5 已发布<br/>Analog O1+A0–A6 & 负片扫描 · 暗房助手/IPC<br/>Capture Sharpening v2 · 200MP/显存规划 · 10-bit HIF"]
    V190["v0.19.0 – v0.19.2 已发布 · AI 蒙版<br/>选择主体(Vision+BiRefNet) · 选择物体(SAM 2.1)<br/>图像蒙版绘制/羽化 · Linux 测试版首发"]
    V200["v0.20.0 已发布 · 基础滑杆与大师配方 v6<br/>处理版本 5 + DNG 亮度校正 · 13 款配方保留基础调整<br/>场景自动调整 · 五端接通 · 已编辑的照片不变"]
    V210["下一个版本 开发中 · 编辑跟着照片走<br/>按内容认照片 · 编辑库自动备份 · Linux 调整 JSON<br/>自动调整按钮 · 胶片外观实时预览"]
    V2XX["后续版本<br/>场景/人像/深度蒙版 · 光照蒙版<br/>磨皮与肤色 · 液化 · 散景 · 去抖"]
    V100["旗舰收官<br/>导出流式 PLKSR 2x 超分 + HDR 齐平<br/>处理版本 6 候选算子 + 多相机定量校准"]
    V172 --> V184 --> V190 --> V200 --> V210 --> V2XX --> V100
    LNX["并行轨道 · Linux 桌面端<br/>测试版已随 v0.19.0 首次公开发布<br/>Qt 6.11 + EGL/Vulkan AI + AppImage"]
    ANA["并行轨道 · Analog<br/>O1/A0–A6 已并仓<br/>深度联动物理散景与扫描仪模拟评估"]
    PLG["并行轨道 · 插件与外部应用<br/>用户自己写插件 · 和其他软件互传照片<br/>RawLab Photos 作为第一个正式插件"]
    V184 -.-> LNX
    V184 -.-> ANA
    V190 -.-> ANA
    V210 -.-> PLG
```

| 里程碑 | 状态 | 追踪 Issue | 核心交付 / 规划摘要 |
| :--- | :--- | :--- | :--- |
| **`v0.15.0`–`v0.17.2`** | **已发布** | [#776](https://github.com/dancancer/RawLab/issues/776)–[#783](https://github.com/dancancer/RawLab/issues/783) | 全驻留 GPU + SQLite WAL + `RFB1` TLV；`Mask Stack v1` + `Spot Heal v1`；`FrontEndV4`（AAHD+VNG、捕获锐化、场景端 `OkLCh_LMSReg` 色域压缩）、DCP 输入配置、广色域 & `16-bit` TIFF、命名快照与样片对照、RAW 对焦点 Phase 1、XMP 只读导入 Phase 1、`rawlab-ai-denoise-v2` |
| **`v0.18.0`–`v0.18.5`** | **已发布** | [#784](https://github.com/dancancer/RawLab/issues/784) | RawLab Analog（`O1` + `A0`–`A6`、`20` 胶片全量程高光单调性守卫 `#1029` / `10` 相纸 / `22` 柔光 / 物理负片扫描 `edit-json-v26` 与 `8` 快捷模式）；Sigma 全系 X3F 扩展线性高光余量（`#1030`）；原生智能暗房助手 v1（BYOK + 本地 VLM、`B→S→H` 技能配置 `#1031`）与 `agent-ipc-v1` 窗口接管；专业示波器与 4 锚点曲线联动；导出隐私开关与 JPEG 质量/体积估算；`200 MP` 上限与分层 GPU 显存预算规划；8 层 DAG 与 `R-GOV-1` / `R-ROT` / `R-PERF` 门禁；`v0.18.1`–`v0.18.4` 交付 **Capture Sharpening v2**（`#1056`、`edit-json-v27`、常量显存 GPU 分条流式 `#1063`）、10-bit SDR HIF/HEIF 与渐进式 RAW 打开/相邻暖预取（`#1057`）及 AI 降噪/解码取消稳定性修复（`#1077`/`#1082`/`#1085`）；`v0.18.5` 修复大图胶片预览、蒙版拖动与 X3F Merrill 打开（`#1104`/`#1105`/`#1107`/`#1108`） |
| **`v0.19.0`–`v0.19.2`** | **已发布** | [#785](https://github.com/dancancer/RawLab/issues/785) | 五个平台的「选择主体」（苹果用系统 `Vision`，其余用 `BiRefNet_lite`；`#1083`/`#1094`/`#1106`/`#1114`/`#1122`）与「选择物体」（`SAM 2.1 small`；`#1119`/`#1123`/`#1127`–`#1129`/`#1142`）、可绘制、擦除和羽化的图像蒙版（`edit-json-v28`）、只传改动的 Agent 蒙版编辑（`#1131`/`#1136`）、多笔画快速涂抹（`#1130`），以及 Linux 测试版首次公开发布；`v0.19.1` 修复普通照片的白平衡、iPhone 导出大尺寸 RAW 和 Linux 保存外部修改（`#1164`）；`v0.19.2` 修复 Android 富士模拟色彩、Linux 配方文案/Nouveau 防崩溃与照片助手保存基准（`#1172`/`#1173`），并随附选择主体/选择物体的安装指南与脚本（`#1169`/`#1171`）。**移到后续版本**（版本号待定，[#1159](https://github.com/dancancer/RawLab/issues/1159)）：天空、背景、植物、建筑、人脸五官和深度蒙版 |
| **`v0.20.0`** | **已发布** | `#1154`/`#1161`/`#1163`/`#1175`–`#1177` | **基础滑杆贴近 Lightroom（处理版本 5，`#1175`）**：对比度、高光、阴影、去雾、自然饱和度、纹理、清晰度与普通图曝光/白平衡（`-100..100`）全部合入五端、CLI/MCP、预设、复制粘贴、局部蒙版与 `.xmp` 导入；新 RAW 默认轻度彩色降噪、DNG 自带亮度校正（`GainMap`）与面积平均缩图；处理版本 1–4 逐像素不变。**大师配方格式 6（`#1177`）**：套配方保留用户的曝光、色温、色调、高光与阴影，新增「从原片套用」，13 款配方按 v5 重调（停用 CineStill 800T，旧照片不变），普通图套配方可调白平衡并统一跨端存盘。**场景自动调整（`#1176`）**、**新 RAW 预览亮度对齐（`#1154`/`#1161`，`edit-json-v29`）** 与 **命令行 AI 降噪（`#1163`）** 一并发布（见 [v0.20.0 发布说明](../releases/v0.20/v0.20.0.md)）。人像功能不在本版 |
| **下一个版本** | 开发中 | [#1180](https://github.com/dancancer/RawLab/issues/1180)、[#1183](https://github.com/dancancer/RawLab/issues/1183)、[#67](https://github.com/dancancer/RawLab/issues/67) | **编辑跟着照片走**：macOS、Windows 和 Linux 改为按照片内容认编辑，照片移动、改名、复制或从备份恢复后，编辑和命名快照自动接回，旧编辑不再被覆盖；编辑库自动备份；Linux 补上调整 JSON 的导入与导出。**配套**：各平台的自动调整按钮、胶片外观实时预览（`#67`）和 Linux 的大师配方预览，另有六项小修，并为插件机制做准备；有余力时加上蒙版图层的复制与单独查看。天空、人脸检测与光照蒙版在本版只做试验，用来选定下一版主题。规则、任务与验收见第 3 节 |
| **后续版本** | 规划中 | [#1159](https://github.com/dancancer/RawLab/issues/1159)，其余待建 | 主题按下一个版本期间的试验结果选定。**场景、人像与深度蒙版**（`#1159`），以及一个蒙版供多个图层使用；**光照蒙版**（预研完成，两道关通过后再排，见第 3 节）；**人像暗房精修、末尾融合液化、语义暗房助手与场景线性光学救片**（原 `v0.20.0` 规划）：`Mask Stack` `Intersect` 紧致包围盒裁剪 + **三频段 `OkLab` 解耦保边磨皮算子**（降采样快速导向中频瑕疵场 + 全尺寸 `r <= 5 px` 毛孔微纹理保留 + 亮度引导 `(a, b)` 色斑匀肤）；**`< 48 B/layer` 白盒 `OkLCh` 局部点色彩与人脸中位数自适应通透肤色算子**（替代局部 3D LUT）及人像智能蒙版配方生成器；**融合进末尾 `photo_geometry` 的单次重采样人脸 2D UV 液化**（MediaPipe 3D 标准人脸 PnP 姿态合成 + 紧支撑 Wendland $\phi_{3,2}$ RBF + 每脸 `64×64` `FP32` SSBO + $\det(J) \ge 0.25$ 雅可比防折叠 + $2\times 2$ 极值钳位 Catmull-Rom）；语义分区 `B→S→H` 遥测与 VLM 暗房助手联动 + CLI/MCP 批处理；桌面硬件 GPU **双射 HDR 有理压缩 `NAFNet-TLC`（`MIT` / `RealBlur-R`）快门微抖动修复**（含散景保护与 Capture Sharpening 互斥联锁）；**Stage 5.5 无界场景线性 2.5 层抗溢色物理散景**（4 级焦平面锚定回退链 + 视差地平线阻尼去雾联动） |
| **旗舰收官** | 规划中 | [#786](https://github.com/dancancer/RawLab/issues/786) | **Stage 9 导出流式分块（+ 1:1 放大镜试看）** 硬件 GPU 专用判别式 AI `2×` 超分（FP16 安全纯卷积 `PLKSR` `MIT` / `SPAN` `Apache-2.0`，基于 `Lanczos3 2×` 仅预测高频残差保证 `ΔE = 0.00`，严禁 GAN 感知损失与扩散重绘）；HDR 管线齐平（目标色域映射 `#821` + `Mask Stack` + `v0.14` 色彩/光学算子 + 统一 HDR Clarity/Dehaze）；择优落地经 200% 对比胜出的处理版本 6 候选白盒算子（`2048 px` 代理流式 Fast LLF / 3D 双边网格、Haze-Lines 场景线性解耦去雾等）；多品牌相机同场景定量 `ΔE` 校准门禁 |
| **并行轨道 · Linux 桌面端** | 测试版已随 `v0.19.0` 首发 | — | `RawLabLinux/`（Qt 6.11.3 Quick + C++17，详见 [linux-desktop-plan.md](../design/linux-desktop-plan.md) 与 [RawLabLinux/README.md](../../RawLabLinux/README.md)）：核心与桌面功能、「选择主体」「选择背景」「选择物体」、自动调整、编辑跟着照片走与每日备份、调整 JSON 导入导出、AppImage 打包、第三方源码包与发布手册均已合入 `development`；后续结合 Linux 摄影社区痛点，按第 3 节推进免终端桌面集成、GPU 崩溃自救、Wayland/X11 显示色彩管理、多卡与 KDE/GNOME 真机验证以及日常功能齐平，达标后摘除测试版标签 |
| **并行轨道 · Analog** | O1/A0–A6 已并仓 | — | `lutools/src/analog/`（`GPL-3.0-only`）、[tools/film-data/](../../tools/film-data/README.md) 自行数字化、`Shared/AnalogAssets/` 洁净资产、A2 逐层空间光扩散、A3 负片扫描（`v26`）与 A4 颗粒物理锚点均已合入；后续与人像及光学阶段协同评估 Stage 5.5 深度联动场景线性 2.5 层弥散圆（CoC）物理散景，并按需评估扫描仪/扫描软件风格模拟 |
| **并行轨道 · 插件与外部应用** | 规划中，尚未开工 | [#1182](https://github.com/dancancer/RawLab/issues/1182) | 让用户和其他应用自己给 RawLab 添加主线以外的功能。插件是独立程序，用什么语言写都可以，不改画面处理。先支持菜单命令、导出后处理和从其他应用送照片进来，再支持外部图库；[RawLab Photos](https://github.com/dancancer/rawlab-photos) 的联动作为第一个正式插件，三个桌面端共用。准备工作随下一个版本完成，规则与分步见第 3 节 |

---

## 2. 已交付基线回顾（`v0.11` – `v0.20.0`）

以下早期路线图核心能力均已交付并合入 `development`（详见 [CHANGELOG.md](../../CHANGELOG.md) 与 `docs/releases/`）：

- **曲线、分级与色彩科学（`v0.11`–`v0.14`）**：四端四通道 Tone Curve v2、三区 Color Grading v2、Camera Calibration、Point Color、Selective Color、Classic B&W 8 通道混色器、Halation / Bloom / 非对称负片颗粒、Texture、明度 USM v2、去紫/绿边、原生 `B→S→H` 诊断 C ABI 与 `rawlab_mcp` 常驻 `--worker`。
- **全驻留 GPU 与存储底座（`v0.15.0`–`v0.15.1`）**：Metal / D3D11 / GLES 3.1 全驻留 SDR 与 HDR GPU 管线（[hdr_gpu.cpp](../../lutools/src/backends/gpu/common/hdr_gpu.cpp)）、Google Highway SIMD 分条滤波、`SQLite 3.54.1` WAL 统一存储（[edit_store_sqlite.cpp](../../lutools/src/domain/store/edit_store_sqlite.cpp)）与 `RFB1` 二进制 TLV 参数通道（[params_binary_tlv.h](../../lutools/src/domain/recipe/params_binary_tlv.h)）。
- **局部光影与画布交互（`v0.16.0`–`v0.16.1`）**：`Mask Stack v1`（6 类参数/手绘子组件 + 布尔合成 + 16 项局部算子 + 三端 GPU 多 Pass）、`Spot Heal / Clone v1`、23 款洁净室参数化 Kodak 风格 LUT（[docs/luts/README.md](../luts/README.md)）与 Classic X3F 高光肩部保护。
- **专业显影 v4、广色域交付与对照工作流（`v0.17.0`–`v0.17.2`）**：
  - `FrontEndV4`（AAHD + VNG 噪声自适应双去马赛克、捕获锐化 `raw_detail`、场景端 `OkLCh_LMSReg` 保色相色域压缩，见 [adr-2026-12-11-working-color-space.md](adr-2026-12-11-working-color-space.md)）；
  - **DCP 相机输入配置**（[camera-input-profile.md](../../lutools/docs/camera-input-profile.md)）；
  - **广色域导出**（`sRGB` / `Display P3` / `Adobe RGB` / `ProPhoto RGB`）与四端 **`16-bit` 无损压缩 TIFF**；
  - **命名快照**（`edits.db` `schema_version = 2`）与**只读参考样片分屏对照**；
  - **RAW 对焦点显示 Phase 1** 与 **Adobe `.xmp` 只读导入 Phase 1**；
  - **AI 降噪 v2**（`rawlab-ai-denoise-v2` 双模式硬件 GPU 推理）。
- **`v0.18.0`–`v0.18.5` 已发布主线（`O1` / `A0`–`A6` / `#784` / `#933` / `#1029`–`#1031` / `#1056` / `#1057` / `#1063`）**：
  - `lutools/src/analog/` 静态并入核心并清除历史授权校验（[test_analog_open_source.py](../../scripts/ci/test_analog_open_source.py)）；`tools/film-data/` 完成 23 份厂商手册数字化、`Shared/AnalogAssets/`（`film_pack_v4.rfilm` / `diffusion_catalog.roptics`）通过 [test_a6_license_audit.py](../../scripts/ci/test_a6_license_audit.py) 全量溯源与零商标审计；`A2` 逐层空间 GPU/CPU 光扩散、`A3` 物理负片扫描（`edit-json-v26` 与 `8` 快捷模式）、`A4` 颗粒锚点、20 款胶片全量程高光单调性守卫（`#1029`）、Sigma 全系 X3F 扩展线性高光余量（`#1030`）；
  - `#784` 原生智能暗房助手 v1 与 `B→S→H` 技能配置（`#1031`）、`agent-ipc-v1` 窗口接管、专业示波器、导出隐私开关、`200 MP` 分层显存预算规划与 8 层 DAG 治理门禁；
  - `v0.18.1`–`v0.18.4` 交付 **Capture Sharpening v2**（`#1056`、`edit-json-v27`、EXIF 光圈/像元间距 PSF 与径向角部增强、Highway SIMD + Metal/D3D11/GLES 3.1 常量显存分条流式 `#1063`）、10-bit SDR HIF/HEIF 解码、渐进式冷打开与相邻样片暖缓存 LRU 预取（`#1057`），以及 AI 降噪与 RAW 切图取消稳定性修复（`#1077`/`#1082`/`#1085`）。
- **`v0.19.0` 已发布**：
  - 五个平台的「选择主体」与「选择物体」、可绘制、擦除和羽化的图像蒙版（`edit-json-v28`），详见 [v0.19.0.md](../releases/v0.19/v0.19.0.md)；
  - `lutools` / CLI / MCP 自动曝光与白平衡（`auto_adjust`）与无头暗房后端；
  - `RawLabLinux/` 桌面端与 AppImage 打包（以测试版首次公开发布）。
- **`v0.19.1` 已发布**：只含修复。处理核心、处理版本 4 与编辑格式（`edit-json-v28`）和 `v0.19.0` 相同；调过白平衡的普通照片，画面和导出会因修复而改变。详见 [v0.19.1.md](../releases/v0.19/v0.19.1.md)。
- **`v0.19.2` 已发布**：只含修复，包括部分 Android 显卡上富士模拟的色彩、Linux 的配方文字与 Nouveau 驱动崩溃。详见 [v0.19.2.md](../releases/v0.19/v0.19.2.md)。
- **`v0.20.0` 已发布**：基础滑杆贴近 Lightroom（处理版本 5）、DNG 自带的亮度校正、大师配方格式 6、场景自动调整与命令行 AI 降噪；用旧处理版本修过的照片画面不变。规则见第 3 节，详见 [v0.20.0.md](../releases/v0.20/v0.20.0.md)。

---

## 3. 后续里程碑关键架构约束

- **算力与确定性三级管线边界**：
  1. **实时非破坏性主干（`< 16 ms` 滑块交互，多端 `<= 2 DN` 位一致）**：高频调色、清晰度、去雾、三频段 `OkLab` 局部磨皮与末尾融合 2D UV 液化重采样均收敛在 `lutools` C++17 核心（Metal / D3D11 / GLES 3.1 + Google Highway SIMD 回退），严格服从 `200 MP` 分层显存预算（`T0`/`T1`/`T2`、`16–32 MiB` 分条上限及移动端 `48/64 MiB` 单缓冲限制），零幻觉且无外部黑盒依赖。
  2. **按需触发的判别式 AI 辅助层（硬件加速专用，绝不静默回退 CPU 神经网络推理）**：语义/实例分割、人脸拓扑关键点、单目深度感知、快门微抖动修复与判别式超分复用 Core ML / DirectML / Linux Vulkan / 移动端硬件 GPU 后端，仅用于提取掩码/几何先验或恢复真实光学退化；扩展 [catalog.json](../../Shared/ai-models/catalog.json) 前强制通过**权重许可 + 硬件算子双重门禁**（优先准入 `MIT` / `Apache-2.0` / `BSD`，**严禁将 `CC-BY-NC-4.0`、`Places365`、Apple ML Research 或自定义受限协议权重打包进开源默认分发**，对上游数据集存在条款争议的按需下载包须在 [licensing.md](../reference/licensing.md) 透明披露；所有导出图须 100% 通过 Core ML `MLComputePlan`、DirectML `disable_cpu_ep_fallback=1` 或硬件 Vulkan/WebGPU 校验，排除无法无损改写为标准 GPU 算子的阻塞算子如复数 `rfft2`/`DFT`，对缺失原生 GPU 算子的 `DeformConv2d` 等仅在可如 [export.py](../../lutools/tools/subject_mask/export.py) 般降级为标准算子并通过硬件校验时方可准入）。
  3. **生成式扩散重绘严格挡在核心管线之外**：重度 RGBA 遮挡补全图层拆解（如 `RLD` / `OmniPSD`）与扩散生成式超分（如 `SUPIR` / `OSEDiff`）不进入 `lutools`；创意分层或生成重排版统一经 `rawlab_mcp` 与 `16-bit` 无损压缩 TIFF 交由外部 Agent / 外部管线衔接。
- **`v0.18.0` 原生智能暗房助手 v1（已发布，[#784](https://github.com/dancancer/RawLab/issues/784)）**：
  - **安全与隐私边界**：默认离线；云端 BYOK 密钥存 Keychain / DPAPI（日志脱敏），首次外发图像须显式知情同意；本地 VLM 结合 `B→S→H` 与 `sony2fuji_derive_agent_scopes` 遥测；四重护栏（Schema 钳位防 `NaN/Inf`、激进跃变二次确认、零落盘 `render_preview` 试看、单步原子 Undo + 自动基线快照）。
  - **协同协议**：区分后台批处理与 `window_takeover` 实时窗口接管，macOS / Windows 已发布，Linux UDS 接管已合入 `development`，协议契约与 JSON-RPC 2.0 接口见 [agent-ipc-v1.md](../design/agent-ipc-v1.md)。
- **`v0.17` 延后子项（按需排期）**：
  - **RAW 对焦点 Phase 2**：扩展多点合焦框、追焦框与人脸/眼控识别框解码，并为后续人像对焦与物理散景 4 级焦平面锚定链提供增强元数据输入。
  - **Adobe XMP Phase 2**：交付导出非调色标准元数据透传（`dc:*` / `xmpRights:*` / `photoshop:*`）与只读选片星级/色标（`xmp:Rating` / `xmp:Label`）读取；坚持不回写 `.xmp` sidecar。
  - **HDR 局部编辑与 HDR 目标色域映射（`#821`）**：在独立 HDR 契约版本中对齐目标色域映射与 `Mask Stack`。
- **AI 语义、五官与三维景深蒙版底座（`Mask Stack v2`，[#785](https://github.com/dancancer/RawLab/issues/785)，剩余部分见 [#1159](https://github.com/dancancer/RawLab/issues/1159)）**：`v0.19.0` 只交付图像蒙版、「选择主体」和「选择物体」；下列分包、`Oklab` 上采样、五官与深度内容移到后续版本，尚未实现。
  - **AI 运行时泛化、`catalog.json` v2 拆包与移动端/Linux 引导**：Android 选主体与选物体已落地 `GPL-3.0-only` 洁净的 **ONNX Runtime 1.31.1（`MIT`）+ Dawn WebGPU（`BSD-3-Clause`）** 硬件后端（`#1097`/`#1129`），Linux 桌面端已落地 Vulkan 硬件 GPU 专用后端（`#1074`/`#1095`），继续**明确禁用已废弃的 Android 15 `NNAPI` 与破坏 `GPL-3.0-only` 的闭源 `Google ML Kit`**；后续将 [catalog.json](../../Shared/ai-models/catalog.json) 升级为按能力与许可解耦的模块化分包（将 `Ansel` `GPL-3.0` + `NAFNet` `MIT` 与非商用 `DualDn` `CC BY-NC 4.0` 分离，解放开源合规分发），泛化 `CoreMLGraph` / `OnnxGraph` 支持多输入/多输出与非正方形张量，并在 Apple 端对掩码/深度/关键点先验放开 `MLComputeUnitsAll`（`GPU + ANE`），同步补齐 iOS `CoreMLGraph` 复用。
  - **交互式分割、OS 原生快路径与 `Oklab` 三通道内联上采样**：
    - macOS 14+ / iOS 18+ 已合入 **`0 MB` 原生 Apple `Vision`（`VNGenerateForegroundInstanceMaskRequest` / `VNGeneratePersonSegmentationRequest`）** 一键选主体快路径（`#1083`/`#1094`，受 GPLv3 System Libraries 例外保护）；
    - 非 Apple 端一键选主体已在 Android、Linux 与 Windows 合入 **`BiRefNet_lite`（`MIT`）** 引擎与 UI（`#1097`/`#1106`/`#1114`/`#1122`，由 [export.py](../../lutools/tools/subject_mask/export.py) 将 `DeformableConv2d` 重写为按行分批采样的纯标准 GPU 算子，上游 `DIS5K` 数据集条款事实记录于 [licensing.md](../reference/licensing.md)），后续按需评估训练集条款零歧义的前景/发丝替代方案 **`MODNet`（`Apache-2.0`）** 与 **`BEN2`（`MIT`）**（继续排除非商用 `RMBG-1.4/2.0`）；
    - 交互式点/框分割已在五个平台合入 **`SAM 2.1 small`（`Apache-2.0`）**（`#1119`，导出见 [export.py](../../lutools/tools/object_mask/export.py)，规避受限协议 `SAM 3`），每张照片只运行一次图像编码器，之后每次点击只运行蒙版解码器；
    - **零 `200 MP` 显存膨胀边缘精修**：摒弃在等亮度色差边界（如金发配绿叶、暗发配蓝影）失效的单通道亮度导向滤波；改为在 `1536–2048 px` 正向源图上用 **`Oklab` 三通道 $3\times 3$ 协方差彩色快速导向滤波** 求解紧凑线性系数场 `(a_L, a_a, a_b, b)`（`RGBA16F` 约 `16–24 MB`），在 `T0/T1/T2` 分条 `lmEvalComponentWeight` 中逐像素内联点乘全分辨率 `200 MP` `Oklab` 像素求值（零全尺寸掩码缓冲分配）。
  - **开源人脸感知底座（`478` 点）与双层检视观察模式**：
    - 集成轻量人脸检测 **`YuNet`（`MIT`）** 与 **`MediaPipe Face Landmarker` 完整 `478` 点拓扑（`Apache-2.0`，含 `468..477` 共 `10` 点虹膜/角膜缘关键点**，以静态 `NCHW` 纯卷积图导出至 `.mlmodelc` / `.onnx` 避免引入 TFLite 运行时，严禁非商用 `InsightFace` 与 `WFLW` 权重），精确切分面部皮肤凸包（扣除眼/眉/鼻孔/唇）、巩膜与虹膜分离区、嘴唇内外缘、牙齿开口区、双颊与下颌线；
    - 结合 [inspection_overlay.h](../../lutools/src/domain/geometry/inspection_overlay.h) 已有的 `SKETCH_LUMINANCE`（Mode 1）与 `SKIN_HUE_AMPLIFICATION`（Mode 4），保留 8-bit 点算子 C ABI 新增第 6 种**等高线曝光观察层（`SOLARIZE_TONE_CURVE` 点算子）**，并将**空间黑白高反差微纹理观察模式**实现在 **`f32` 浮点视口显示着色器（8-bit 量化之前）**，杜绝在量化后 `RGBA8` 缓冲上放大 `1/255` 步阶造成伪断层，导出自动忽略。
  - **单目 `16-bit` 深度感知（仿射视差“一图三用”底座）**：全平台基础包采用 **`Depth Anything V2 Small`（`Apache-2.0`，静态尺寸 `bilinear` 导出，严禁打包 `CC-BY-NC-4.0` 的 `Base / Large / Giant`）**；桌面高精度扩展包改用 **`Depth Anything 3`（`DA3MONO-LARGE` / `DA3METRIC-LARGE` / `DA3-BASE`，`Apache-2.0`）**（**明确排除权重受 *Apple ML Research Model License* 非商用限制的 `Apple Depth Pro`，以及 `CC-BY-NC` 的 `MoGe` / `UniDepthV2`**）。单次推理经 `Oklab` 三通道导向滤波边界对齐后缓存 `1536–2048 px` `R16_UNORM` 归一化仿射视差图 $\tilde{d} \in [0, 1]$，直接驱动全格式 `Mask Stack v2` **`Depth Range`** 蒙版，并为后续物理散景与地平线阻尼去雾复用。
  - **未裁切正向源图坐标锚定与无 AI 设备复现契约**：所有 AI 提示点/框、`478` 人脸关键点、压缩 `R8` 光栅掩码、`Oklab` 导向系数场与 `R16` 视差图统一锚定在**镜头校正后、裁切/旋转/透视前的未裁切正向源图 `[0, 1]²` 坐标系**（`edit-json.md#geometry-in-recipe-v2`），Edit JSON（`schema v28+`）与 `RFB1` TLV 直接保存成品光栅掩码（见 [edit-json.md](../../lutools/docs/edit-json.md) 的 `Raster Masks`）；可选的来源标记记录模型、类别和生成时的镜头校正设置等信息，不影响画面，提示坐标目前不保存。人脸关键点、导向系数场与视差图存入本地缓存。渲染阶段通过逆几何矩阵 $\mathcal{G}_{\text{geo}}^{-1}$ 采样——事后扩裁切、旋转或改透视均可 `120 fps` 零重推理且无缺边黑洞，无 AI 运行环境的设备亦可一致出图。
  - **一个蒙版供多个图层使用（规划中，随 [#1159](https://github.com/dancancer/RawLab/issues/1159) 立项）**：图层可以直接使用同一张照片里另一个图层的蒙版，也可以反过来用。主体只抠一次，提亮主体、压暗背景、锐化主体都用它，以后改一处，用到它的图层一起变。现在每个图层都要各抠一遍；Linux 能复制图层，但复制后互不相干。引用关系要存进编辑，需要升级编辑格式。被引用的图层删掉时怎么办、旧版本怎么读，立项时先定。
- **`v0.20.0` 基础滑杆贴近 Lightroom、DNG 亮度校正与大师配方格式 6（已发布）**：
  - **基础滑杆与普通图（`#1175`）**：对比度、阴影与高光、去雾、自然饱和度与纹理、清晰度，以及普通照片（JPEG/TIFF）的曝光与 `-100..100` 相对白平衡均已进入处理版本 5，并在五个平台、CLI/MCP、局部蒙版、预设、复制粘贴与 `.xmp` 导入中接通（Linux 测试版仍无自动曝光与 `.xmp` 导入）。新 RAW（X3F 除外）默认启用轻度彩色降噪，小尺寸导出改用面积平均缩图。默认 RAW 曲线与 HDR 滑杆不变。
  - **DNG 自带的亮度校正（`#1175`）**：很多无人机、手机和便携相机的 DNG 把镜头暗角与四角偏色的校正写在文件里（`OpcodeList2`/`OpcodeList3` 的 `GainMap`），版本 1–4 不读取它，四角因此偏暗、偏色。处理版本 5 在去马赛克之后、相机矩阵之前应用它，SDR、相机 HDR、预览与导出一致。文件里的校正损坏或不受支持时，整份不用。畸变校正会改变构图，另行立项。
  - **大师配方格式 6 与场景自动调整（`#1176`、`#1177`）**：13 款可选大师配方已按处理版本 5 重调并改为叠加保留用户五项基础滑杆（曝光、色温、色调、高光、阴影），新增「从原片套用」按钮；CineStill 800T 已从可选列表中停用（旧照片不变，胶片模拟里的 800T 胶片不受影响）；普通照片套配方时可调白平衡且各端存盘一致；命令行与管线自动调整已按处理版本 5 场景规则重校。
  - **已编辑的照片不变**：处理版本 1–4 与格式 2–5 配方记录的公式与像素不动，已存编辑不自动升级；没有编辑记录的新照片默认已切换至处理版本 5。只在处理版本 4 下可用的 RAW 功能（捕获锐化、DCP 相机配置等），在处理版本 5 下同样可用。
  - **版本规则**：处理版本 5 随 `v0.20.0` 发布后冻结，此后改变 SDR 画面的算法一律进入处理版本 6；HDR 滑杆使用自己的版本号。去雾先以贴近 Lightroom 为准，第 4 节的物理去雾只有对比明显更好时才进入处理版本 6。
  - **依据**：只用自己测得的数据与公开资料，不反编译 Adobe 程序，Lightroom 的导出结果不入库。
  - **收口**：四组滑杆与 DNG 亮度校正定稿后不再增加新内容，只完成上面列出的接通、对比检查和默认版本切换。此后新发现的问题，只修会丢失编辑、崩溃、打不开或导不出的，其余进入后续版本。
- **下一个版本：编辑跟着照片走（开发中，[#1180](https://github.com/dancancer/RawLab/issues/1180)）**：
  - **要解决的问题**：三个桌面端靠文件的位置、大小和修改时间认编辑（macOS 另比文件编号，Windows 另比创建时间和文件编号）。文件夹改名或搬到另一块硬盘后，照片会显示成没修过，也没有接回的入口；位置没变、只是修改时间变了（例如从备份恢复），下一次保存会覆盖旧编辑。iPhone 和 iPad 已按内容认照片；Android 按系统给出的文件地址认，本版不改。
  - **认照片的规则**（只在 `lutools` 实现一次，各客户端、命令行与 MCP 共用）：
    1. 位置、大小、修改时间都一致，直接使用，不多读文件。文件编号变了时用指纹核对一次：一组连拍删掉几张再重新编号，大小和时间可能完全相同。
    2. 不一致，或该位置没有编辑时，先在库里找大小相同的编辑，再读照片开头、中间、结尾各 `64 KiB`，连同文件大小算出 `BLAKE2b-128` 指纹（不超过 `256 KiB` 的文件读全部）。指纹相同就是同一张照片。算法与 [RawLab Photos](https://github.com/dancancer/rawlab-photos) 逐字节一致。
    3. 保存编辑时记下指纹，已有编辑在后台补算。补算前就挪走的照片，用文件名、大小、修改时间三项都一致来认。
    4. 位置没变但内容变了，保留旧编辑，并询问一次是否沿用。只用这一个兜底，不为各种改动分别处理。
  - **接回编辑**：把编辑和命名快照复制到新位置，原记录保留，因为软件分不清照片是挪走了还是硬盘没接上。库里有多份时以最后一次操作为准，重置也算一次操作，所以重置过的照片不会又变回旧编辑；照片挪走、改过、再挪回来，用的是最新的编辑。接回后两处各自独立。Linux 的星级、留用和颜色标签一起跟随。
  - **存储与兼容**：指纹存进 `edits.db` 的新表，`schema_version` 保持 `2`。`v0.20.0` 及更早版本遇到不认识的版本号，会把整个库当成损坏的移到一旁并重新建库；它们会忽略新表，所以退回旧版后编辑照常可用。旧格式的 `edits.json` 被其他程序改过时，只合并其中的编辑，不再清空库里其余的。
  - **自动备份**：有改动时每天备份一份，保留最近 10 份；库损坏时自动用最近一份恢复。目前只有 macOS 和 Windows 在更新软件时备份。
  - **任务**（按顺序进行，每项单独合入）：
    1. 核心库：指纹、查找、补算、保留旧编辑与 C 接口；
    2. macOS 接入，用真实编辑库的副本验证；
    3. Windows 与 Linux 接入；
    4. 三个桌面端的自动备份与损坏恢复；
    5. Linux 调整 JSON 的导入与导出，格式与 macOS、Windows 相同。
  - **验收**：三个桌面端都实际走一遍文件夹改名、搬到另一块硬盘、复制、从备份恢复、相机卡拷贝导致的修改时间偏移、硬盘未接上、同名但不同的照片、大小相同的未压缩 RAW，以及用 `v0.20.0` 打开新版写过的库，编辑与快照一条不丢。打开 1000 张照片的文件夹不比现在慢，需要读照片内容的部分放在后台。
- **下一个版本的配套功能与小修（开发中，[#1183](https://github.com/dancancer/RawLab/issues/1183)）**：
  - **自动调整按钮**：场景自动调整（`#1176`）目前只有命令行和 MCP 能用，客户端只有自动曝光（Linux 连自动曝光也没有）。增加 C 接口并接入各平台；结果写进普通滑杆，可以接着改，一步撤销。
  - **胶片外观实时预览（`#67`）**：外观列表用当前照片的小图显示每款效果，沿用大师配方预览的做法（[MasterRecipePreviewPlan.swift](../../Shared/RawLabKit/Models/MasterRecipePreviewPlan.swift)）；同时补上 Linux 缺的大师配方预览。
  - **小修**：
    - Android 处理器计算用上更多核心：`OpenCV` 在 Android 上默认只给 2 个线程，[parallel_pixels.h](../../lutools/src/base/parallel_pixels.h) 以它为上限；改为跟随核心库的线程预算（最多 8 个），并在实机上量耗时与发热；
    - 「选择背景」：把「选择主体」的结果反选，不用新模型（`#1159`）；
    - 助手调整降噪（已完成）：三个桌面端都能读写 `detail.denoise.{enabled,luma,chroma,coarse}`。此前 macOS 和 Windows 会忽略，Linux 会拒绝整次调用；
    - 已编辑的 JPEG/TIFF 换用处理版本 5：iPhone、iPad、Android 与 Windows 补上 macOS、Linux 已有的入口；
    - Android 大图的胶片模拟与光学柔光：单个缓冲上限为 `128 MiB` 的显卡，超过约 8.4 MP 会改用处理器；改为分条在显卡上运行；
    - 照片不在时关不掉窗口（[#1181](https://github.com/dancancer/RawLab/issues/1181)，外部用户反馈，代码中已找到原因，开工时先复现）：打开的照片被删除、移走或所在硬盘断开后，调整存不上，macOS 和 Windows 版就不让关窗口；改为说明原因，并允许不保存直接关闭。
  - **有余力时做：蒙版图层的复制与单独查看**。复制图层目前只有 Linux 有，macOS、Windows、iPhone、iPad 和 Android 补上，并可以在复制时反转，方便分别处理主体和背景；五个平台都增加「只看这一层」，临时关掉其他图层看效果，不写进编辑。两项都不改编辑格式。
  - **为插件机制做准备**（规则见本节末尾）：
    - macOS 安装包带上命令行程序，Windows 和 Linux 的安装包已经有；
    - 命令行说清楚该怎么做：直接给 JPEG 或 TIFF 时，目前只报「不是 RAW 文件」，改为提示使用 `--recipe`；普通照片的配方可以不写曝光；`--version` 显示 RawLab 的版本号。
  - **只做试验，不进正式版**：天空模型（`#1159`）、人脸检测，以及下文光照蒙版的两道关。先给维护者看真实照片的 200% 对比图，再定下一版主题。
  - **RawLab Photos 联动**：改用插件来做，见本节末尾。`feature/pinejay` 分支继续试用，不合入下一个版本。
  - **收口**：以上内容定稿后不再增加新功能。此后新发现的问题，只修会丢失编辑、崩溃、打不开或导不出的，其余进入后续版本。
- **光照蒙版（预研完成，尚未立项）**：
  - **做法**：拖动一个虚拟光源，由单张照片估计的表面朝向、深度与人像蒙版算出受光权重，再用普通局部调整提亮或压暗。预研选定微软 `DAViD`（`MIT`），一个模型同时输出三者；M3 Max 上转为 Core ML 后每次识别约 `0.10 s`，权重约 `690 MB`。非人物主体没有许可合适的模型（`MoGe-2` 权重为非商用）。
  - **两道关，安排在下一个版本期间验证，通过后才排期**：
    1. 再看 20–30 张真实人像，覆盖多人合影、全身、逆光、深肤色与儿童，由维护者看 200% 对比图确认；
    2. 在一台普通配置的 Mac 与一台 Windows 电脑上测出耗时与内存，并确认全部算子都在 GPU 上运行。
  - **第一版设想**：仅人像、仅 SDR、先上 Mac（Apple 芯片）、模型按需下载。手机先只显示结果，等有更小的模型再评估。
  - **存储规则（建议）**：把算好的受光权重存成现有的图像蒙版（`v28`），再与人像蒙版取 `Intersect`，没有模型的设备也显示同一画面，不新增蒙版类型。光源参数只供再次编辑；`v28` 没有存放它们的字段，存在哪里、是否升级编辑格式，立项时再定。
  - **实现位置**：光照公式、深度比例换算、投影与蒙版生成只在 `lutools` 实现一次。
  - **许可**：`DAViD` 的训练集 `SynthHuman` 为 `CDLA-Permissive-2.0`；官方未说明骨干网络的预训练数据，立项时须写入 [licensing.md](../reference/licensing.md)。
  - **与人像规划的关系**：若第一道关通过，下文的「自动立体光 Dodge & Burn」优先评估由光照蒙版实现。它不能替代五官分区，也不提供散景所需的背景深度。
- **后续版本：人像暗房精修、末尾融合液化、语义暗房助手与场景线性光学救片（原 `v0.20.0` 规划，版本号待定）**：
  - **`Mask Stack` `Intersect` 紧致包围盒裁剪 + 三频段 `OkLab` 解耦保边磨皮算子**：
    - 首先修复 `computeLayerTightBbox` 与 GPU 空间调度在含 `ColorRange` 交集时退化为全图计算的问题，使 `Face Region ∩ Skin Range` 仅在人脸 ROI 内执行空间 Pass；
    - 摒弃会撞穿 `128 px` ROI 留边与 `16 MiB` 分条预算的全分辨率单尺度导向滤波以及违背朗伯反射物理的线性光加性 `I_in - I_low`；采用 **三频段 `OkLab` 解耦架构**：在 `1024–1536 px` 降采样代理上用快速导向滤波提取并压制 **`4–48 px` 中频瑕疵/痘印场** 与 **亮度引导 `OkLab (a, b)` 色斑红斑匀肤场**（`0` 额外分条留边），同时在 `16 MiB` `T2` 全分辨率分条内以窄核（`r <= 5 px`, `halo <= 6` 行）100% 保留 **`1–3 px` `OkLab L` 毛孔微纹理** 与 **`>64 px` 3D 骨相立体光影**；支持按人脸框等效尺寸 `pio` 自适应缩放中频尺度（含小脸防糊保底）及 `120fps` 边缘画笔手动涂抹，多端 GPU 与 Highway SIMD 保持 `<= 2 DN` 一致。
  - **`< 48 B/layer` 白盒 `OkLCh` 局部点色彩与自适应通透肤色算子 + 人像智能蒙版配方生成器**：
    - **放弃在 `Mask Stack` 局部图层挂载 `65³` 3D LUT（`.cube`/`.rlook`）**（规避 Android GLES 3.1 `4` SSBO 与动态 `sampler3D` 索引上限、`70 MiB` 纹理膨胀、8 槽 `ParsedResourceCache` 抖动、无界高光截断及深肤色 MST 6–10 泛灰缺陷）；
    - 改为在 `LocalMaskAdjustments` 中内置轻量 **白盒 `OkLCh` 局部点色彩 + 人脸中位数 `(L_med, C_med, h_med)` 自适应通透肤色参数块（`<= 48 B/layer`，零 3D 纹理）**，实现跨全肤色（MST 1–10）、广色域与无界 HDR 安全的暗部泥黄清理、色度方差收敛与高光通透滚降；一键人像操作自动向 `Mask Stack` 注入可二次微调的白盒图层组（一键通透、红润/减黄/减红、基于关键点几何分区的自动立体光 Dodge & Burn、基于 `478` 点巩膜/虹膜分离的亮眼、美牙、唇彩/腮红与头发分割保边护发）。
  - **末尾融合单次重采样人脸液化引擎（`Liquify ∘ GeometryOptions`）**：
    - 依据 `lutools` 真实管线顺序（[photo_geometry.h](../../lutools/src/domain/geometry/photo_geometry.h) 位于 `SpotHeal`、`LocalMasks`、`Analog`、`Atmosphere` 之后的管线末端），**将 Face Liquify 2D UV 位移直接复合进末尾统一几何重采样（`runGeometryResident` / `applyGeometryROI` / `finishGeometry`）**，消除级联重采样锐度损失，且在 `60–120 fps` 拖动液化滑块时**零重建 `BasicTone` / `LocalMask` / `Clarity` 缓存**并让眼/唇/皮肤蒙版与污点修复随五官解剖结构自动锁定跟随；
    - 采用 MediaPipe `Apache-2.0` 3D 标准人脸 PnP 刚体姿态拟合 + 表面法线可见度衰减在 **3D 标准空间合成侧脸与歪头安全的目标位移**，在每张脸独立包围盒内求解 **紧支撑 Wendland $\phi_{3,2}$ ($C^2$) RBF**（带 $C^2$ 零边界窗与多人合照 Partition-of-Unity 融合，脸外严格 `0` 位移、绝不掰弯背景直线）；
    - 摒弃会造成 `8 px` 量化阶梯与合照眼部欠采样的全图 `128×128` `RG16F` 硬件纹理，改为上传 **每脸独立 `64 × 64` `FP32` SSBO 位移块（最多 16 脸 `<= 512 KB`）**，经缩放平方微步烘焙强制满足**雅可比防折叠守卫 $\det(J) \ge 0.25$**，多端以显式 `fp32` 软件插值 + **$2\times 2$ 极值钳位防振铃 Catmull-Rom** 达成 `<= 2 DN` 一致性，并以 4 步阻尼牛顿法为 `SessionReadSnapshot`（探针、蒙版画笔、污点修复、对焦点）提供 `< 0.002 px` 双向精确逆映射。
  - **语义感知暗房助手协同与 CLI / MCP 人像批处理**：
    - 将后续版本的人脸/天空蒙版接入 [agent_scopes.cpp](../../lutools/src/domain/recipe/agent_scopes.cpp)，在 `lutools` 内自动生成分区 `B→S→H` 遥测（消除未钉选探针时依赖全局 `orange_hsl >= 2%` 误判落日/木纹为肤色的缺陷），并在 [agent-policy-v1.json](../../Shared/specs/agent-policy-v1.json) 统一单源 `B→S→H` 技能配置；
    - 扩展 `v0.18.0` 桌面 VLM 暗房助手与 `agent-ipc-v1`，允许 VLM 直接调用确定性白盒人像配方宏与语义局部意图并按分区示波器零落盘校验；在 `sony2fuji` CLI 与 `rawlab_mcp` 暴露整夹动态人脸推理 → 生成 Edit JSON → 冻结批处理导出入口。
  - **桌面端双射 HDR 有理压缩快门微抖动修复（`NAFNet-TLC`）**：
    - **移除 `FFTformer`**（复数 `rfft2`/`DFT` 无法通过 Core ML `MLComputePlan` 与 DirectML 零 CPU 回退门禁）；标准化采用纯空间卷积 **`NAFNet-TLC`（`MIT`，以 Megvii ECCV 2022 局部池化 `TLC` 替换全局 `SCA` 消除分块棋盘缝，配 `64 px` 余弦羽化重叠）**；
    - **规避现有 `scene_rgb_adapter` 在 `L >= 1.0` 将权重归零的鬼影陷阱**，采用可逆有理色调映射 $T(L') = (L'/(L'+\tau))^\gamma$ 双向包裹在 **`RealBlur-R`（`CC BY 4.0` 真实线性抖动）** 与散景负样本上微调的权重，使 `+4~+5 EV` 点光源拖影在不溢出 FP16 的前提下真正收敛；叠加基于后续版本深度图与合焦平面的**合焦置信掩码** 100% 保护浅景深焦外散景光斑，并与 Capture Sharpening v2（`capture_sharpening` / 旧版 `raw_detail`）互斥联锁。
  - **Stage 5.5 无界场景线性 2.5 层抗溢色物理散景（Physical Lens Bokeh）**：
    - 严格置于 **Stage 5 降噪之后、Stage 6 `BasicToneV3` 高光压缩之前**的无界场景线性正向源图空间，保留 `> 1.0` 原始点光源动态范围以形成真实物理光斑；
    - 利用 `Depth Anything` 仿射视差差值 $|\tilde{d} - \tilde{d}_f|$ 代数消去未知偏移 $b$ 计算有符号 CoC，在复用 `RawLab Analog` 架构的 `<= 2048 px`（导出 `<= 3072 px`）金字塔上实现 **2.5 层抗遮挡 Scatter-as-Gather 合成（`Dr.Bokeh` / Jimenez 配方：`Far` 远景层 + 原生 `200 MP` 全分辨率合焦层 + 预乘 `Near` 半透明近景遮挡层）**，彻底消除单层 Gather 前景溢色与硬边剪纸感；
    - 建立 **4 级焦平面锚定回退链**（用户画布钉选 → `RAW Focus Point` 投影 + 先对焦后构图人脸清晰度校验 → 最清晰人脸/眼部关键点视差 → 梯度能量加权视差峰值），无缝覆盖光栅图、负片扫描、Sigma X3F、Pentax、旧 Nikon 与手动镜头；深度联动去雾采用**地平线视差下界平滑阻尼**（严禁直接代入无保护 $e^{-\beta/d}$）。
- **旗舰收官（[#786](https://github.com/dancancer/RawLab/issues/786)）**：
  - **Stage 9 导出流式分块（+ 可选 `1:1` 视口放大镜局部试看）硬件 GPU 判别式 AI `2×` 超分**：避免前置内联放大撞破 Metal / D3D11 `16,384 px` 硬件纹理上限与 `kMaxSourcePixels = 200,000,000` 校验；首选 FP16 安全纯卷积 **`PLKSR`（`ECCV 2024`，`MIT`，仅限 L1/Charbonnier PSNR 权重——严禁 GAN / VGG 感知损失）** 与轻量快速档 **`SPAN`（`Apache-2.0`）**（避开 `HAT` / `SwinIR` / `DAT` 的 FP16 注意力溢出），基于多端确定性 `Lanczos3 2×` 仅预测高频残差，严格保证平坦色块 `ΔE = 0.00` 与自然胶片颗粒保真；
  - **先放大，再加颗粒**：先加颗粒再放大，放大的是颗粒本身，质感会变差。普通颗粒与放大同在 Stage 9，按这个顺序排；`RawLab Analog` 的颗粒在 Stage 8 与胶片密度一起计算，不能直接挪到后面，立项时先定做法，并出 200% 对比图；
  - HDR 管线（[sony2fuji_hdr.h](../../lutools/include/sony2fuji/ffi/sony2fuji_hdr.h)、[hdr-color-contract.md](../../lutools/docs/hdr-color-contract.md)）对齐目标色域映射（`#821`），补齐 `Mask Stack`、统一 `0`-留边引导场 HDR Clarity/Dehaze 与择优 `v0.14` 色彩/光学算子；
  - 将第 4 节经 200% 对比胜出的核心白盒算子（`2048 px` 代理流式 Fast LLF / 3D 双边网格清晰度、Haze-Lines 场景线性解耦去雾等）择优纳入处理版本 6；
  - 完成多品牌相机同场景定量 `ΔE` 校准门禁验证。
- **并行轨道 · Linux 桌面端演进（从测试版走向正式版）**：结合 Linux 摄影师社区（如 PIXLS.US）反复提到的痛点——打包沙箱割裂、Wayland 色彩管理困惑、显卡驱动碎片、终端操作门槛与跨软件工作流——按以下四个方向收口，达标后摘除测试版标签：
  - **分发与免终端桌面集成**：长期保留 **AppImage 为官方主力分发格式**（避免 Flatpak 沙箱阻断跨软件协作与 `#1182` 外部插件，不引入 Snap）；应用内增加一键「添加到应用程序菜单 / 移除快捷方式」（基于 `$APPIMAGE` 自动写入 `.desktop` 与图标），消除普通用户手动跑 `sed` 等终端命令的门槛；在 [build-appimage.sh](../../RawLabLinux/Packaging/build-appimage.sh) 评估嵌入标准 AppImage 更新元数据，兼容 `Gear Lever`、`AM-GUI` 等社区管理工具；继续保持 Linux 包不含使用统计 SDK。
  - **显卡稳定性与排错兜底**：
    - 落地单点启动级 GPU 崩溃哨兵：在初始化离屏 EGL / DMA-BUF / Vulkan 前落盘轻标记，首帧完成后清除；若驱动层直接段错误崩溃，下次启动自动回退 CPU 兼容模式并在顶部给出提示与「重试 GPU」入口（遵循单点总兜底原则，不靠逐卡堆补丁）；
    - 补齐物理硬件验证矩阵：优先覆盖 **KDE Plasma 6（Wayland）** 与 **GNOME（Wayland / X11）**，在实体 **AMD（RADV）、Intel（ANV）、NVIDIA 闭源驱动** 与 **双显卡笔记本** 上完成签收，同步实测 Wayland 下的「选择物体」与分数缩放（`125%` / `150%`）；
    - 消除双显卡电脑必须手动在终端设置 `VK_LOADER_DRIVERS_SELECT` 才能启用 AI 的门槛：界面清楚列出检测到的显卡与不可用原因，并探索界面选卡或配套启动配置；
    - 菜单增加「帮助 → 复制系统诊断信息」（汇总发行版、桌面/窗口协议、GPU/驱动/Vulkan、glibc、渲染模式，不含照片路径），降低用户反馈与排错成本。
  - **Wayland 与 X11 显示色彩管理**：
    - 补齐 [LinuxColorMonitor.cpp](../../RawLabLinux/Viewport/LinuxColorMonitor.cpp) 缺口：Wayland 下经 Qt 6.11 接入 `wp-color-management-v1` 表面色彩空间声明，让广色域显示器在 KDE Plasma 6 / GNOME 50 下直接准确显示且不与合成器叠加二次校色；X11 下补齐 `colord` 查询、多屏 `_ICC_PROFILE` 与 `QWindow::screenChanged` 跨屏刷新；
    - 在 [DisplayColorPopup.qml](../../RawLabLinux/Qml/loupe/DisplayColorPopup.qml) 展示一句话状态说明，告知用户当前由谁负责显示器色彩转换（合成器托管 vs 应用内 ICC 转换），避免二次校色困惑。
  - **日常修图齐平与外部生态协作**：
    - 在已合入 `development` 的自动调整、编辑跟着照片走、每日备份、调整 JSON 与外观/配方预览之外，按日常高频程度优先补齐：**白平衡吸管（`W`）、统一设置窗口、命名快照与操作历史、`.cube`/`.xmp`/`.dcp` 导入、PNG/DNG 导出**，再推进示波器、暗房助手与 HDR；
    - 主程序继续不内置 CUPS/打印驱动；借助 `#1182` 第一版插件提供 Linux 开箱示例（如「发送到 GIMP 往返编辑」「导出后交给自定义打印/Hugin 脚本」），配合第 4 节自定义输出 ICC 导出候选打通 Linux 多工具链。
- **并行轨道 · Analog 后续演进（`A2`–`A4`）**：
  - **A2 逐层空间效果**：拆分为逐点曝光 → 逐层光扩散与光晕 → 两步显影抑制 → `65³` 印片表，多端 GPU 与 CPU 参照并存并复用 ROI 光晕留边。
  - **A3 负片扫描输出**与 **A4 颗粒物理标定**：补齐扫描光谱输出与 RMS/PGI 颗粒锚点标定；每次像素改动须出 200% 并排对比图逐款目视签字；并与人像及光学阶段协同评估 Stage 5.5 深度联动物理散景及未来扫描仪风格模拟。
- **并行轨道 · 插件与外部应用（规划中，尚未开工，[#1182](https://github.com/dancancer/RawLab/issues/1182)）**：
  - **目的**：主程序专心做修图；上传、打印、改名、和其他软件互传照片这类功能，由用户和其他应用写插件来做。已有外部用户写了从 Photoshop 送图到 RawLab 的脚本，但因为没有正式入口，只能自己编译命令行程序，再让系统用 RawLab 打开文件。
  - **怎么运行**：插件是独立程序，用什么语言写都可以，不加载进 RawLab。每个插件一个文件夹，放程序和一份说明文件，写明名称、版本、接入口和各系统要运行的程序。RawLab 用到时启动它；需要同步的插件，在连接期间一直运行。双方通过标准输入输出收发 JSON，消息格式沿用 [agent-ipc-v1](../design/agent-ipc-v1.md)，照片等大文件只传路径，不开网络端口。darktable 用内嵌的 Lua 脚本做同类功能，这里不采用：三个桌面端的界面用了三种语言，内嵌脚本要各接一遍；独立程序出错也不会带倒 RawLab。
  - **接入口**：
    1. 菜单命令：对选中的照片运行，例如送进 Photoshop，再把结果带回来；
    2. 导出后：把刚导出的文件交给插件，例如上传、打印或改名；
    3. 从外部打开：其他应用用 `rawlab://` 链接或命令行送照片进来。链接可以写明由哪个插件处理，命令行可以指定外观；
    4. 照片来源：插件提供相册、缩略图和原图，RawLab 用自己的界面显示；
    5. 编辑同步：编辑保存后通知插件，并由 RawLab 导出成品图交给它；插件也能把别处的编辑送进来。
  - **规则**：
    - 插件不能改画面处理，同一份编辑在各平台的结果才能一致。需要处理像素的插件，处理导出的 `16-bit` TIFF，结果作为新照片带回。
    - 插件改编辑时沿用智能助手的规则：先存快照，一次操作算一步撤销，并记下是哪个插件改的。同步来的编辑例外：没有冲突就直接换上，有冲突时先把被替换的那份存成快照。
    - 照片来源里的照片，以来源给的编辑为准，不按内容自动接回本机的编辑。
    - 插件默认关闭，由用户逐个启用。它和普通程序一样能读写用户的文件，RawLab 限制不了，启用时要说清楚。
    - 网页也能发出 `rawlab://` 链接，所以链接只能打开照片，不能改编辑或写文件。
    - 接口带版本号，同一版本内只增加、不改动。
    - 手机端不做，系统不允许应用这样启动外部程序。不做插件商店，也不自动下载或更新插件。
  - **RawLab Photos**：作为第一个正式插件，由 RawLab Photos 项目维护。`feature/pinejay` 分支已有约 1.5 万行代码，目前只能用在 macOS。连接、下载、同步和上传搬进插件，三个桌面端共用；照片列表、多选等界面留在 RawLab。分支不再整体合入。
  - **分步**：
    1. 准备工作，随下一个版本完成；
    2. 第一版：前三个接入口、启用页面、开发说明和两个示例插件，用「从 Photoshop 送图，修完送回」来验收；
    3. 第二版：照片来源和编辑同步，先在 macOS 接上 RawLab Photos，再接 Windows 和 Linux。另写一个接 [Immich](https://github.com/immich-app/immich)（开源的自建图库）的示例插件，只做照片来源，用来检验接口不是只适合 RawLab Photos；Immich 的公开接口已有相册、缩略图和原图。
  - **验收**：只看开发说明、不改 RawLab 代码，就能写出可用的插件；接口在三个桌面端一致；插件卡住、出错或被删掉，都不影响打开、编辑和导出。

---

## 4. 候选能力与画质算法评估队列

本节记录候选演进项，不代表已批准排期。**凡涉及画质或像素结果的算法候选，均须遵循「先对比、再决策」原则：先以独立原型或测试选项在代表性样张上完成 200% 并排对比与数值初筛，确认明显更优后再立项新处理版本与多端 GPU 实现。**

| 候选项 | 关联阶段 | 规模 | 准则与状态 |
| :--- | :--- | :--- | :--- |
| 导出隐私选项（GPS 开关 + 默认剥离机身/镜头序列号） | 已合入 `v0.18.0` | 小 | 四端统一导出字段与预设，覆盖全部导出格式（含 Android `0xA435`） |
| 专业示波器与取色联动（波形图、RGB 分量图、矢量示波器） | 已合入 `v0.18.0` | 中 | 像素统计收敛在 `lutools` 后台线程，macOS/Windows 已交付 4 锚点曲线联动 |
| Capture Sharpening v2（EXIF 衍射 PSF、径向角部增强、X-Trans、Highway SIMD 与多端常量显存分条流式） | 已合入 `v0.18.2`–`v0.18.3`（`#1056`/`#1063`） | 中 | 已交付 [capture_sharpening_psf.h](../../lutools/src/codecs/raw/capture_sharpening_psf.h) 与 [capture_sharpening.cpp](../../lutools/src/codecs/raw/capture_sharpening.cpp) 全量 v2 能力（`edit-json-v27`）；后续按需评估 **Sigma X3F Quattro / Linear DNG** 等特殊传感器的扩展适配（仍不引入会破坏 CPU 解码缓存确定性的神经深度反馈） |
| 代理流式 Fast LLF / 3D 双边网格无光晕清晰度评估（SDR 处理版本 6 + HDR 统一） | 处理版本 6 候选 / HDR 旗舰收官 | 中到大 | **禁止全分辨率 LLF 金字塔**（`3–19 GiB` 显存与 `halo >= 126` 必触发 `PhotoBands` `16–32 MiB` 报错）；`Texture` 维持全尺寸窄核（`halo <= 12`）。评估在 `2048 px` 对数/`OkLab L` 代理上跑流式 Fast LLF（`~38 MiB` 恒定内存）或 `12 MiB` 3D 双边网格 + `(slope, intercept)` `0`-留边全尺寸引导上采样，同步替换 [photo_atmosphere.cpp](../../lutools/src/domain/effects/photo_atmosphere.cpp) 单尺度清晰度与 [hdr_detail.cpp](../../lutools/src/pipeline/hdr/hdr_detail.cpp) 稀疏 9 点 HDR 清晰度并做 200% 对比 |
| Haze-Lines 场景线性明度/色度解耦物理去雾评估（SDR 处理版本 6 + HDR 统一） | 处理版本 6 候选 / 旗舰收官 | 中 | 放弃黑盒神经网络去雾，且**禁止将无保护负值线性逆运算直接送入 [photo_gamut.h](../../lutools/src/domain/color/photo_gamut.h) `OkLCh_LMSReg`**（会导致暗部死黑与 100% 霓虹色边）。评估在代理图采用去高光四叉树大气光 + **Non-Local Haze-Lines** + 逐像素正值透射率下界 $t_{\text{eff}}$ + `OkLab` 明度/色度解耦增益（$t^{-\gamma}, \gamma \in [0.45, 0.65]$）+ `LumaNoiseFit` SNR 与地平线视差阻尼，同步替换 [hdr_detail.cpp](../../lutools/src/pipeline/hdr/hdr_detail.cpp) 全局标量减雾 |
| `Spot Heal v2` 纯 C++17 多尺度确定性金字塔合成 + 多频段拉普拉斯/泊松融合评估 | `Spot Heal` 优先升级 | 中 | 针对现行 [photo_spot_heal.cpp](../../lutools/src/domain/effects/photo_spot_heal.cpp) 单刚性位移与 8 点均值混合的局限，优先评估 **2005 年前专利已过期的确定性由粗到细金字塔块搜索（Wexler 2004 / Criminisi 2004）+ 多频段拉普拉斯/泊松梯度融合**（**明确规避有效期至 2030-08 的 Adobe 随机化 PatchMatch 专利 `US8,861,869 B2`**），多端确定性、零外部权重且完整保留 16-bit 线性动态范围与真实传感器颗粒 |
| 桌面端可选大面积去杂物局部静态烘焙评估（纯空间合规权重门槛） | `Spot Heal` 远期可选扩展 | 中 | **红牌预警**：原候选 `LaMa`（`big-lama`）同时存在 **MIT `Places365` 非商用权重污染**与 **`FFC` `rfft2`/`DFT` 在 Core ML / DirectML 硬失败**两大阻塞；仅当后续出现纯空间卷积（过 `verifyGPUPlacement` + `disable_cpu_ep_fallback=1`）、商用洁净训练集且配套传感器噪点重注入的候选时，方可作为桌面局部包围盒静态烘焙扩展立项 |
| 超广角/鱼眼等距柱状投影（ERP）零样本度量深度评估（如 `DAC`） | 深度蒙版之后 | 中 | 针对超广角与鱼眼镜头在常规透视单目深度模型下的边缘空间畸变，按需评估视场角（FoV）自适应深度修正 |
| LMMSE 去马赛克评估 | 画质算法评估 | 中 | 基于 Zhang & Wu (2005) 与现行 v4 `AAHD+VNG` 做 200% 对比原型 |
| 富士 X-Trans 去马赛克评估 | 画质算法评估，优先 | 中到大 | 处理版本 4、5 的新去马赛克只覆盖 Bayer，富士 X-Trans 仍用 LibRaw 自带的 Markesteijn 三遍插值。2026 年 11 月公开的 [Mimizan](https://github.com/Draganito/mimizan) 按 `6×6` 周期，用最小二乘同时解出亮度和色差；作者自测的 CPSNR 为 `39.8 dB`，Markesteijn 三遍为 `34.2 dB`（24 张合成采样图，不是真实富士照片）。它的源码是 `GPL-3.0-or-later`，没有 RawLab 官方安装包需要的链接许可，不能直接移植，只能按公开的信号处理理论自行实现。先用树叶、砖墙、织物等真实 RAF 出 200% 对比图；耗时也要过关，作者的实现处理 2600 万像素约需 45 秒 |
| AI 降噪按明暗调节力度评估 | 画质算法评估 | 小 | 现在整张照片用同一个力度。评估暗部多降、亮部少降，保住亮部细节：不重跑模型，只改原图与降噪结果的混合这一步。用高 ISO 真实照片出 200% 对比图，明显更好再立项；已有编辑的画面不变 |
| 高光重建：局部截断高斯估计评估 | 画质算法评估 | 中到大 | 优先候选（Zhang & Brainard, 2004），开工前复核专利状态并做 200% 对比 |
| 保色相统一显示变换评估 | 旗舰收官 | 大 | 评估以亮度映射原型替代分通道显示曲线及 SDR/HDR 统一变换的可行性 |
| 光照蒙版（虚拟光源 + `DAViD` 人像法线/深度/蒙版） | 蒙版后续 | Mac 首版中，全平台大 | 预研完成、尚未立项；第 3 节的两道关通过后再排期 |
| 局部调整算子补齐（白盒 `OkLCh` 局部点色彩/肤色流形与三频段 `OkLab` 磨皮） | `Mask Stack` 后续 | 每项中等 | 不引入节点式调色图与局部 3D LUT；按需补齐并严格守卫 GLES 3.1 `4` SSBO 与 D3D11 着色器体积上限 |
| 编辑历史存盘 | 不限版本 | 中 | 若立项则采用有限长度线性历史写入 `edits.db`，不做复杂版本树 |
| 照片旁边的编辑文件（默认关闭的选项） | 下一个版本之后 | 中 | 换电脑时编辑能随照片带走。使用 RawLab 自己的格式，照片文件夹只读时不影响编辑；立项前先定好库和文件都改过时以哪份为准。仍不默认写 `.xmp` sidecar |
| 导出转换至自定义输出 ICC（纸张/打印与特定设备交付） | 下一个版本之后 | 小到中 | 复用 Linux 软打样已有的自定义 `.icc` 加载能力，支持在导出 `16-bit` TIFF/JPEG 时按指定输出配置文件转换并嵌入，配合 `#1182` 导出后插件服务打印工作流，主程序仍不内置打印驱动 |
| 翻拍黑白负片转正 | 下一个版本有余力时，否则后续版本 | 中 | 把翻拍的真实底片转成正片，与现有的负片扫描效果（模拟底片外观）不是一回事。先出 200% 对比图，确认后再立项 |
| Analog 肤色误差测试 | 并行轨道 · Analog | 小到中 | [spectral_prior.py](../../tools/film-data/film_data/spectral_prior.py) 由颜色推算反射光谱，还没有用实测肤色检验过。在 `tools/film-data/` 里离线算出肤色和标准色卡在各感光层的曝光误差。肤色用 ISSA 皮肤光谱（`CC BY 4.0`，需署名，见 [许可审计](film-simulation-data-survey-2026-12-16.md)），只用来检验，不参与拟合；不使用 Athanor 的成品表（`CC BY-SA 4.0`）。误差大才改，改动画面前出 200% 对比图 |
| 鸿蒙（HarmonyOS）版（[#66](https://github.com/dancancer/RawLab/issues/66)） | 未排期 | 大 | 已记录用户需求；立项前先评估核心库移植、显卡接口与界面的工作量 |
| 常见负片扫描设备与扫描软件风格模拟评估（先出 200% 对比原型再决策） | 未来独立项目 | 中到中大 | 200% 并排对比原型先行；预设保持无商标描述性命名 |

---

## 5. 治理与不变量护栏

- 遵循 [AGENTS.md](../../AGENTS.md)、[color-contract.md](../../lutools/docs/color-contract.md) 与 [integration-workflow.md](../process/integration-workflow.md)。
- 触及 [high_risk_paths.py](../../scripts/ci/high_risk_paths.py) 路径的 PR 受 `R-GOV-1`（`test_contract_monotonicity.py`）保护，强制要求绑定当前 head/base SHA 的独立 / carbon 复核。
- **洁净室、开源 AI 权重、硬件算子与专利合规门禁**：所有新增端侧 AI 模型（分割、人脸关键点、单目深度、去模糊、超分）进入 [catalog.json](../../Shared/ai-models/catalog.json) 前须完成**代码 + 权重 + 训练集许可证审计**（严禁 `CC-BY-NC`、`Places365`、Apple ML Research 或自定义受限协议权重混入开源默认分发；对上游训练集存在条款争议的按需下载包须在 [licensing.md](../reference/licensing.md) 透明记录；严禁 Android 链入违反 `GPL-3.0-only` 的闭源 `Google ML Kit`）、**硬件纯 GPU/ANE 算子验证**（排除触发 Core ML / DirectML / Vulkan CPU 回退报错的复数 `rfft2`/`DFT`，缺失原生 GPU 算子的 `DeformConv2d` 等仅可在导出期无损重写为纯标准 GPU 算子并通过硬件验证后准入）及**第三方活跃专利排查**（如规避至 2030 年有效的随机化 PatchMatch 专利 `US8,861,869 B2`）；所有内置人像外观/配方与胶片资产均须洁净室自研，严禁提取第三方商业插件内嵌私有 LUT 或网格二进制数据。
- 所有发版遵循 [release-packaging-guide.md](../process/release-packaging-guide.md) 并完成真包本地启动冒烟。
- **产品与架构明确不做**：不做光栅像素图层栈盖印合成、自由涂抹式任意像素液化画笔、证件照换底与 N-up 相纸拼版导出；不做生成式扩散重绘（AI 扩图/换天、遮挡脑补式 RGBA 多图层分解如 `RLD`/`OmniPSD`、扩散或 GAN 幻觉超分如 `SUPIR`/`OSEDiff`/`Real-ESRGAN`——此类重度创意工作流统一经 `rawlab_mcp` + `16-bit` 无损 TIFF 交由外部工具链衔接）；不做黑盒神经网络去雾或神经网络替代去马赛克；不做 Adobe `crs:*` 双向实时同步或默认写 `.xmp` sidecar；保留跨平台多 GPU 后端与非 AI 算子的 CPU 兜底，不引入节点式调色图、局部 `3D LUT` 图层或通用云图库。

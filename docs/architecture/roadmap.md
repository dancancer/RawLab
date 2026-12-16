# RawLab 产品与技术演进路线图（`v0.15.0` → `v1.0.0`）

> **同步基线**：`origin/development` @ `0b9b0559c`（**`v0.15.0`，build `28`**，见 [version.json](../../Shared/version.json)、[v0.15.0.md](../releases/v0.15/v0.15.0.md)、[baseline.md](baseline.md)）。  
> **动态追踪**：实时任务状态与逐 PR 验收证据统一维护在 GitHub Milestones / Issues（`#776`–`#786`）；历史 `v0.15` 之前旧版路线图可通过 `git show 079a60a7b:docs/architecture/roadmap.md` 查阅。  
> **定位提醒**：路线图条目记录已确认的规划意图，**不代表已实现或已通过真机/GPU 验收**；已发布能力边界以对应版本 Release Notes 与 [PRODUCT.md](../../PRODUCT.md) 为准。

---

## 1. 已确认的演进决策（2026-12-06）

1. **先做局部蒙版**：`v0.16.0` 直接主攻 **`Mask Stack v1` 非破坏性局部蒙版与轻量污点修复 v1**；随后 `v0.17.0` 交付广色域 / `16-bit` TIFF 与快照/样片对照；`v0.18.0` 交付原生智能暗房助手（上线即一步联动全局滑块、参数化局部蒙版与快照保护，避免二次重构协议）。
2. **原生智能暗房助手桌面先行**：`v0.18.0` 由 **macOS + Windows 桌面端**首发，同步将编排协议、Schema 与四重安全护栏沉淀在共享层，移动端后续按需接入。
3. **`v0.15.1` 单独发版**：Windows GPU 适配器加固与 `v0.14.0` 遗留已知问题独立走维护版发布，不与 `v0.16.0` 混包；在途 PR `#767`（`feature/rawlab-analog`）继续占用 **SDR Edit JSON schema `v21`**，`v0.16.0` 新特性从 **`v22`** 起步。
4. **Android 同期开放 `16-bit TIFF`**：`v0.17.0` 广色域导出与 `16-bit` 无损压缩 TIFF 在 macOS / Windows / iOS / Android **四端同期开放**（Android 侧采用分条流式写盘与显式原生内存上限预检）。
5. **RAW 对焦点显示纳入 `v0.17.0`（2026-12-07 增补）**：作为与 `v0.16.0` 正交的只读画布检视能力分阶段交付——首版基于 `lutools` 内置 **LibRaw 0.22.2** 支持主流品牌单点坐标与基础 `AFInfo` 解析，后续扩展多点合焦框与人脸/眼控框。
6. **Adobe XMP 只读兼容分阶段纳入 `v0.17.0`（2026-12-14 增补）**：采用「显式、只读导入、转化即脱离 XMP」原则，坚持 `edits.db` / `presets.db` 作为运行时唯一真源、不默认创建 sidecar 且不承诺与 Lightroom 像素级等价——Phase 1 交付 `.xmp` 预设与 Enhanced Profile 单向导入；Phase 2 随交付与选片能力补齐导出标准元数据透传与 `xmp:Rating` / `xmp:Label` 只读读取。

---

## 2. 演进总览与 GitHub 追踪索引

```mermaid
flowchart LR
    V150["v0.15.0 已发布\n全驻留 GPU + SQLite WAL\n+ v0.14 色彩光学 + HDR GPU"]
    V151["v0.15.1 维护版\nWindows GPU 加固\n+ 遗留缺陷清零"]
    V160["v0.16.0 局部光影\nMask Stack v1\n+ 污点修复 v1"]
    V170["v0.17.0 交付与对照\n广色域 / 16-bit TIFF\n+ 快照 / 对焦点 / XMP 只读导入"]
    V180["v0.18.0 智能暗房\nAgent Mode v1\n(Mac / Win 先行)"]
    V190["v0.19.0 AI 蒙版\n语义与人像五官\n+ 三维景深蒙版"]
    V100["v1.0.0 旗舰收官\nAI 2x 超分 + HDR 齐平\n+ 多相机定量校准"]
    V150 --> V151 --> V160 --> V170 --> V180 --> V190 --> V100
    ANA["并行轨道 · Analog\n开源并入 + 胶片数据重建\n+ 逐层光谱引擎"]
    V170 -.-> ANA
```

| 里程碑 | 阶段主题 | 追踪 Issue | 核心交付摘要 |
| :--- | :--- | :--- | :--- |
| **`v0.15.1`** | 独立维护与 GPU 加固 | [#776](https://github.com/dancancer/RawLab/issues/776) | Windows DXGI/D3D11 适配器策略加固（关联 `#147`）、`v0.14.0` 遗留已知问题（[v0.14.0.md](../releases/v0.14/v0.14.0.md)）、`#768` 评估 |
| **`v0.16.0`** | 局部二次布光与污点修复 | Epic [#781](https://github.com/dancancer/RawLab/issues/781)（W0 [#777](https://github.com/dancancer/RawLab/issues/777) · W1A [#778](https://github.com/dancancer/RawLab/issues/778) · W1B [#779](https://github.com/dancancer/RawLab/issues/779) · W2 [#780](https://github.com/dancancer/RawLab/issues/780)） | `Mask Stack v1`（线性/径向/边缘画笔 + 亮度/颜色/低饱和保护 + 布尔组合 + 三端 GPU 多 Pass）+ `Spot Heal / Clone v1` |
| **`v0.17.0`** | 专业交付与对照工作流 | [#782](https://github.com/dancancer/RawLab/issues/782) · [#783](https://github.com/dancancer/RawLab/issues/783)（对焦点 / XMP 待建 Issue） | 广色域导出与 `16-bit` 无损压缩 TIFF（**四端同期含 Android**）+ SQLite 命名快照与同屏样片对照 + **RAW 对焦点显示**（首版主流品牌单点/`AFInfo`，后续补多点与人脸眼控框）+ **Adobe XMP 只读兼容**（Phase 1 `.xmp` 预设/Profile 单向导入，Phase 2 导出元数据透传与选片标记只读） *(与 `v0.16.0` 正交，可并行)* |
| **`v0.18.0`** | 原生智能暗房助手 v1 | [#784](https://github.com/dancancer/RawLab/issues/784) | macOS / Windows 桌面端先行，BYOK 云端 + 本地离线 VLM，首版联动全局 + `Mask Stack v1` 渐变/范围蒙版与单步 Undo |
| **`v0.19.0`** | 端侧 AI 语义与景深蒙版 | [#785](https://github.com/dancancer/RawLab/issues/785) | 硬件加速专用 `Mask Stack v2`（5 类通用语义 + 6 类人像五官）+ 多摄原生/单目 `16-bit` 深度蒙版 + `catalog.json` v2 |
| **`v1.0.0`** | 全平台旗舰收官 | [#786](https://github.com/dancancer/RawLab/issues/786) | AI 2× 分块超分（硬件 GPU 专用）+ HDR 算子齐平 + 多品牌相机同场景定量 `ΔE` 校准门禁 |
| **并行轨道** | Analog 开源并入与胶片光谱引擎 | 待建 Issue | Analog 引擎并入主仓、按 `GPL-3.0-only` 开源；用来源可查、许可证清晰的数据重新生成胶片、相纸、柔光资源，资源和数据工具随仓库公开；引擎从整片 3D LUT 逐步升级为逐层光谱模型（O1、A0–A6，见第 5 节和 [调研报告](film-simulation-data-survey-2026-12-16.md)） *(与版本里程碑正交，可并行)* |

---

## 3. 已交付基线回顾（`v0.11` – `v0.15.0`）

以下早期路线图核心能力均已交付并合入 `development`（详见 [CHANGELOG.md](../../CHANGELOG.md)）：

- **曲线与分级（`v0.11`–`v0.13`）**：四端四通道（RGB / R / G / B）Tone Curve v2、自由端点 `X/Y`、Luminosity 仅明度模式、4 分区参数曲线与画布靶向拖拽；三区 Color Grading v2（独立明亮度、全局轮、混合、平衡）。
- **白平衡、降噪与定量检视（`v0.12`–`v0.13`）**：画布白平衡吸管（含死白保护）、SDR 光栅相对白平衡、桌面 DualDn `0–100%` 连续线性残差混合、实时 `RGB + HSB` 采样（4 几何锚点 + 直方图游标）与 5 种无损诊断视图。
- **交付与 Agent 遥测底座（`v0.12`–`v0.15`）**：JPEG `sRGB IEC61966-2.1` `APP2 ICC_PROFILE`、8-bit 确定性抖动、缩放后输出锐化、四端 `16-bit` 无损 PNG 导出（`libspng` 加速）；原生 `B→S→H` 诊断 C ABI、CLI `--analyze` / `--sample`、`rawlab_mcp` 与 `--worker` 常驻进程、桌面热重载。
- **色彩科学、胶片光学与空间细节（`v0.14.0`）**：Camera Calibration、Point Color（8 swatch + `variance` 收敛）、Selective Color（9 CMYK 组）、Classic B&W 8 通道混色器、Halation、Bloom、非对称负片颗粒（135/120）、Texture、明度 USM v2（四端边缘蒙版预览）、去紫/绿边与桌面端 AI 降噪模型按需下载。
- **性能与存储重构（`v0.15.0`）**：Metal（含嵌入式预编译 `.metallib`）/ D3D11 / GLES 3.1 全驻留 SDR GPU 管线、`DisplayBuffer` 与 1:1 `ViewportROI` 上 GPU、三端 HDR GPU 加速（[hdr_gpu.cpp](../../lutools/src/gpu/hdr_gpu.cpp)）、Google Highway SIMD 分条滤波、桌面三阶段并发批导、`SQLite 3.54.1` WAL 统一存储（[edit_store_sqlite.cpp](../../lutools/src/core/edit_store_sqlite.cpp)）与 `RFB1` 二进制 TLV 参数通道（[params_binary_tlv.h](../../lutools/src/core/params_binary_tlv.h)）。

---

## 4. 下一核心里程碑：`v0.16.0` 执行波次（`Mask Stack v1` + `Spot Heal v1`）

1. **Wave 0 · 共享契约锁定（[#777](https://github.com/dancancer/RawLab/issues/777)）**
   - 预留 SDR Edit JSON schema `v21` 给 PR `#767`，定义 `edit-json-v22.schema.json`（空蒙版/空修瑕时继续输出最低兼容 schema 版本）。
   - 所有控制点、画笔笔触与修复点统一存于**归一化未裁切源图坐标系 `[0, 1]²`**，正逆几何映射严格收敛在 `lutools`。
   - 经 `sony2fuji_apply_params` 与 `RFB1` 二进制 TLV 事务提交（非法输入原子回滚）；**禁止新增冻结 `sony2fuji_session_set_*` setter**。
   - 初版容量上限：`<= 16` 蒙版层、`<= 16` 子组件/层、`<= 128` 污点修复点；[adjustment-fields-v1.json](../../Shared/specs/adjustment-fields-v1.json) 保持 `divergent_fields <= 60`（零新增分歧）。
2. **Wave 1A · `Mask Stack v1` 核心与三端 GPU（[#778](https://github.com/dancancer/RawLab/issues/778)）**
   - 子组件：线性渐变、双圈羽化径向渐变、边缘感知画笔、亮度范围、颜色范围、低饱和保护；支持 `Add / Subtract / Intersect / Invert` 布尔合成与洋红遮罩染色预览。
   - 14 项局部算子（曝光、对比度、高光、阴影、黑白场、色温/色调、曲线、饱和度、色相偏移、纹理、清晰度、去朦胧、锐化、降噪），无激活蒙版时零额外 GPU Pass。
   - Metal / D3D11 / GLES 3.1 全驻留多 Pass 合成 + CPU 参考实现，误差 `<= 2` RGB8 DN，`Force GPU` 诚实准入。
3. **Wave 1B · `Spot Heal / Clone v1` 核心算子（[#779](https://github.com/dancancer/RawLab/issues/779)）**
   - 圆形与胶囊涂抹修复点（`Heal` / `Clone`、半径、羽化、不透明度、自动纹理相似寻源 + 手动源点）。
   - 置于去马赛克 / WB / 镜头几何之后、局部蒙版与全局色调曲线之前，支持 ROI 瓦片一致求值。
4. **Wave 2 · 四端原生画布 UX 与传输（[#780](https://github.com/dancancer/RawLab/issues/780)）**
   - 四端原生图层栈、手柄/画笔/吸管交互、洋红预览开关、Undo/Redo 与草稿状态保留。
   - 复制/粘贴调整新增 `masks` / `heal` 独立勾选组（**默认不勾选**）；补齐 6 语种文案与 CLI/MCP `v22` 支持。
5. **Wave 3 · 终验门禁**
   - 连续旋转/裁切/拉直/透视后，预览、1:1 ROI 与全尺寸导出对齐误差 `<= 1 px`；
   - 无蒙版历史配方零偏差且 `tests/e2e_perf/` 性能无退化；
   - 切图与内存压力时释放所有遮罩/临时 GPU 缓存；四端本地真包启动冒烟。

---

## 5. 后续里程碑关键架构要点

- **`v0.17.0` 广色域与 `16-bit` TIFF（[#782](https://github.com/dancancer/RawLab/issues/782)）**：复用仓内已链接的 `libtiff`、`libspng`（`spng_set_iccp`）、`rawlab_lcms`（非 Apple）/`ColorSync`（Apple）与 `ColorConverter` 矩阵（[common.h](../../lutools/include/sony2fuji/common.h)）。**前置必查**：审计线性 sRGB 管线各阶段 clamp 点，避免将 sRGB 截断数据套入广色域容器；Classic TIFF 强制 `< 4 GiB` 溢出预检；Android 端分条流式写盘并校验原生内存预算。
- **`v0.17.0` 快照与同屏样片对照（[#783](https://github.com/dancancer/RawLab/issues/783)）**：在 `edits.db` 新增 `edit_snapshots` 表（SDR / HDR 独立），复用 `ScopedFileLock` + `.notify` / 纪元围栏；恢复快照走单步 Undo；参考样片严格只读不落库，切图/内存压力立即释放缓存。
- **`v0.17.0` RAW 对焦点显示（只读叠加检视，分阶段交付，待建 Issue）**：元数据解析与坐标映射严格收敛在 `lutools`（复用固定版本 **LibRaw 0.22.2**，见 [libraw README](../../lutools/third_party/libraw/README.md)，零新增第三方依赖起步），通过只读查询接口同步供四端画布叠加与 `raw_info` CLI/MCP 使用；纯视图层叠加，不写入编辑参数与导出成片，切图与内存压力时释放缓存。
  - **Phase 1（首版）**：读取 LibRaw 直接解出的坐标（Sony `FocusLocation` / `FlexibleSpotPosition`、Fujifilm `FocusPixel`、Olympus `AFPointSelected` / `AFAreas`、Pentax `AFPointSelected` / `AFPointsInFocus`），按版本解析 `makernotes.common.afdata` 中的 Canon（`0x0012`/`0x0026`/`0x003c`）与 Nikon（`0x0088`/`0x00b7`）基础 `AFInfo` 合焦点，并通过 `set_exifparser_handler` 兜底标准 EXIF `SubjectArea`（`0x9214`）及 Panasonic 等单点 tag；统一归一化至未裁切源图坐标系 `[0, 1]²`，复用 `lutools` 正逆几何映射以对齐 EXIF `Orientation`、机内画幅/APS-C 裁切及旋转/裁剪/拉直/镜头畸变校正；手动对焦、转接无触点镜头或缺失 MakerNotes 时诚实提示不可用（不伪造默认值）。
  - **Phase 2（后续扩展）**：补齐各厂商多点合焦框、追焦框与人脸/眼控识别框解码，并按需扩展其余机型 MakerNotes 与 DNG `DNGPrivateData` 覆盖。
- **`v0.17.0` Adobe XMP 只读兼容（分阶段交付，待建 Issue）**：XML/RDF 解析与参数映射严格收敛在 `lutools`（优先引入轻量 `MIT` 许可 XML 解析器如 `pugixml`，按 [许可与归属](../reference/licensing.md) 登记归属，不引入重型 Adobe XMP Toolkit SDK 或 Exiv2；严格防御 XXE、实体膨胀与超大输入），通过稳定 C ABI 供四端客户端与 CLI 复用；运行时坚持以 `edits.db` / `presets.db` 为唯一真源，不改写原始照片，也不默认向照片目录生成 sidecar。
  - **Phase 1（`.xmp` 预设与 Enhanced Profile 单向导入）**：
    - **Enhanced Profile（含内嵌 3D LUT / Look Table）**：解包并转为 RawLab 受管外观，复用现有外观库事务安装与 [LUT 色彩契约 v1](../reference/formats/lut-color-contract-v1.md) 的「近似 / Appearance unverified」诚实标识体系，不宣称与 Adobe 私有配置像素一致。
    - **参数型 `.xmp` 预设（`crs:*`）**：将可对应的基础光影、白平衡相对偏移、Tone Curve、8 色 HSL、Color Grading、Camera Calibration、暗角、颗粒、纹理/清晰度/去雾等字段经 `lutools` 声明式映射转为 RawLab 用户预设写入 `presets.db`；导入交互复用现有「忽略并提示」契约，显式列出**已近似映射项**与**跳过/不支持项**（如 Adobe 私有 Camera Profile、AI 语义蒙版、Adaptive Presets、早期 Process Version 差异等），转化完成后彻底脱离 `.xmp`。
  - **Phase 2（导出标准元数据透传与选片标记只读读取）**：
    - **交付元数据透传**：配合 `v0.17.0` 广色域与 `16-bit` TIFF / JPEG / PNG / DNG 导出链路，支持可选保留源图或相邻 `.xmp` sidecar 中的标准非调色 XMP 元数据（如 `dc:*` / `xmpRights:*` / `photoshop:*` 中的版权、作者、标题、描述、关键词），同时确保不破坏 JPEG MPF / HDR Gain-Map 段及渲染型 DNG 的中性 `crs:*` 契约。
    - **选片标记只读导入**：与 Select 工作区演进联动，按需支持只读读取外部软件（Photo Mechanic / Bridge / Lightroom 等）写入相邻 `.xmp` 的 `xmp:Rating`（星级）与 `xmp:Label`（色标），严格只读，绝不回写覆盖原有 `.xmp`。
- **`v0.18.0` 原生智能暗房助手 v1（[#784](https://github.com/dancancer/RawLab/issues/784)）**：默认离线；云端 BYOK 密钥存 Keychain / DPAPI（日志脱敏），首次外发图像须显式知情同意；本地 VLM 结合 `B→S→H` 遥测；2–3 步有界推演 + 最多 1 次自动收敛；四重护栏（Schema 钳位防 `NaN/Inf`、激进跃变二次确认、零落盘分屏试看、单步原子 Undo）。
- **`v0.19.0` AI 语义与景深蒙版（[#785](https://github.com/dancancer/RawLab/issues/785)）**：仅硬件加速后端（Apple Vision/Core ML、Windows DirectML、Android GPU/NNAPI），**绝不静默回退 CPU 神经网络推理**；扩展 [catalog.json](../../Shared/ai-models/catalog.json) v2 前须完成权重许可证审计（优先系统原生 API 或商用友好许可，与 `GPL-3.0-only` 核心隔离）。
- **`v1.0.0` 收官（[#786](https://github.com/dancancer/RawLab/issues/786)）**：AI 2× 超分复用 DualDn 分块调度与硬件专用边界；HDR 管线（[sony2fuji_hdr.h](../../lutools/include/sony2fuji/ffi/sony2fuji_hdr.h)、[hdr-color-contract.md](../../lutools/docs/hdr-color-contract.md)）择优补齐 `v0.14` 色彩/光学算子与 `Mask Stack`；主流相机同场景受控 `ΔE` 校准验证。
- **并行轨道 · Analog 开源并入与胶片光谱引擎（2026-12-16 规划，待建 Issue；调研见 [film-simulation-data-survey-2026-12-16.md](film-simulation-data-survey-2026-12-16.md)）**：
  - **目标：**
    - Analog 引擎并入主仓，按 `GPL-3.0-only` 开源。
    - 只用来源可查、许可证允许公开再分发的数据，重新生成胶片、相纸、柔光资源；资源、数据工具和来源清单都随仓库公开。
  - **数据来源：**
    - 用源头数据：胶片和相纸曲线由 RawLab 从厂商数据手册自行数字化，标准数据取自发布机构（如 CIE）。
    - 上游项目从手册数字化出来的数值只用来核对，不直接引用；数字化方法可以借鉴。
    - 源头付费或已找不到时才考虑二手转录，并在来源清单里标明。
    - 不用：第三方 GPL 代码（主仓的链接例外只覆盖 RawLab 原创代码）、SMPTE 等保留全部权利的表格。
  - **顺序：** O1 与 A0 并行，接着 A1、A5，再做 A6；A2–A4 随后逐步推进。
  - **O1 引擎并入**（详细计划：[O1 计划](../design/film-data/2026-12-16-o1-engine-merge.md)）：
    - CPU 实现、Metal、D3D11、GLES 内核、ROI 光晕和资源读取用新提交并入主仓，旧资源包和原有的授权校验不随之并入。
    - 干净资源到位前，Analog 面板保持隐藏。
    - `scripts/ci` 中有关 Analog 的打包断言需要相应修改，按治理规则另行批准。
  - **A0 来源登记与自行数字化**（详细计划：[A0 计划](../design/film-data/2026-12-16-a0-source-registry-and-digitization.md)）：
    - 新建 `tools/film-data/`：来源清单（文档编号、版本、官网地址、SHA-256、许可说明、用途）、按哈希下载手册的脚本、排除清单。
    - 自己写 PDF 矢量路径取点工具（用刻度线校准坐标轴，残差超限即报错），所有型号和相纸都从厂商手册自行数字化。
    - 用上游数据核对自己的结果，只输出差异报告，上游数值不进仓库。
  - **A1 离线光谱烘焙**：
    - 离线脚本按"光谱重建 → 逐层曝光 → 染料量 → 负片光谱密度 → 印片与观察"的顺序生成新的胶片资源包。
    - 运行时仍沿用"负片段 LUT → 颗粒 → 印片段 LUT"的结构，附加的密度、反差类 LUT 改成参数化运算。
  - **A2 逐层空间效果**：
    - 拆成四步：逐点曝光 → 逐层光扩散与光晕 → 两步显影抑制 → 以负片密度为坐标的 65³ 印片表。
    - Metal、D3D11、GLES 3.1 三端都实现，复用 Analog 已有的 ROI 光晕留边。
    - 遵守 GPU `Auto` 保留 CPU 兜底、`Force` 失败如实报错的规则；CPU 实现同时作为数值参照。
  - **A3 负片扫描输出**：理想高斯光带扫描仪，默认中性扫描，可选自动校色（取偏色较小的估计），作为印片之外的第二种出图方式。
  - **A4 颗粒数据化**：按数据手册的 RMS 颗粒度或 PGI 给每款胶片定颗粒强度，刻度锚点自行确定；沿用现有的程序化颗粒渲染。
  - **A5 柔光资源重建**：用参数化散射模型，档位按目视选定，名称改为描述性名称，不出现滤镜品牌商标。
  - **A6 发布前许可审计**：
    - 资源包里每个数据块都能追溯到来源清单，并且许可证在允许范围内，由主仓的检查脚本保证。
    - 各端的第三方声明页加入用到的数据集署名（CIE、反射率数据集等）、借鉴代码的许可声明和胶片商标声明。
  - **拍摄色温**：核对引擎是否已拿到 RAW 拍摄色温和色调，供"按拍摄参数"场景光使用；没有就补只读字段。现有参数化胶片 LUT（`#813`）与 Analog 面板怎么共存，在 O1 的详细计划里定。
  - **验收：** 每一步只要改变像素，就出 200% 对比图逐款目视签字；性能目标在 A2 的详细计划中确定。

---

## 6. 治理与不变量护栏

- 遵循 [AGENTS.md](../../AGENTS.md)、[color-contract.md](../../lutools/docs/color-contract.md) 与 [integration-workflow.md](../process/integration-workflow.md)。
- 触及 [CODEOWNERS](../../.github/CODEOWNERS) 路径的 PR 强制要求绑定当前 head/base SHA 的独立复核。
- 所有发版（含 `v0.15.1` 维护版）遵循 [release-packaging-guide.md](../process/release-packaging-guide.md) 并完成真包本地启动冒烟。
- **产品边界（明确不做）**：不做像素图层合成、手工高低频磨皮画笔、液化塑形与生成式 AI 扩图/换天；重度像素精修通过 `v0.17.0` 的 `16-bit` 广色域 TIFF 交由外部软件接力。**Adobe XMP 边界**：不做 `crs:*` 调色参数的实时双向同步、不默认向照片原目录写入 sidecar，也不承诺与 Lightroom / ACR 像素级一致（运行时持久化坚持以 SQLite `edits.db` / `presets.db` 为唯一真源；跨机便携配方迁移如需支持，仅通过显式导出/导入独立 `rawlab:` 命名空间或配方包实现）。

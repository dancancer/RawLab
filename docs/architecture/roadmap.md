# RawLab 产品与技术演进路线图（`v0.18.0` → `v1.0.0`）

> **同步基线**：`origin/development` @ `3904b70bd`（**`v0.18.0`，build `35`**，见 [version.json](../../Shared/version.json)、[v0.18.0.md](../releases/v0.18/v0.18.0.md)、[baseline.md](baseline.md)）。
>
> **动态追踪**：实时任务状态与逐 PR 验收证据统一维护在 GitHub Milestones / Issues（`#776`–`#786`）。
>
> **定位提醒**：未交付的路线图与候选条目记录已确认的规划意图，**不代表已实现或已通过真机/GPU 验收**；已发布能力边界以对应版本 Release Notes 与 [PRODUCT.md](../../PRODUCT.md) 为准。

---

## 1. 演进总览与里程碑状态

```mermaid
flowchart LR
    V172["v0.15.0 – v0.17.2 已发布\nGPU全驻留 · Mask Stack v1 · FrontEndV4\nDCP输入 · 广色域/16-bit TIFF · 快照 · 对焦点/XMP · AI降噪v2"]
    V180["v0.18.0 已就绪\nAnalog O1+A0–A6 & 负片扫描\n暗房助手/IPC · 专业示波器 · 200MP/显存规划"]
    V190["v0.19.0 AI 蒙版\n语义与人像五官\n+ 三维景深蒙版"]
    V100["v1.0.0 旗舰收官\nAI 2x 超分 + HDR 齐平\n+ 多相机定量校准"]
    V172 --> V180 --> V190 --> V100
    ANA["并行轨道 · Analog\nO1/A0–A6 已并仓\n扫描仪风格模拟待评估"]
    V180 -.-> ANA
```

| 里程碑 | 状态 | 追踪 Issue | 核心交付 / 规划摘要 |
| :--- | :--- | :--- | :--- |
| **`v0.15.0`–`v0.17.2`** | **已发布** | [#776](https://github.com/dancancer/RawLab/issues/776)–[#783](https://github.com/dancancer/RawLab/issues/783) | 全驻留 GPU + SQLite WAL + `RFB1` TLV；`Mask Stack v1` + `Spot Heal v1`；`FrontEndV4`（AAHD+VNG、捕获锐化、场景端 `OkLCh_LMSReg` 色域压缩）、DCP 输入配置、广色域 & `16-bit` TIFF、命名快照与样片对照、RAW 对焦点 Phase 1、XMP 只读导入 Phase 1、`rawlab-ai-denoise-v2` |
| **`v0.18.0`** | **待发版就绪** | [#784](https://github.com/dancancer/RawLab/issues/784) | RawLab Analog（`O1` + `A0`–`A6`、`20` 胶片 / `10` 相纸 / `22` 柔光 / 物理负片扫描 `edit-json-v26` 与 `8` 快捷模式）；原生智能暗房助手 v1（BYOK + 本地 VLM）与 `agent-ipc-v1` 窗口接管；专业示波器与 4 锚点曲线联动；导出隐私开关与 JPEG 质量/体积估算；`200 MP` 上限与分层 GPU 显存预算规划；8 层 DAG 与 `R-GOV-1` / `R-ROT` / `R-PERF` 门禁 |
| **`v0.19.0`** | 规划中 | [#785](https://github.com/dancancer/RawLab/issues/785) | 硬件加速专用 `Mask Stack v2`（5 类通用语义 + 6 类人像五官）+ 多摄/单目 `16-bit` 深度蒙版 + AI 蒙版随编辑记录持久化 |
| **`v1.0.0`** | 规划中 | [#786](https://github.com/dancancer/RawLab/issues/786) | AI 2× 分块超分（硬件 GPU 专用）+ HDR 算子齐平 + 多品牌相机同场景定量 `ΔE` 校准门禁 |
| **并行轨道 · Analog** | O1/A0–A6 已并仓 | — | `lutools/src/analog/`（`GPL-3.0-only`）、[tools/film-data/](../../tools/film-data/README.md) 自行数字化、`Shared/AnalogAssets/` 洁净资产、A2 逐层空间光扩散、A3 负片扫描（`v26`）与 A4 颗粒物理锚点均已合入；后续按需评估扫描仪/扫描软件风格模拟 |

---

## 2. 已交付基线回顾（`v0.11` – `v0.17.2`）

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
- **已并仓底座与 `v0.18.0` 收口（`O1` / `A0`–`A6` / `#784` / `#933`）**：`lutools/src/analog/` 静态并入核心并清除历史授权校验（[test_analog_open_source.py](../../scripts/ci/test_analog_open_source.py)）；`tools/film-data/` 完成 23 份厂商手册数字化、`Shared/AnalogAssets/`（`film_pack_v4.rfilm` / `diffusion_catalog.roptics`）通过 [test_a6_license_audit.py](../../scripts/ci/test_a6_license_audit.py) 全量溯源与零商标审计；`A2` 逐层空间 GPU/CPU 光扩散、`A3` 物理负片扫描（`edit-json-v26` 与 `8` 快捷模式）、`A4` 颗粒锚点、`#784` 暗房助手与 `agent-ipc-v1` 接管、专业示波器、导出隐私开关与 `200 MP` 分层显存预算规划均已合入 `development`。

---

## 3. 后续里程碑关键架构约束

- **`v0.18.0` 原生智能暗房助手 v1（[#784](https://github.com/dancancer/RawLab/issues/784)）**：
  - **安全与隐私边界**：默认离线；云端 BYOK 密钥存 Keychain / DPAPI（日志脱敏），首次外发图像须显式知情同意；本地 VLM 结合 `B→S→H` 与 `sony2fuji_derive_agent_scopes` 遥测；四重护栏（Schema 钳位防 `NaN/Inf`、激进跃变二次确认、零落盘 `render_preview` 试看、单步原子 Undo + 自动基线快照）。
  - **协同协议**：区分后台批处理与 `window_takeover` 实时窗口接管，协议契约与 JSON-RPC 2.0 接口见 [agent-ipc-v1.md](../design/agent-ipc-v1.md)。
- **`v0.17` 延后子项（按需排期）**：
  - **RAW 对焦点 Phase 2**：扩展多点合焦框、追焦框与人脸/眼控识别框解码。
  - **Adobe XMP Phase 2**：交付导出非调色标准元数据透传（`dc:*` / `xmpRights:*` / `photoshop:*`）与只读选片星级/色标（`xmp:Rating` / `xmp:Label`）读取；坚持不回写 `.xmp` sidecar。
  - **HDR 局部编辑与 HDR 目标色域映射（`#821`）**：在独立 HDR 契约版本中对齐目标色域映射与 `Mask Stack`。
- **`v0.19.0` AI 语义与景深蒙版（[#785](https://github.com/dancancer/RawLab/issues/785)）**：
  - 仅硬件加速后端（Apple Vision / Core ML、Windows DirectML、Android GPU / NNAPI），**绝不静默回退 CPU 神经网络推理**；扩展 [catalog.json](../../Shared/ai-models/catalog.json) 前须完成权重许可证审计。
  - 确认后的 AI 蒙版随编辑记录或配套蒙版资源持久化；后续渲染只读已存结果，确保无 AI 运行环境的设备也可一致出图。
- **`v1.0.0` 收官（[#786](https://github.com/dancancer/RawLab/issues/786)）**：
  - AI 2× 超分复用 DualDn 分块调度与硬件专用边界；HDR 管线（[sony2fuji_hdr.h](../../lutools/include/sony2fuji/ffi/sony2fuji_hdr.h)、[hdr-color-contract.md](../../lutools/docs/hdr-color-contract.md)）择优补齐 `v0.14` 色彩/光学算子与 `Mask Stack`；多相机同场景定量 `ΔE` 校准验证。
- **并行轨道 · Analog 后续演进（`A2`–`A4`）**：
  - **A2 逐层空间效果**：拆分为逐点曝光 → 逐层光扩散与光晕 → 两步显影抑制 → 65³ 印片表，三端 GPU 与 CPU 参照并存并复用 ROI 光晕留边。
  - **A3 负片扫描输出**与 **A4 颗粒物理标定**：补齐扫描光谱输出与 RMS/PGI 颗粒锚点标定；每次像素改动须出 200% 并排对比图逐款目视签字。

---

## 4. 候选能力与画质算法评估队列

本节记录候选演进项，不代表已批准排期。**凡涉及画质或像素结果的算法候选，均须遵循「先对比、再决策」原则：先以独立原型或测试选项在代表性样张上完成 200% 并排对比与数值初筛，确认明显更优后再立项新处理版本与三端 GPU 实现。**

| 候选项 | 关联阶段 | 规模 | 准则与状态 |
| :--- | :--- | :--- | :--- |
| 导出隐私选项（GPS 开关 + 默认剥离机身/镜头序列号） | 已合入 `v0.18.0` | 小 | 四端统一导出字段与预设，覆盖全部导出格式（含 Android `0xA435`） |
| 专业示波器与取色联动（波形图、RGB 分量图、矢量示波器） | 已合入 `v0.18.0` | 中 | 像素统计收敛在 `lutools` 后台线程，macOS/Windows 已交付 4 锚点曲线联动 |
| LMMSE 去马赛克评估 | 画质算法评估 | 中 | 基于 Zhang & Wu (2005) 与现行 v4 `AAHD+VNG` 做 200% 对比原型 |
| 高光重建：局部截断高斯估计评估 | 画质算法评估 | 中到大 | 优先候选（Zhang & Brainard, 2004），开工前复核专利状态并做 200% 对比 |
| 保色相统一显示变换评估 | `v1.0.0` | 大 | 评估以亮度映射原型替代分通道显示曲线及 SDR/HDR 统一变换的可行性 |
| 局部调整算子补齐 | `Mask Stack` 后续 | 每项中等 | 不引入节点式调色图；按需补齐并评估三端 GPU 多 Pass 开销 |
| 编辑历史存盘 | 不限版本 | 中 | 若立项则采用有限长度线性历史写入 `edits.db`，不做复杂版本树 |
| 常见负片扫描设备与扫描软件风格模拟评估（先出 200% 对比原型再决策） | 未来独立项目 | 中到中大 | 200% 并排对比原型先行；预设保持无商标描述性命名 |

---

## 5. 治理与不变量护栏

- 遵循 [AGENTS.md](../../AGENTS.md)、[color-contract.md](../../lutools/docs/color-contract.md) 与 [integration-workflow.md](../process/integration-workflow.md)。
- 触及 [high_risk_paths.py](../../scripts/ci/high_risk_paths.py) 路径的 PR 受 `R-GOV-1`（`test_contract_monotonicity.py`）保护，强制要求绑定当前 head/base SHA 的独立 / carbon 复核。
- 所有发版遵循 [release-packaging-guide.md](../process/release-packaging-guide.md) 并完成真包本地启动冒烟。
- **产品与架构明确不做**：不做像素图层合成、手工磨皮画笔、液化与生成式 AI 扩图/换天；不做 Adobe `crs:*` 双向实时同步或默认写 `.xmp` sidecar；保留跨平台多 GPU 后端与 CPU 兜底，不引入节点式调色图、通用图库或神经网络替代去马赛克。

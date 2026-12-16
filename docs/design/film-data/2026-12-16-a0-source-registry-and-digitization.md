# A0 来源登记与自行数字化（详细计划）

- **日期**：2026-12-16
- **上级计划**：[路线图](../../architecture/roadmap.md) 第 5 节"并行轨道 · Analog 开源并入与胶片光谱引擎"的 A0 步
- **调研**：[胶片模拟数据来源与许可调研](../../architecture/film-simulation-data-survey-2026-12-16.md)，第 1 节第 7 点是本计划遵守的取用原则
- **范围**：建立来源清单和数字化工具，把 Analog 用到的胶片和相纸从厂商数据手册自行数字化。光谱烘焙和资源包格式属于 A1，不在本计划内。

## 1. 规则

1. **只用源头数据。**
   - 胶片和相纸曲线全部由我们从厂商数据手册数字化。
   - 手册优先取厂商官网的版本；厂商已不提供时才用存档镜像，并在来源清单里标为镜像。
2. **上游数值只作核对。** spectral_film_lut、alcedo-film-lab、fotufilm 等项目的数值不进仓库，只在本机和我们的结果比对，输出差异报告。
3. **方法可以借鉴，代码自己写。**
   - 取点方法参照 alcedo-film-lab P0、P18（MIT）：读 PDF 矢量路径，用刻度线校准坐标轴。
   - 不用 PyMuPDF（AGPL），PDF 解析用 pdfminer.six（MIT）。
4. **手册 PDF 不进仓库。** 按 SHA-256 下载到本机缓存，哈希不符就停下。
5. **不平滑、不外推。** 数字化结果只做重采样，曲线以外的区间留空。

## 2. 目录与运行方式

```text
tools/film-data/
  pyproject.toml, uv.lock   独立的 uv 项目（numpy、pdfminer.six，版本锁定）
  README.md
  sources.json              来源清单
  EXCLUDED.md               排除清单
  charts/<doc_id>.json      图表定义，手写：页码、坐标框、坐标轴、曲线识别规则、测试条件
  data/<material_id>.json   数字化结果，提交进仓库
  film_data/                Python 包：registry、fetch、pdfvec、calibrate、digitize、overlay、crosscheck、provenance
  tests/                    单元测试，用测试里生成的小 PDF，不依赖真实手册
```

- **运行：** `uv run --project tools/film-data --frozen python -m film_data <子命令>`
- **手册缓存：** `.cache/shared/film-data/pdfs/<doc_id>.pdf`，不进仓库。
- **CI：** 在 `ci.yml` 的 contracts 步骤加一行，运行 `tools/film-data/tests`，写法和现有的 `tools/mcp` 那一行相同。`tools/film-data/` 不在 `scripts/ci/affected_platforms.py` 的任何平台前缀下，默认只跑 contracts，不需要改 `scripts/ci`。

## 3. 数据格式

### 3.1 来源清单 `sources.json`

每份文档一条，字段如下：

| 字段 | 含义 |
| --- | --- |
| `id` | 例如 `kodak-e4050-2025-01` |
| `publisher`、`document_number`、`title`、`revision` | 发布者、文档编号、标题、修订版 |
| `url` | 下载地址 |
| `mirror` | 是否为存档镜像；为真时必须填 `mirror_reason` |
| `sha256`、`bytes`、`retrieved` | 哈希、大小、取用日期 |
| `kind` | `manufacturer-datasheet`、`standard-dataset` 或 `secondary` |
| `license_note` | 许可说明，例如"厂商技术资料，未声明再分发许可；只发布我们数字化的数值" |
| `used_for` | 用到它的材料 ID |

`kind` 为 `secondary` 的条目必须带 `approved_by` 和 `approved_on`，记录谁批准了使用二手数据。

### 3.2 图表定义 `charts/<doc_id>.json`

每张图一条：
- `chart_id`、`page`（从 1 开始）、`kind`：`spectral_sensitivity`、`characteristic_curve`、`spectral_dye_density`、`mtf`、`granularity`；
- `approx_frame`：坐标框的大致位置，单位为 PDF 点；
- `x`、`y`：物理量、单位、线性或对数、坐标框两端的值、刻度间隔；
- `curves`：每条曲线的标签和识别规则（线色、虚线样式、线宽，或者按位置排序）；
- `conditions`：冲洗工艺、密度类型（Status M 或 Status A）、曝光条件、光源等，照手册原文记录。

### 3.3 数字化结果 `data/<material_id>.json`

- **材料信息：** 厂商、型号、类型（彩色负片、反转片、黑白负片、印片胶片、相纸）、密度类型。
- **曲线：** 每条曲线存起点、步长和数值数组。波长按 1 nm，曝光量按 0.01 log10 lux·s。
- **出处：** 每条曲线记文档 ID、页码、图表 ID、坐标校准的最大残差、取点方式（`pdf-vector`）和工具版本。
- `inferred_rules` 留空。推断类型号（例如 CineStill）在 A1 处理。

## 4. 数字化方法

1. **读取路径：** 用 pdfminer.six 取出页面上的线段、三次贝塞尔曲线和矩形，带变换矩阵、线色、线宽和虚线样式。
2. **找坐标框：** 在 `approx_frame` 附近找到坐标框和网格线、刻度线。
3. **校准坐标轴：**
   - x、y 各拟合一个线性映射；对数轴先取对数。
   - 每条刻度线或网格线映射回去，都要落在标注值的容差内：波长 0.5 nm，其他量 0.005。任何一条超限，这张图就报错。
4. **取曲线：**
   - 取坐标框内、不属于网格的描边路径，按识别规则分给各条曲线。
   - 贝塞尔段每段取 64 个点，去掉重叠的段。
5. **重采样：** 在均匀网格上线性插值，只覆盖原曲线实际的范围。
6. **自查：** 特性曲线在噪声范围内应单调不减；同一张图的曲线数要和 `curves` 一致。
7. **叠图：** 输出 SVG，把原始路径和重采样后的点画在一起，供人工目视检查。不需要把 PDF 渲染成位图。

**位图图表：** 有些手册的图表是位图，不是矢量。位图的取点方法另写计划（A0c），本计划只登记哪些文档是位图。

## 5. 核对

- **子命令：** `crosscheck --film-lab <本机克隆> --spectral-film-lut <本机克隆>`。上游克隆要固定提交号：film-lab `12137cd` 或更新，spectral_film_lut `e6e94c4`。
- **方法：** 在重叠区间上逐条曲线比较，报告最大差和平均差。
- **提示阈值：** 密度差超过 0.05，或对数感光度差超过 0.1，就人工查看。
- **输出：** 报告只写到 `.cache/tmp/`，不写进 `tools/film-data/data/`。

## 6. 来源检查（自动）

单元测试检查以下几点：
- `data/` 里每条曲线的出处都能在 `sources.json` 里找到。
- 上游项目、fispec、SMPTE ST 2065 不作为出处出现。
- `secondary` 条目有批准记录。
- `tools/film-data/` 下没有 PDF 文件。

## 7. 任务

| 任务 | 内容 | 验收 |
| --- | --- | --- |
| T1 | 项目骨架：`pyproject.toml`、`uv.lock`、README、CI 一行 | CI 的 contracts 步骤能跑通空测试 |
| T2 | 来源清单的格式和校验、`fetch` 子命令、`EXCLUDED.md` | 哈希不符时报错退出；格式测试覆盖必填字段和镜像、二手规则 |
| T3 | 路径读取、坐标轴校准、重采样 | 用测试里生成的 PDF 验证贝塞尔取点和校准；人为把刻度挪出容差，测试要报错（回退变红） |
| T4 | 图表定义格式、`digitize` 子命令、SVG 叠图；先做 Kodak E-4050（Portra 400）和 E-4070（Endura Premier） | 两份手册的全部刻度残差都在容差内；叠图目视无偏差 |
| T5 | `crosscheck` 子命令 | 两份手册对 film-lab 和 spectral_film_lut 的差异报告；超阈值的逐条说明原因 |
| T6 | 来源检查测试 | 往 `data/` 塞一个出处是上游项目的条目，测试要报错 |
| T7 | 文档普查：给 20 款胶片和用到的相纸逐一找到官网手册，记录哈希、各图表所在页、矢量还是位图 | 填入 `sources.json`，并补全第 8 节 |

第一个 PR 包含 T1–T7。其余手册的数字化按 T7 的普查结果分两批：
- **A0b：** 矢量手册，沿用 T4 的流程。
- **A0c：** 位图手册，先写取点方法的计划。

## 8. 材料与手册清单

由 T7 填写。每行一款材料：材料 ID、手册编号和修订版、来源（官网或镜像）、图表齐不齐、矢量还是位图、归入哪一批。

## 9. 待定

- **Status A、Status M 密度响应：**
  - 源头是 ISO 5-3，要付费购买。
  - 免费的只有二手转录，例如 python-colormath（BSD-3）。
  - A1 才用到，A0 只登记。用哪一份待定。
- **数字化结果的许可证：** 默认随仓库 `GPL-3.0-only`。是否另外按更宽松的数据许可证发布，方便别人使用，以后再定。

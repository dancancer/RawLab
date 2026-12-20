# A0 来源登记与自行数字化（实施记录）

- **日期**：2026-12-16
- **状态**：**A0a / A0b 已实施落地**，当前 `tools/film-data/` 已维护 23 份图表定义（`charts/*.json`）与 23 份数字化材料数据（`data/*.json`），CI 门禁已接入 `.github/workflows/ci.yml`；后续基于此数据的烘焙与 A6 许可审计已交付 `Shared/AnalogAssets/`。
- **上级计划**：[路线图](../../architecture/roadmap.md) 并行轨道 · Analog 开源并入与胶片光谱引擎
- **调研**：[胶片模拟数据来源与许可调研](../../architecture/film-simulation-data-survey-2026-12-16.md)，第 1 节第 7 点是本计划遵守的取用原则
- **范围**：建立来源清单和数字化工具，把 Analog 用到的胶片和相纸从厂商数据手册自行数字化。光谱烘焙与封装实现见 `tools/film-data/film_data/pack_v4.py` 与 `diffusion_bake.py`。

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
- **CI：** 在 `ci.yml` 的 contracts 步骤加一行，运行 `tools/film-data/tests`，写法和现有的 `tools/mcp` 那一行相同。`tools/film-data/` 不在 `scripts/ci/affected_platforms.py` 的任何平台前缀下，默认只跑 contracts。
  - `scripts/ci/test_python_discovery.py` 原先会把这套测试当成没人运行的孤立测试，并拒绝带连字符的目录名，所以改了它（`1adcdaee8`，维护者 2026-12-16 批准）：像 `tools/mcp/tests` 一样跳过这两项检查，并新增一条断言，要求 `ci.yml` 里有运行这套测试的那一行。`scripts/ci` 的其他文件没有改。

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
   - 肩部确实画成回落的曲线，可以在图表定义里给这一条曲线单独写 `monotonic_exception`：最多回落 0.05，必须写原因；`x_from` 必须落在这条曲线的范围内，且不早于曲线最大值所在位置（余量 0.02 log H），所以只能放行最大值之后的回落，`x_from` 之前仍按 0.01 检查。来源检查会按 `data/` 里存的数值重新核对。目前只有 Endura Premier 的红层用到：最大值在 log H −0.38，之后平滑回落约 0.020。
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
- `tools/film-data/` 下没有 PDF 文件；`data/` 里只有 `<material_id>.json`。

这些检查只看文件本身。本机另有 `check --reproduce`：用缓存的手册重新数字化，和 `data/` 逐字节比较，缓存里缺手册就报错退出。CI 没有手册，不跑这一项。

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

2026-12-16 普查结果。判断矢量还是位图用的是 pdfminer.six 的对象统计，可疑页面另外渲染成图片目视核对过。

“来源”一栏的含义：
- **官网：** 从厂商网站直接下载，已登记进 `sources.json`。
- **官网（手动）：** Ilford 官网用 Cloudflare 拦截了我们的网络，命令行和真实浏览器都被拦。2026-12-16 由维护者换网络从官方地址下载，哈希和 Internet Archive 存档一致，已按官网地址登记。以后重新下载要换网络，或者把文件手动放进缓存。
- **镜像：** 厂商已不再提供，只能从第三方存档拿到。

镜像里 2393 已经登记，Polymax II RC 是备选，暂不登记。

| 材料 ID | 手册与修订版 | 来源 | 图表 | 格式 | 批次 |
| --- | --- | --- | --- | --- | --- |
| kodak-portra-160 | E-4051，1-25 | 官网 | 特性曲线、光谱感光度、染料密度（只有中灰）、MTF | 矢量 | A0b |
| kodak-portra-400 | E-4050，1-25 | 官网 | 同上 | 矢量 | 已完成 |
| kodak-portra-800 | E-4040，1-25 | 官网 | 特性曲线 ×3（EI 800/1600/3200）、光谱感光度、染料密度（只有中灰）、MTF | 矢量 | A0b |
| kodak-gold-200 | E-7022，06-23 | 官网 | 特性曲线、光谱感光度、染料密度（只有中灰）；无 MTF | 矢量，无文本层 | A0b |
| kodak-ektar-100 | E-4046，1/25 | 官网 | 同 Portra 160 | 矢量 | A0b |
| kodak-colorplus-200 | 无 | — | 厂商没有发布技术手册 | — | 受阻 |
| kodak-vision3-50d-5203 | H-1-5203，3-26 | 官网 | 特性曲线、光谱感光度、分层染料密度、MTF、颗粒度 | 位图 | A0c，见第 9 节 |
| kodak-vision3-200t-5213 | H-1-5213，3-26 | 官网 | 同上 | 位图 | A0c，见第 9 节 |
| kodak-vision3-250d-5207 | H-1-5207，3-26 | 官网 | 同上 | 位图 | A0c，见第 9 节 |
| kodak-vision3-500t-5219 | H-1-5219，3-26 | 官网 | 同上 | 位图 | A0c，见第 9 节 |
| kodak-ektachrome-e100 | E-4000，8-18 | 官网 | 特性曲线（Status A）、光谱感光度、分层染料密度、MTF | 矢量 | A0b |
| kodak-tri-x-400 | F-4017，12-16 | 官网 | 特性曲线、光谱感光度、MTF、反差指数曲线 | 矢量，曲线用虚线区分 | A0b |
| fujifilm-velvia-50 | AF3-0221E2 | 官网 | 特性曲线、光谱感光度、染料密度、MTF | 位图（约 600 dpi） | A0c |
| fujifilm-velvia-100 | AF3-202E | 官网 | 同上 | 矢量，曲线是填充轮廓 | A0b |
| fujifilm-provia-100f | AF3-036E | 官网 | 同上 | 光谱感光度矢量，其余位图 | A0b + A0c |
| fujifilm-acros-100-ii | AF3-0258E，2020-02 | 官网 | 特性曲线、光谱感光度 | 位图（约 300 dpi） | A0c |
| ilford-hp5-plus | 技术资料，Nov 2018 | 官网（手动） | 特性曲线、光谱感光度、显影反差曲线 | 位图（约 150 dpi） | A0c |
| ilford-delta-400 | 技术资料，Nov 2018 | 官网（手动） | 同上 | 位图 | A0c |
| cinestill-800t | 无 | — | 厂商没有发布带曲线的技术资料 | — | 受阻，A1 按推断型号处理 |
| cinestill-400d | 无 | — | 同上 | — | 受阻，A1 按推断型号处理 |
| kodak-endura-premier | E-4070，12-17 | 官网 | 特性曲线（Status A）、光谱感光度、分层染料密度 | 矢量 | 已完成 |
| fujifilm-crystal-archive | Type CA，AF3-0250U2，2018-11 | 官网 | 光谱感光度、染料密度；**没有特性曲线** | 位图 | A0c，特性曲线见第 9 节 |
| kodak-vision-2383 | H-1-2383，8-26 | 官网 | 特性曲线（Status A）、光谱感光度、染料密度、MTF、颗粒度 | 位图（约 120–180 dpi，偏糊） | A0c |
| kodak-vision-premier-2393 | H-1-2393，1998-09 | 镜像，已登记 | 同上 | 矢量 | A0b |
| ilford-multigrade-fb-classic | 技术资料，Oct 2013 | 官网（手动） | 光谱感光度、按滤镜号分色的特性曲线 | 矢量 | A0b |
| ilford-multigrade-rc-deluxe | 技术资料，Oct 2020 | 官网 | 光谱感光度、特性曲线 ×8 | 位图 | A0c |
| kodak-polymax-ii-rc | G-26，2005-06 | 镜像 | 特性曲线 ×3、光谱感光度 | 矢量 | 备选，待批准 |

统计（27 款）：
- 官网 22 款（其中 Ilford 3 款是手动下载的），全部已登记；只有镜像 2 款（2393 已登记）；没有手册 3 款。
- 矢量 12 款（含 2 款镜像），位图 11 款，Provia 100F 两种都有。

对 A0b 和 A1 有影响的发现：
- **Kodak 彩色负片的染料密度只有中灰：** Portra、Ektar、Gold 的手册只有“中灰”和“最小密度”两条，没有分开的青、品、黄曲线。A1 的光谱模型要考虑这一点。VISION3、E100、Endura 有分层曲线。
- **矢量图里要额外处理的情况：**
  - Kodak 彩色负片三条曲线同色，要按位置和图内 R/G/B 字样识别。
  - Kodak 光谱感光度图里有几段无描边的填充路径，取点时要排除。
  - Gold 200 新版没有文本层，刻度值只能在图表定义里手填；光谱感光度切成约 65 段，要拼接。
  - Tri-X 一份手册覆盖 320 和 400，要按虚线样式只取 400。
  - Velvia 100 的曲线是填充轮廓，要先求中线。
- **Fujifilm 各地区网站上有不同字节的同编号文件：** 只是首页图片不同，图表一致。登记的是美国站支持页链接的版本，其他副本的哈希写在 `note` 里。

CIE 数据（1931 2° 配色函数、D65、照明体 A、日光分量 S0/S1/S2）：
- 取自 CIE 官网 `files.cie.co.at/Publications-datasets/`，四个 sha256 都与 CIE 元数据里的校验值一致。
- 许可证写在元数据 JSON 的 `rightsList` 里，是 CC BY-SA 4.0。
- S0/S1/S2 的元数据把范围写成 360–830 nm、1 nm，实际文件是 300–830 nm、5 nm，以文件为准。
- 已登记进 `sources.json`（`kind: "standard-dataset"`）。`fetch` 的缓存文件沿用下载地址的扩展名，所以存成 `<id>.csv`。用 CC BY-SA 数据算出的结果怎么标注许可，到 A1 再定。

## 9. 已定与待定

已定（用户 2026-12-16 同意）：
- **VISION3 以 2026-03 版为准：** 走 A0c 位图取点。2015-07 矢量版只用来核对，不作出处；5207 的 2015 版只有镜像，不用。
- **Crystal Archive 没有特性曲线：** 到 A1 再推断，数据里标明是推断值，不冒充手册数值。
- **ColorPlus 200、CineStill 800T、CineStill 400D：** 和 D1、D2 一起决定。
- **Ilford 3 份手册：** Codex 在真实浏览器里也被 Cloudflare 拦下；维护者换网络下载后，哈希与存档一致，已按官网地址登记。
- **只有镜像的手册：** 2393 按镜像登记（`mirror: true`，写明原因）。Polymax II RC 只是备选，用到时再登记。

- **Status A、Status M 密度响应（D6）：** 源头 ISO 5-3:2009 要付费（CHF 181）。按用户的决定，评估别人的转录，可用性高、没有授权问题就直接用：
  - 采用 luce-develop（固定提交 `a7276fd`，MIT 或 Apache-2.0）的转录，登记为 `secondary`，带批准记录。
  - 核对结果：它的 77 个表内值和 12 个表外斜率，与 ANSI/NAPM IT2.18-1996 扫描件 Table 3、Table 4 逐个相同。扫描件的每个数值都渲染成图片目视校对过。
  - 旁证：fotufilm-engine 从 Hunt《The Reproduction of Colour》第 6 版表 14.1 转抄，是另一条转抄链，77 个值也相同。
  - 不用 python-colormath：Status A 蓝 480 nm 抄错（写成 0.79，应约 0.97）；只保留两位小数，曲线末端的精度丢了。
  - ISO 5-3:2009 引言 0.3 写明 10 nm 的相对光谱乘积没有变，所以 1995 版数值仍然有效。2009 版另给了 1 nm 插值的权重表，我们没有，误差估计在小数点后第三位。
  - 发布时随数据附上 luce-develop 的版权声明和许可文本（A6）。

待定：
- **数字化结果的许可证：** 默认随仓库 `GPL-3.0-only`。是否另外按更宽松的数据许可证发布，方便别人使用，以后再定。

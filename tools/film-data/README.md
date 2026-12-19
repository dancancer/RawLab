# film-data：胶片、相纸与柔光数据的来源清单、数字化与烘焙

这个目录把 Analog 用到的胶片与相纸曲线从厂商数据手册自行数字化、登记每项数值的出处，并烘焙生成 `Shared/AnalogAssets/` 下的洁净二进制资产与清单。设计与采样规则见 [A0 来源登记与自行数字化](../../docs/design/film-data/2026-12-16-a0-source-registry-and-digitization.md) 与 [A0c 位图采样规格](../../docs/design/film-data/2026-12-16-a0c-bitmap-plan.md)。

## 规则

- **只用源头数据。** `data/` 里的每个数值都由这里的工具从厂商手册 PDF 的矢量路径取出。
- **上游数值只作核对。** spectral_film_lut、alcedo-film-lab、fotufilm 的数值不进仓库；`crosscheck` 只在本机读取核对对象，报告写到 `.cache/tmp/`。spektrafilm（原名 agx-emulsion）不读、不用，也不作核对对象（见 [EXCLUDED.md](EXCLUDED.md)）。
- **来源检查拦下的名字：** 上述上游项目、fispec，以及 SMPTE ST 2065（`ST 2065`、`ST2065`、`ST-2065`、`2065-2` 这类写法，或者 `SMPTE` 和独立的 `2065` 同时出现）。SMPTE 的其他标准可以提到。
- **源文档不进仓库。** `fetch` 按 SHA-256 下载到 `.cache/shared/film-data/pdfs/<doc_id>.<扩展名>`（下载地址无扩展名时按 `.pdf` 保存），哈希或大小不符就报错退出。
- **不平滑、不外推。** 结果只是在均匀网格上线性插值，网格不超出原曲线的范围。
- 排除了哪些来源、为什么，见 [EXCLUDED.md](EXCLUDED.md)。

## 运行

在仓库根目录：

```bash
uv run --project tools/film-data --frozen python -m film_data check       # 校验来源清单、图表定义和数据出处
uv run --project tools/film-data --frozen python -m film_data check --reproduce   # 另外用缓存的手册重新数字化，和 data/ 逐字节比较
uv run --project tools/film-data --frozen python -m film_data fetch       # 下载手册到本机缓存（可指定 doc_id）
uv run --project tools/film-data --frozen python -m film_data digitize    # 数字化（pdf-vector / pdf-bitmap），写 data/ 和叠图
uv run --project tools/film-data --frozen python -m film_data crosscheck \
  --film-lab <alcedo-film-lab 克隆> --spectral-film-lut <spectral_film_lut 克隆>
uv run --project tools/film-data --frozen python -m film_data bake-diffusion  # 生成 diffusion_catalog.roptics 与清单
uv run --project tools/film-data --frozen python -m film_data bake-film       # 烘焙 film_pack_v4.rfilm 与清单
uv run --project tools/film-data --frozen python -m film_data bake-all        # 一键生成全量 Shared/AnalogAssets/ 产物
uv run --project tools/film-data --frozen python -m unittest discover -s tools/film-data/tests -v
```

- 内网直连下载失败时，可以加 `https_proxy=http://127.0.0.1:7893` 重试。
- `check --reproduce` 只在本机用：它需要 `.cache/shared/film-data/pdfs/` 里的手册（或 `--cache-dir` 指定的目录），CI 没有手册，不跑这个选项。缓存里缺哪份手册就报出哪份并以非零退出，不会悄悄跳过；改了工具或图表定义、提交 `data/` 之前都要跑一次。
- `digitize` 的叠图写到 `.cache/tmp/film-data/overlays/<chart_id>.svg`：线是 PDF 原始路径，点是重采样后的数值按校准反算回页面的位置，刻度旁标着标注值和残差。每次重新数字化后要目视检查。
- `crosscheck` 的报告写到 `.cache/tmp/film-data/crosscheck/`；`--out` 只能指向 `.cache/tmp/` 下面，因为报告里有上游的数值。
  - 两个克隆都必须是各自 git 仓库的根目录（嵌在别的仓库里的普通目录会拿到外层仓库的版本）。film-lab 要求 `12137cd` 或更新，spectral_film_lut 要求正好是 `e6e94c4`（计划第 5 节）；不符合时照样出报告，但在报告和命令输出里警告。
  - 上游没有对应曲线、或者横轴没有重叠的曲线，在报告的“没有比上的曲线”一节逐条列出。

## 文件

| 路径 | 内容 |
| --- | --- |
| `sources.json` | 来源清单，每份文档一条 |
| `engine_constants.json` | 引擎光学/光谱常数分类与溯源清单（由 `scripts/ci/test_a6_license_audit.py` 校验） |
| `charts/<doc_id>.json` | 图表定义，手写（含矢量与位图图表） |
| `data/<material_id>.json` | 数字化结果，由 `digitize` 生成，不要手改；`data/` 里不能放别的文件或子目录 |
| `film_data/` | Python 包：`registry`、`fetch`、`pdfvec`、`bitmap`、`bitmap_extract`、`calibrate`、`digitize`、`overlay`、`crosscheck`、`provenance`、`standards`、`spectral_prior`、`spectral_model`、`calibration_tables`、`pack_v4`、`diffusion_bake` |
| `tests/` | 单元测试；测试用的 PDF 在测试里现场生成，不依赖真实手册 |

### 来源清单 `sources.json`

`{"schema_version": 1, "documents": [...]}`，每条的字段：

| 字段 | 含义 |
| --- | --- |
| `id` | 小写、用 `-` 连接，例如 `kodak-e4050-2025-01`（厂商、文档号、修订年月） |
| `publisher`、`document_number`、`title`、`revision` | 发布者、文档编号、标题、修订版 |
| `url` | 下载地址，必须是 https |
| `mirror` | 是否为存档镜像；为真时必须填 `mirror_reason` |
| `sha256`、`bytes`、`retrieved` | 哈希、大小、取用日期（`YYYY-MM-DD`） |
| `kind` | `manufacturer-datasheet`、`standard-dataset` 或 `secondary` |
| `license_note` | 许可说明 |
| `used_for` | 用到它的材料 ID |

- `kind` 为 `secondary`（二手数据）的条目必须带 `approved_by` 和 `approved_on`，记录谁批准了使用。
- 可以另加说明字段（例如 `note`），校验不会拒绝。

### 图表定义 `charts/<doc_id>.json`

- 顶层：`schema_version`、`doc_id`、`materials`（材料 ID → 厂商、型号、类型、密度类型）、`charts`。
- 每张图：
  - `chart_id`、`material_id`、`page`（从 1 开始）、`kind`、`title`；
  - `approx_frame`：坐标框的大致位置 `[x0, y0, x1, y1]`，PDF 点，原点在页面左下角，y 向上；工具在 3 点以内找到真正的边；
  - `x`、`y`：`quantity`、`unit`、`scale`（`linear` 或 `log`）、`range`（坐标框两端的标注值）、`tick_step`，或者给出全部刻度值 `ticks`（对数轴必须这样给）；
    - `quantity` 按图表种类固定，因为容差由轴和物理量决定：光谱感光度 x `wavelength`、y `log_sensitivity`；特性曲线 x `log_exposure`、y `density`；染料密度 x `wavelength`、y `spectral_density`。波长只能在横轴；别的写法在图表定义和 `data/` 检查里都报错。MTF、颗粒度在 A0b 再定；
    - 手册没有文本层（文字转成了轮廓，例如 Kodak Gold 200 的 E-7022）时，可以在这根轴上写 `"label_check": {"enabled": false, "reason": "..."}` 关掉刻度文字核对，原因必填，会写进每条曲线的出处；不能用来打开或放宽别的检查；
  - `curves`：每条曲线一个 `label`；可以用 `match`（`stroke_color`、`line_width`、`dash`）按线型识别；
    - `monotonic_exception`（可选，只用于特性曲线，写在需要它的那条曲线上）：肩部确实画成回落时，允许从 `x_from` 起最多回落 `max_drop`（上限 0.05），必须写 `reason`。`x_from` 必须落在这条曲线的范围内，且不早于曲线最大值所在位置（余量 0.02），所以只能放行最大值之后的回落；
  - `order_by`：没有 `match` 的曲线按这个规则排序后依次对应 `curves`，键可以是 `mean_y`、`max_y`、`min_y`、`x_at_max_y`、`y_at_min_x`、`min_x`、`max_x`，必须写 `reason`；
  - `conditions`：手册原文的测试条件（冲洗、密度类型、曝光、光源等），`printed` 记录图上印的原句；
- 重采样网格只为两种横轴定义：波长 1 nm，曝光量 0.01 log10 lux·s。MTF、颗粒度等图表留到 A0b。
- 上面没列的键一律报错（例如轴上写 `tolerance`、`match` 里拼错键名），免得以为生效其实被忽略；`conditions` 照抄手册原文，键不限；顶层、材料、图表、曲线都可以另加 `notes`。`chart_id` 会拼进叠图文件名，只能用小写字母、数字和单个连字符。

### 数字化结果 `data/<material_id>.json`

- 材料信息：厂商、型号、类型、密度类型；`inferred_rules` 在 A0 保持为空。
- 每张图记录测试条件和校准信息（坐标框、刻度个数、容差）。
- 每条曲线存 `x_start`、`x_step`、`values`，以及出处 `provenance`：文档 ID、页码、图表 ID、校准最大残差、刻度文字核对结果 `tick_labels`（每根轴 `{"matched": 对上的个数, "observations": 观测个数}`，或者 `{"skipped": 关掉的原因}`）、取点方式 `pdf-vector`、工具版本。

## 数字化方法

1. **读路径：** pdfminer.six 解释页面内容流，记录每条描边或填充路径的线段、三次贝塞尔段（含 `v`、`y` 两种简写）、变换矩阵、线色、线宽和虚线样式。不用 PyMuPDF（AGPL）。
   - pdfminer 对 Form XObject 的处理不符合 PDF 规范，这里改正了：Form 继承调用处的图形状态（线色、线宽、虚线），执行完恢复外层的变换矩阵。
   - 线宽和虚线按描边时的变换矩阵换算到页面点（pdfminer 在设置线宽时就换算），`gs` 里的 `LW`、`D` 也生效。
   - `m` 之前出现线段或贝塞尔段的路径直接报错。
2. **找坐标框：** 只看全部由水平、竖直线段组成的路径；在 `approx_frame` 附近找覆盖框的大部分长度的边。同一条边画了几次取中位数，几次之间相差超过 0.5 点就报错。
3. **校准：** 和某条框边相接的垂直短线（刻度）或贯穿的网格线，以及两条框边，都是坐标轴标注值的观测。先用两条框边粗略换算，把每个刻度归到最近的标注值，再对全部观测做最小二乘直线拟合（对数轴先取对数）。每个观测都要落在标注值的容差内：波长 0.5 nm，其他量 0.005。任何一个超限，这张图就报错。
   - **刻度文字核对：** 标注值来自图表定义，整根轴写错一格时拟合照样通过，所以还要读页面文本层里印的数字：x 轴取整个在框下方 15 点以内、y 轴取整个在框左侧 15 点以内的数字，文字中心离观测不超过最小间距的 0.35 倍就算这个观测的标注。印出的数和标注值不同就报错；对上的观测少于 2 个也报错（只标了一部分刻度的图照常通过）。
4. **取曲线：** 框内、不全是水平竖直线段、尺寸不小于框的 5% 的描边路径算曲线；数量必须和 `curves` 一致。贝塞尔段每段取 64 个点；重复画的段只保留一次；同一条曲线的几个子路径在横轴上不能重叠，之间的空隙超过横轴容差也报错（插值会把空隙悄悄连上）。
5. **重采样：** 网格从曲线起点之后的第一个网格点开始，到终点之前的最后一个网格点结束，在其间线性插值。曲线沿横轴往回退超过横轴容差就报错。同一 x 上有两个 y（画成竖直的一段）、差别超过纵轴容差也报错，因为重采样对同一 x 只能留一个点。
6. **自查：** 特性曲线的回落不得超过 0.01（`monotonic_exception` 只放宽它所在曲线 `x_from` 之后的部分）。`check` 会按 `data/` 里存的数值重新核对一遍，包括例外的上限、原因和 `x_from` 的位置。
7. **叠图：** SVG，见上文。

## 已知限制

- **线宽、虚线在非等比缩放下是近似值：** 变换矩阵两个方向缩放不同时，PDF 里的线宽在页面上没有唯一的值，这里取面积缩放的平方根。只影响 `match` 规则，不影响取点。
- **`gs` 只取 `LW` 和 `D`：** 其余图形状态参数（透明度、线帽等）与取点无关，不读。
- **刻度文字只认框下方和左侧的横排数字：** 印在框上方或右侧的刻度、旋转的文字、`10²` 这类上标写法都读不到。读不到时按“对上的少于 2 个”报错，需要改工具，或者在这根轴上写明原因关掉核对。
- **旋转的页面不支持**，遇到直接报错。

## 第三方声明

取点方法参照了 [alcedo-film-lab](https://github.com/zidage/alcedo-film-lab) 的 `scripts/poc/p0_data_and_reference/digitize_kodak_charts.py`（提交 `12137cd`）：从 PDF 矢量路径取点，用框边和刻度校准坐标轴并检查残差，贝塞尔段每段取 64 个点，排序去重后在均匀网格上线性插值。这里的代码是重新编写的，PDF 解析换成了 pdfminer.six，校准改为对全部刻度做最小二乘拟合。其中找框边、找刻度和重采样几步与原脚本做法相近，按 MIT 许可附上原声明：

```text
MIT License

Copyright (c) 2026 Yurun Zi

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

`data/` 里没有任何来自 alcedo-film-lab 的数值。

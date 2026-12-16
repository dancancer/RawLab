# A0c 位图图表数字化采样方案（待审批，未执行）

- **日期**：2026-12-16
- **前置依赖**：A0a（已合入）与 A0b（10 份矢量手册已完成数字化与交叉核对）
- **状态**：**仅设计方案，等待用户批准后再启动 A0c 实现**
- **许可与合规红线**：
  - 仅使用 MIT / BSD / Apache-2.0 协议的依赖：`pdfminer.six`（MIT）、`Pillow`（HPND/MIT-like）、`numpy`（BSD）、`scipy`（BSD）、`scikit-image`（BSD）；**严禁使用 PyMuPDF（AGPL）**。
  - **严禁**引用 `spektrafilm`（`agx-emulsion`）、SMPTE ST 2065 APD/ADX 或 `fispec` 数值作为数据来源。
  - `alcedo-film-lab`、`spectral_film_lut` 与缓存的 2010/2015 旧版矢量手册（`kodak-h1-5203-2015-07`、`harman-hp5-plus-2010`、`harman-delta-400-2010`）**仅作 `crosscheck` 交叉比对**，不写入 `data/*.json` 的 `provenance`。

---

## 1. 目标范围与 PDF 栅格图像清点

A0c 覆盖 **11 份纯位图手册 + 1 份混合手册（`fujifilm-af3-036e` 的非光谱敏感度位图图表）**，共 **12 个 PDF 文档、12 种材料**。以下全部图像元数据均通过 `pdfminer.six` 实测提取（`LTImage.srcsize`、`bbox`、`colorspace`、`stream.get_filters()`）：

| `doc_id` | 材料 (`material_id`) | 页码 | 图表与图像流 | 分辨率 (px) | 实测 DPI | 位深 / 色彩空间 | 压缩编码 | 处理分组 |
| :--- | :--- | :---: | :--- | :---: | :---: | :---: | :--- | :--- |
| `kodak-h1-5203-2026-03` | `kodak-vision3-50d-5203` | p3, p4 | `Im0..Im2` (p3/p4, 共 5 张主体图 + 小图) | `587×562` ~ `768×723` | 220–261 | 8-bit `DeviceRGB` / Indexed | `FlateDecode`（无损） | Group 1 |
| `kodak-h1-5213-2026-03` | `kodak-vision3-200t-5213` | p3, p4 | `Im0..Im2` | `587×538` ~ `757×642` | 219–257 | 8-bit `DeviceRGB` / Indexed | `FlateDecode`（无损） | Group 1 |
| `kodak-h1-5207-2026-03` | `kodak-vision3-250d-5207` | p3, p4 | `Im0..Im2` | `587×557` ~ `737×749` | 213–257 | 8-bit `DeviceRGB` / Indexed | `FlateDecode`（无损） | Group 1 |
| `kodak-h1-5219-2026-03` | `kodak-vision3-500t-5219` | p3, p4 | `Im0..Im2` | `587×574` ~ `782×715` | 220–246 | 8-bit `DeviceRGB` / Indexed | `FlateDecode`（无损） | Group 1 |
| `fujifilm-af3-0258e-2020-02` | `fujifilm-acros-100-ii` | p3 | `Im7..Im10` (特征/光谱/MTF/粒度) | `808×769` ~ `913×652` | 300 | 8-bit `DeviceCMYK` / Indexed | `FlateDecode`（无损） | Group 1 |
| `fujifilm-af3-036e` | `fujifilm-provia-100f`（补充位图） | p6 | `Im58..Im61`(特征4层), `Im62`(MTF), `Im63..Im66`(染料4层) | `941×767` ~ `1004×886` | 300 | **1-bit CMYK 分色蒙版** | `CCITTFaxDecode`（无损） | **Group 2** |
| `fujifilm-af3-0221e2` | `fujifilm-velvia-50` | p8 | `Im13..Im16` (特征/光谱/MTF/染料) | `1762×1476` ~ `1896×1702` | 600 | **1-bit 黑白二值** | `CCITTFaxDecode`（无损） | **Group 3** |
| `kodak-h1-2383-2026-08` | `kodak-vision-2383` | p4, p5 | `Im0..Im2`(p4), `Im0..Im1`(p5) | `412×402` ~ `577×593` | **120–182** | 8-bit `DeviceRGB` / Indexed | `FlateDecode`（偏糊缩放） | **Group 4** |
| `harman-hp5-plus-2018-11` | `ilford-hp5-plus` | p1, p5 | `p1 Im3`(sens), `p5 Im7`(char) | `515×264`, `488×344` | **149–170** | 8-bit `DeviceRGB`/Indexed | **`DCTDecode` (JPEG)** | **Group 4** |
| `harman-delta-400-2018-11` | `ilford-delta-400` | p1, p6 | `p1 Im2`(sens), `p6 Im10`(char) | `542×260`, `514×364` | **132–185** | 8-bit Indexed | `FlateDecode`（低分辨率抗锯齿） | **Group 4** |
| `harman-mg-rc-deluxe-2020-10` | `ilford-multigrade-rc-deluxe` | p1, p3 | `p1 Im25`(sens), `p3 Image30..37`(8 级反差) | `423×247` ~ `646×417` | **142–203** | 8-bit `DeviceRGB` | `DCTDecode` / `FlateDecode` | **Group 4** |
| `fujifilm-af3-0250u2-2018-11` | `fujifilm-crystal-archive-type-ca` | p3 | `Image43..46` (光谱/染料；**无特征曲线**) | `660×306` ~ `780×539` | 216–220 | 8-bit `DeviceRGB` | **`DCTDecode` (JPEG)** | **Group 4** |

> 注：以上 12 份中，每页内部文字（轴标签、图例、标题）有时落在 PDF 文本层、有时烧录在图像本身中，需在抽图后用双阶段策略处理。

---

## 2. 总体架构与 `pdf-bitmap` 模块设计

在 `tools/film-data/film_data/` 中新增平行模块 `bitmap_extract.py`、`bitmap_calibrate.py`、`bitmap_digitize.py`（或合并为 `bitmap.py` + 与 `digitize.py` 共享重采样/单调性/schema 校验），保持与 `pdf-vector` 相同的严格原则：

1. **原始光栅直取（禁止整页光栅化重采样）**：
   - 使用 `pdfminer.six` 定位页面内容流/布局树中的 `LTImage` 对象及其 PDF 流，直接按原始像素宽高解码为 `PIL.Image`（`CCITTFaxDecode` / `FlateDecode` / `DCTDecode` / `Indexed` 调色板展开为 RGB 或保留原始分色蒙版），**不经过 `pdftoppm` 整页重采样**，避免二次插值引入的像素偏移。
   - **例外**：当图表边框或刻度文字位于 PDF 矢量层而非嵌入位图内部（混合图文叠加，需核对 `bbox` 映射），使用 `LTImage.bbox` 将位图像素坐标 `(px, py)` 精确仿射映射到 PDF 页面点坐标，再对矢量坐标执行相同的轴标注核对。
2. **数据契约隔离**：
   - 仅允许 `method: "pdf-bitmap"` 用于上述 12 份无矢量路径的图表，**不得放宽 `pdf-vector` 的任何现有容差**（`WAVELENGTH_TOLERANCE = 0.5`、`DEFAULT_TOLERANCE = 0.005`、`MONOTONIC_NOISE = 0.01` 保持不变）。
   - 为 `pdf-bitmap` 单独设定有物理依据、按 DPI 上界的容差模型（详见第 4 节）。

---

## 3. 四类数据源的精细化提取策略

### Group 1：高对比度无损 RGB/CMYK 图表（Vision3 5203/5213/5207/5219、Acros 100 II）
- **图像特点**：213–300 DPI 无损 `FlateDecode`，曲线颜色与网格、文字颜色明显可分（如 Vision3 的蓝/绿/红曲线与黑灰网格；Acros 的蓝/品红/青色开发时间曲线或单黑 MTF/粒度曲线）。
- **提取流程**：
  1. **色相/色度掩码分割**：转换至 `Lab` / `HSV` 空间，在 `charts/<doc_id>.json` 中为每条曲线声明预期颜色（`approx_rgb` + 欧氏色差半径），优先去除无彩色的网格/框线/文字像素。对于单色黑曲线（如 MTF、Acros 特征曲线组），在剥离垂直/水平网格线与图例框 ROI 后，按连通域 / 切线连续性分离。
  2. **网格线与黑字遮挡剔除**：利用全图行/列投影峰值精确标定内部网格线位置；仅屏蔽曲线交叉/网格交点处的 1–2 px 缺口，不破坏曲线主干。
  3. **亚像素中心线提取**：在掩码范围内按列做高斯加权质心（`y_c(x) = sum(y * w(y)) / sum(w(y))`），其中权重 `w(y)` 取曲线颜色置信度（距背景色距离），对近似竖直陡峭段（如 Kodak 580 nm 青形成层陡坡，`|dy/dx| > 2`）切换为**沿法向/行向扫描**，避免列扫描丢失陡壁采样精度。
  4. **交叉处解耦**：当两条同色或相近色曲线相交时，根据交叉区前后各 5–10 px 窗口的二阶平滑切线外推配对（若为异色曲线，则颜色通道掩码已天然正交分离）。

### Group 2：Provia 100F（`fujifilm-af3-036e` p6）四层 1-bit `CCITTFaxDecode` 分色提取
- **关键发现**：`fujifilm-af3-036e` 第 6 页的**特征曲线 (`Im58..Im61`, 1004×886)** 与 **光谱染料密度 (`Im63..Im66`, 972×734)** 并非混在一起的单张 RGB 图，而是分别以 **4 张完全对齐的 1-bit `CCITTFaxDecode` 二值分色图（对应 K/C/M/Y 油墨版）** 叠加嵌入同一 `bbox`！MTF (`Im62`, 941×767) 为单层 1-bit 图。
- **提取优势与方案**：
  - 直接从 PDF 内容流读取同一 `bbox` 下各 `LTImage` 及其图形状态颜色/绘制顺序，**逐层提取独立的 1-bit 二值曲线掩码**，从物理源头上彻底消除色彩分割误差与多曲线交叉遮挡（如 Provia 特征曲线 B/G/R 重叠区、染料曲线底部重叠尾段）。
  - 外框与刻度网格位于黑色 (`K`) 层，其余 3 层分别为 R/G/B（或 Y/M/C）单条干净曲线，仅做行/列质心扫描与微小断点桥接即可达到近矢量精度。

### Group 3：Velvia 50（`fujifilm-af3-0221e2` p8）600 DPI 单色二值细化与线型分离
- **图像特点**：1762×1476 ~ 1896×1702 @ 600 DPI 1-bit `CCITTFaxDecode`（纯黑白，无彩色区分）。特征曲线中 R（实线）、G（点划线）、B（虚线）在中部高度重合/贴近；光谱敏感度与染料密度中有嵌图文字标注（`Blue Sensitive Layer`、`Yellow` 等）。
- **提取流程**：
  1. **框与网格精确剥离**：在 600 DPI 二值图上通过长直线形态学开运算（长度 > 40% 框宽/框高）精确抽取水平/垂直网格线位置并从曲线候选掩码中扣除（保留交点像素先连通后修剪，防止曲线被网格切断）。
  2. **嵌图文字与图例框屏蔽**：根据 `charts/<doc_id>.json` 中声明的 `mask_boxes`（图例框及标签文字矩形，在叠图上明示阴影区域）与小连通域面积过滤，去除图表内印刷说明文字与标号字符。
  3. **骨架提取与分支追踪**：使用 `skimage.morphology.skeletonize` 提取 1 px 宽中心骨架，构建端/分叉节点图（graph）；依据切线连续性穿过 `T`/`X` 分叉与短虚线间隔（点划线、虚线按最大间隙阈值连接相邻共线片段），按线型占用率（solid vs dashed duty cycle）及已知端序标记曲线归属（并在重叠合并段记录共享路径区间）。

### Group 4：低分辨率、模糊与 JPEG 压缩图表（Vision 2383、Ilford HP5+/Delta 400/MG RC、Crystal Archive CA）
- **主要难点**：
  - `kodak-h1-2383-2026-08`：120–182 DPI，`FlateDecode`（典型 412×402 ~ 577×593 px）。按 120 DPI 计，1 px 对应约 `0.015–0.025` 密度或 `1.5–2.0 nm` 波长。
  - `harman-hp5-plus-2018-11` & `harman-mgrc-2020-10` & `fujifilm-af3-0250u2-2018-11`：`DCTDecode`（JPEG 有损压缩，边缘存在振铃噪声和色度 4:2:0 模糊，约 142–220 DPI）。
  - `harman-delta-400-2018-11`：132–185 DPI 无损但低像素高度（感光度仅 542×260 px）。
- **去模糊与防锯齿设计**：
  1. **禁止硬二值阈值化**：在 120–170 DPI 下硬阈值会产生 `±0.5 px` 以上的台阶跳变，直接破坏特征曲线单调性。改用**亚像素连续脊线提取（Sub-pixel Ridge Centroid）**：
     - 对彩色图计算到网格/背景色（白底灰线）的色差/亮度响应图；对 JPEG 仅施加极轻度的双边滤波（`sigma_spatial=0.8` 抑制振铃且不模糊曲线中心），绝不做大核高斯模糊以免偏移不对称肩/趾部位置。
     - 沿局部曲线窗口做二阶抛物线拟合 / 强度加权质心 (`centroid_y = sum(y * R(y)) / sum(R(y))`)，实现 ~`0.15–0.25 px` 亚像素定位精度。
  2. **交叉与贴边先验处理**：
     - Vision 2383 特征曲线/染料曲线中，如 `cyan`/`magenta`/`yellow` 高斜率交汇处通过色彩距离分离；与 A0b 矢量版 `2393` 一致，检查短波端是否存在低于底框的 UV 独立尾段，若被框截断则在 `ignore_boxes` 记录原因，不做外推补全。
     - Ilford MG RC Deluxe 共 8 张分反差号曲线图（p3 `Image30..37`）与 HP5+/Delta 400 多显影时间曲线图：与 Tri-X/MGFB 相同，采用色相/灰度及起点/肩部顺序分离，并显式记录显影液/稀释比条件。
     - Ilford HP5+ / Delta 400 / MG RC 光谱敏感度（楔形光谱图，p1）：与 MGFB Classic 一致，纵轴无绝对对数灵敏度数字刻度（仅有等距网格），标注 `label_check: {"enabled": false, "reason": "..."}` 与相对归一化说明。

---

## 4. 坐标标定、容差预算与单调性规则（`pdf-bitmap`）

为防止掩盖真正的坐标错位或错误提取，`pdf-bitmap` 遵守“由物理像素分辨率推导”的严格容差边界，并与 `pdf-vector` 隔离：

1. **像素域框线与刻度标定**：
   - 在 `approx_frame`（支持图像像素坐标或页面点坐标）内通过 1D 投影梯度极大值亚像素精确定位四条框边及全部内部网格线/刻度线。
   - 最小二乘线性拟合 `pixel -> axis_value`，检查每个刻度的线性残差；容差上限按图像物理尺度决定：
     - 像素定标残差 `<= max(vector_tol, 0.75 px * scale_per_px)`（例如在 150 DPI、200 px 宽的光谱图上 `0.75 px` 约 `1.8 nm`；特征曲线约 `0.015` 密度），且硬性封顶（`wavelength <= 2.0 nm`、`density/log_exposure <= 0.025`）。
   - **轴文字核对 (`label_check`)**：若数字位于 PDF 文本层，直接复用 `calibrate.check_tick_labels`（利用 `LTImage.bbox` 将像素刻度映射到页面坐标核对）；若数字烧录在位图中（无文本层），必须在 `charts/<doc_id>.json` 中如实声明 `"enabled": false` 与原因，并在审核叠图上**显式绘制像素刻度数字校准标记**供人工 100% 目检。
2. **重采样与单调性噪声预算**：
   - 与 `pdf-vector` 使用完全相同的输出网格步长（波长 `1.0 nm`、曝光量 `0.01 log10 lux·s`、空间频率 `1.0 cycles/mm`），不外推、不做全局平滑掩盖特征拐点。
   - `pdf-bitmap` 特征曲线的 `BITMAP_MONOTONIC_NOISE` 按 `0.75 px * (y_span / frame_height_px)` 与 `0.025` 取较小值作为像素量化抖动容限（仍严格拦截真实反转或错认曲线）；超出部分同样必须声明可审计的 `monotonic_exception`（含 `max_drop`、区间和原因）。
3. **`provenance` 扩充字段**：
   - `method`: `"pdf-bitmap"`
   - `source_image`: `{"page": int, "image_name": str, "width_px": int, "height_px": int, "dpi": [float, float], "filter": str}`
   - `tick_labels`: 沿用现有格式（文本层核对记录或明确 `skipped` 原因）
   - `max_tick_residual`: `{"x": float, "y": float}`
   - 保留 `inferred_rules: []` 在 A0 阶段为空，确保位图提取数据 100% 源自原始 PDF 光栅，不混入任何推断规则。
4. **可视化复核叠图 (`overlay`)**：
   - 在 `.cache/tmp/film-data/overlays/` 生成高对比 SVG/PNG 叠图：底图嵌入原始无缩放 PDF 光栅图像（`pixel-exact`），叠加青色定标框、红色刻度拟合误差、白色掩码遮罩框（图例/文字屏蔽区）、提取的亚像素中心线以及最终重采样网格点，所有结果均须逐张人工/视觉核查通过。

---

## 5. 特殊缺失数据处置：Fujifilm Crystal Archive Type CA (`fujifilm-af3-0250u2-2018-11`)

经 A0a 对全部 8 份 Fujifilm Crystal Archive 系列公开手册核查，包括目标文档 `AF3-0250U2` 在内的所有 Crystal Archive 手册均**只公布光谱染料密度与光谱敏感度曲线，从未公布过特征曲线（Characteristic Curves）**。
- **A0c 执行原则（严禁虚构出处）**：
  - A0c 对 `fujifilm-af3-0250u2-2018-11` **仅数字化其真实存在的两张图**（Spectral Dye Density、Spectral Sensitivity），写入 `tools/film-data/data/fujifilm-crystal-archive-type-ca.json`（`inferred_rules: []`），**不在 A0c 伪造特征曲线**。
- **A1 阶段后续处置建议（待 A1 单独确认）**：
  - RA-4 彩色放大相纸均遵循统一的 RA-4 工艺规范；在 **A1（拟合与补全）** 阶段，通过显式记录 `inferred_rules`（例如引用同类 RA-4 相纸 `kodak-endura-premier` 的参考特征曲线形态并结合手册标称反差参数，或由用户确认是否仅提供染料+感光度或显式代理特性曲线）完成物理建模闭环。

---

## 6. 交叉验证与交付门禁

1. **`check --reproduce` 确定性**：A0c 算法不得包含随机种子或非确定性浮点顺序；重跑 `digitize` 后 `tools/film-data/data/*.json` 须实现**逐字节完全复现**。
2. **`crosscheck` 三路交叉核对（仅写 `.cache/tmp/`）**：
   - 与 `alcedo-film-lab`、`spectral_film_lut` 比对 Vision3 50D/200T/250D/500T、2383、Velvia 50、Provia 100F、Acros 100 II 等。
   - **额外矢量旧版交叉核对**：使用已缓存在 `.cache/shared/film-data/pdfs/` 的 2015 年 Vision3 矢量手册及 2010 年 Ilford HP5+/Delta 400 矢量手册作为**纯交叉核对参照系**（仅报告差异，严禁将 2010/2015 矢量数据替代 2018/2026 权威数据源）。若 2026/2018 位图与 2015/2010 矢量在有效区内偏差超出密度 `0.05` 或对数感光度 `0.10`，逐项人工核查是否为版本修订差异或提取偏差。
3. **单测覆盖**：围绕 Group 1–4 合成带 JPEG 压缩/网格交叉/分色蒙版/600 DPI 虚线骨架的测试图像，确保每个分支均可稳定回归测试。
4. **待用户决策确认项**：
   - 确认是否批准以上 Group 1–4 提取方案与 `pdf-bitmap` 独立容差策略；
   - 确认 Crystal Archive Type CA 特征曲线在 A0c 留空、延后至 A1 用显式 `inferred_rules` 处理。

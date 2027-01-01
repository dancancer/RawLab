# `lutools` (`sony2fuji`) Engine & CLI Reference

RawLab 跨平台 C++17 核心图像处理引擎、C ABI 动态/静态库及命令行工具（`sony2fuji`）。
Cross-platform C++17 RAW/raster processing core, C ABI libraries (`sony2fuji_core` / `sony2fuji`), and `sony2fuji` CLI.

- **许可 / License**: GPL-3.0-or-later（含根目录 `LICENSE-ALIYUN-RUM-EXCEPTION` 例外说明）。
- **核心文档 / Specifications**:
  - [`docs/color-contract.md`](docs/color-contract.md) — SDR 去马赛克、捕获锐化、OkLCh 色域映射、Rendered DNG、GPU 降噪契约
  - [`docs/hdr-color-contract.md`](docs/hdr-color-contract.md) — HDR 双平面与 `rawlab_hdr` (`1..10`) 契约
  - [`docs/edit-json.md`](docs/edit-json.md) — 编辑配方 Schema (`1..29`)、`CanonicalEditState` 与 `RFB1` TLV 线协议
  - [`docs/processing-version.md`](docs/processing-version.md) — SDR 处理版本 (`1..5`) 兼容性参考
  - [`docs/camera-input-profile.md`](docs/camera-input-profile.md) — WP4 场景线性 `.dcp` 与内嵌 DNG 输入配置文件契约
  - [`docs/processing-concurrency.md`](docs/processing-concurrency.md) — 会话锁、CPU 线程池、协作式取消与缓存同步
  - [`docs/x3f-rendering.md`](docs/x3f-rendering.md) — Sigma X3F `normal-v1` / `legacy` 渲染契约

---

## 1. 源码分层架构 / 8-Layer + Analog Architecture (`lutools/src/`)

由 [`lutools/tools/verify_arch_dag_map.py`](tools/verify_arch_dag_map.py) 强制校验单向依赖 DAG：

| 层级 / Layer | 目录 | 职责范围 / Responsibilities |
| :--- | :--- | :--- |
| 1 | [`src/base/`](src/base/) | 内存预算、CPU 执行器 (`CpuExecutor`)、取消门闩、LRU 解析缓存 (`ParsedResourceCache`)、SIMD/SHA-256 与公共类型 |
| 2 | [`src/platform/`](src/platform/) | 文件锁、主机物理内存准入 (`host_memory_budget`, `sdr_memory_admission`)、UTF-8 NFC 路径规范化 |
| 3 | [`src/codecs/`](src/codecs/) | `raw/`（LibRaw、双去马赛克、`capture_sharpening`、`rendered_dng`、`x3f_processor`）、`hdr/`（Ultra HDR JPEG、Gain-map HEIF、Apple/Portable HDR I/O）、`raster/`（JPEG/PNG/16-bit TIFF/ICC） |
| 4 | [`src/domain/`](src/domain/) | 纯域数学：`color/`（DCP、LUT、OkLCh、HSL Probe、Scopes）、`tone/`、`geometry/`、`effects/`、`hdr/`、`gpu_plan/`、`recipe/`（Schema 解析与 `RFB1` TLV）、`store/`（SQLite 持久化） |
| 5 | [`src/backends/`](src/backends/) | `cpu_hwy/`（Highway SIMD）、`gpu/{common,metal,gles,d3d11}/`（GPU 着色与条带调度）、`ai/`（Core ML / DirectML / Linux GPU `Ansel`、`DualDn` 与 `NAFNet` 硬件 AI 降噪） |
| Plugin | [`src/analog/`](src/analog/) | 胶片乳剂与光学柔光引擎（`RAWLAB_ANALOG_LINKED=1` 静态编入核心） |
| 6 | [`src/pipeline/`](src/pipeline/) | `sdr/`、`hdr/`、`tether/` 会话级渲染状态与管线编排 |
| 7 | [`src/ffi/`](src/ffi/) | 对外稳定 C ABI 实现（[`sony2fuji_c.h`](include/sony2fuji/ffi/sony2fuji_c.h)、[`sony2fuji_hdr.h`](include/sony2fuji/ffi/sony2fuji_hdr.h)） |
| 8 | [`src/cli/`](src/cli/) | `sony2fuji` 命令行与结构化 JSON Agent 接口 |

---

## 2. 构建与测试 / Build & Test

### 2.1 快速构建与测试（macOS）

```bash
bash lutools/build.sh
bash lutools/test.sh
```

直接 CMake 构建（可选开启 AI 降噪、X3F 等选项）：

```bash
cmake -S lutools -B lutools/build \
  -DBUILD_TESTING=ON \
  -DSONY2FUJI_ENABLE_GPU=ON \
  -DSONY2FUJI_ENABLE_X3F=ON
cmake --build lutools/build -j
ctest --test-dir lutools/build --output-on-failure
```

| 关键 CMake 选项 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `SONY2FUJI_ENABLE_GPU` | `ON` | 启用 Metal (Apple) / D3D11 (Windows) / OpenGL ES (Android / Linux) GPU 加速 |
| `SONY2FUJI_ENABLE_X3F` | macOS `ON`，其余 `OFF` | 链接固定版本 `x3fuse-core` Rust 桥接库（交叉编译需显式提供 `RAWLAB_X3F_RUST_TARGET`） |
| `SONY2FUJI_ENABLE_AI_DENOISE` | `OFF` | 启用硬件 GPU AI 降噪（Desktop 端需配套 `ONNXRUNTIME_ROOT` / DirectML / Core ML） |
| `SONY2FUJI_REQUIRE_EMBEDDED_METAL` | `OFF` | 若缺少预编译 Metal `.metallib` 则使构建失败（Release 打包设为 `ON`） |

> 外部资产检查：测试与构建前可通过 `python3 scripts/assets/prepare.py --group all --check` 核验/准备外置夹具资产。

---

## 3. CLI (`sony2fuji`) 常用接口 / CLI Reference

### 3.1 直接渲染模式

```bash
# 无 LUT 输出 sRGB 参考 JPEG
sony2fuji input.ARW -o output.jpg --no-lut

# 应用 3D LUT 并指定 16-bit TIFF 压缩与广色域导出
sony2fuji input.ARW -l lutools/tests/fixtures/golden-flog2-look.cube \
  -o output.tiff --format tiff --tiff-compression deflate --color-space display_p3

# 渲染为 16-bit 线性 Rendered DNG
sony2fuji input.ARW -l lutools/examples/lut-contracts/identity.cube -o output.dng --format dng
```

关键选项：`--format {jpeg,png,dng,tiff,tif}`、`--tiff-compression {deflate,zip,lzw}`、`--color-space {srgb,display_p3,adobe_rgb,prophoto_rgb}`、`--raw-exposure {scene,preview,sensor}`、`--gpu {auto,off,force}`、`-q/--quality <1-100>`、`--auto-wb` / `--camera-wb`、`--exposure <EV>`、`--include-location`、`--include-serial-numbers`。

### 3.2 配方、分析与 Agent JSON 模式

```bash
sony2fuji --recipe edit.json --print-recipe --json
sony2fuji --recipe edit.json --json
sony2fuji --recipe edit.json --ai-denoise quality --ai-strength 0.75 --json
sony2fuji --recipe edit.json --preview preview.png --long-edge 1600 --json
sony2fuji --recipe edit.json --analyze --sample 0.5,0.5,center --json
sony2fuji --input photo.ARW --analyze --json
sony2fuji --input photo.ARW --analyze --agent-scopes --json
sony2fuji --auto-adjust photo.ARW [--scene night] [--preview auto.png --long-edge 1600] --json
sony2fuji --recipe edit.json --print-transfer --json
sony2fuji --capabilities --json
sony2fuji --info photo.ARW --json
sony2fuji --import-xmp preset.xmp [--output-look out.cube] [--save-preset] --json
sony2fuji --probe-input-profile camera.dcp [--input photo.ARW] --json
sony2fuji --list-dng-profiles photo.dng --json
```

`--auto-adjust` 只建议参数，不改照片和编辑记录：

- `result.edits` 可直接作为配方的 `edits`；`result.recipe` 是完整起点配方，补上 `output` 即可渲染或导出（配方里 `highlights` 正值为压暗）。
- `result.notes` 逐项给出 `field`、`confidence`、`reason_code` 和中文理由；`result.changed` 为 `false` 表示照片保持原样。
- `--scene` 可选 `auto`、`night`、`sunset`、`silhouette`、`snow`、`stage`、`high_key`、`low_key`、`backlit`；不给提示时自行判断。
- `--ai-denoise <quality|fast>`（配套 `--ai-strength <0..1>`、`--ai-model-dir` / `RAWLAB_AI_MODEL_DIR`、`--ai-cache-dir`）仅在硬件 GPU 上运行 SDR RAW 配方（`--recipe`、`--preview`、`--analyze`、`--worker`），无可用 GPU 或模型时明确报错，不静默回退 CPU。
- 普通 X3F 不估白平衡；拿不准有没有偏色时返回 `white_balance_uncertain`，不校正；HDR 图像返回 `unsupported`。

---

## 4. 跨端打包脚本 / Platform Packaging

- iOS XCFramework 集成参考：[`lutools/platform/ios/README.md`](platform/ios/README.md)
- X3F Rust 桥接文档：[`lutools/x3f-bridge/README.md`](x3f-bridge/README.md)
- AI 降噪模型导出与校准参考：[`lutools/tools/dualdn/README.md`](tools/dualdn/README.md)

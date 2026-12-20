# DualDn / Restormer AI 降噪导出与原生验证参考

定义 `lutools/tools/dualdn/` 模型导出脚本、运行时模型目录布局、传感器标定域及 C++/ONNX/Core ML 验证入口。

- 脚本目录：[`lutools/tools/dualdn/`](.)
- 原生运行时实现：[`lutools/src/backends/ai/`](../../src/backends/ai/)
- CMake 测试配置：[`lutools/cmake/ai-denoise.cmake`](../../cmake/ai-denoise.cmake)

---

## 1. 脚本矩阵

| 脚本 | 职责 |
| :--- | :--- |
| [`export.py`](export.py) | 基于固定上游权重导出 `raw.onnx`、`isp.onnx`、`rgb.onnx` 与标准包结构 |
| [`export_optimized.py`](export_optimized.py) | 导出代数等价优化的 FP16 Core ML / ONNX 候选模型（`FastBiasFreeLN` + `FastGDFN`）：`dualdn_320`/`256`、`restormer_320`、`ansel_480`、`nafnet_w32_512`/`_320`、`nafnet_w64_512` |
| [`export_coreml.py`](export_coreml.py) | 导出 Apple Core ML `.mlmodelc` 模型包与元数据清单 |
| [`export_restormer.py`](export_restormer.py) | 导出 Restormer real-sRGB v1.0（MIT）模型与 replay 夹具 |
| [`check_real_tensors.py`](check_real_tensors.py) | 使用真实 16-bit RAW 裁剪（`1280x1280` -> `640` tile）对比 PyTorch 与 `native-runner` 的数值等价性 |

---

## 2. 运行时包布局与设备端路径

原生加载器（[`model_package.cpp`](../../src/backends/ai/model_package.cpp)、[`dualdn_cache.cpp`](../../src/backends/ai/dualdn_cache.cpp)）校验模型包目录下的 `manifest.json`、权重图（ONNX / `.mlmodelc`）及 SHA-256 完整性：

| 平台 | 运行时缓存目录 |
| :--- | :--- |
| macOS / Apple | `~/Library/Caches/RawLab/DualDn` |
| Windows | `%LOCALAPPDATA%/RawLab/DualDn` |

> **硬件 GPU 强制约束**：AI 降噪在生产与门禁路径中**仅在硬件 GPU 后端（Core ML ANE/GPU 或 DirectML）运行**，禁止静默回退到慢速 CPU 神经网络推理。

---

## 3. 噪声标定域（`noise_profile.cpp`）

当前线性传感器噪声系数 `var(x) = k * x + b` 的生产标定域来自 [`lutools/src/backends/ai/noise_profile.cpp`](../../src/backends/ai/noise_profile.cpp)（ILCE-7CM2 `14-bit` `7008x4672` 实测域，相邻锚点间按对数 ISO 插值；超域或非 Bayer/X-Trans 回退至 `estimateRawNoise()`）：

| ISO 标定锚点 | `k` | `b` |
| :--- | :--- | :--- |
| `100` | `1.4017175356283488e-05` | `4.012456627349693e-09` |
| `800` | `0.00011384917115434277` | `2.2385292275415084e-08` |
| `3200` | `0.0004553081677833925` | `3.6243917036353184e-07` |
| `12800` | `0.0018241977770013236` | `5.150549402363373e-06` |

> 注意：`check_real_tensors.py` 中传入的 `{k, b}` 仅作为跨后端数值一致性测试输入，**不**扩大产品允许的标定域（超域机身/高 ISO 不应外推为正式标定支持）。

---

## 4. 构建与原生验证

```bash
# 启用实验性 AI 降噪构建（Desktop）
cmake -S lutools -B lutools/build-ai \
  -DBUILD_TESTING=ON \
  -DSONY2FUJI_ENABLE_AI_DENOISE=ON \
  -DONNXRUNTIME_ROOT=/path/to/onnxruntime \
  [-DRAWLAB_DUALDN_TEST_PACKAGE=/path/to/package] \
  [-DRAWLAB_DUALDN_TEST_MODEL=/path/to/replay-model]
cmake --build lutools/build-ai --target dualdn_probe dualdn_onnx_tests dualdn_native_tests dualdn_api_tests

# 运行不含私人大图的 AI 合同测试
ctest --test-dir lutools/build-ai --output-on-failure -L ai
```

真实 RAW 张量对齐检查（需提供本地 Python `torch`/`rawpy`、导出权重与已构建的 `dualdn_native_tests` / `dualdn_onnx_tests`）：

```bash
python3 lutools/tools/dualdn/check_real_tensors.py \
  --source /path/to/dualdn-src \
  --weights /path/to/weights.pth \
  --model-package /path/to/package \
  --cases /path/to/cases.json \
  --native-runner lutools/build-ai/dualdn_native_tests \
  --output /tmp/dualdn-replay-out \
  [--diagnostic]
```

许可证提醒：DualDn / Restormer 上游权重与代码遵循各自开源许可（Restormer 许可副本见 [`lutools/tests/fixtures/restormer-v1-LICENSE.txt`](../../tests/fixtures/restormer-v1-LICENSE.txt)）。

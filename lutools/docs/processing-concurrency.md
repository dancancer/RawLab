# 处理并发模型、取消语义与共享资源同步参考

本文档定义 `lutools` 在多线程宿主（UI 交互、后台导出与并行测试）下的并发边界、取消协议与内部锁分级规范。

## 1. 会话句柄与序列化约束

公开 C API 的 [`sony2fuji_session`](../include/sony2fuji/ffi/sony2fuji_c.h) 由 [`SessionRegistry`](../src/ffi/session_registry.cpp) 与 [`Pipeline`](../src/pipeline/sdr/pipeline.h) 维护状态：

| 对象 / 作用域 | 同步机制 | 行为契约 | 源码位置 |
| :--- | :--- | :--- | :--- |
| `SessionRegistry` | `registry.mutex` + `slot->in_use` | `SessionLease::acquire()` 以非阻塞方式占用 `slot->in_use`；同一 `sony2fuji_session*` 发生并发重入时直接失败（返回 `SONY2FUJI_STATUS_INVALID_ARGUMENT` 或空/默认值），不排队阻塞 | [`lutools/src/ffi/session_registry.cpp`](../src/ffi/session_registry.cpp) |
| 会话销毁 | `slot->in_use` 校验 | `sony2fuji_session_destroy()` 在 `in_use == true` 时拒绝销毁并返回失败 | [`lutools/src/ffi/session_registry.cpp`](../src/ffi/session_registry.cpp) |
| 焦点投影只读入口 | `SessionReadSnapshot::acquire()` | 仅 `sony2fuji_session_project_focus_point()` 使用非独占快照租约，读取共享只读管线状态，不占用 `in_use` | [`lutools/src/ffi/raw_focus_point_c.cpp`](../src/ffi/raw_focus_point_c.cpp) |
| 内部管线状态 | `Pipeline::stateMutex_` | 保护单会话内部的 `runtime_`、`state_`、`rawCache_`、`viewportCache_` 与 `fieldCaches_`；跨会话可并行 | [`lutools/src/pipeline/sdr/pipeline.h`](../src/pipeline/sdr/pipeline.h) |
| 进程内多会话并发 | 每会话独立上下文 | 不同 `sony2fuji_session*` 可从不同线程并发进入；CPU/GPU/X3F 工作池在进程级受控共享 | [`lutools/src/ffi/session_internal.h`](../src/ffi/session_internal.h) |

## 2. CPU 工作池与线程预算

所有像素/行范围并行计算均通过 [`parallelPixelRanges` / `parallelRowRanges`](../src/base/parallel_pixels.h) 路由至 [`CpuExecutor::parallelForRangesWithCap`](../src/base/cpu_executor.h)，不在各算法内私自创建未受控线程池：

| 机制 | 默认行为 | 环境变量覆盖 / 硬上限 | 实现位置 |
| :--- | :--- | :--- | :--- |
| 进程线程预算 (`defaultHardwareBudget()` / `CpuExecutor::budget()`) | `clamp(hardware_concurrency, 1, 8)` | `SONY2FUJI_MAX_THREADS`（硬上限 `64`） | [`lutools/src/base/cpu_executor.cpp`](../src/base/cpu_executor.cpp) |
| Apple CPU 分发 | `dispatch_apply_f`（`QOS_CLASS_USER_INITIATED`） | 同上 | [`lutools/src/base/cpu_executor.cpp`](../src/base/cpu_executor.cpp) |
| 非 Apple CPU 分发 | 进程级单池 `PersistentPool`；`acquireMutex_`（`try_to_lock`）失败或 `inWorker()` 为真时内联执行 | 防止多会话并行时嵌套线程过订阅 | [`lutools/src/base/cpu_executor.cpp`](../src/base/cpu_executor.cpp) |
| OpenCV 线程协调 | 启用 `SONY2FUJI_ENABLE_CHROMA_DENOISE` 或 `SONY2FUJI_ENABLE_WAVELET_DENOISE` 时同步收紧 `cv::getNumThreads()` | 与 `CpuExecutor` 预算一致 | [`lutools/src/base/cpu_executor.cpp`](../src/base/cpu_executor.cpp) |
| X3F Rust Rayon 池 | `rawlab_x3f_set_max_threads()` 维护有界 `bounded_rayon_pool`，默认 `[1, 8]` | `SONY2FUJI_MAX_THREADS`（硬上限 `64`） | [`lutools/x3f-bridge/src/lib.rs`](../x3f-bridge/src/lib.rs) |

## 3. 协作式取消协议

| 组件 | 协议语义 | 实现位置 |
| :--- | :--- | :--- |
| `ProcessingCancellation` / `ProcessingCancellationScope` | 会话入口安装原子一次性门闩 `latch`；宿主回调首次返回非零后 `latch` 持久保持取消态，调用 `checkProcessingCancellation()` 抛出 `ProcessingCancelled`（FFI 映射为 `SONY2FUJI_STATUS_CANCELLED`） | [`lutools/src/base/processing_cancellation.h`](../src/base/processing_cancellation.h) |
| `WorkerCancellationGuard` | 将父线程的取消指针/门闩传播到 `CpuExecutor` 及小波工作线程 | [`lutools/src/base/parallel_pixels.h`](../src/base/parallel_pixels.h)、[`lutools/src/pipeline/sdr/wavelet_denoise.cpp`](../src/pipeline/sdr/wavelet_denoise.cpp) |
| 目标与意图门控 | 当 `outputTarget == Buffer`、`outputTarget == GpuSurface` 或 `intent == Final` 时安装取消回调；`PREVIEW + FILE` 路径显式清空取消上下文（`ProcessingCancellation{}`） | [`lutools/src/pipeline/sdr/pipeline_render.cpp`](../src/pipeline/sdr/pipeline_render.cpp) |
| HDR 会话取消 | `sony2fuji_hdr_cancel_callback` 通过同一取消机制传播至 CPU 与 GPU 条带执行器 | [`lutools/src/ffi/hdr_session.h`](../src/ffi/hdr_session.h) |

主要取消检查点覆盖以下长耗时阶段：
- RAW 解码、双去马赛克与 Rendered DNG：[`codecs/raw/`](../src/codecs/raw/)、`pipeline/sdr/`
- 色度降噪、小波/EAW 降噪：[`pipeline/sdr/chroma_denoise.cpp`](../src/pipeline/sdr/chroma_denoise.cpp)、[`pipeline/sdr/wavelet_denoise.cpp`](../src/pipeline/sdr/wavelet_denoise.cpp)
- 几何重采样与特征采样：[`domain/geometry/photo_geometry.cpp`](../src/domain/geometry/photo_geometry.cpp)
- GPU 条带渲染与调度：[`backends/gpu/common/`](../src/backends/gpu/common/)、[`backends/gpu/metal/`](../src/backends/gpu/metal/)、[`backends/gpu/gles/`](../src/backends/gpu/gles/)、[`backends/gpu/d3d11/`](../src/backends/gpu/d3d11/)
- AI 降噪会话与切片保存：[`backends/ai/ai_session.cpp`](../src/backends/ai/ai_session.cpp)

## 4. 只读共享资源缓存与 GPU / AI 锁分级

| 子系统 | 共享状态 | 同步规则 | 源码位置 |
| :--- | :--- | :--- | :--- |
| 3D LUT / DCP Look / HDR Look 解析缓存 | 8 槽 LRU `ParsedResourceCache<Value, Capacity = 8>` | 文件读取、SHA-256 校验、pinning 与解析全部在 **锁外** 执行；仅 LRU 查找、插入与淘汰持有 `cache.mutex_` | [`lutools/src/base/parsed_resource_cache.h`](../src/base/parsed_resource_cache.h)、[`lutools/src/domain/color/lut_parser.cpp`](../src/domain/color/lut_parser.cpp)、[`lutools/src/domain/color/dcp_look.cpp`](../src/domain/color/dcp_look.cpp)、[`lutools/src/domain/hdr/hdr_look.cpp`](../src/domain/hdr/hdr_look.cpp) |
| Metal 后端 | `MetalPhotoContext` / `MetalContext` 单例、二进制归档与 `StandaloneMetalFilterState::mutex` | 上下文懒初始化持有独立 `mutexPtr`；独立滤波/EAW 状态按持有者互斥 | [`lutools/src/backends/gpu/metal/metal_photo_context.mm`](../src/backends/gpu/metal/metal_photo_context.mm)、[`metal_lut.mm`](../src/backends/gpu/metal/metal_lut.mm)、[`metal_denoise.mm`](../src/backends/gpu/metal/metal_denoise.mm) |
| OpenGL ES 后端 | `sharedDisplay()`、线程局部 EGL 上下文 | 共享 Display 初始化按静态锁同步；LUT 与渲染管线绑定线程局部上下文，无全局 LUT 串行锁 | [`lutools/src/backends/gpu/gles/gles_photo_context.cpp`](../src/backends/gpu/gles/gles_photo_context.cpp)、[`gles_lut.cpp`](../src/backends/gpu/gles/gles_lut.cpp)、[`gles_hdr_context.cpp`](../src/backends/gpu/gles/gles_hdr_context.cpp) |
| Direct3D 11 后端 | `FilterBufferPool`、D3D11 HDR 上下文 `ctx.mutex`、设备账本 `ledger` | 滤镜资源池按 `mutex_` 借还；会话销毁仅释放本会话设备绑定的 Analog GPU 资源（`analogReleaseGpuDevice`） | [`lutools/src/backends/gpu/common/filter_buffer_pool.h`](../src/backends/gpu/common/filter_buffer_pool.h)、[`d3d11_photo_context.cpp`](../src/backends/gpu/d3d11/d3d11_photo_context.cpp)、[`d3d11_hdr.cpp`](../src/backends/gpu/d3d11/d3d11_hdr.cpp) |
| AI 降噪缓存 | 模型目录与元数据缓存 | `dualdn_cache.cpp` 以内部静态互斥锁保护路径与元数据解析；推理仅在硬件 GPU 后端执行 | [`lutools/src/backends/ai/dualdn_cache.cpp`](../src/backends/ai/dualdn_cache.cpp)、[`ai_session.cpp`](../src/backends/ai/ai_session.cpp) |

锁分级约束：所有局部互斥锁（`ParsedResourceCache::mutex_`、GPU 上下文初始化锁、`FilterBufferPool::mutex_`）禁止跨越阻塞式文件 I/O、用户取消回调或外部插件重入，且不得与 `SessionRegistry` 构成环形依赖。

## 5. 验证入口

```bash
bash lutools/test.sh
ctest --test-dir lutools/build-macos --output-on-failure -R "session_boundary|processing_session|processing_cancellation|cpu_parallel_determinism|x3f_parallel"
```

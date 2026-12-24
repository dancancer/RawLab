# RawLab Linux 桌面版架构与开发规划

本规划基于 `origin/development` 的 `v0.18.0` 与 build `35` 基线编写，版本真源见 [`Shared/version.json`](../../Shared/version.json)。规划覆盖 Linux `x86_64` 与 `aarch64` 原生桌面客户端 `RawLabLinux/`、`lutools` 的 Linux EGL `OpenGL ES 3.1` 计算后端适配、`GuiStorePlatform::Linux` 持久化身份、Linux 硬件 GPU AI 推理、相机联机导入，以及离线可复现的 Flatpak 分发方案。

下列仓内上游契约构成本文档的强制约束：

- [架构基线](../architecture/baseline.md)
- [产品与技术演进路线图](../architecture/roadmap.md)
- [lutools 8 层单向 DAG 规格](../architecture/lutools-8layer-dag.md)
- [SDR 色彩与渲染契约](../../lutools/docs/color-contract.md) 与 [HDR 色彩契约](../../lutools/docs/hdr-color-contract.md)
- [Agent IPC v1 契约](agent-ipc-v1.md)
- [Sony Wi-Fi 传图设计](camera-transfer/sony-wifi-design.md) 与 [无线联机实拍设计](camera-transfer/wireless-tethering.md)
- [许可与归属](../reference/licensing.md)

## 架构选型与许可证边界

Linux 桌面版复用 `lutools` C++17 核心与非 Apple 便携编解码链路，包括 `hdr_image_portable.cpp`、`libheif`、`libde265`、`libultrahdr`、`rawlab_lcms`、`SQLite 3.54.1`、Google Highway SIMD 与 Rust `x3f-bridge`。宿主壳选用 Qt 6.11 与纯 C++17 桥接层，避免跨语言编组损耗并保持 `<= 2 DN` 跨端像素一致性。

下表定义七个模块层的选型与代码复用边界：

| 模块层级 | 技术选型 | 架构边界与复用策略 |
| :--- | :--- | :--- |
| UI 表现层 | Qt 6.11 `QtQuick` 与 `QtQuickControls2` 自定义暗色工作台 | Qt 6.10 起支持 `wp-color-management-v1`，原生支持 Wayland 分数缩放与 `TabletHandler` 数位板压感。曲线、直方图与示波器采用自绘节点，不引入纯 GPLv3 附加模块。 |
| 宿主桥接层 | C++17 `QObject` 与 `QAbstractListModel` | 仅调用冻结 C ABI [sony2fuji_c.h](../../lutools/include/sony2fuji/ffi/sony2fuji_c.h) 与 [sony2fuji_hdr.h](../../lutools/include/sony2fuji/ffi/sony2fuji_hdr.h)。高频参数经 `RFB1` 二进制 TLV [params_binary_tlv.h](../../lutools/src/domain/recipe/params_binary_tlv.h) 提交。 |
| 显影与视口渲染 | 后台显影线程运行 `lutools` 离屏 EGL `OpenGL ES 3.1` Compute 管线 | Phase 1 采用双缓冲 `QSGTexture` 上屏。Phase 2 扩展 `DMA-BUF` `EGLImage` 跨上下文零拷贝导入。 |
| 显示色彩管理 | `lutools` 输出 `Display P3` 视口缓冲，按窗口协议分流 | X11 会话通过无插件 `lcms2` 结合 `colord` 或 `_ICC_PROFILE` 烘焙 `65x65x65` `GL_RGB16F` 3D LUT。Wayland 会话对接 `wp-color-management-v1` 避免二次校色。 |
| 硬件 AI 推理 | 收敛于第 5 层 `lutools/src/backends/ai/` | 接入 ONNX Runtime 硬件 GPU 执行后端与可选动态厂商插件。严格禁止 CPU 神经网络推理回退。 |
| 相机联机与导入 | `libgphoto2` USB 有线联机优先，POSIX Socket 复用 `sony_ptpip_c.cpp` | 先交付免配对 USB 联机与读卡导入。再补充已连网络下的 Sony Wi-Fi 选片导入。 |
| 构建与分发 | CMake 构建与 `org.kde.Platform` `6.8` 离线 Flatpak | 静态编译仓内锁定的源码依赖闭包与 Rust `x3f-bridge`。同包内置 `sony2fuji` CLI。 |

### 已否决的备选方案

前期评估排除了四项与现有代码基线冲突的设计方案：

- **否决桌面 `OpenGL 3.3 Core Profile` 与 `QSGRenderThread` 同步渲染。** [gles_photo_context.cpp](../../lutools/src/backends/gpu/gles/gles_photo_context.cpp) 全链路依赖 `#version 310 es` Compute Shader、`std430` SSBO 与 `image2D`，且自建未共享的私有 `EGLContext`。桌面 `OpenGL 3.3` 不支持 Compute Shader。在 Qt 渲染线程同步执行多 Pass RAW 显影会突破 `16 ms` 预算并阻塞界面帧率。
- **否决宿主直接 `#include` `lutools/src/` 私有头文件。** 第 8 层 `cli/` 与现有四端均严格遵循冻结 C ABI 边界。`RawLabLinux/` 直接引入私有核心类会破坏 `R-ROT-2` 单向依赖与 ABI 冻结守卫。同进程 C++17 调用 `extern "C"` 接口本身不存在跨语言序列化开销。
- **否决宿主自建 ONNX 封装与 CPU 推理兜底。** [onnx_graph.cpp](../../lutools/src/backends/ai/onnx_graph.cpp) 已实现分块 `OnnxGraph` 并硬编码拒绝非 `ISP` 图的 CPU 神经网络推理。上游 ONNX Runtime 不提供官方通用的桌面 `VulkanExecutionProvider`。
- **否决在 SQLite 中建立照片目录图库表。** [edit_store_sqlite.h](../../lutools/src/domain/store/edit_store_sqlite.h) 管理的 `Edits/edits.db` 与 `Presets/presets.db` 只存储按文件身份索引的编辑配方、命名快照与预设，不存储文件夹索引或缩略图缓存。

### 许可证与合规红线

Linux 构建必须满足以下三项许可证与合规约束：

- **Qt 6 仅动态链接 `LGPL-3.0-only` 核心模块。** Flatpak 运行时 `org.kde.Platform` 提供的 `QtCore`、`QtGui`、`QtQml`、`QtQuick` 与 `QtQuickControls2` 动态库兼容主仓 `GPL-3.0-only`、[LICENSE-ALIYUN-RUM-EXCEPTION](../../LICENSE-ALIYUN-RUM-EXCEPTION) 与 [LICENSE-RAWLAB-ANALOG-EXCEPTION](../../LICENSE-RAWLAB-ANALOG-EXCEPTION)。禁止引入仅提供纯 GPLv3 或商业许可的 `QtCharts` 与 `QtDataVisualization`。
- **保持无插件版 `lcms2` 配置。** 遵循 [hdr-portable.cmake](../../lutools/cmake/hdr-portable.cmake) 的 `Audit F7` 规则，固定 `LCMS2_WITH_FASTFLOAT=OFF` 与 `LCMS2_WITH_THREADED_PLUGIN=OFF`，避免引入 `GPL-3.0-or-later` 插件许可冲突与外部线程池干扰。
- **严格隔离非商用 AI 权重与闭源加速库。** 遵循 [licensing.md](../reference/licensing.md)，Flatpak 镜像绝不打包 `DualDn` `CC-BY-NC-4.0` 与 `Restormer` 非商用权重，继续沿用应用内显式按需下载与独立许可提示。可选 CUDA 或 ROCm 执行后端采用运行时动态探测，主程序不静态链接闭源库。

## 仓库目录拓扑与治理门禁

Linux 客户端置于顶层目录 `RawLabLinux/`，与 `RawLab/`、`RawLabMac/`、`RawLabAndroid/`、`RawLabWindows/` 保持平级，不引入 `apps/linux/` 目录层级。所有新增源码文件须控制在 `800` 行以内、单函数控制在 `150` 行以内，以满足 `R-ROT-1` [test_source_size_ratchet.py](../../scripts/ci/test_source_size_ratchet.py)。每个目录的直属文件上限为 `40` 个，以满足 `R-ROT-4` [test_directory_topology.py](../../scripts/ci/test_directory_topology.py)。

以下目录结构定义了 `RawLabLinux/` 的模块划分：

```text
RawLabLinux/
	CMakeLists.txt
	README.md
	ThirdPartyNotices.md
	build.sh
	App/
		main.cpp
		PlatformEnvironment.h
		PlatformEnvironment.cpp
	Bridge/
		DevelopController.h
		DevelopController.cpp
		DevelopWorker.h
		DevelopWorker.cpp
		MaskOverlayModel.h
		MaskOverlayModel.cpp
		ScopesModel.h
		ScopesModel.cpp
	Generated/
		AdjustmentFieldSpec.g.h
		AgentPolicy.g.h
		Catalog.g.h
		Strings.g.h
		Version.g.h
	Viewport/
		RawViewportItem.h
		RawViewportItem.cpp
		LinuxColorMonitor.h
		LinuxColorMonitor.cpp
		DisplayLutBaker.h
		DisplayLutBaker.cpp
	Workspace/
		WorkspaceFolderModel.h
		WorkspaceFolderModel.cpp
		ThumbnailCache.h
		ThumbnailCache.cpp
		ExternalStoreWatcher.h
		ExternalStoreWatcher.cpp
	Agent/
		AgentIpcServer.h
		AgentIpcServer.cpp
		DarkroomOrchestrator.h
		DarkroomOrchestrator.cpp
	Tether/
		CameraTetherSession.h
		CameraTetherSession.cpp
		CameraImportStore.h
		CameraImportStore.cpp
		GphotoUsbTransport.h
		GphotoUsbTransport.cpp
		Sony/SonyWifiImportTransport.h
		Sony/SonyWifiImportTransport.cpp
	Qml/
		Main.qml
		workspace/
		controls/
	Packaging/
		xyz.rawlab.RawLab.yml
		xyz.rawlab.RawLab.desktop
		xyz.rawlab.RawLab.metainfo.xml
	scripts/
	tests/
```

### 治理白名单与单一真源生成器

在任何客户端代码入库前，须完成高风险契约文件注册与单一真源生成器扩展。下列 CI 护栏文件属于 [high_risk_paths.py](../../scripts/ci/high_risk_paths.py) 管控范围，修改前必须获得用户明确批准并通过 `R-GOV-1` [test_contract_monotonicity.py](../../scripts/ci/test_contract_monotonicity.py) 独立复核：

- 在 [test_directory_topology.py](../../scripts/ci/test_directory_topology.py) 的 `ALLOWED_TOP_DIRS` 与 `SUBSYSTEM_ALLOWLISTS` 中注册 `RawLabLinux`。
- 在 [test_architecture_boundaries.py](../../scripts/ci/test_architecture_boundaries.py) 的 `MATH_ROOTS` 中加入 `RawLabLinux/`，并将 `.qml`、`.cpp`、`.h` 纳入色彩矩阵与双层像素循环静态扫描，守卫单一数学真源。
- 在 [`affected_platforms.py`](../../scripts/ci/affected_platforms.py) 的 `CLIENT_DIRECTORIES` 中加入 `"RawLabLinux/": "linux"`，并在 [`.github/workflows/ci.yml`](../../.github/workflows/ci.yml) 中接入 Linux 无头构建与契约作业。

仓内 `120` 个调整字段、`6` 种本地化语言、`14` 款大师配方与 `24` 款内置外观由单一真源生成器维护，严禁在 QML 或 C++ 中手工复制常量。须按下列映射为五套生成器新增 C++17 头文件输出目标：

- 扩展 [`scripts/specs/generate.py`](../../scripts/specs/generate.py) 生成 `RawLabLinux/Generated/AdjustmentFieldSpec.g.h`。
- 扩展 [`scripts/specs/generate_agent_policy.py`](../../scripts/specs/generate_agent_policy.py) 生成 `RawLabLinux/Generated/AgentPolicy.g.h`。
- 扩展 [`scripts/localization/generate.py`](../../scripts/localization/generate.py) 生成 `RawLabLinux/Generated/Strings.g.h`。
- 扩展 [`scripts/catalog/generate.py`](../../scripts/catalog/generate.py) 生成 `RawLabLinux/Generated/Catalog.g.h`。
- 扩展 [`scripts/version/generate.py`](../../scripts/version/generate.py) 生成 `RawLabLinux/Generated/Version.g.h`。

运行以下命令校验所有生成器产物与仓库真源同步：

```bash
python3 scripts/specs/generate.py --check && \
	python3 scripts/specs/generate_agent_policy.py --check && \
	python3 scripts/localization/generate.py --check && \
	python3 scripts/catalog/generate.py --check && \
	python3 scripts/version/generate.py --check
```

## 核心子系统设计

五个核心子系统共同决定 Linux 桌面版的交互流畅度、色彩准确度与架构一致性。

### 异步显影线程与 EGL GLES 3.1 零拷贝演进

`RawLabLinux/` 沿用 macOS 与 Windows 的异步显影模型。`lutools` 会话固定运行在独立后台工作线程 `DevelopWorker` 中，绝不在 Qt UI 线程或 `QSGRenderThread` 中执行同步显影。

下列时序图展示了高频滑块拖动、协作取消与异步上屏的线程交互：

```mermaid
sequenceDiagram
	participant UI as UIThread DevelopController
	participant Worker as DevelopWorker lutools Session
	participant Render as QSGRenderThread RawViewportItem
	UI->>Worker: 写入原子 RFB1 增量补丁并递增纪元
	Worker->>Worker: 通过取消回调抢占旧任务并在私有 EGL 上下文执行 GLES 3.1 Compute
	Worker-->>Render: 提交就绪帧缓冲或 DMA-BUF 句柄与 EGLSyncKHR
	Render->>Render: 在 updatePaintNode 交换 QSGTexture 并执行显示色彩映射
```

`lutools` 侧需要完成四项精确适配：

1. 修改 [`lutools/CMakeLists.txt`](../../lutools/CMakeLists.txt)，将 `SONY2FUJI_ENABLE_GLES` 与 `src/backends/gpu/gles/*.cpp` 的编译条件从 `if(ANDROID)` 扩展到桌面 Linux 条件 `UNIX AND NOT APPLE AND NOT ANDROID`，并链接 `OpenGL::EGL` 与 `OpenGL::GLES3`。
2. 修改 [gles_photo_internal.h](../../lutools/src/backends/gpu/gles/gles_photo_internal.h) 与 [gles_photo_context.cpp](../../lutools/src/backends/gpu/gles/gles_photo_context.cpp)，使用 `#ifdef __ANDROID__` 隔离 `<android/log.h>` 与 `__android_log_print`。当 Wayland GBM 驱动不提供 `EGL_PBUFFER_BIT` 时，回退到 `EGL_KHR_surfaceless_context` 创建离屏 `EGLContext`。
3. 在 `DevelopWorker` 中注册 `sony2fuji_session_set_cancellation_callback`。当 UI 线程写入更新的 `RFB1` 原子快照时立即终止过期计算，确保滑块响应稳定在 `60 Hz` 至 `120 Hz`。
4. 分两阶段演进纹理上屏机制。Phase 1 由后台线程渲染视口分辨率缓冲并写入双缓冲主机内存，`QSGRenderThread` 上传为 `QSGTexture`，在 4K 预览长边下上传耗时约 `1 ms` 至 `2 ms`，且无需修改冻结 C ABI。Phase 2 在 [sony2fuji_c.h](../../lutools/include/sony2fuji/ffi/sony2fuji_c.h) 的 `sony2fuji_gpu_surface_kind` 中新增 `SONY2FUJI_GPU_SURFACE_LINUX_DMABUF = 4`，并在 [gles_photo_surface.cpp](../../lutools/src/backends/gpu/gles/gles_photo_surface.cpp) 中通过 `EGL_MESA_image_dma_buf_export` 与 `EGLSyncKHR` 导出纹理描述符。Qt Quick 渲染线程无论运行于 Vulkan RHI 还是 OpenGL RHI，均可直接导入 `DMA-BUF` 实现零拷贝上屏。

### 区分 Wayland 与 X11 的显示色彩管理

根据 [SDR 色彩与渲染契约](../../lutools/docs/color-contract.md)，Stage 8 外观层与 Stage 9 后处理层输出的像素已处于显示目标色域编码空间，而非无界场景线性空间。`RawLabLinux/` 统一请求 `lutools` 以 `TargetGamut::DisplayP3` 渲染视口输出，保留广色域饱和度并避免修改受 `R-GOV-1` 保护的 `lutools` 核心着色器。

`LinuxColorMonitor` 根据 `QGuiApplication::platformName()` 按窗口协议执行分流：

- **X11 会话使用客户端 3D LUT 校准。** 在 `xcb` 平台下优先经 `org.freedesktop.ColorManager` DBus 接口查询当前屏幕绑定的 `.icc` 文件，未配置 `colord` 时回退读取根窗口 `_ICC_PROFILE` 原子。`DisplayLutBaker` 在后台线程调用无插件 `lcms2`，以相对比色与黑点补偿方式烘焙 `Display P3` 至显示器 ICC 的 `65x65x65` `GL_RGB16F` 3D LUT，耗时小于 `15 ms`。`RawViewportItem` 在最终 QSG Fragment Shader 中采样该 3D LUT 并应用微抖动，同时监听 `QWindow::screenChanged` 在跨屏拖拽时自动重建。
- **Wayland 会话优先走合成器色彩协议。** 在 `wayland` 平台下通过 `wp-color-management-v1` 为视口表面声明 `Display P3` 原色与传输函数，由 KDE Plasma 6 或 GNOME 47 及以上版本的合成器完成单次输出映射，杜绝客户端与合成器叠加校色导致的欠饱和。仅当合成器未声明 `wp_color_manager_v1` 或用户在偏好设置中手动指定 `.icc` 文件时，才启用客户端 `colord` 3D LUT。

### XDG 存储身份、热重载与 Agent IPC 接管

`WorkspaceFolderModel` 负责本地目录扫描、只读 `.xmp` 元数据发现与异步缩略图缓存池管理，不向 `edits.db` 写入目录表。编辑态、快照与预设全部通过 `sony2fuji_store_*` C ABI 存取。

核心存储与自动化协同需补齐三项 Linux 适配：

1. 扩展 [gui_store.cpp](../../lutools/src/domain/store/gui_store.cpp) 并新增 `lutools/src/domain/store/gui_store_linux.cpp`，同步登记到 `lutools/tools/verify_arch_dag_map.py` 的第 4 层 `domain/store/` 映射表。定义 `GuiStorePlatform::Linux` 与 `StorePlatform::Linux`，采用规范 UTF-8 路径、字节大小、`st_mtime` 纳秒时间戳、`st_dev` 与 `st_ino` 组合构建稳定文件身份。默认数据目录解析为 `$XDG_DATA_HOME/RawLab`，未设置时回退到 `~/.local/share/RawLab`。
2. 在 `ExternalStoreWatcher` 中通过 `inotify` 与 `QFileSystemWatcher` 监听 `Edits/.edits.notify` 与 `Presets/.presets.notify`。外部变更触发重载前先排空在途异步保存队列，并使用单调递增纪元作废过期提交。
3. 按 [Agent IPC v1 契约](agent-ipc-v1.md) 在 `AgentIpcServer` 中实现基于 Unix Domain Socket 的 JSON-RPC 2.0 接管服务。套接字与发现文件默认存放在 `$XDG_RUNTIME_DIR/rawlab/agent/`，目录权限为 `0700`，套接字权限为 `0600`，未设置运行时目录时回退到 `~/.local/share/RawLab/Agent/`，确保完整路径远小于 Linux 的 `108` 字节 `sun_path` 上限。同步扩展 [ipc_client.py](../../tools/mcp/src/rawlab_mcp/ipc_client.py) 的 `default_ipc_dir` 函数，支持 `sys.platform == "linux"` 自动发现。

### 硬件 GPU 专用 AI 推理后端

所有端侧神经网络推理保持在 `lutools/src/backends/ai/` 第 5 层，复用 [onnx_graph.cpp](../../lutools/src/backends/ai/onnx_graph.cpp) 的分块调度、显存准入与 [ai-denoise.cmake](../../lutools/cmake/ai-denoise.cmake) 构建体系。会话配置强制开启 `session.disable_cpu_ep_fallback = "1"`。当设备缺少可用硬件 GPU 执行后端时，返回 `SONY2FUJI_STATUS_UNSUPPORTED` 并清晰告知用户，不回退到 CPU 推理。

Linux 硬件加速按双层策略推进：

- **基础包跨厂商 GPU 路线。** 优先评估 ONNX Runtime 的 `WebGPU` 执行后端，该后端在 Linux 上通过 Dawn 调用 Vulkan `1.2` 及以上驱动，单份产物可覆盖 Mesa RADV、Mesa ANV 与 NVIDIA 显卡。在启用前必须在实体显卡上通过 `ai_gpu_parity_tests`（用随应用下载的五个网络，对照 CPU 参考，最大差异 `3e-4`）。若 Dawn WebGPU 存在算子缺口或 FP16 数值越界，则在 `NetworkGraph` 抽象下接入纯 Vulkan 推理库 `ncnn` 的 `BSD-3-Clause` 实现。
- **厂商扩展加速路线。** 基于 ONNX Runtime `1.23+` 的 Plugin EP 机制（`RegisterExecutionProviderLibrary` / `OrtEpDevice`）在运行时动态加载可选的第三方硬件 GPU 执行后端插件（例如通过 `RAWLAB_ORT_EP_PLUGINS` 或插件目录加载 NVIDIA CUDA / 其他硬件 GPU 插件，同时排除 ORT `1.23.0` 已移除的内置 ROCm EP），避免基础安装包膨胀至数 GB。
- **运行库版本。** 官方 Linux 版 ONNX Runtime 主包不含 WebGPU，需另装 WebGPU 插件；插件要求 ONNX Runtime `1.24.4` 及以上。Linux 安装包锁定 ONNX Runtime `1.28.3` 与插件 `0.2.1`，版本和校验值写在 [fetch-ai-runtime.sh](../../RawLabLinux/Packaging/fetch-ai-runtime.sh)；其他平台锁定的 `1.23.2` 不用于 Linux 安装包。官方包从 ONNX Runtime `1.29.0`、插件 `0.3.0` 起默认向微软上报处理器型号、设备编号和程序路径等信息，与“编辑全部在本机完成”的承诺冲突，因此打包脚本会拒绝含上报地址的库；以后升级必须改用关闭上报的自编译版本或先确认官方包不再上报。实测 ONNX Runtime `1.27.0` 内置的 WebGPU 在默认 NHWC 布局下对 6、9、18 通道输入的 3×3 卷积会静默算错，而 Ansel 粗网络正好是 6 通道输入；本项目使用 NCHW 布局，设备探测还会实际运行一次这种卷积并核对数值，算错即判为不可用。
- **显卡实测。** 2026-12-24 在 NVIDIA Tesla T10（驱动 `580.196.07`）上用锁定版本实测，五个网络的最大差异为 `2.41e-6`；AMD 与 Intel 显卡尚未实测。`ai-replay-tensors.json` 是为旧版模型的 640 图块生成的，与现在的 320 和 512 图块不匹配，不用于这项验收。
- **显卡绑定限制。** ONNX Runtime 无法证明插件实际跑在哪张卡上：WebGPU 后端忽略传入的设备，由 Dawn 自行选卡；CUDA 后端按枚举顺序编号；OpenVINO 后端会把所有 Intel 显卡对应到它唯一能看见的那张。为保证绝不静默换卡或落到软件渲染，只有当选中的显卡是该后端唯一可能的目标时才启用：WebGPU 要求系统 Vulkan 仅暴露这一张硬件设备且没有同型号显卡；CUDA、TensorRT、MIGraphX 与 OpenVINO 要求系统只有一张对应厂商的显卡。未登记的插件一律拒绝，设备列表会给出具体原因。

### 相机联机与离线 Flatpak 构建闭包

相机接入遵循桌面可靠性优先顺序。第一步通过 `libgphoto2` 的 `LGPL-2.1` 接口实现免配对 USB 有线联机拍摄与存储卡读取，覆盖多品牌相机并避开无线认证碎片化。第二步在 POSIX TCP `15740` 端口上对接 `sony_ptpip_c.cpp`，实现主机连入相机热点或同局域网后的 Sony Wi-Fi 选片导入。相机地址默认取当前网络的网关并由用户确认，与其他客户端一样不做 SSDP 组播发现；开启访问验证的相机经系统 OpenSSH 客户端转发。导入遵循 [Sony Wi-Fi 传图设计](camera-transfer/sony-wifi-design.md) 的原件字节校验与不误标缩略图规则。

离线 Flatpak 清单 `RawLabLinux/Packaging/xyz.rawlab.RawLab.yml` 基于 `org.kde.Platform` `6.8` 构建，须满足三项打包要求：

- **开启 Rust 扩展与 X3F 渲染器。** [x3f.cmake](../../lutools/cmake/x3f.cmake) 默认仅在 macOS 开启 `SONY2FUJI_ENABLE_X3F`。Linux 构建必须显式传入 `-DSONY2FUJI_ENABLE_X3F=ON`，在 Flatpak 清单中声明 `org.freedesktop.Sdk.Extension.rust-stable` 工具链并附带离线 Cargo vendor 源，满足 MSRV `1.88` 要求。
- **使用仓内锁定的源码依赖闭包。** 发行版系统库不包含 RawLab 定制补丁版 `LibRaw 0.22.2` 与 `Adobe DNG SDK 1.7.1`，也常低于 `libtiff 4.7.1` 版本门槛。构建必须开启 `-DSONY2FUJI_BUILD_RAW_DEPS=ON`、`-DSONY2FUJI_BUILD_TIFF_DEPS=ON` 与 `-DSONY2FUJI_BUILD_DENOISE_DEPS=ON`，并传入 `-DLIBRAW_PATH` 与 `-DLIBRAW_CMAKE_SOURCE_DIR`，桌面 Unix 的 Lensfun 通过 `pkg-config` 的 `lensfun >= 0.3.4` 接入 `-DSONY2FUJI_ENABLE_LENSFUN=ON`，复用 [ThirdPartyDeps.cmake](../../lutools/cmake/ThirdPartyDeps.cmake) 的固定哈希源码包与许可证收集流程。
- **收敛沙箱权限并优化 Portal 工作流。** Flatpak 单文件 Portal 授权只映射单个照片描述符，宿主无法自动读取同目录 `.xmp` 或相邻照片。应用交互以目录选择器 `QFileDialog::getExistingDirectory` 作为工作区主入口。清单 `finish-args` 声明以下必要权限：`--socket=wayland`、`--socket=fallback-x11`、`--device=dri`、`--share=network`、`--system-talk-name=org.freedesktop.ColorManager`、`--system-talk-name=org.freedesktop.Avahi` 与 `--filesystem=xdg-run/rawlab:create`。

## 分阶段里程碑与验收门禁

开发拆分为四个可独立合入与独立验收的里程碑，先验证无 UI 核心链路再增量构建桌面界面。

1. **Phase 0 交付 Linux 无头核心、EGL GLES 3.1 与 CLI 闭环。** 不引入任何 Qt 依赖。在 Ubuntu 24.04 打通 `lutools` 全量构建，显式开启 `SONY2FUJI_ENABLE_X3F=ON`、`SONY2FUJI_ENABLE_GLES=ON` 与仓内锁定源码依赖闭包。完成 `<android/log.h>` 条件隔离与 `EGL_KHR_surfaceless_context` 回退。合入 `GuiStorePlatform::Linux` 与 `verify_arch_dag_map.py` 登记。在 Linux CI 跑通 `ctest` 的 CPU 与 GLES `<= 2 DN` 一致性测试、`sony2fuji` CLI 及 `rawlab_mcp` 单测套件。
2. **Phase 1 交付 `RawLabLinux/` 宿主骨架、生成器接入与暗房最小闭环。** 完成经授权的 `R-ROT-4`、`R-ROT-2` 与 `affected_platforms.py` 登记，合入五套生成器的 C++17 头文件输出。落地 `DevelopWorker` 异步显影线程、`RFB1` 增量提交通道与双缓冲 `QSGTexture` 视口。打通文件夹浏览与缩略图条、RAW 与 X3F 与 HDR 基础显影、大师配方、内置外观、RawLab Analog `v26` 胶片模拟，以及广色域 `16-bit` TIFF 与 JPEG 导出。
3. **Phase 2 交付 `v0.18.0` 工作台齐平、`DMA-BUF` 零拷贝与双协议色彩管理。** 合入 `SONY2FUJI_GPU_SURFACE_LINUX_DMABUF` 扩展与 Qt 零拷贝导入。补齐四通道色调曲线、4 锚点专业示波器、`Mask Stack v1` 与 `TabletHandler` 数位板压感、`Spot Heal v1`、命名快照与参考样片分屏对照及 6 类无损检视叠加层。落地 X11 客户端 `lcms2` 3D LUT 与 Wayland `wp-color-management-v1` 色彩管理、`.notify` 热重载、智能暗房助手 v1 及 `agent-ipc-v1` UDS 窗口接管。
4. **Phase 3 交付硬件 GPU AI 推理与相机联机导入（离线 Flatpak/AppImage/deb 打包与许可证审计归入 Phase 4）。** 在 `lutools/src/backends/ai/linux/` 交付 Linux 硬件 GPU AI 后端（默认保持零 CPU 推理回退，发行包须在物理 Linux GPU 上通过 `ai_gpu_parity_tests` 后开启）与 `RawLabLinux` AI 降噪面板及按需模型管理；交付 `libgphoto2` USB 有线联机拍摄/导入与 Sony Wi-Fi 选片原件导入。离线 `.flatpak` 打包、`RawLabLinux/ThirdPartyNotices.md` 全量审计及 GNOME/KDE Plasma 真机启动冒烟在 Phase 4 完成。

### 分层验证与报告矩阵

遵循 [AGENTS.md](../../AGENTS.md) 要求，每个 PR 必须分别报告静态契约、托管无头 CI、本地桌面测试与待检实体硬件签收结果：

| 验证层级 | 执行环境 | 覆盖范围与通过标准 |
| :--- | :--- | :--- |
| 静态契约与卫生门禁 | 任意开发机或 Ubuntu CI | 全量 `scripts/ci` 60 余项守卫、`verify_arch_dag_map.py --strict`、`R-ROT-1`、`R-ROT-2`、`R-ROT-4`、`R-GOV-1`、五套 `--check` 生成器与文档链接零死链。 |
| 托管无头核心 CI | GitHub `ubuntu-24.04` Runner | `lutools` 全功能编译含 `X3F` 与 `GLES`、`ctest` 核心与色彩与降噪套件、`sony2fuji` CLI 批导与 `rawlab_mcp` 协议测试全部通过。 |
| 本地桌面自动化测试 | Linux 桌面构建机 `QT_QPA_PLATFORM=offscreen` | `RawLabLinux/tests/` 的 `DevelopController`、`ExternalStoreWatcher`、`AgentIpcServer`、`DisplayLutBaker` 与 QML 交互测试全部通过。 |
| 实体硬件签收门禁 | 物理 AMD、Intel、NVIDIA GPU 宿主与真机外设 | 物理 GPU 下的 `DMA-BUF` 零拷贝与 AI 推理 `<= 2 DN` 校验、校色广色域显示器 X11 与 Wayland 目视校验、Wacom 数位板压感测试，以及实体 Sony 与 USB 相机原件 SHA-256 校验。 |

运行以下命令分别执行静态契约、核心构建与 MCP 验证：

```bash
python3 -m pytest scripts/ci && \
	python3 lutools/tools/verify_arch_dag_map.py --strict

bash lutools/platform/linux/verify-headless.sh

uv run --project tools/mcp --frozen python -m unittest discover -s tools/mcp/tests
```

## 风险登记与回退预案

下表记录五个已识别的 Linux 平台工程风险、触发信号与确定性回退措施：

| 风险项 | 触发条件与观测信号 | 工程缓解与确定性回退 |
| :--- | :--- | :--- |
| NVIDIA 闭源驱动在 Wayland 下出现多线程 OpenGL 闪烁或黑屏 | 旧版驱动在 Qt OpenGL RHI 跨线程渲染时出现画面撕裂或黑帧 | Phase 2 默认通过 `DMA-BUF` 将纹理导入 Qt Vulkan RHI，彻底移除跨线程 GL 上下文共享。启动器与偏好设置保留 `--platform xcb` 强制 XWayland 回退开关。 |
| Wayland 合成器色彩协议行为不一致导致偏色或二次映射 | 绑定广色域 ICC 后，相同样张在 KDE Plasma 6、GNOME 与 wlroots 合成器间出现饱和度偏差 | 运行时探测 `wp_color_manager_v1` 协议能力。合成器支持时声明 `Display P3` 表面并关闭客户端 ICC 3D LUT。设置面板提供 **系统合成器托管**、**客户端 ICC 校准** 与 **标准 sRGB** 三档显式切换。 |
| 核显驱动 `GL_MAX_SHADER_STORAGE_BLOCK_SIZE` 偏小导致 `200 MP` 原图分配失败 | 高像素 RAW 在集成显卡触发 `GpuCapabilityLimitError` 或 `GL_OUT_OF_MEMORY` | 复用 `lutools` 现有的 `GpuMemoryBudget` `T0`、`T1`、`T2` 分条预算与运行时 OOM 降档重试。`GpuMode::Auto` 在显存不足时自动回退 Google Highway SIMD 路径，不伪装 GPU 成功。 |
| ONNX Runtime Dawn WebGPU 后端在特定算子或 FP16 精度上超差 | `ai_gpu_parity_tests` 报错或驱动编译着色器失败 | 不放宽数值门禁，也不启用 CPU 推理回退。在 `NetworkGraph` 抽象层切换纯 Vulkan `ncnn` 推理实现，并保留可选动态加载外部 CUDA 或 ROCm 执行后端的路径。 |
| Flatpak 沙箱阻断同目录 `.xmp` 读取或 `rawlab_mcp` 窗口接管 | 用户经单文件 Portal 打开 RAW 后未加载同目录 `.xmp`，或外部 MCP 客户端连接不到接管套接字 | 界面主流程引导打开文件夹触发目录级 Portal 授权。Flatpak 清单声明 `--filesystem=xdg-run/rawlab:create` 暴露 UDS 接管目录，并在 `/app/bin` 同包安装 `sony2fuji` CLI。 |

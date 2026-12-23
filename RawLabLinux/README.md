# RawLab Linux

Linux 桌面客户端（Qt 6.8 Quick + C++17），与其他客户端一样只经冻结 C ABI [`sony2fuji_c.h`](../lutools/include/sony2fuji/ffi/sony2fuji_c.h) 调用 `libsony2fuji.so`。架构、目录规划与分阶段里程碑见 [Linux 桌面版规划](../docs/design/linux-desktop-plan.md)。

当前是 Phase 1 骨架：启动后显示一个空的暗色主窗口，用来承接后续的后台显影、视口与暗房面板。尚无发行包，第三方组件见 [ThirdPartyNotices.md](ThirdPartyNotices.md)。

## 构建

依赖：Ubuntu 24.04（x86_64 或 arm64）、CMake 3.21+、Ninja、GCC 13、`uv`（用来运行 `aqtinstall`）、OpenGL 与 zlib 开发包（`libgl-dev`、`zlib1g-dev`）。Ubuntu 24.04 软件源只有 Qt 6.4，`build.sh` 会用 `aqtinstall 3.3.0` 安装官方 Qt 6.8.3。

先构建核心库（同时跑完核心测试），再构建应用：

```bash
bash lutools/platform/linux/verify-headless.sh
bash RawLabLinux/build.sh
```

`build.sh` 读取的环境变量：

| 变量 | 默认值 | 作用 |
| --- | --- | --- |
| `RAWLAB_QT_ROOT` | `.cache/shared/qt` | Qt 安装缓存目录，可跨工作树和多次构建共用；装完写入 `.rawlab-installed` 标记，并发构建用文件锁排队 |
| `RAWLAB_LUTOOLS_BUILD_DIR` | `$RAWLAB_LINUX_BUILD_DIR/core` | 含 `libsony2fuji.so` 的 lutools 构建目录，与 `verify-headless.sh` 默认位置一致 |
| `RAWLAB_LINUX_APP_BUILD_DIR` | `.cache/tmp/rawlab-linux-app` | 应用构建目录，产物为其中的 `rawlab` |
| `JOBS` | `nproc` | 并行编译数 |

## AI 降噪

核心库默认不带 AI，此时面板只说明“此版本未包含 AI 降噪功能”，不提供下载。用 `-DSONY2FUJI_ENABLE_AI_DENOISE=ON` 构建的核心可以直接替换，应用不必重编。

- 模型用 `Shared/ai-models/catalog.json` 里的 `windows-x64` ONNX 包，装在 `<数据目录>/AI/DualDn/<清单摘要>/`；处理结果缓存在 `~/.cache/RawLab/DualDn/`，所选显卡记在 `<数据目录>/ai-denoise.json`。
- `RAWLAB_AI_MODEL_OVERRIDE` 指向本地模型目录时直接使用该目录，不校验也不下载。
- 启动时若没有设置 `VK_LOADER_DRIVERS_DISABLE`，应用会设为 `*lvp*`，让 Vulkan 忽略软件驱动 lavapipe；用户自己的设置优先。

`RAWLAB_AI_SCREENSHOT_DIR=<目录> ./ai_ui_tests` 会顺带保存六种语言下各状态的 1440x920 截图。

## 无头冒烟

```bash
bash RawLabLinux/scripts/smoke.sh            # 截图默认写到 <构建目录>/smoke/first-frame.png
bash RawLabLinux/scripts/ci-build-smoke.sh   # CI 入口：以 root 运行时先补装 Qt 运行库与 xvfb，再构建并冒烟
```

冒烟用 `xvfb-run` 加软件渲染（`LIBGL_ALWAYS_SOFTWARE=1`）启动 `rawlab --smoke <png>`；没装 xvfb 时改用 `QT_QPA_PLATFORM=offscreen`。通过条件：应用打印 `libsony2fuji request ABI v…` 并以 0 退出，首帧截图中至少 99% 的像素是画布底色 `#1C1C1E`（由 `tests/check_smoke_screenshot.py` 检查）。

## 约定

- 只包含 `lutools/include/sony2fuji/ffi/` 下的头文件，不引用 `lutools/src/` 私有头。
- 色彩矩阵、逐像素循环等图像数学只在 `lutools` 里实现；`scripts/ci/test_architecture_boundaries.py` 会扫描本目录的 C/C++（`.c`/`.cc`/`.cpp`/`.cxx`/`.h`/`.hh`/`.hpp`/`.hxx`）及 QML/JS（`.qml`/`.js`/`.mjs`）文件。
- UI 线程不做整图或分块的像素循环，显影放到后台线程。
- 新建子目录前先在 `scripts/ci/test_directory_topology.py` 登记。

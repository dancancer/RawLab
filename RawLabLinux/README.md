# RawLab Linux

Linux 桌面客户端（Qt 6.11 Quick + C++17），与其他客户端一样只经冻结 C ABI [`sony2fuji_c.h`](../lutools/include/sony2fuji/ffi/sony2fuji_c.h) 调用 `libsony2fuji.so`。架构、目录规划与分阶段里程碑见 [Linux 桌面版规划](../docs/design/linux-desktop-plan.md)。

测试版从 0.19.0 开始公开发布，也可以自己打包（见“打包”）。第三方组件见 [ThirdPartyNotices.md](ThirdPartyNotices.md)。

## 构建

日常开发依赖：Ubuntu 22.04 或 24.04（x86_64 或 arm64）、CMake 3.21+、Ninja、GCC 12 或 13、`uv`（用来运行 `aqtinstall`）、OpenGL 与 zlib 开发包（`libgl-dev`、`zlib1g-dev`）、USB 联机的头文件（`libgphoto2-dev`，可选，见下文）。发行版软件源里的 Qt 版本较旧，`build.sh` 会用 `aqtinstall 3.3.0` 安装官方 Qt 6.11.3。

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
| `RAWLAB_GPHOTO2` | `AUTO` | USB 联机：`AUTO` 有头文件才编译，`ON` 缺头文件时报错（CI 使用），`OFF` 不编译 |
| `RAWLAB_VIRTUAL_CAMERA_PREFIX` | 空 | 指向 `scripts/build-virtual-camera.sh` 的安装目录时，多构建 `virtual_camera_tests` |

## 打包

正式发布包统一在隔离的 Ubuntu 22.04.5（`jammy-security`、`g++-12`）环境里构建和打包，确保二进制符号不超过 `GLIBC_2.35`、`GLIBCXX_3.4.30`、`CXXABI_1.3.13`。任何装有 `sudo`、`unshare`、`chroot`、`findmnt`、`curl`、`rsync` 的 x86_64 Linux 机器都可以用一条命令从头建好该环境并跑完编译、全套测试、AppImage 打包和第三方源码归档（不改动宿主机任何软件包）：

```bash
bash RawLabLinux/Packaging/build-ubuntu22-appimage.sh .cache/tmp/appimage
```

该脚本会核对官方 `ubuntu-base-22.04.5` 与各工具包 SHA-256，拉取 `jammy-security` 最新安全补丁并输出软件包清单 `RawLab-Linux-<版本>-ubuntu22-packages.tsv`；为避免因系统库变旧损失新相机支持，还会从上游固定源码编译 `libgphoto2 2.5.31`（同样剔除 `UNUSED_CAMERA_DRIVERS`）和 `lensfun 0.3.4`。

若已经在 Ubuntu 22.04 环境里编译好核心与应用，也可以继续用原有的分步脚本打包（`make_appdir.py` 默认同样强制检查 `GLIBC <= 2.35`、`GLIBCXX <= 3.4.30`、`CXXABI <= 1.3.13`，在 Ubuntu 24.04 上直接运行会因符号超限报错停下）：

```bash
python3 scripts/assets/prepare.py --group luts   # 外观文件不在版本库里，缺了会拒绝打包
export RAWLAB_ONNXRUNTIME_ROOT="$PWD/.cache/shared/linux-ai-runtime"
bash RawLabLinux/Packaging/fetch-ai-runtime.sh "$RAWLAB_ONNXRUNTIME_ROOT"
bash lutools/platform/linux/verify-headless.sh   # 构建带 AI 降噪的核心并跑测试
RAWLAB_GPHOTO2=ON bash RawLabLinux/build.sh
bash RawLabLinux/Packaging/build-appimage.sh .cache/tmp/appimage
```

输出 `.cache/tmp/appimage/RawLab-Linux-<版本>-x86_64.AppImage`，包内有 Qt、核心库、AI 推理运行时、libgphoto2 2.5.31、lensfun 0.3.4 和全部外观与胶片数据；模型不在包内，由用户在应用里下载。打出的包需要 glibc 2.35 或更新（Ubuntu 22.04、Linux Mint 21、Debian 12、Ubuntu 24.04、Debian 13、Fedora 43 及之后的系统；已发布的 0.20.0 旧包仍需 glibc 2.39+）。`RawLab-Linux-*.AppImage --cli ...` 运行包内的 `sony2fuji`。

正式发布从 0.19.0 开始，叫“Linux 测试版”。`build-ubuntu22-appimage.sh` 已自动调用 `collect_sources.py`；分步打包时需单独运行源码收集，并在干净的各发行版里检查能否启动：

```bash
python3 RawLabLinux/Packaging/collect_sources.py <AppImage> <输出目录>   # 生成 RawLab-Linux-<版本>-third-party-sources.tar
bash RawLabLinux/scripts/check-package.sh <AppImage> [照片]              # 在干净的 Ubuntu 22.04/24.04/26.04、Debian 12/13、Fedora 43 中验证
```

- AppImage 不会自己登记到桌面。校验、启动、添加到应用菜单和卸载的步骤见[用户操作手册](../docs/guides/user-manual.zh-CN.md#linux-测试版x86_64)。
- 提示缺少 FUSE 时，安装 `fuse3`，或在命令后加 `--appimage-extract-and-run`；后者退出后会在临时目录留下约 450 MB 的解包文件，下次启动接着用。
- 桌面的 portal 服务没有响应时，启动最多多等 3 秒，这次运行改用 Qt 自带的文件对话框，并在终端输出一行说明。自己设了 `QT_QPA_PLATFORMTHEME` 就不做这项检查。
- 除 CMake 和 Qt 外还需要 `mksquashfs`（`squashfs-tools`）、`uvx`，以及 Qt 的 Wayland 与 xcb 插件依赖的系统库（例如 `libwayland-cursor0`、`libwayland-egl1`）；缺库时脚本会列出名字。
- 包内 `usr/share/doc/rawlab/licenses/` 收齐了每个程序和库的许可：`SOURCES.txt` 写明 Ubuntu 22.04 库的软件包、版本和源码地址，`BUILT-SOURCES.txt` 与 `built/` 写明自编上游库（`libgphoto2`、`lensfun`）的固定版本、SHA-256、源码地址与许可证全文。查不到许可的文件会让打包停下并列出名字，所以系统库要用 `apt` 安装，不能用手工解包的。
- 升级 Qt 后运行 `Packaging/collect_qt_notices.py <Qt 版本> <Qt 自带的 ICU 版本>` 重新生成 `Packaging/licenses/qt-<版本>/` 并提交；升级 AppImage 运行头时同样要更新 `Packaging/licenses/appimage-runtime-<版本>.txt`。
- 显卡驱动、X11、Wayland 和字体相关的库一律用系统自带的，清单在 `make_appdir.py` 的 `SYSTEM_LIBS`。

## 检查更新

应用启动后向 GitHub 查询最新的正式版本，24 小时内最多自动查询一次，也可以在“关于 RawLab”里手动查询。GitHub 会看到你的 IP 地址；请求里没有照片、编辑或文件名。默认开启，可在同一窗口关闭。

- 有新版本时菜单栏右侧出现提示，点击打开 GitHub 发布页；应用不会自己下载或替换文件。
- 只认附有 `RawLab-Linux-<版本>-x86_64.AppImage` 的正式发布，草稿和预发布不会提示。
- 开关、上次查询的时间和已知的新版本记在 `<数据目录>/updates.json`。`--smoke` 不会联网。

`RAWLAB_UPDATE_SCREENSHOT_DIR=<目录> ./update_tests` 会顺带保存六种语言下各状态的截图。

## AI 降噪

核心库默认不带 AI，此时面板只说明“此版本未包含 AI 降噪功能”，不提供下载。构建核心时设 `RAWLAB_ONNXRUNTIME_ROOT`（见“打包”）就会带上，应用不必重编。

- 模型用 `Shared/ai-models/catalog.json` 里的 `windows-x64` ONNX 包，装在 `<数据目录>/AI/DualDn/<清单摘要>/`；处理结果缓存在 `~/.cache/RawLab/DualDn/`，所选显卡记在 `<数据目录>/ai-denoise.json`。
- `RAWLAB_AI_MODEL_OVERRIDE` 指向本地模型目录时直接使用该目录，不校验也不下载。
- 启动时若没有设置 `VK_LOADER_DRIVERS_DISABLE`，应用会设为 `*lvp*`，让 Vulkan 忽略软件驱动 lavapipe；用户自己的设置优先。
- AI 只在 Vulkan 看得到唯一一块显卡时启用。电脑有两块显卡时要自己指定一块再启动，例如 `VK_LOADER_DRIVERS_SELECT='*nvidia*'`。目前只在 NVIDIA 显卡上实测过，AMD 显卡、Intel 显卡和有两块显卡的电脑都没有测过。这个变量只能按驱动选，两块显卡用同一个驱动时（例如都是 AMD）仍然不能用 AI。

`RAWLAB_AI_SCREENSHOT_DIR=<目录> ./ai_ui_tests` 会顺带保存六种语言下各状态的 1440x920 截图。

## 选择主体

蒙版面板里的“选择主体”在本机识别照片的主体，加成一个图像蒙版图层，之后可以用画笔加入或擦掉。它和 AI 降噪一样需要带 AI 的核心库，也用同一块所选显卡；没有带上时点击后说明“此设备不支持选择主体。”

- 模型有 1024、768、512 三档，用到哪档才下载哪档，约 82 MB 一档，装在 `<数据目录>/AI/SubjectMask/<模型键>/`。默认用最细的一档，显存或内存不够时由核心降档。
- 下载中断后留下 `partial-<校验值>`，下次接着下。占用的空间在“AI 降噪模型管理”窗口里显示，也在那里删除。

`RAWLAB_SUBJECT_SCREENSHOT_DIR=<目录> ./subject_mask_ui_tests` 会顺带保存各状态的截图。

## 选择物体

蒙版面板里的“选择物体”用于在照片上拖框或点击选中指定物体，随后可继续点击增减选区，按“完成”或回车生成普通图像蒙版图层“物体”（一步撤销）。与“选择主体”一样依赖带 AI 的核心库和同一块所选显卡；首次按按钮时在后台检测支持情况，不支持的设备会记住并灰掉按钮。

- 识别模型（约 73 MB）装在 `<数据目录>/AI/ObjectMask/`，支持断点续传；每次启动后首次使用前校验全部文件 SHA-256，损坏包自动删除并提示重新下载。
- 停手 0.3 秒后自动精修边缘；若已安装“选择主体”的 BiRefNet 模型会一并用来细化毛发和边缘，未安装时由 SAM 在裁切上复算，无需额外提示。模型占用的空间在“AI 降噪模型管理”窗口里显示和删除。

`RAWLAB_OBJECT_SCREENSHOT_DIR=<目录> ./object_mask_ui_tests` 会顺带保存中德语各状态的截图。

## 星级、留用和颜色标签

标记存在 `<数据目录>/Marks/`，每个照片文件夹一个 JSON，照片身份的判断和编辑记录相同（真实路径、大小和修改时间）；默认不往照片文件夹里写东西。照片旁已有的 `.xmp` 仍会读取：它比 RawLab 里的标记新时，以它写了的那几项为准。文件菜单里可以打开“新的星级和标记也写入 .xmp 文件”，只影响之后做的标记。

## 与其他客户端的差异

Linux 上还没有这些功能：

- HDR：不能按 HDR 编辑或导出。带增益图的手机 HDR 照片按文件里的 SDR 图像打开、编辑和导出，状态栏会显示“HDR → SDR”。PQ 或 HLG 格式的 HEIF 会直接报错，打不开。
- 调色：白平衡吸管、自动曝光、相机校准、点颜色、可选颜色、黑白混合器、DCP 相机输入配置；不能在照片上拖动来调整 HSL 和色调曲线。
- 看图：波形图、RGB 分量图、矢量示波器、取色探针、并排对比、参考照片对照，以及中性灰等检视层。
- 导入和导出：不能导入 `.cube`、`.rlook`、`.dcp`、`.xmp` 外观或预设，不能导入或导出调整 JSON，不能导出 PNG 和 DNG；批量导出中断后要重新开始，也没有单张重试。
- 其他：命名快照、操作历史列表、暗房助手、使用统计、诊断日志。没有设置窗口：语言跟随系统，渲染方式在状态栏里选。

快捷键与 macOS、Windows 基本相同（`Cmd` 换成 `Ctrl`），完整列表在“帮助 → 快捷键参考”。主要的不同：

| 操作 | Linux | macOS、Windows |
| --- | --- | --- |
| 适合窗口 ↔ 100% | 双击画布或 `Z` | 单击画布或 `Z` |
| 调整前后对比 | `Y` 和 `Shift+Y` 都是分割线对比 | `Y` 并排，`Shift+Y` 分割线 |
| 照片信息 `I` | 显示或隐藏 | 在隐藏、文件信息和拍摄参数之间切换 |
| 星级；留用、淘汰、清除；颜色标签 | `Alt+0`–`Alt+5`；`P`、`X`、`U`；`6`–`9` | 没有这些标记 |
| 显示对焦点 | `Shift+F` | 在菜单里，没有快捷键 |
| 软打样 | `S` | 没有这项功能 |
| 白平衡吸管、自动曝光、中性灰、设置 | 没有 | `W`、`Ctrl+U`、`Shift+G`、`Ctrl+,` |

`<数据目录>` 默认是 `~/.local/share/RawLab`；设了 `XDG_DATA_HOME` 时是 `$XDG_DATA_HOME/RawLab`，设了 `RAWLAB_DATA_DIR` 时以它为准。

## 无头冒烟

```bash
bash RawLabLinux/scripts/smoke.sh            # 截图默认写到 <构建目录>/smoke/first-frame.png
bash RawLabLinux/scripts/ci-build-smoke.sh   # CI 入口：以 root 运行时先补装 Qt 运行库与 xvfb，再构建并冒烟
```

冒烟用 `xvfb-run` 加软件渲染（`LIBGL_ALWAYS_SOFTWARE=1`）启动 `rawlab --smoke <png>`；没装 xvfb 时改用 `QT_QPA_PLATFORM=offscreen`。通过条件：应用打印 `libsony2fuji request ABI v…` 并以 0 退出，首帧截图中至少 99% 的像素是画布底色 `#1C1C1E`（由 `tests/check_smoke_screenshot.py` 检查）。

## 相机导入与联机拍摄

入口是文件菜单的“从相机导入”（`Ctrl+Shift+I`）和欢迎页的同名按钮。界面在 `Qml/camera/`，由 `Bridge/Camera/` 里的 `CameraWorkspaceController` 驱动；USB 与 Sony Wi-Fi 各有一个 `CameraTetherSession`，共用同一套保存与去重逻辑。

### USB

`Tether/` 对着系统 `libgphoto2` 的头文件编译，运行时才用 `dlopen` 加载 `libgphoto2.so.6`（Ubuntu 包 `libgphoto2-6t64`）；没装时应用照常启动，状态里能读到原因。界面只用 [`CameraTetherSession.h`](Tether/CameraTetherSession.h)，接口约定写在头文件里。

原件默认存到图片目录下的 `RawLab Imports/<相机>/`，清单与跨进程锁在 `$XDG_DATA_HOME/RawLab/CameraImports/`。存储卡里的文件从不删除。

没有实体相机时，用虚拟相机跑通真实的 `libgphoto2` 与 `ptp2` 驱动，包括在真实界面上走一遍：

```bash
bash RawLabLinux/scripts/build-virtual-camera.sh .cache/shared/virtual-camera
RAWLAB_VIRTUAL_CAMERA_PREFIX="$PWD/.cache/shared/virtual-camera" bash RawLabLinux/build.sh
ctest --test-dir .cache/tmp/rawlab-linux-app -R 'camera|gphoto' --output-on-failure
```

### Sony Wi-Fi

`Tether/Sony/` 只浏览和导入存储卡里的原件，不能遥控拍摄。协议解析全部走 `sony2fuji_c.h` 的现有接口，这里只负责套接字、超时和取消。

- 相机地址由用户确认，默认填当前网络的网关（相机作热点时就是它）；不扫描网络，只连 `sony2fuji_sony_ssh_is_permitted_host_ipv4` 允许的地址。
- 相机打开“访问验证”时需要系统的 `ssh` 命令（Ubuntu 包 `openssh-client`）。第一次连接和指纹变化时都要用户核对指纹；密码只留在内存里，经伪终端交给 `ssh`。指纹和用户名存在 `CameraImports/sony-access.json`。

不需要相机的测试：

| 测试 | 内容 |
| --- | --- |
| `sony_wifi_transport_tests` | 本机上说真实协议的假相机，加一个假 `ssh` |
| `sony_ssh_client_tests` | 真实 `ssh` 登录真实 `sshd` 并经隧道导入，不需要 root；系统没有 `sshd` 时不构建，配置时会警告 |
| `camera_workspace_tests` | 控制器在每个状态和每种失败下的行为 |
| `camera_ui_tests`、`camera_ui_states_tests` | 真实主窗口，后者专门覆盖少见的状态和最窄的窗口；设置 `RAWLAB_CAMERA_SCREENSHOT_DIR` 可保存每个状态的截图 |

## 约定

- 只包含 `lutools/include/sony2fuji/ffi/` 下的头文件，不引用 `lutools/src/` 私有头。
- 色彩矩阵、逐像素循环等图像数学只在 `lutools` 里实现；`scripts/ci/test_architecture_boundaries.py` 会扫描本目录的 C/C++（`.c`/`.cc`/`.cpp`/`.cxx`/`.h`/`.hh`/`.hpp`/`.hxx`）及 QML/JS（`.qml`/`.js`/`.mjs`）文件。
- UI 线程不做整图或分块的像素循环，显影放到后台线程。
- 新建子目录前先在 `scripts/ci/test_directory_topology.py` 登记。

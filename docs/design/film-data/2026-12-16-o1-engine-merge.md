# O1 Analog 引擎并入主仓（历史设计记录）

- **日期**：2026-12-16
- **状态**：**已实施并合入 `development`**（随后 `PR-6A`/`PR-7` 将 `lutools/src/{core,gpu}` 重排为 8 层 DAG，`scripts/luts/generate-cleanroom-kodak-luts.py`、`RawLabMac/scripts/` 与 `Shared/AnalogAssets/` 亦已按最新拓扑就位；`CODEOWNERS` 已由 `R-GOV-1` `scripts/ci/high_risk_paths.py` 取代）。下文保留 O1 并入时的基线对照、去除授权链与常量清洗规则，供追溯设计与审计。
- **上级计划**：[路线图](../../architecture/roadmap.md) 并行轨道 · Analog 开源并入与胶片光谱引擎
- **基线**：
  - 主仓 `origin/development` @ `b658ee6d8`（历史并入前基线）；
  - 私有引擎仓库 `rawlab-analog` 的 `origin/main` @ `1baa41c`。文中写成"私仓 `src/...`"的路径都指这个提交。
- **范围**：
  - 把引擎代码用新提交并入 `lutools`，按 `GPL-3.0-only` 发布：CPU、Metal、D3D11、GLES、ROI 光晕、资源读取和提供者表。
  - 去掉授权令牌、租约和撤销相关的全部代码。
  - 保留一个由宿主提供的"最高已解锁大版本"输入，默认全部解锁。
  - 干净资源到位前，四端的 Analog 面板保持隐藏。
  - 不做：新资源（A1、A5），以及导出门槛的宿主接线（P1）。
- **已定（2026-12-16，用户批准）**：
  - Q1 选方案 (b)：引擎编进核心库，不保留单独的动态库。
  - 第 5.1、5.2 节的 CI 断言改动批准。
  - Q7 按 1.11 处理：常数先清理，推不出的放中性占位；A5、A2 重新标定和验算时，可在本机把被替换的旧值作为依据与参考（具体旧值不进公开仓库）。
  - 其余问题按第 9 节的建议执行。

## 0. 结论摘要

1. **引擎并入核心库，删掉运行时加载器**（第 2 节方案 b）。
   - 现在的 iOS 路径已经是"静态链进核心、直接取入口"，O1 把它推广到所有平台。
   - 改动最小，也能删掉最多的打包和检查代码。
2. **"可用"改成"引擎在且资源已加载"。**
   - 以后每个构建都带引擎。如果 `sony2fuji_analog_available` 仍然只看引擎在不在，没有资源的构建会显示面板，带 Analog 字段的配方也会渲染失败。
   - 所以给提供者表加一个"资源就绪"回调，核心据此判断。客户端的显示和隐藏逻辑不用改。
3. **授权链整体删除**：四端的令牌存储（钥匙串、DPAPI、Android Keystore）、激活界面和 C ABI 里的三个授权函数。
   - 保留导出状态码 `SONY2FUJI_STATUS_LICENSE_REQUIRED = 9` 和整条传递链，给 P1 的导出门槛用。
4. **导出门槛留成桩。**
   - 引擎内部保留"条目标记 + `since_major`"的判断，改为读取进程内的"最高已解锁大版本"，默认值是最大整数，也就是全部解锁。
   - 提供者表留一个可选的设置回调；对宿主公开的 C 函数留到 P1 再加。
5. **测试资源在测试运行时生成**：一份合成的 `.roptics` 和 `.rfilm`，不提交二进制，也不含任何胶片数据。CPU/GPU 一致性、光晕、颗粒测试都改用它。
6. **建议分 3 个 PR**，第 8 节详述。改动和删除 CI 断言要用户一次性批准第 5.1 节的清单。
7. **引擎代码里有一部分标定常数的来源不能公开，不能原样搬**，见 1.11。T4 要先做常数来源清理。

## 1. 现状清单

"处理"一列：**保留**、**改**、**删**。

### 1.1 核心 `lutools`

| 位置 | 现状 | 处理与原因 |
| --- | --- | --- |
| `lutools/CMakeLists.txt:11` | `RAWLAB_ANALOG_DIR` 缓存变量，指向私仓 | **删**。引擎改在仓库内，不再注入外部目录。 |
| `lutools/CMakeLists.txt:351-363` | 有 `RAWLAB_ANALOG_DIR` 时 `add_subdirectory` 私仓；只有 iOS 定义 `RAWLAB_ANALOG_LINKED=1` 并链接 `rawlab_analog` | **改**。所有平台都 `add_subdirectory(src/analog)`，定义 `RAWLAB_ANALOG_LINKED=1`，并把 `rawlab_analog` 加进 `SONY2FUJI_CORE_LINK_LIBRARIES`。 |
| `lutools/CMakeLists.txt:365-371` | 为加载器链接 `${CMAKE_DL_LIBS}`，Android 链接 `log` | **改**。确认没有其他代码用 `dlopen` 后，删掉 `CMAKE_DL_LIBS`。`log` 仍给注册表打日志用，保留。 |
| `lutools/CMakeLists.txt:135-136` | 核心源列表里的 `analog_registry.cpp`、`analog_loader.cpp` | **保留**。 |
| `lutools/CMakeLists.txt:1645` | `gles_photo_pixel_tests` 单独编译注册表和加载器 | **保留**。这类目标不定义 `RAWLAB_ANALOG_LINKED`，走"无引擎"分支。 |
| `lutools/CMakeLists.txt:2488-2495` | `analog_hook` 测试 | **改**。删掉授权部分，见 5.2。 |
| `lutools/CMakeLists.txt:2496-2527` | 8 个假引擎 `MODULE` 库和 11 个 `analog_loader_*` 用例 | **删**。不再有运行时加载。 |
| `lutools/CMakeLists.txt:2528-2542` | `analog_roi_halo` 通过 `--module` 换上 HALO48 假引擎；另有 `fill-roi`、`release-device` 两个用例 | **改**。`roi-halo` 改成进程内注册假提供者，其他两个保留。 |
| `lutools/CMakeLists.txt:2663-2664` | 引入私仓的 `tests/CMakeLists.txt` | **改**。换成仓库内的引擎测试块，见第 6 节。 |
| `lutools/src/core/analog_loader.cpp:8-28, 62-182, 225-288` | iOS 走静态入口；其他平台用 `dlopen`/`LoadLibraryExW`，按核心映像所在目录找库 | **改**。只留静态入口分支，另加"无引擎"分支（独立测试目标用），删掉约 230 行。 |
| `lutools/src/core/analog_loader.cpp:186-216` | `validateAnalogProvider` | **改**。跟着 ABI v2 调整，见 3.1。 |
| `lutools/src/core/analog_loader.cpp:218-223`，`lutools/src/core/analog_internal.h:38-40` | `setAnalogLibraryPathForTesting` | **删**。 |
| `lutools/src/core/analog_loader.h:9-16` | `AnalogEngineLoad`，含 `libraryMissing` | **改**。字段改名为 `engineMissing`，语义不变。 |
| `lutools/src/core/analog_registry.cpp:116-124` | `sony2fuji_analog_available` 只看提供者是否注册 | **改**。注册了而且资源就绪才返回 1，见 3.2。 |
| `lutools/src/core/analog_registry.cpp:155-189` | 三个授权宿主函数 | **删**。 |
| `lutools/src/core/analog_registry.cpp:71-81` | `RAWLAB_ANALOG_LICENSE_REQUIRED` 映射为 `RenderStatus::LicenseRequired`（`:78`） | **保留**。P1 的导出门槛用这个状态。 |
| `lutools/src/core/analog_registry.cpp:204-211`，`lutools/src/core/analog_internal.h:33-36` | `analogOptionsForRender`：没有引擎时两个挂点按"未启用"渲染 | **保留**，改注释。有了就绪语义，"有引擎但没资源"也按未启用渲染，像素与关闭时一致。 |
| `lutools/src/core/pixel_buffer.h:21`、`lutools/src/gpu/photo_gpu.h:21`、`lutools/src/core/pipeline_gpu_dispatch.cpp:231`、`lutools/src/core/pipeline_roi.cpp:965`、`lutools/src/gpu/metal_photo.mm:1781-1782`、`lutools/src/gpu/d3d11_photo.cpp:2561-2562`、`lutools/src/gpu/gles_photo.cpp:3040-3041`、`lutools/src/ffi/sony2fuji_buffer_c.cpp:324`、`lutools/src/cli/agent_commands.cpp:39` | `LicenseRequired` 状态和 GPU 失败类型的整条传递链，以及文案 "RawLab Analog license required" | **保留**。GPU 上遇到这个状态不回退 CPU，这条行为要保住。文案和标识符是否改名，见第 9 节 Q3。 |
| `lutools/src/core/pipeline_render.cpp:288`、`lutools/src/core/pipeline_query.cpp:491` | 胶片乳剂开启时不应用底片 Look/LUT | **保留**，第 7 节会用到。 |
| `lutools/docs/edit-json.md:695-702` | 写着"开源构建不注册扩展；注册了但未授权返回 9" | **改**，写成内置引擎、资源就绪、导出门槛三层语义。 |

### 1.2 公共 C ABI 与共享规格（CODEOWNERS 路径）

| 位置 | 现状 | 处理 |
| --- | --- | --- |
| `lutools/include/sony2fuji/ffi/analog_extension.h:10-21` | 头注释：引擎是运行时库，开源构建没有引擎 | **改**写。 |
| `…/analog_extension.h:23` | `RAWLAB_ANALOG_ABI_VERSION 1u` | **改为 2**。提供者表布局有变化，`validateAnalogProvider` 按版本和大小严格比对。 |
| `…/analog_extension.h:191-194` | 提供者表里的三个授权回调 | **删**。 |
| `…/analog_extension.h:179-259` | 提供者表 | **加**两个可选回调：`query_ready` 和 `set_max_unlocked_major`，见 3.1。 |
| `…/analog_extension.h:261-271` | 入口、资源目录、构建标记的符号名宏和函数类型 | **删**。入口声明挪到引擎内部头文件，构建标记整体删除。 |
| `…/analog_extension.h:287-289`，`lutools/include/sony2fuji/ffi/sony2fuji_c.h:2234-2243` | 三个授权宿主函数（两处重复声明） | **删**，并改写 `:2234` 的注释。 |
| `…/analog_extension.h:45`，`…/sony2fuji_c.h:32` | `RAWLAB_ANALOG_LICENSE_REQUIRED = 6`、`SONY2FUJI_STATUS_LICENSE_REQUIRED = 9` | **保留数值**。 |
| `Shared/fixtures/abi-layout-v1.json:2488-2505` | 三个授权函数的条目 | 由生成脚本**重新生成**。`:3528` 的枚举值不变。 |
| `Shared/specs/*`、`lutools/docs/edit-json-*.schema.json` | Analog 字段（v21 起） | **不变**。不动 `divergence_policy`。 |

`scripts/ci/test_abi_header_freeze.py` 只禁止新增 `sony2fuji_session_set_*`。P1 将来新增 `sony2fuji_analog_set_max_unlocked_major` 不受它约束。

### 1.3 Apple（`Shared/`、`RawLabMac/`、`RawLab/`）

| 位置 | 现状 | 处理 |
| --- | --- | --- |
| `Shared/RawLabNative/AnalogBridge.swift:4, 8-15` | `import Security`、授权锁、钥匙串服务名、遗留 `UserDefaults` 键 | **删** |
| `…/AnalogBridge.swift:54-124` | `licenseStatus`、`activateLicense`、`clearLicense`、`restorePersistedLicense*` | **删** |
| `…/AnalogBridge.swift:133-156` | `requiresProLicenseForExport` | **删**。O1 全部解锁，P1 按宿主输入重做。 |
| `…/AnalogBridge.swift:158-190` | 钥匙串后端 | **删** |
| `…/AnalogBridge.swift:17-52, 126-130` | `capabilities`、`isAvailable`、`catalog`、`trimMemory` | **保留**。`isAvailable` 跟着核心的就绪语义自动变。 |
| `Shared/RawLabKit/AnalogTokenStore.swift`（45 行） | 令牌存储 | **删** |
| `Shared/RawLabKit/AnalogSettings.swift:491-535` | `AnalogLicenseStatus` | **删** |
| `RawLabMac/Sources/Presentation/AnalogLicenseSheet.swift`（118 行） | 激活窗口 | **删** |
| `RawLabMac/Sources/Controls/AnalogDarkroomControls.swift:13-30, 53-67, 826` | 授权状态、头部入口、打开激活窗口 | **删** |
| `…/AnalogDarkroomControls.swift:124, 147, 175, 385, 416, 426, 839-847` | 条目标记徽标（`tierPill`） | **删**（Q4） |
| `RawLabMac/Sources/Editor/View/EditorView.swift:517, 525-526`、`…/Editor/Model/EditorModel.swift:409`、`…/EditorModel+Workflow.swift:1479` | 激活窗口状态，导出出错时弹窗 | **删**。导出出错改为普通错误提示。 |
| `RawLabMac/Sources/Rendering/RenderError.swift:7, 14, 23, 52-53` | 状态 9 映射为 `analogLicenseRequired` | **改**为中性文案（Q3），保留映射。 |
| `RawLabMac/Sources/Rendering/Engine.swift:629` | 启动时恢复授权 | **删** |
| `RawLab/RawLab/App/RawLabApp.swift:48`、`…/Core/RawProcessing/Sony2FujiProcessor.swift:75` | 恢复授权 | **删** |
| `RawLab/RawLab/Core/RawProcessing/Errors/ProcessorError.swift:12-15, 24, 42, 56` | 状态 9 的映射 | **改**为中性文案 |
| `RawLab/RawLab/UI/Panels/IOSAnalogDarkroomPanel.swift:19-31, 55-66, 428-522` | 授权状态、入口、`IOSAnalogLicenseSheet` | **删** |
| `…/IOSAnalogDarkroomPanel.swift:93, 127, 218, 240, 250, 419-424` | 条目标记徽标 | **删**（Q4） |
| `RawLab/RawLab/UI/Editor/ContentView.swift:220-229`、`…/ContentView+Helpers.swift:196, 224`、`…/EditorState/EditorCoordinator.swift:1019`、`…/UI/Panels/LookPanels.swift:45` | 激活窗口的状态和入口 | **删** |
| `tests/RawLabKitTests/AnalogTokenStoreTests.swift`（65 行） | 令牌存储测试 | **删** |
| `RawLabMac/tests/DesktopUpdateControllerTests.swift:19-21` | 三个授权函数的 `@_cdecl` 桩 | **删** |
| `tests/RawLabKitTests/AnalogAvailabilityTests.swift` | 不可用时不暴露 Analog 字段 | **保留**。语义不变。 |
| `RawLab/tests/snapshot-reference.sh:50`、`RawLab/tests/xmp-import.sh:63` | 状态 9 的文字映射 | **保留** |

启动时 `IOSPhotoPreviewPlan.analogAvailable = AnalogBridge.isAvailable` 只取一次（`RawLab/RawLab/App/RawLabApp.swift:11`）。Apple 端的资源随包，启动时就在，这样取一次没有问题。

### 1.4 Windows

| 位置 | 现状 | 处理 |
| --- | --- | --- |
| `RawLabWindows/Core/AnalogBridge.cs:10, 46-91, 93-130, 132-154, 156-170, 185-220, 280-450` | 授权锁、恢复、状态、激活、清除、`RequiresProLicenseForExport`、DPAPI 令牌文件（`CryptProtectData` 在 `:370-450`） | **删**。保留可用性、目录和资源目录相关的部分。 |
| `RawLabWindows/AnalogLicenseDialog.cs`（162 行） | 激活对话框 | **删** |
| `RawLabWindows/AnalogDarkroomPanel.cs:21, 699` | 缓存的授权状态、导出提示 | **删** |
| `RawLabWindows/Core/AnalogSettings.cs:467-476` | `AnalogLicenseStatus` | **删** |
| `RawLabWindows/Core/AppPaths.cs:35` | `analog-license.dat` 路径 | **删** |
| `RawLabWindows/Core/Native.cs:907-912` | 三个授权函数的 P/Invoke | **删**。`AbiLayoutChecks` 按夹具交叉核对，两边同时删就一致。 |
| `RawLabWindows/Core/Native.cs:579, 589, 671-672` | 状态 9 转成 `AnalogLicenseRequiredException` | **保留**。异常类是否改名见 Q3。 |
| `RawLabWindows/MainWindow.xaml.cs:71, 285`、`RawLabWindows/MainWindow/InteractionExport.cs:666-669, 683-690` | 启动时恢复授权、导出出错时弹激活框 | **删**恢复授权；导出出错改为普通错误提示。 |
| `RawLabWindows/tests/editing/AnalogLicenseStorageTests.cs`（96 行） | DPAPI 存储测试 | **删** |
| `RawLabWindows/ThirdPartyNotices.md:151-155` | "闭源官方模块"一条 | **删**，见 1.9。 |

### 1.5 Android

| 位置 | 现状 | 处理 |
| --- | --- | --- |
| `RawLabAndroid/app/src/main/java/com/rawlab/android/engine/AnalogBridge.kt:26-28, 35, 52-53, 91-96, 108-111, 129-175, 180-195, 267-273, 326-338` | 授权 JNI 声明、偏好名、授权状态流、启动恢复、激活、清除、`requiresProLicenseForExport`、令牌读写、状态解析 | **删** |
| `…/engine/AnalogBridge.kt:24, 200-250` | `nativeSetAssetsDir`；把 APK 里的 `assets/AnalogAssets/` 解压到 `filesDir` | **保留**。A1 资源进 APK 后照用；O1 没有资源，所以不会设置目录。 |
| `…/engine/AnalogTokenStore.kt`（104 行，Keystore 别名在 `:73`） | 令牌存储 | **删** |
| `RawLabAndroid/app/src/main/cpp/jni_analog.cpp:53-79` | 三个授权 JNI 函数 | **删** |
| `…/engine/AnalogSettings.kt:381-392` | `AnalogLicenseStatus` | **删** |
| `…/editor/panels/AnalogDarkroomControls.kt:62, 119, 574, 644-771` | 授权状态、入口、导出提示、`AnalogLicenseDialog` | **删** |
| `…/editor/EditorState.kt:116-117`、`…/EditorViewModel.kt:1062-1070`、`…/ui/AdjustmentDock.kt:147, 377, 385`、`…/ui/EditorScreen.kt:159-161, 379-384, 715`、`…/MainActivity.kt:401-403` | 对话框状态和回调 | **删** |
| `…/editor/EditorDocumentSession.kt:213-240` | 导出返回 9 时打开授权框 | **改**为普通错误消息 |
| `…/engine/NativeProcessor.kt:70, 78-79, 87`、`RawLabAndroid/app/src/main/cpp/jni_sdr.cpp:173` | 状态 9 的映射 | **保留**；文案改为中性（Q3） |
| `RawLabAndroid/app/src/test/.../engine/AnalogTokenStoreTest.kt`、`.../panels/AnalogLicenseFeedbackTest.kt` | 令牌和反馈测试 | **删** |
| `.../engine/AnalogSettingsTest.kt:96-105` | `requiresProLicenseForExport` 的断言 | **删** |
| `.../editor/EditorDocumentSessionTest.kt:165-190` | 导出返回 9 必须打开授权框 | **改**为"显示错误消息，不打开对话框" |

### 1.6 共享字符串

- **授权相关的键**：`Shared/strings/common/catalog.json` 中第 `226`、`738`、`2106`、`4570`、`4578`、`4946`、`4954`、`5034`、`5314`、`5666-5720`、`6394`、`8282`、`8290`、`8442`、`8810`、`9570`、`9618`、`9626` 行附近的键，涉及"激活""离线授权""授权码""移除授权"等。
- **平台文件**：`Shared/strings/platforms/android.json`（如 `:297`、`:369`）以及 iOS、macOS、Windows 的平台文件里对应的条目。
- **生成的文件**：Android 六种语言的 `editor_strings.xml`（英文见 `RawLabAndroid/app/src/main/res/values/editor_strings.xml:34, 46, 75-88, 94`）、Apple 的 `Localizable.strings`、Windows 的 `Resources/Localization/*.json`。
- **处理**：在源头删掉授权相关的键，再运行 `python scripts/localization/generate.py` 重新生成。CI 会跑 `--check`（`.github/workflows/ci.yml:117`）。
- 状态 9 的中性文案按 Q3 新增一个键。

### 1.7 构建与发布脚本

见第 4 节的表。涉及的文件：

- `RawLabMac/build.sh`、`RawLabMac/tests/bundle.sh`、`RawLabMac/tests/test_build_environment.py`；
- `lutools/platform/ios/build-framework.sh`、`lutools/platform/ios/verify-framework.sh`；
- `RawLabWindows/build.ps1`、`RawLabWindows/tests/BuildScriptChecks.ps1`、`RawLabWindows/build-remote.py`、`RawLabWindows/tests/remote_build_test.py`、`RawLabWindows/tests/native/d3d11/CMakeLists.txt:42-43`；
- `RawLabAndroid/app/build.gradle.kts`、`RawLabAndroid/app/src/main/cpp/CMakeLists.txt:72-77`、`RawLabAndroid/scripts/build-release.sh`；
- `scripts/release/check_analog_engine.py` 及其测试。

### 1.8 CI 与契约测试

见第 5 节。`pyproject.toml` 的 `testpaths` 包含 `scripts/ci`、`scripts/release/tests`、`RawLabMac/tests`、`RawLabWindows/tests`，CI 在 contracts 步骤运行 `python -m pytest`（`.github/workflows/ci.yml:116`）。所以第 5.2 节列出的 Python 测试也都是 CI 门禁。

### 1.9 文档与许可文本

| 位置 | 现状 | 处理 |
| --- | --- | --- |
| `README.md:312-318`、`docs/README.zh-CN.md:227` | "目前的闭源模块是 Analog 引擎""引擎是运行时加载的独立动态库""开源构建不含闭源模块" | **改**：引擎以 GPL 源码在 `lutools` 中。链接例外仍覆盖 Google Play Billing Library 的那句保留。 |
| `docs/reference/licensing.md:53-70` | 同上，并说明包内带 `RawLab-Analog-Exception.txt` | **改**：说明部分改写；例外文件照常随包。 |
| `LICENSE-RAWLAB-ANALOG-EXCEPTION:16-20` | 例外正文以"如通过 `analog_extension.h` 加载的 RawLab Analog 引擎"举例 | **O1 不改正文**（Q5） |
| `RawLabWindows/ThirdPartyNotices.md:151-155` | 闭源模块一条 | **删** |
| `docs/process/release-packaging-guide.md:46, 87, 112-114, 131-132` | `RAWLAB_ANALOG_DIR` 注入、根公钥、正式与开发两种状态 | **改**：所有构建都带引擎；O1 包里不得出现 `AnalogAssets`。 |
| `lutools/docs/edit-json.md:695-702` | 见 1.1 | **改** |
| `docs/architecture/roadmap.md:110-114` | O1 计划 | 合入后更新状态 |
| `docs/releases/**` | 历史发布说明 | **不改** |

### 1.10 私仓里搬什么、不搬什么

| 类别 | 私仓文件 | 处理 |
| --- | --- | --- |
| 引擎源码 | `src/analog_provider.cpp`（524 行）、`src/analog_internal.h`（452）、`src/cpu/diffusion_cpu.cpp`（400）、`src/cpu/film_cpu.cpp`（548）、`src/gpu/metal_analog.mm`（983）、`src/gpu/metal_analog_shaders.h`（700）、`src/gpu/d3d11_analog.cpp`（996）、`src/gpu/d3d11_analog_shaders.h`（668）、`src/gpu/gles_analog.cpp`（989）、`src/gpu/gles_analog_shaders.h`（636）、`src/roi_halo.cpp`（117）、`src/platform/apple_bundle_assets.mm`（36）、`src/platform/windows_assets.cpp`（62） | **搬**，删掉授权部分后约 7,000 行 |
| 门槛判断 | `src/license_ed25519.cpp:288-313`（`licensedMaxMajor`、`checkDiffusionEntitlement`、`checkFilmEntitlement`） | **只重写这几个函数的逻辑**，放进新文件 `export_gate.cpp`。不带过来任何验签代码。 |
| 授权链 | `src/license_codec.cpp`、`src/license_ed25519.cpp`、`src/license_v2.cpp`、`third_party/monocypher/*`、`cmake/AnalogLicenseKeys.cmake`、`tools/analog_keys.py`、`tools/keygen_ed25519.py`、`tools/tests/test_analog_keys.py`、`tests/license_tests.cpp`、`tests/license_v2_tests.cpp`、`tests/license_official_tests.cpp`、`tests/cmake/test_root_key_guard.cmake`、`tests/fixtures/*`、`docs/key-ceremony.md`、`docs/license-format-v2.md` | **不搬** |
| 资源与打包工具 | `assets/film_pack_v3.rfilm`、`assets/diffusion_catalog.roptics`、`assets/manifest.json`、`tools/pack_assets.py`、`tools/tests/test_pack_assets_flags.py` | **不搬**。`pack_assets.py` 里的旧资源读取、型号名单和格式写入混在一起，没法干净拆开；A1、A5 各自重写打包器时，再移植 `encode_*_flags` 和它的测试。 |
| 动态库专用 | `src/analog_export.h`、`src/analog_exports.map`、`tests/check_exports.py`、`tests/dynamic_load_tests.cpp`、`tests/test_provider_registration.h` | 按方案 b **不搬** |
| 测试 | `tests/grain_sensitometry_tests.cpp`、`tests/roi_halo_tests.cpp`、`tests/metal_cpu_parity_tests.mm`、`tests/metal_roi_parity_tests.mm`、`tests/d3d11_cpu_parity_tests.cpp`、`tests/gles_cpu_parity_tests.cpp`、`tests/validate_shaders.py` | **搬**，改为使用合成资源，见第 6 节 |

还要搬走的授权调用点（门槛调用保留，只是改成调用新的门槛函数）：

- `src/cpu/diffusion_cpu.cpp:300`、`src/cpu/film_cpu.cpp:312`；
- `src/gpu/metal_analog.mm:467, 690`；
- `src/gpu/d3d11_analog.cpp:504, 704`；
- `src/gpu/gles_analog.cpp:499, 715`。

`src/analog_provider.cpp` 里要删的内容：

- 三个授权回调，约在 `:192-216`；
- 构建标记，约在 `:484-488`；
- 提供者表中的授权字段，约在 `:515-517`；
- 编译期默认资源目录 `RAWLAB_ANALOG_DEFAULT_ASSETS_DIR`，约在 `:452`。

### 1.11 引擎常数的来源清理

私仓引擎里，柔光半径换算、光晕的半径和权重、边缘外推这几处标定常数和公式，来源和旧资源包相同，不能随开源代码发布。逐项对照只记在维护者本机，不放进公开仓库，以免把这些数值本身公开出去。

**处理：**
- T4 搬入引擎前，先列出引擎和三端着色器里的全部常数和公式，逐项标出处：公开标准（例如 sRGB、Rec.709 的编码常数和亮度系数）、自有、来源不能公开。
- 来源不能公开的，O1 里一律换掉：
  - 能由公开物理关系或我们自己的数据推出的，就推导；
  - 推不出的，先放中性占位值，并注明"待 A5（柔光）或 A2（光晕）重新标定"。
  - 面板在 O1 期间是隐藏的，所以这些改动不会影响用户。
- 搬进主仓的每个常数都在 `tools/film-data/` 的常数清单里记出处，和 A0 的来源清单用同一套检查。
- 维护者合入前在本机对照一次，确认被替换的旧值一个都没有带进 `lutools/src/analog/`。
- A5、A2 重新标定和验算时，可在本机把被替换的旧值作为标定与验算的依据和参考：
  - 旧值本身与比对记录只留在本机或私有仓库，不进公开仓库，不作为公开出处，也不写进公开测试。

## 2. 引擎落在哪里

### 2.1 目录

```text
lutools/src/analog/
  CMakeLists.txt              静态库 rawlab_analog（隐藏可见性）
  analog_engine.h             由私仓 analog_internal.h 改名，避免和 core/analog_internal.h 同名
  analog_engine_entry.h       rawlab_analog_get_provider_v1 / rawlab_analog_set_assets_dir 的声明，从公共头挪来
  analog_provider.cpp
  export_gate.h / .cpp        新文件：最高已解锁大版本和逐条目导出判断
  roi_halo.cpp
  cpu/diffusion_cpu.cpp, cpu/film_cpu.cpp
  gpu/metal_analog.mm, gpu/metal_analog_shaders.h
  gpu/d3d11_analog.cpp, gpu/d3d11_analog_shaders.h
  gpu/gles_analog.cpp, gpu/gles_analog_shaders.h
  platform/apple_bundle_assets.mm, platform/windows_assets.cpp
lutools/tests/
  analog_engine_*_tests.cpp / .mm   见第 6 节
  analog_synthetic_assets.h         测试运行时生成合成资源
```

- 命名空间仍是 `rawlab::analog`，C 符号仍以 `rawlab_analog_` 开头，不会和核心冲突。
- `.mm` 文件继续加 `-fobjc-arc`。
- GPU 宏：`SONY2FUJI_ENABLE_GPU` 打开时，按平台定义 `RAWLAB_ANALOG_ENABLE_METAL`、`_D3D11` 或 `_GLES`。
- 链接依赖：Metal、Foundation、d3d11、d3dcompiler、EGL、GLESv3 在核心的链接列表里已经有了（`lutools/CMakeLists.txt:320, 345, 348`），没有新增系统依赖。
- 引擎用到的 `nlohmann/json.hpp` 取自 `lutools/third_party`，和核心是同一份。

### 2.2 两个方案的比较

| | (a) 保留独立动态库和加载器 | (b) 并入核心，删掉加载器（推荐） |
| --- | --- | --- |
| 核心 CMake | `add_subdirectory` 改为常开。保留共享库专用设置：导出版本脚本、16 KiB 对齐、`--no-undefined`、Windows 去前缀、`install_name` | 把现在只给 iOS 用的静态链接路径（`lutools/CMakeLists.txt:358-363`）推广到所有平台，约改 15 行 |
| 加载器 | 保留 `analog_loader.cpp` 的 290 行、8 个假引擎模块和 `analog_loader_tests.cpp` 的 277 行 | 删掉 `dlopen` 和路径查找，约 230 行；删掉加载器测试和 8 个假模块 |
| 导出检查 | 保留 `analog_export.h`、版本脚本、`check_exports.py`、动态加载测试，构建标记还要改造 | 都不需要 |
| 打包 | 四端都要无条件带上引擎库：Mac 复制 dylib 并断言，Windows 复制 dll 并断言，Android 断言 `.so`，`check_analog_engine.py` 要改造 | 没有单独的库：删掉 dylib、dll、so 的复制和断言，删掉 `check_analog_engine.py`（88 行）及其测试（125 行） |
| 失败模式 | 漏打包引擎库时面板会静默消失，只在日志里留一行（`lutools/src/core/analog_registry.cpp:31-37, 48-50`） | 引擎和核心在同一个二进制里，不会漏 |
| 体积 | 主程序不变，另外多带一个库 | 核心变大。估计几百 KB，T4 实测后写进 PR |
| 已有先例 | 桌面和 Android 现有路径 | iOS 现有路径（`lutools/src/core/analog_loader.cpp:8-11, 226-228`） |
| 粗估改动（不含引擎本身） | 约 30 个文件，净删约 400 行 | 约 30 个文件，净删约 1,500 行 |

**推荐 (b)。**

- 当初拆成动态库是为了让闭源模块和开源核心分开分发。引擎开源以后，这个理由没有了。
- (b) 复用已经跑通的 iOS 路径，删掉的代码比新增的多，也去掉了"漏打包"这种失败方式。
- 提供者表 `rawlab_analog_v1` 继续保留，作为核心和引擎之间的接缝，测试也可以注册假提供者。所以 `analog_registry.cpp` 里约 600 行的挂点代码基本不用动。

### 2.3 CMake 改动要点

- **`lutools/src/analog/CMakeLists.txt`**：
  - 从私仓的 CMake 里只保留源列表、平台宏、编译选项和链接项。
  - 删掉：Monocypher、根公钥、正式构建选项、构建标记、v1 公钥、共享库专用设置、`rawlab_analog_testkit`、Xcode 锚点（静态库有真实源文件，不需要锚点）。
- **`lutools/CMakeLists.txt`**：
  - 删 `:11`；
  - `:351-363` 改成无条件接入；
  - `:2663-2664` 换成仓库内的测试块。
- **单独编译注册表和加载器的测试目标**（`lutools/CMakeLists.txt:1645`、`RawLabWindows/tests/native/d3d11/CMakeLists.txt:42-43`）不定义 `RAWLAB_ANALOG_LINKED`，走"无引擎"分支，不需要改。
- **不加开关**：引擎总是编译进核心，避免测试矩阵翻倍。

## 3. 移除授权与令牌

### 3.1 C ABI（CODEOWNERS 路径）

提供者表 v2（`lutools/include/sony2fuji/ffi/analog_extension.h`）：

1. 删掉 `get_license_status_json`、`activate_license_token`、`clear_license_token`（`:191-194`）。
2. 新增 `int32_t (*query_ready)(void* context)`。
   - 资源已加载时返回 1，否则返回 0。
   - 字段可以为空，为空时视为就绪，这样测试里的假提供者不用改。
3. 新增 `void (*set_max_unlocked_major)(void* context, int32_t major)`，可以为空。O1 只有测试调用它。
4. `RAWLAB_ANALOG_ABI_VERSION` 改为 `2u`。
   - 这个结构只在仓库内部使用，引擎和核心总是从同一份源码构建，所以改版本号没有兼容问题。
   - `validateAnalogProvider` 会严格比对版本和 `struct_size`。
5. 删除 `:261-271` 的符号名宏、类型和构建标记，入口声明挪到 `lutools/src/analog/analog_engine_entry.h`。
6. 删除三个授权宿主函数（`:287-289`、`sony2fuji_c.h:2239-2241`），并重新生成 `Shared/fixtures/abi-layout-v1.json`。
7. 保留 `RAWLAB_ANALOG_LICENSE_REQUIRED`、`SONY2FUJI_STATUS_LICENSE_REQUIRED` 的数值。
8. 不改 `Shared/specs`，也不改编辑 JSON 的 schema。

### 3.2 可用性改成"资源就绪"

- **核心**：
  - `sony2fuji_analog_available` 在提供者已注册、而且 `query_ready` 为空或返回 1 时才返回 1；只在就绪时报告能力位。
  - 下游都通过它判断，所以行为一起跟着变：
    - `analogOptionsForRender`（`analog_registry.cpp:204-211`）；
    - GPU 准入（`pipeline_render.cpp:200-204`、`pipeline_query.cpp:529-578`）；
    - 四端客户端的 `isAvailable`。
- **结果**：没有资源时，面板隐藏，复制、预设、批量都不暴露 Analog 字段，带 Analog 字段的配方按"未启用"渲染。这和今天开源构建的表现完全一致，客户端不用改代码。
- **引擎**：
  - `query_ready` 返回 `loadAssetStore() != nullptr`。
  - 现在的 `loadAssetStore` 只缓存成功的结果，失败了每次都要重新扫描文件系统（私仓 `src/analog_provider.cpp:422-471`）。新实现加一个"资源目录代数"：`rawlab_analog_set_assets_dir` 每调用一次，代数加一；同一代数下的失败结果也缓存起来。这样就不会在每次渲染或界面查询时都去访问磁盘。
- **资源搜索顺序**：
  - 先查宿主设置的目录，再查 `RAWLAB_ANALOG_ASSETS_DIR` 环境变量，然后是 Windows 的 dll/exe 同目录和 Apple 的 bundle 目录。
  - 删掉编译期默认目录 `RAWLAB_ANALOG_DEFAULT_ASSETS_DIR`（私仓 `src/analog_provider.cpp:452`），避免开发机上的私有资源被自动找到。
  - 环境变量保留，给开发和测试用；打包脚本不设置它（5.3 的检查会拦）。

### 3.3 导出门槛桩

`lutools/src/analog/export_gate.{h,cpp}`：

- `std::atomic<int32_t>`，默认值 `kAllMajorsUnlocked = INT32_MAX`，所有构建都一样；
- `setMaxUnlockedMajor(int32_t)` 和 `maxUnlockedMajor()`，供提供者表的 `set_max_unlocked_major` 回调转发；
- `checkDiffusionExport(purpose, rec)` 和 `checkFilmExport(purpose, stock, usesAdvanced)`：
  - 逻辑和私仓 `src/license_ed25519.cpp:296-313` 相同：预览永远放行；导出时，条目带免费标记，或者 `since_major <= maxUnlockedMajor()`，就放行。
  - 高级暗房参数（Lab、锐度）还要满足 `maxUnlockedMajor() >= kAdvancedSinceMajor`，这个常量由私仓 `src/analog_internal.h:101` 的 `kProAdvancedSinceMajor` 改名而来。
  - 不满足时返回 `RAWLAB_ANALOG_LICENSE_REQUIRED`。
- 引擎八个调用点只改函数名。
- P1 只需要新增宿主函数 `sony2fuji_analog_set_max_unlocked_major(int32_t)`，转发到提供者表，再在宿主侧接线，ABI 不必再升版。

### 3.4 各端要做的事

- **Apple**：删掉 1.3 节列的项目，包括钥匙串存储、`AnalogTokenStore`、激活窗口和面板里的入口。状态 9 改用中性文案。
- **Windows**：删掉 DPAPI 令牌文件、激活对话框和启动恢复。`Native.cs` 删除三个 P/Invoke。
- **Android**：删掉 Keystore 令牌存储、三个 JNI 函数、激活对话框和授权状态流；导出出错改为普通消息。
- **遗留数据**：Analog 从来没有在发布包里启用过（`docs/releases/v0.17/v0.17.0.md:32`），所以不写清理旧钥匙串项、旧 `analog-license.dat` 或旧偏好的迁移代码。开发机上的残留可以手工删除。

## 4. 构建与发布脚本

| 文件 | 现在 | O1 之后 |
| --- | --- | --- |
| `RawLabMac/build.sh:26-29` | 发布构建带私仓但缺根公钥时退出 | 删 |
| `RawLabMac/build.sh:101-110` | `ANALOG_CMAKE_FLAGS`：`RAWLAB_ANALOG_DIR`、正式或开发标志、根公钥 | 删，CMake 不再收到任何 `RAWLAB_ANALOG_*` |
| `RawLabMac/build.sh:132` | 复制链接例外文本 | 保留 |
| `RawLabMac/build.sh:291-296` | 先 `rm -rf AnalogAssets`，带私仓时再复制两个资源 | 保留删除这一步，去掉复制 |
| `RawLabMac/build.sh:322-327` | 复制 `librawlab_analog.dylib` 并改 `install_name` | 删 |
| `RawLabMac/build.sh:372-380` | 按是否带私仓传 `RAWLAB_ANALOG_EXPECTED`；发布时调用 `check_analog_engine.py` | 不再传这个变量，`bundle.sh` 无条件检查；删掉 `check_analog_engine.py` 的调用 |
| `RawLabMac/tests/bundle.sh:118-141` | 带私仓的构建必须有资源和 dylib；开源构建不得有；主程序不得含引擎符号 | 改成无条件：不得有 `AnalogAssets`，不得有 `librawlab_analog.dylib`。删掉"不得含引擎符号"那条。 |
| `RawLabMac/tests/test_build_environment.py:777-857` | `_run_analog_build` 和 4 个用例 | 删，新增 1 个用例：即使环境里设了 `RAWLAB_ANALOG_DIR`，CMake 也收不到 Analog 参数，包里也没有 `AnalogAssets` |
| `lutools/platform/ios/build-framework.sh:70, 115-119, 169` | 传 `RAWLAB_ANALOG_DIR`、复制资源、传 `RAWLAB_ANALOG_EXPECTED` | 删前两项；第三项改为无条件检查 |
| `lutools/platform/ios/verify-framework.sh:28-30` | 检查导出了 `_sony2fuji_analog_available` | 保留 |
| `lutools/platform/ios/verify-framework.sh:31-45` | 按标志检查资源有无 | 改成无条件：不得有 `AnalogAssets` |
| `RawLabWindows/build.ps1:6` | `-AnalogDir`、`-AnalogRootPubkeys` 参数 | 删 |
| `RawLabWindows/build.ps1:54-74` | `Assert-ReleaseAnalogOutput`：按是否带私仓检查 dll 和资源 | 只留开源分支：不得有 `rawlab_analog.dll`，不得有 `AnalogAssets` |
| `RawLabWindows/build.ps1:76-112` | `Assert-AnalogRootPubkeys`、`Get-AnalogCMakeOptions`、`Assert-ReleaseAnalogEngine` | 删 |
| `RawLabWindows/build.ps1:154-156, 210-217` | 读取私仓参数并传给 CMake | 删 |
| `RawLabWindows/build.ps1:230-245, 344-350` | 先删旧 dll 和资源，再从私仓复制 | 保留删除，去掉复制 |
| `RawLabWindows/build.ps1:370-371` | 发布时做两项 Analog 断言 | 只留 `Assert-ReleaseAnalogOutput $output` |
| `RawLabWindows/build-remote.py:17-19, 54, 125-130, 357-400` 一带 | `--analog-dir` 上传私仓的 `git archive` | 删 |
| `RawLabAndroid/app/build.gradle.kts:66-75` | `rawlabAnalogDir`、`rawlabAnalogOfficial`、根公钥参数及缺公钥时的报错 | 删 |
| `RawLabAndroid/app/build.gradle.kts:169` | 复制链接例外文本 | 保留 |
| `RawLabAndroid/app/build.gradle.kts:176-185` | 把私仓 `assets/` 复制成 APK 里的 `AnalogAssets` | 删 |
| `RawLabAndroid/app/build.gradle.kts:202-214` | 给 CMake 传 Analog 参数 | 删，包括空的 `-DRAWLAB_ANALOG_DIR=` |
| `RawLabAndroid/app/src/main/cpp/CMakeLists.txt:72-77` | 用私仓源文件编译 GLES 一致性测试，链接 `rawlab_analog_testkit` | 改用仓库内的 `lutools/tests/analog_engine_gles_parity_tests.cpp`，只链接 `sony2fuji_core`，仍为 `EXCLUDE_FROM_ALL` |
| `RawLabAndroid/scripts/build-release.sh:5-14, 27` | 私仓目录、正式标志和根公钥 | 删 |
| `RawLabAndroid/scripts/build-release.sh:29-54` | 内嵌 Python：带私仓时资源和 `.so` 必须存在，否则必须不存在 | 改成无条件：不得有 `assets/AnalogAssets/`，不得有 `*/librawlab_analog.so` |
| `RawLabAndroid/scripts/build-release.sh:55-58` | 调用 `check_analog_engine.py` | 删 |
| `scripts/release/check_analog_engine.py`、`scripts/release/tests/test_check_analog_engine.py` | 构建标记检查 | 整个删除 |

A1、A5 的干净资源进来以后，"不得有 `AnalogAssets`"要改成"`AnalogAssets` 的内容必须和仓库内的干净资源清单逐个哈希一致"。这一步属于 A1、A5，O1 不预留代码。

## 5. CI

### 5.1 需要用户批准的 `scripts/ci` 断言改动（AGENTS.md）

| 文件:行 | 断言 | 处理 |
| --- | --- | --- |
| `scripts/ci/test_analog_token_storage.py:29` | `self.assertIn("SecItemAdd(", code)` | 删（整个文件删除，被检查的代码不存在了） |
| `scripts/ci/test_analog_token_storage.py:30` | `self.assertIn("UserDefaults.standard.removeObject(forKey:", code)` | 删 |
| `scripts/ci/test_analog_token_storage.py:35` | `self.assertEqual(writes, [], "AnalogBridge.swift must not write UserDefaults")` | 删 |
| `scripts/ci/test_analog_token_storage.py:40` | `self.assertTrue(uses)` | 删 |
| `scripts/ci/test_analog_token_storage.py:42` | `self.assertEqual(others, [], "UserDefaults may only be used to remove the legacy plaintext token")` | 删 |
| `scripts/ci/check_ctest_inventory.py:69-83` | `APPLE_ONLY_TEST_SOURCES`、`WINDOWS_ONLY_TEST_SOURCES` | 只增不减：加入 `analog_engine_metal_parity_tests.mm`、`analog_engine_metal_roi_parity_tests.mm`、`analog_engine_d3d11_parity_tests.cpp`；新增一个"只在 Android 设备上运行"的集合，放 `analog_engine_gles_parity_tests.cpp` |

不改断言、但会影响的地方：

- `scripts/ci/test_abi_layout.py`：断言不变，夹具重新生成。
- `scripts/ci/affected_platforms.py:53`、`scripts/ci/test_affected_platforms.py:59`：引用的是链接例外文件名，文件名不变。

### 5.2 `scripts/ci` 以外、同样作为门禁的契约测试（建议和 5.1 一起批准）

| 文件:行 | 现有断言 | 处理 |
| --- | --- | --- |
| `scripts/release/tests/test_check_analog_engine.py:39-118` | 13 个构建标记用例 | 整个删除 |
| `RawLabMac/tests/bundle.sh:122-128` | 带私仓的构建必须有资源和 dylib | 删 |
| `RawLabMac/tests/bundle.sh:130-135` | 开源构建不得有 `AnalogAssets` 和 dylib | 改为无条件 |
| `RawLabMac/tests/bundle.sh:138-140` | 主程序 `nm -gU` 不得含 `_rawlab_analog_` | 删 |
| `RawLabMac/tests/test_build_environment.py:815-857` | `test_pro_release_requires_root_pubkeys`、`test_pro_dev_build_passes_explicit_dev_flags`、`test_pro_release_passes_official_flags`、`test_oss_build_passes_no_official_flags` | 删，另加一个新用例（见第 4 节） |
| `lutools/platform/ios/verify-framework.sh:32-43` | 带私仓的构建必须有资源，开源构建不得有 | 改为无条件"不得有" |
| `RawLabWindows/tests/BuildScriptChecks.ps1:38-66` | 用 AST 检查 Analog 函数是否存在及调用顺序（含 `AnalogRootPubkeys` 参数和 `Assert-ReleaseAnalogEngine`） | 只留"`Assert-ReleaseAnalogOutput` 已定义，并且在打包前调用一次" |
| `RawLabWindows/tests/BuildScriptChecks.ps1:112-159` | 两种构建的 dll 和资源输出用例 | 只留开源用例 |
| `RawLabWindows/tests/BuildScriptChecks.ps1:161-199` | 构建标记、根公钥、CMake 参数用例 | 删 |
| `RawLabWindows/tests/remote_build_test.py:400-530` | `AnalogEngineUploadTest` 的 7 个用例 | 删 |
| `RawLabAndroid/scripts/build-release.sh:42, 44, 48` | 资源和 `.so` 必须存在、资源不压缩 | 删 |
| `RawLabAndroid/scripts/build-release.sh:51, 53` | 开源构建不得有资源和 `.so` | 改为无条件 |
| `lutools/tests/analog_hook_tests.cpp:45-80, 283-294, 303-349` | 模拟授权、宿主授权 API 往返、未授权导出返回 `LicenseRequired`、激活后放行 | 删掉授权 API 部分。"导出返回 `LicenseRequired`"改由 `set_max_unlocked_major` 驱动。 |
| `lutools/tests/analog_hook_tests.cpp:553-566, 741-743` | Metal 和通用路径上 `LicenseRequired` 的传递 | 保留 |
| `lutools/tests/analog_loader_tests.cpp`（整个文件）和 `lutools/CMakeLists.txt:2496-2527` | 运行时加载的 11 个用例 | 删 |
| `tests/RawLabKitTests/AnalogTokenStoreTests.swift` | 钥匙串令牌存储 | 删 |
| `RawLabWindows/tests/editing/AnalogLicenseStorageTests.cs` | DPAPI 令牌 | 删 |
| `RawLabAndroid/app/src/test/.../AnalogTokenStoreTest.kt`、`.../AnalogLicenseFeedbackTest.kt` | 令牌存储、激活失败提示 | 删 |
| `RawLabAndroid/app/src/test/.../AnalogSettingsTest.kt:96-105` | `requiresProLicenseForExport` | 删 |
| `RawLabAndroid/app/src/test/.../EditorDocumentSessionTest.kt:165-190` | 导出返回 9 时必须打开授权框 | 改为"显示错误消息，不打开对话框" |

### 5.3 新增检查

1. **`scripts/ci/test_analog_open_source.py`**（新文件，只是新增）：
   - **不得出现授权代码**：受控文件中搜不到下列标识：
     - `monocypher`、`crypto_ed25519`、`RLA1-`；
     - `RAWLAB_ANALOG_ROOT_PUBKEYS`、`RAWLAB_ANALOG_OFFICIAL_BUILD`、`RAWLAB_ANALOG_DIR`、`rawlab_analog_build_marker`；
     - `activate_license`、`copy_license_status`、`AnalogTokenStore`、`analog-license.dat`、`com.rawlab.analog.license`。

     豁免 `docs/releases/**` 和本计划文件。
   - **不得出现旧资源**：
     - 受控文件里不得有 `*.rfilm`、`*.roptics`，也不得有名为 `AnalogAssets` 的目录。A1、A5 会再加一个带清单的白名单目录。
     - 旧资源三个文件的 SHA-256 列入黑名单，任何受控文件的哈希与之相同就失败（Q9）。
   - **打包脚本不得从外部目录取 Analog 资源**：`RawLabMac/build.sh`、`RawLabWindows/build.ps1`、`RawLabAndroid/app/build.gradle.kts`、`RawLabAndroid/scripts/build-release.sh`、`lutools/platform/ios/build-framework.sh` 里不得出现 `RAWLAB_ANALOG_DIR`、`RAWLAB_ANALOG_ASSETS_DIR`。
2. **打包检查**：第 4 节四端的"不得有 `AnalogAssets`、不得有单独引擎库"都改成无条件。
3. **核心 CTest**：
   - `analog_engine_builtin`：没有资源时不可用，带 Analog 字段的渲染和关闭时逐像素一致；有合成资源时可用，能力位含 CPU，目录 JSON 结构正确。
   - `analog_engine_export_gate`：门槛桩的单元测试。

## 6. 测试迁移

| 私仓测试 | 主仓新名称 | 标签 | 运行环境 |
| --- | --- | --- | --- |
| `tests/grain_sensitometry_tests.cpp` | `lutools/tests/analog_engine_grain_tests.cpp` | `core analog ci_macos_arm64 ci_macos_x86_64 ci_windows` | CI |
| `tests/roi_halo_tests.cpp` | `lutools/tests/analog_engine_halo_tests.cpp` | 同上 | CI |
| 新增 | `lutools/tests/analog_engine_builtin_tests.cpp`（替代 `dynamic_load_tests.cpp`） | 同上 | CI |
| 新增 | `lutools/tests/analog_engine_export_gate_tests.cpp` | 同上 | CI |
| `tests/validate_shaders.py` | `lutools/tests/analog_engine_validate_shaders.py`（由 CTest 调用） | `gpu gles_shader analog ci_macos_arm64 ci_macos_x86_64` | CI（要求 `RAWLAB_GLSLANG`） |
| `tests/metal_cpu_parity_tests.mm` | `lutools/tests/analog_engine_metal_parity_tests.mm` | `gpu metal analog hw_gpu` | **本机实体 Apple GPU** |
| `tests/metal_roi_parity_tests.mm` | `lutools/tests/analog_engine_metal_roi_parity_tests.mm` | 同上 | **本机实体 Apple GPU** |
| `tests/d3d11_cpu_parity_tests.cpp` | `lutools/tests/analog_engine_d3d11_parity_tests.cpp` | `gpu d3d11 analog hw_gpu` | **实体 Windows GPU**（可选后续：接入 WARP，Q11） |
| `tests/gles_cpu_parity_tests.cpp` | `lutools/tests/analog_engine_gles_parity_tests.cpp`（由 `RawLabAndroid/app/src/main/cpp/CMakeLists.txt` 构建） | — | **Android 实机**，`adb -s <serial>` 推送运行 |

- **随授权链丢弃**：`license_tests.cpp`、`license_v2_tests.cpp`、`license_official_tests.cpp`、`test_root_key_guard.cmake`、`fixtures/*`、`tools/tests/test_analog_keys.py`。
- **随动态库丢弃**：`dynamic_load_tests.cpp`、`check_exports.py`、`test_provider_registration.h`。
  - 按方案 b，链接 `sony2fuji_core` 的测试已经带上引擎，不再需要单独的测试库，也不用手动注册。
- **一致性测试中的"未授权导出"段**：私仓 `metal_cpu_parity_tests.mm:153-166`、`d3d11_cpu_parity_tests.cpp:160-173`、`gles_cpu_parity_tests.cpp:136-149` 改为：把最高已解锁大版本设得低于条目的 `since_major`，GPU 导出返回 `GpuFailureKind::LicenseRequired`，并且不回退 CPU。
- **删除 `clear_license` 调用**：私仓 `metal_cpu_parity_tests.mm:80`、`metal_roi_parity_tests.mm:327`、`d3d11_cpu_parity_tests.cpp:87`、`gles_cpu_parity_tests.cpp:80`。
- **合成资源 `lutools/tests/analog_synthetic_assets.h`**：
  - 在测试运行时把 ROPT v2 和 RFLM v3 写进临时目录，再调用 `sony2fuji_analog_set_assets_dir`。
  - 内容：
    - 名为 "Synthetic …" 的柔光档位，光晕测试需要的最大 sigma 按用例给定；
    - 几款合成胶片，`native_iso` 分别为 160、400、800，另有单色和反转片各一款；
    - 一款不带免费标记、`since_major = 2` 的条目，给门槛测试用；
    - 9³ 或 17³ 的解析曲线 LUT，以及合成的印片和 Lab LUT。
  - 数值全部是合成的，和任何胶片数据无关。二进制不进仓库。
  - 现有测试里的型号名改成合成名，例如私仓 `grain_sensitometry_tests.cpp:74-88`、`roi_halo_tests.cpp:54-117`，以及各一致性测试里的配方 JSON。期望值按合成数据重新推出，不参照旧资源的结果。
- **CTest 清单**：新的 `analog_engine_*_tests` 放在 `lutools/tests/` 一级目录，`check_ctest_inventory.py` 扫描源文件时会覆盖到；平台集合的新增项见 5.1。

## 7. 和 `#813` 参数化胶片 LUT 共存

**现状**

- **`#813` 是"Look"功能**：
  - 23 款以 Kodak 型号命名的 display-sRGB 33³ LUT，由洁净室参数化生成器生成（`Shared/generate-cleanroom-kodak-luts.py:1-25`，GPL-3.0-only）。
  - 目录 `Shared/BundledLooks/catalog.json` 共 24 条，另一条是 EKTAR 100 RawLab edition。
  - 发布说明在 `docs/releases/v0.16/v0.16.1.md:13-14`。
- **管线里已经互斥**：胶片乳剂开启时不应用底片 Look 和 LUT（`lutools/src/core/pipeline_render.cpp:288`、`lutools/src/core/pipeline_query.cpp:491`，文档见 `lutools/docs/edit-json.md:697-698`），所以不会叠成"两层胶片味"。
- **还有一处可能重叠**：大师配方 v5 用核心的 Film Optics（光晕、柔光）和负片颗粒（`lutools/src/core/photo_film_optics.cpp`）。Analog 的胶片乳剂有自己的光晕和颗粒（私仓 `src/analog_internal.h:300-301`）。

**建议**

1. O1 不动 `#813` 的 Look 和 Film Optics。它们来源清楚、已经发布、而且一直可用，O1 期间 Analog 面板又是隐藏的，没有界面冲突。
2. A1 目视签字通过以后再决定：
   - **两者并存**：Look 是轻量的显示参考 LUT；Analog 是场景参考的引擎阶段，开启时取代 Look。界面上用名称区分。
   - **或者**用 A1 的烘焙结果重新生成同名 Look，让两边共用一份数据源，出 200% 对比图签字。
   - 不管选哪种：已有的 Look ID（`RawLab_look_*_v1`）不变，新版用新 ID，不静默改变已有编辑的观感。
3. Film Optics 的光晕和颗粒在 Analog 胶片乳剂开启时会不会叠加，留到 A2、A4 核对，并定规则：例如互斥，或者界面提示。

## 8. 任务拆分

先删私仓注入和授权，再搬引擎，这样主仓里不会出现"仓库内引擎"和"外部注入引擎"同时存在的阶段。分支 `feature/analog-oss-merge`，从 `origin/development` 拉出，放在 `../rawtools-worktrees/analog-oss-merge`。

| 任务 | 内容 | 验收 | 验证命令 | 估时 |
| --- | --- | --- | --- | --- |
| **T0** | 用户批准第 5.1、5.2 节清单；用户确认第 9 节问题，尤其是 Q1、Q2、Q7 | 批准记录写进 Issue 或 PR 描述 | — | 已完成（2026-12-16，见开头“已定”） |
| **T1** 客户端去授权 | 1.3–1.6 节中四端的删改；中性文案；重新生成字符串；删 `scripts/ci/test_analog_token_storage.py`。这一步还不改 C ABI，三个授权函数暂时还在，只是没人调用。 | 四端都能编译；客户端代码中搜不到 `activateLicense`、`AnalogTokenStore`、`Keychain`、`DPAPI`、`Keystore` 授权用法；可用性测试通过 | `python3 -m pytest scripts/ci`；`python scripts/localization/generate.py --check`；`swift test --filter AnalogAvailabilityTests`；`swift test --filter AnalogSettingsTests`；`bash RawLabMac/build.sh`；`./gradlew -p RawLabAndroid :app:testDebugUnitTest :app:assembleDebug`；Windows：`python3 RawLabWindows/build-remote.py --verify` 或在本机运行 `RawLabWindows/build.ps1` 和托管测试 | 1.5 天 |
| **T2** 去掉私仓注入 | 第 4 节全部；删 `scripts/release/check_analog_engine.py` 及测试；四端打包检查改成无条件 | 任何脚本都不再读取 `RAWLAB_ANALOG_DIR` 或根公钥；四端包里都没有 `AnalogAssets` 和引擎库 | `python3 -m pytest RawLabMac/tests/test_build_environment.py RawLabWindows/tests/remote_build_test.py scripts/release/tests`；`bash RawLabMac/build.sh`（会运行 `bundle.sh`）；`bash lutools/platform/ios/build-framework.sh`；`RawLabWindows/tests/BuildScriptChecks.ps1`；`bash RawLabAndroid/scripts/build-release.sh`（需要本机签名配置） | 1 天 |
| **T3** C ABI v2 | 3.1、3.2 节的核心部分：删授权字段和函数，加 `query_ready`、`set_max_unlocked_major`，版本改为 2；注册表实现就绪语义；加载器去掉 `dlopen`；删加载器测试和假模块；`analog_hook_tests` 改造，新增"已注册但未就绪时按未启用渲染"的用例；重新生成 ABI 夹具；删 Windows 的 P/Invoke 和 Mac 的测试桩 | 不带引擎时核心测试全绿；夹具一致；`AbiLayoutChecks` 通过 | `bash lutools/test.sh`；`ctest --test-dir lutools/build-macos --output-on-failure -L analog`；`python3 -m pytest scripts/ci/test_abi_layout.py scripts/ci/test_abi_header_freeze.py`；Windows 托管测试 | 1 天 |
| **T4** 搬入引擎 | 先按 1.11 做常数来源清理并提交常数清单；再按 1.10、2.1、2.3 节新提交引擎源码，提交说明写明来源 `1baa41c`；删授权部分；新建 `export_gate`；`query_ready` 带负缓存；去掉编译期默认资源目录；合成资源头文件；迁移测试（第 6 节）；Android 一致性测试接线 | 默认构建 `sony2fuji_analog_available` 返回 0，配方渲染逐像素不变；合成资源下 CPU 测试全绿；记录核心体积变化 | `bash lutools/test.sh`；`ctest --test-dir lutools/build-macos --output-on-failure -R analog_engine`；`bash RawLabMac/build.sh`；iOS `build-framework.sh`；Android `:app:assembleDebug`；Windows 构建。**实体 GPU**：`ctest --test-dir lutools/build-macos -L hw_gpu -R analog_engine`（本机 Mac）、Windows 实体 GPU 上跑 `analog_engine_d3d11_parity`、Android 实机推送 `rawlab_analog_gles_parity` | 2.5 天 |
| **T5** 新检查 | 5.3 节的 `test_analog_open_source.py`；`check_ctest_inventory.py` 加集合 | 对照验证：临时加回一处 `RAWLAB_ANALOG_DIR`、一个 `.rfilm` 文件，检查会变红，撤回后变绿 | `python3 -m pytest scripts/ci`；`python scripts/ci/check_ctest_inventory.py --build-dir lutools/build-macos --ci-label ci_macos_arm64 --platform macos` | 0.5 天 |
| **T6** 文档 | 1.9 节；`analog_extension.h` 头注释；`edit-json.md` | `scripts/ci/test_doc_links.py` 通过；公开文档只写技术内容 | `python3 -m pytest scripts/ci/test_doc_links.py` | 0.5 天 |
| **T7** 全量验证与 PR | 每端一次完整构建、本机启动冒烟（面板隐藏、带 Analog 字段的配方能打开和导出）；PR 描述里分开写本机检查、托管 CI、静态检查、待做的实机/GPU 验证 | 托管 CI 全绿；CODEOWNERS 路径有绑定 head/base SHA 的独立复核 | `python3 -m pytest`（等同于 CI 的 contracts 步骤） | 1–1.5 天 |

合计约 8–9 个工作日，比路线图估的"约 1 周"略多，主要多在合成测试资源和三端实机验证上。

**PR 拆分（建议）**：按 `docs/process/integration-workflow.md:13` 的"C ABI 小 PR 优先"。

- PR-1：T1 + T2（客户端和脚本）。
- PR-2：T3（ABI v2，范围小）。
- PR-3：T4 + T5 + T6。

三个 PR 都触及 CODEOWNERS 路径（`scripts/ci/`、`lutools/include/`、`Shared/fixtures/`），都需要独立复核。推送、开 PR、合并都要另行授权。

## 9. 待确认问题

| 编号 | 问题 | 建议 |
| --- | --- | --- |
| Q1 | 保留独立动态库（a），还是并入核心（b） | **已定 (b)**，理由见 2.2 |
| Q2 | 导出门槛输入在 O1 做到哪一层 | 引擎内部函数加提供者表的可选回调（随 ABI v2 一起加）；对宿主公开的 `sony2fuji_analog_set_max_unlocked_major` 留到 P1，免得 O1 多出一个没人调用的公共函数 |
| Q3 | `LICENSE_REQUIRED` 的标识符、核心文案 "RawLab Analog license required"，以及客户端的异常类名要不要改 | O1 保留所有数值和标识符；客户端提示改成中性文案，例如"当前配方暂时无法导出"；标识符改名留到 P1，和门槛语义一起定 |
| Q4 | 条目标记徽标（`tierPill` 等）和目录 JSON 的 `tier`、`since_major` 字段 | O1 在四端删掉徽标（面板本来就隐藏，用户看不到变化）；目录字段保留，P1 再按宿主输入决定是否显示 |
| Q5 | 链接例外正文 `LICENSE-RAWLAB-ANALOG-EXCEPTION:16-20` 里以 Analog 引擎举例 | O1 不改正文，只改描述性文档；正文修订和例外的后续审阅一起做 |
| Q6 | 引擎着色器放在 `lutools/src/analog/gpu/`，不在现有 `/lutools/src/gpu/*shader*` 的 CODEOWNERS 范围内 | 在 `.github/CODEOWNERS` 加一行 `/lutools/src/analog/gpu/*shader*`，和核心着色器同等复核 |
| Q7 | 引擎代码里的经验常数是不是自有的 | **已核实，不全是**：柔光半径换算、光晕半径和权重、边缘外推的来源和旧资源包相同，见 1.11。**已定**：T4 按 1.11 清理，能推导的推导，推不出的先放中性占位，等 A5、A2 重新标定；标定和验算时可在本机以旧值作为依据和参考（旧值不进公开仓库）。颗粒的 ISO 幂律和片幅尺度也在清理范围内逐项核对。默认型号名 O1 不改，型号 ID 保持不变，商标改名在 A5 处理 |
| Q8 | 测试资源是在运行时生成，还是提交小的二进制文件 | 运行时生成，仓库里不出现任何 `.rfilm`、`.roptics` |
| Q9 | 旧资源的 SHA-256 黑名单要不要写进公开测试 | 要。哈希不泄露内容，能直接拦住误提交 |
| Q10 | PR 拆分 | 3 个 PR，见第 8 节 |
| Q11 | D3D11 一致性测试是否接入 CI 现有的 WARP 软件适配器作业（`.github/workflows/ci.yml:577-588`） | O1 之后单独做，不阻塞 O1 |
| Q12 | `#813` 的去留 | O1 不动，A1 之后按第 7 节再定 |
| Q13 | `RAWLAB_ANALOG_ASSETS_DIR` 环境变量是否保留 | 保留，给开发和测试用；打包脚本禁止使用它（5.3） |

## 10. 风险

| 风险 | 应对 |
| --- | --- |
| Android 的资源是异步解压的（`AnalogBridge.kt:200-250`），就绪语义下可用性会在启动后从"否"变成"是" | O1 没有资源，所以不会发生；A1 资源进 APK 时补界面刷新 |
| 核心体积变大 | T4 实测，写进 PR |
| 引擎代码按核心的警告级别编译（`-Wall -Wextra`、`/W4`）会冒出新警告 | T4 当场修掉，不放宽编译选项 |
| 就绪检查放在热路径上 | 负缓存按资源目录代数失效，不在每次渲染时访问磁盘 |
| 测试改用合成资源后，覆盖面可能比用真实资源时窄 | 合成资源要覆盖单色、反转、印片、Lab、高级参数、多档 sigma；A1 资源进来后，再加一组基于真实资源的回归 |

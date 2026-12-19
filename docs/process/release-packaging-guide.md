# RawLab 统一发版与四端打包规范（Release Packaging Guide）

> 本文档是 RawLab **全平台正式发布打包、签名、验证与 GitHub Release 上架的唯一权威执行入口**。后续任何智能体或发布人员执行正式发版时，只需先向用户取得**发布与签名授权**，即可直接依据本手册与本机私有环境配置自动完成全流程，**不得再次向用户重复索要证书路径、Sparkle 公私钥位置、AI 模型缓存或远端构建主机连接方式**。

---

## 一、本机私有配置约定（不入库）

发布主机本机的私有路径、证书指纹、AI/工具链缓存位置以及远端构建/验证主机清单统一维护在用户主目录受保护文件中（权限 `600`，严禁提交进 Git）：

1. **环境变量配置**：`"$HOME/.config/rawlab/release-env.sh"`
   - 发布启动时直接执行 `source "$HOME/.config/rawlab/release-env.sh"` 加载（仅导出路径与公开身份/SHA-256 指纹，不含私钥或口令明文）。
   - 涵盖标准变量：`RAWLAB_CODESIGN_IDENTITY`、`RAWLAB_CODESIGN_KEYCHAIN`、`RAWLAB_CODESIGN_KEYCHAIN_PW_FILE`、`RAWLAB_UPDATE_CERTIFICATE_SHA256`、`RAWLAB_SPARKLE_PUBLIC_KEY`、`RAWLAB_SPARKLE_CACHE`、`SPARKLE_BIN`、`SPARKLE_PRIVATE_KEY_FILE`、`RAWLAB_ONNXRUNTIME_ROOT`、`RAWLAB_RELEASE_KEYSTORE`、`RAWLAB_RELEASE_PASSWORD_FILE`、`RAWLAB_RELEASE_KEY_ALIAS`、`RAWLAB_ANDROID_CERT_SHA256`、`WINDOWS_TRUST_JSON`、`WINDOWS_PRIVATE_PEM`（若仍导出 `RAWLAB_DUALDN_MODEL_DIR` / `RAWLAB_DUALDN_MANIFEST_SHA256`，正式发布构建不再要求模型输入，仅在提供 `RAWLAB_DUALDN_MODEL_DIR` 时做构建期校验且不打包进正式产物；Windows GPU 冒烟脚本继续从包外传入外部模型目录）。
2. **远端主机与设备指南**：`"$HOME/.config/rawlab/release-hosts.md"`
   - 记录 Windows 打包/签名机（`Paul-dev`）、Windows 物理独显测试机（`DESKTOP-216`）、macOS 二机验签机（`Mac-mini.lan`）、完整 Xcode `DEVELOPER_DIR`、Android AVD/物理设备与局域网缓存绕行细节。

**安全红线**：
- **严禁读取、打印或复制**任何密码文件与私钥文件（`keychain-password.txt`、`p12-password.txt`、`codesign-key.pem`、`ed25519-private-key.txt`、`update-p256-private.pem`、`store-password.txt` 等）的明文内容。
- 仅通过文件路径参数传递，或在 `set +x` 静默模式下通过 `"$(cat "$RAWLAB_CODESIGN_KEYCHAIN_PW_FILE")"` 解锁钥匙串；Windows 私钥仅可在签名瞬间临时传输并在 `try { ... } finally { Remove-Item ... -Force }` 中销毁，且必须校验 `Test-Path` 为 `False`。
- GitHub CLI 操作统一使用授权发布账号令牌：`GH_TOKEN="$(gh auth token --user dancancer)"`。

---

## 二、标准产物清单（13 个文件，不多不少）

每个全平台稳定版本 `<version>`（如 `0.12.0`）对应的 GitHub Release 必须严格包含以下 **13 个资产**：

| 序号 | 文件名 | 说明 |
| :---: | :--- | :--- |
| 1 | `RawLab-Mac-<version>-arm64.zip` | Apple Silicon macOS 应用包（启用 DualDn Core ML 运行时 + RUM + Sparkle，不含内置 AI 模型，首次使用按需下载） |
| 2 | `RawLab-Mac-<version>-x86_64.zip` | Intel macOS 应用包（禁用 AI + 含 RUM + Sparkle） |
| 3 | `RawLab.Desktop-stable-Setup.exe` | Windows x64 当前用户安装器（含 DirectML 运行时与自动更新，不含内置 AI 模型，首次使用按需下载） |
| 4 | `RawLab.Desktop-<version>-stable-full.nupkg` | Velopack 更新包（供 `windows-stable.json` 校验与增量拉取） |
| 5 | `RawLab-Windows-<version>-x64.zip` | Windows x64 免安装手动压缩包（含 DirectML 运行时，不含内置 AI 模型） |
| 6 | `RawLab-Android-<version>.apk` | Android 正式签名 APK（`arm64-v8a` + `x86_64`，16 KiB 对齐，含 RUM） |
| 7 | `RawLab-iOS-<version>-unsigned.ipa` | iOS 未签名正式包（内含 `sony2fuji.framework` 与 RUM SDK） |
| 8 | `RawLab-<version>-source.tar.gz` | 对应正式 Tag 提交的纯净源码归档（`git archive`） |
| 9 | `appcast-arm64.xml` | 已签名 macOS Apple Silicon Sparkle 更新源 |
| 10 | `appcast-x86_64.xml` | 已签名 macOS Intel Sparkle 更新源 |
| 11 | `windows-stable.json` | 已 P-256 签名 Windows 更新描述文件 |
| 12 | `BUILD-PROVENANCE.json` | 完整构建来源、SHA-256、CI 记录与验证边界证明 |
| 13 | `SHA256SUMS.txt` | 涵盖上述 1–12 共 12 个文件的 `shasum -a 256` 清单（不含自身） |

> **外置 AI 模型说明**：桌面端正式发布包均**不包含** DualDn / Restormer 模型权重，仅随包提供推理运行时（ONNX Runtime / DirectML）与 `ai-model-catalog.json`。首次使用 AI 降噪时需由用户在应用内手动触发一次下载；从早期内置模型版本升级的用户同样需要执行一次应用内下载。Intel macOS 包不含 AI 运行时与模型。
>
> **RawLab Analog（开源内置引擎与资产边界）**：RawLab Analog 物理光学柔光与胶片显影引擎（`lutools/src/analog/`）随 `lutools` 以 `GPL-3.0-only` 静态编译进四端核心库（不再作为独立动态库加载，无需额外构建变量）。在无外部 `.rfilm` / `.roptics` 资产时，引擎保持未就绪状态（`sony2fuji_analog_available()` 返回 `0`），渲染路径与启用前逐像素一致；所有 O1 发布构建产物（macOS `.app`、Windows 发布目录、Android `.apk`、iOS `.xcframework`）中均不得打包任何私有 `.rfilm` / `.roptics` 资产或旧动态库（`AnalogAssets` / `librawlab_analog.*` / `rawlab_analog.dll`）。iOS 与四端均统一导出 `sony2fuji_analog_available` 等公共 C ABI 符号。
>
> **禁止上传的文件**：Velopack 附带生成的 `RawLab.Desktop-stable-Portable.zip`、`RELEASES-stable`、`releases.stable.json`、`assets.stable.json` 严禁上传至 GitHub Release；仅在确认仅更新部分平台的热修复发布中，按 [桌面端发布 SOP](desktop-release.md#acceptance-and-publication) 完整保留并校验 `appcast-arm64.xml`、`appcast-x86_64.xml` 与 `windows-stable.json`。

---

## 三、发版前准备与独立工作区隔离

1. **前置核查**：
   - 确认目标版本已在 `main` 合入并打好附注标签 `v<version>`（不得修改主工作区本地未跟踪宣发目录如 `release-artifacts/`）。
   - 使用独立工作区检出目标 tag 提交：
     ```bash
     git fetch origin --tags
     COMMIT_SHA="$(git rev-parse "v$VERSION^{commit}")"
     git worktree add --detach ../rawtools-worktrees/v"$VERSION"-pkg "$COMMIT_SHA"
     python3 ../rawtools-worktrees/v"$VERSION"-pkg/scripts/version/generate.py --check
     ```
2. **生成源码归档与发布说明**：
   - 使用 `git archive --format=tar.gz --prefix="RawLab-$VERSION/" "$COMMIT_SHA" -o "$DIST/RawLab-$VERSION-source.tar.gz"`，并用 `tar -tzf` 核对不含私钥或外部 RAW 样片。
   - 准备 UTF-8 格式的发布说明文本（同时传给 `macos_appcast.py --notes`、Windows `update-manifest sign` 与 `scripts/release/upload-draft-release.sh --notes-file`）。
3. **本机快检（切 `release/*` 前与打包 worktree 中各跑一次）**：
   ```bash
   bash scripts/release/preflight.sh            # 版本/文档链接 + Metal Toolchain + RawLabMac 全量类型检查 + macOS/iOS apple-models
   bash scripts/release/preflight.sh --models none   # 只跑前四步，约 1 分钟
   ```
   - 依次执行：`generate.py --check` 与构建号单调/血统门禁（`scripts.ci.test_versioning`）、入库文档相对链接（`scripts.ci.test_doc_links`）、Metal Toolchain 检查（`lutools/cmake/generate_metal_libraries.py --probe` 为 `macosx` 与 `iphoneos` 各编译链接一个最小着色器；缺失时按提示运行 `xcodebuild -downloadComponent MetalToolchain`，否则下面的 Mac / iOS 正式构建会失败）、RawLabMac 主工程 `swiftc -typecheck`（与 `RawLabMac/build.sh` 同一组源文件，打开 `RAWLAB_RUM`，拦截只有完整应用编译才暴露的 SwiftUI 编译错误）、`scripts/ci/apple-models.sh macos|ios`。
   - 任一步失败立即停止，并在 stderr 打印失败步骤名与退出码；apple-models 并行失败时会额外汇总每个失败套件及其退出码。
   - SwiftPM 产物缓存在 `<worktree>/.cache/tmp/release-preflight`（可用 `RAWLAB_PREFLIGHT_CACHE` 改位置），与本 worktree 源码绑定；首次约 80 秒，增量约 40 秒；发布结束后随 worktree 一起清理。
4. **CI 手动门禁错峰派发**：手动 `workflow_dispatch` 的 `checks=full` 按设计冷编原生依赖（`cold=true`，只查询不恢复缓存），并在 macOS full 的作业成功后保存原生依赖缓存：arm64 的 `(arm64, all)` 与 `(arm64, ctest)` 两行共用一个缓存键，先成功的那行保存，另一行因键已存在只给出警告；`(x86_64, intel)` 单独保存（full 的 Intel 部分只构建一次，在同一作业里依次跑 core、agent、render）；自动触发的 `release/*` / `hotfix/*` / `-> main` PR 同样执行四端 `checks=full`，但默认复用精确 content-hash 匹配的原生依赖缓存（`cold=false`，依赖定义变化时自动 cache miss 走冷编）；`checks=build` 也复用同一缓存键。
   - 先派发 `platform=macos checks=full`，等上述作业结束（`Save successful native dependencies` 完成，或因缓存键已存在而显示 skipped）后再派发 `platform=macos checks=build`；同时派发时 build 的 arm64 与 x86_64 两个作业会与 full 的三个 macOS 作业（`(arm64, all)`、`(arm64, ctest)`、`(x86_64, intel)`）一起冷编，并争用 GitHub 托管 macOS 的并发额度，整体反而更慢。
   - 不同 `(platform, checks)` 组合的派发互不取消；同一组合重复派发会取消前一次，等它结束再重派。

---

## 四、四端分平台打包、签名与验收步骤

### 4.1 macOS（`arm64` + `x86_64`）
详细架构与签名细节见 [桌面端发布 SOP](desktop-release.md#macos) 与 [macOS 文档](../../RawLabMac/README.md)。
1. 在 `set +x` 下加载 `"$HOME/.config/rawlab/release-env.sh"`，解锁 `$RAWLAB_CODESIGN_KEYCHAIN` 并将其加入当前用户钥匙串搜索列表。
2. **构建 `arm64`**（独立 `RAWLAB_BUILD_DIR`）：
   - 设置 `RAWLAB_RELEASE=1 RAWLAB_ARCH=arm64 RAWLAB_DUALDN=1 RAWLAB_ONNXRUNTIME_ROOT=... RAWLAB_RELEASE_ZIP="$DIST/RawLab-Mac-$VERSION-arm64.zip"`，执行 `bash RawLabMac/build.sh`（不再要求 `RAWLAB_DUALDN_MODEL_DIR` / `RAWLAB_DUALDN_MANIFEST_SHA256`；若 `release-env.sh` 仍导出了 `RAWLAB_DUALDN_MODEL_DIR`，仅做构建期 `dualdn_probe --validate` 校验，不向应用包复制任何模型文件，且打包前会硬性校验 `Contents/Resources/AI/DualDn` 不存在、`Contents/Resources/ai-model-catalog.json` 存在）。
   - 打包脚本不接收外部引擎路径，并硬性断言产物内不含 `AnalogAssets` 与任何独立 `librawlab_analog.dylib`。
   - `RAWLAB_RELEASE=1` 会打开 `SONY2FUJI_REQUIRE_EMBEDDED_METAL`：核心的 11 个预编译 Metal 库没能全部生成，或应用包里的 `Contents/Resources/HDRCanvas.metallib` 编不出来时，构建直接失败，不再静默退回到用户机器上现场编译（#903）。`build.sh` 默认用 CommandLineTools 编译 C++/Swift，而 CommandLineTools 没有 `metal`，这两步都通过 `lutools/cmake/generate_metal_libraries.py` 自动改用 `xcode-select -p` 选中的完整 Xcode。
   - 运行 `python3 scripts/release/macos_appcast.py` 生成 `$DIST/appcast-arm64.xml`，随后用 `swift scripts/release/verify-sparkle.swift "$RAWLAB_SPARKLE_PUBLIC_KEY" "$DIST/appcast-arm64.xml" feed` 验签。
3. **构建 `x86_64`**（独立 `RAWLAB_BUILD_DIR`，**必须显式清除 AI 环境变量**）：
   - 使用 `env -u RAWLAB_DUALDN_MODEL_DIR -u RAWLAB_DUALDN_MANIFEST_SHA256 -u RAWLAB_ONNXRUNTIME_ROOT RAWLAB_RELEASE=1 RAWLAB_ARCH=x86_64 RAWLAB_DUALDN=0` 执行 `bash RawLabMac/build.sh`。
   - 生成并验签 `$DIST/appcast-x86_64.xml`。
4. **验收**：
   - 本机运行 `RawLabMac/tests/workspace/smoke.sh`（双架构）、`RawLabMac/tests/updates/update-trust.sh`、`RawLabMac/tests/updates/sparkle-adapter.sh`。
   - **Apple Silicon 真实硬件 Core ML AI 门禁（发布前必过）**：托管 macOS CI 虚拟机无物理 GPU，`ai_session_memory`、`dualdn_native`、`dualdn_api` 在托管完整检查中明确标为「托管机器上不适用」；发布前必须在真实 Apple Silicon Mac 上执行 `bash RawLabMac/tests/dualdn-api-package.sh` 并全部通过（脚本拒绝在非 `arm64`、虚拟机或未触达硬件 GPU 推理/跳过的情况下通过）。
   - **超过 128 MP 的大图门禁（#933，发布前必过）**：在 36 GB 及以上内存的 Apple Silicon Mac 上，用 lutools 测试构建配置 `-DSONY2FUJI_TEST_LARGE_RAW=<IQ4 样张> -DRAWLAB_DUALDN_TEST_PACKAGE=<模型包>`，运行 `ctest -L large_photo --output-on-failure`。样张是 raw.pixls.us 编号 3900 的 Phase One IQ4 150MP IIQ（CC0，下载地址 `https://raw.pixls.us/getfile.php/3900/nice/Phase%20One%20-%20IQ4%20150MP%20-%20IIQ%20L%20%284%3A3%29.iiq`，SHA-256 以 `c8c94e41b394` 开头；本机共享副本放在主工作区 `.cache/shared/raw-gate-2026-12/`）。`large_photo_hdr` 覆盖 HDR 解码、编辑、内存内 Ultra HDR JPEG 导出和 SDR 原尺寸导出，`large_photo_ai` 覆盖 SDR AI 与 HDR AI。内存内 Ultra HDR JPEG 导出在额度不够的机器上允许被动态准入拒绝，但必须报告内存不足（status 5、reason 10）且不留文件，不能崩溃。ctest 输出里 `large_photo_hdr` 或 `large_photo_ai` 显示 Skipped 表示样张或模型包没有配置，不算通过；两项都要显示 Passed。
   - 对 Apple Silicon 正式应用包执行**真实启动冒烟**：启动应用确认不含内置模型，在界面中触发一次应用内模型下载，下载完成后在 Apple Silicon 硬件 GPU（Core ML）上跑通一次 AI 降噪。Intel 正式包不含 AI 功能，只需完成常规启动与更新验收。
   - 传输至 `release-hosts.md` 中的二机验签 Mac mini 执行 `codesign --verify --deep --strict --all-architectures` 及 `DYLD_PRINT_LIBRARIES=1 "<app>/Contents/MacOS/RawLabMac" --smoke missing.raw /tmp/dyld-smoke` 检查动态库闭包（注意：**不要传 `--help`**，GUI 主程序不会退出）。

### 4.2 Windows（`x64`）与 `windows-stable.json`
1. 将 `RawLab-$VERSION-source.tar.gz`、`UpdateTrust.release.json` 与发布说明文本传至 `release-hosts.md` 中的 Windows 发布机（`Paul-dev`），解压到干净目录。
   - **复用 `Paul-dev` 已校验缓存**：源码归档没有 `.git`，`build.ps1` 找不到主工作区，会把 `<源码>\.cache\shared` 当共享缓存，RUM SDK、Velopack 工具等每次重新下载。构建前先建目录联接并导出缓存变量：
     ```powershell
     New-Item -ItemType Directory -Force "$src\.cache" | Out-Null
     New-Item -ItemType Junction -Path "$src\.cache\shared" -Target 'E:\RawLabRelease\.cache\shared' | Out-Null
     $env:NUGET_PACKAGES = 'E:\RawLabRelease\.cache\shared\nuget'
     $env:RAWLAB_SOURCE_ARCHIVE_CACHE = 'E:\RawLabCI\cache\rawlab-deps'
     $env:RAWLAB_LENS_SOURCE_CACHE = 'E:\RawLabCI\cache\lens-sources'
     $env:RAWLAB_HDR_SOURCE_CACHE = 'E:\RawLabRelease\.cache\shared\hdr-codecs'
     ```
     `-OnnxRuntimeRoot` 直接传 `E:\RawLabCI\cache\onnxruntime\windows-directml-1.23.0\installed`。
   - 清理源码树前先用 `cmd /c rmdir "$src\.cache\shared"` 只删除联接本身；**不要**对联接执行 `Remove-Item -Recurse`（Windows PowerShell 5.1 会顺着联接删掉共享缓存内容）。
2. 调用 `RawLabWindows/build.ps1 -ReleasePackage`（传入 `-DotNet`、`-UpdateTrustFile`、`-OnnxRuntimeRoot`、`-ReleaseOutput`；不再需要 `-DualDnModel` 与 `-DualDnManifestSha256`，即使传入 `-DualDnModel` 也仅用于构建期校验，不会进入产物）。
   - RawLab Analog 引擎静态编入 `sony2fuji.dll`；`build.ps1` 硬性校验 `out\publish\` 中不出现独立 `rawlab_analog.dll` 或 `AnalogAssets` 目录。
3. 校验 `out\publish\RawLab.exe` 的 `FileVersion` / `ProductVersion` 与 `Shared/version.json` 一致，并确认 `out\publish\AI\DualDn` 不存在且 `out\publish\ai-model-catalog.json` 存在（`build.ps1` 在调用 `vpk.exe` 前也会硬性校验）。
4. 在 Windows 上签名并校验 `windows-stable.json`（因 `UpdatePackageVerifier` 需读取 PE `FileVersionInfo`，必须在 Windows 主机执行）：
   - 仅在签名命令的 `try { ... } finally { Remove-Item ... -Force }` 内临时传入 `$WINDOWS_PRIVATE_PEM`，有效期设 `365` 天、`MinimumVersion` 按兼容基线设置（当前 `0.9.0`）；完成后核实 `Test-Path` 为 `False`，再运行 `update-manifest verify`。
5. 仅将 `Setup.exe`、`*-full.nupkg`、`RawLab-Windows-$VERSION-x64.zip` 与 `windows-stable.json` 传回本机 `$DIST/`，同时取回构建树的 `dualdn_probe.exe` 与 `bin\Release\windows_vram_gate_host.exe` 供第 6、7 步使用（不放进 `$DIST/`）。
6. **物理独显冒烟（`DESKTOP-216`）**：用 `scripts/release/smoke-windows-gpu.ps1` 对正式 ZIP 做无损冒烟，脚本头部注释给出完整的上传与调用命令：
   - 必须经原生 Windows OpenSSH 端口 `2222` 连接（`ssh -p 2222` / `scp -P 2222`）；端口 `22` 进入 WSL2，进程带 `PreferSystem32Images` 限制会加载 `System32\onnxruntime.dll`，脚本检测到即拒绝运行；
   - 需通过 `-ModelDir` 从包外传入已校验的模型目录；脚本依次核对：正式 ZIP 内**不含** `AI\DualDn` 且包含 `ai-model-catalog.json` 与 DirectML 运行库、用包内运行库对外部 `-ModelDir` 执行 `dualdn_probe --validate` 与强制 DirectML 的 `pipeline` 探针（`producer` 须含 DirectML 且无回退）、`sony2fuji.exe` CLI 出图、ExifTool 版本、子进程加载 `sony2fuji.dll` 的 `sony2fuji_ai_available=1` 与 `sony2fuji_ai_hardware_available=1`（且运行库来自安装包目录）；
   - 调用时加 `-NonInteractive`，漏传参数直接报错而不是在 ssh 会话里等待输入；前置守卫失败同样会清理；工作目录与 `-StagingDir` 在 `finally` 中删除并核实 `Test-Path` 为 `False`；`%LOCALAPPDATA%\RawLab` 前后指纹不一致即判失败；不启动 GUI。输出的 `SUMMARY:` 行可直接写入 `BUILD-PROVENANCE.json`。
7. **8 GB 显存门禁（`DESKTOP-216`，必做）**：用 `scripts/release/gate-windows-vram.ps1` 让正式包按 8 GB 显卡的尺寸运行最重的全分辨率流程，并记录进程显存峰值。脚本头部注释给出完整调用命令：
   - 原理：测试机是 48 GB 的 RTX 4090 D，占位进程无法把它"变小"（WDDM 会把闲置分配换到内存）。脚本给每个流程设置测试专用环境变量 `SONY2FUJI_SIMULATED_VRAM_BYTES=8589934592`，原生核心据此把 D3D11 照片与 HDR 的常驻预算当成 8 GB 卡来算，生效时在 stderr 打印一行，脚本以此确认开关生效；显卡选择不受影响。DirectML 预算也会被截到 8 GB，但它只出现在设备清单、诊断字段和显存不足的报错文字里，AI 流程不按它分配显存，所以 `ai-*` 测到的峰值就是 AI 的真实分配量，与显卡大小无关。该变量不是用户设置，正式运行时不设置它。
   - 流程：每个样张依次跑 `photo`（GPU 强制模式全分辨率 SDR JPEG 导出）、`hdr`（全分辨率 HDR 解码、GPU 强制模式 HDR 渲染、HDR JPEG 导出）、`ai-fast` 与 `ai-quality`（应用默认的快速模式与质量模式 DirectML AI 降噪准备 + 全分辨率导出，模型同第 6 步经 `-ModelDir` 从包外传入）；带编辑的 `mask`（一个线性渐变局部蒙版）与 `heal`（一个自动取源的污点修复），GPU 强制模式全分辨率导出，所用编辑数据就是 Windows 应用导出时 `CanonicalEditRecipe.EncodeState` 生成、经 `sony2fuji_apply_params_json` 提交的那份 JSON；以及 `photo-auto`、`mask-auto` 与 `heal-auto`，同样的编辑改用 GPU Auto，每个样张开关开、关各跑一次（按运行对与完整输入路径配对），记录实际后端与耗时，并逐像素比较两次导出的 JPEG（尺寸、平均差值与差值超过 4 级的像素比例）；Auto 行门禁执行成功（退出码 0）及与参考导出一致，GPU 后端与显存峰值断言仅针对 Force 行；驱动程序是同一构建树的 `windows_vram_gate_host.exe`，复制到包内 DLL 旁，只调用正式包 `sony2fuji.dll` 的 C 接口（与应用导出走同一条原生调用链）。脚本默认每 50 ms 采样 `\GPU Process Memory(pid_<pid>_*)\Dedicated Usage` 与 `Shared Usage`：每次采样都新建查询，进程创建设备后才出现的计数器实例也能读到；一次采样约 4 ms，循环会扣掉这部分耗时。不用 250 ms 是因为 36 MP 这类整幅常驻的渲染，峰值只持续不到 250 ms：2026-12-18 在 `DESKTOP-216` 上，250 ms 采样时同一个 K-1 污点修复两次读到 0.83 与 1.23 GiB，Auto 参考行甚至只读到 0.01 GiB；50 ms 采样时每次重复都读到同样的峰值（受 Windows 15.6 ms 计时粒度影响，实际间隔中位 63 ms、最长 85 ms）。比一次间隔还短的瞬时峰值仍可能漏掉。
   - 样张：raw.pixls.us 的 CC0 样张，本机缓存在 `.cache/shared/raw-gate-2026-12/` 与 `.cache/shared/raw-reference/raw-pixls-large-20261022/`（`manifest.json` 含下载地址与 SHA-256）。分三次调用：
     - 全部四个流程（默认 `-Flows`）：Panasonic DC-G9M2（100 MP，id 7000）、Fujifilm GFX100S（id 4495）、Hasselblad X2D 100C（id 6565）、Sony ILCE-7RM5（61 MP，id 6235）、Pentax K-1（36 MP，id 2471；8 GB 下仍整幅常驻显存，用来覆盖常驻路径的峰值），并加 `-BaselineRaw` 指向 G9M2，不设开关再跑一遍作参考行，不参与判定；
     - 只跑 `-Flows photo`：Phase One IQ4 150MP（id 3900）。HDR 与 AI 降噪的源像素上限已放宽到 200 MP（`lutools/include/sony2fuji/pixel_limits.h`，#933），但 IQ4 的 HDR 与 AI 流程在 8 GB 模拟显存下的峰值还没测过，暂不列入本门禁；超过 128 MP 的 HDR 与 AI 由第 8 步的大图门禁覆盖；
     - `-Flows "mask;heal;mask-auto;heal-auto"`：Sony ILCE-7RM5（61 MP，8 GB 下蒙版与污点修复都能整幅常驻）、Panasonic DC-G9M2（100 MP，带空间调整的蒙版超出 8 GB 的常驻预算）、Pentax K-1（36 MP，作为对照，应当通过）；
     - Panasonic DC-S1RM2（177 MP，id 7724）解码已在 #924 修复，macOS 与 Android 真机（`HA1ZKK0Q`）均已通过；待在 `DESKTOP-216` 补测 8 GB 模拟显存峰值后按 IQ4 的方式只跑 `photo`。
     - 在 `DESKTOP-216` 上三次调用合计约 30 分钟。
   - 通过标准：Force 流程（`photo`、`hdr`、`ai-*`、`mask`、`heal`）要求每个样张 × 流程都成功、确实在 GPU 上执行（D3D11 后端且无回退；`ai-*` 另要求 DirectML 且无 CPU）、stderr 有开关生效行、至少一次采样看到进程在 GPU 上、确认走了 GPU 的运行必须读到大于 0 的专用显存峰值、驱动程序退出码为 0、进程专用显存峰值不超过 `-CeilingBytes`；Auto 流程（`photo-auto`、`mask-auto`、`heal-auto`）要求执行成功且驱动程序退出码为 0，并与配对的未开开关参考行导出一致（尺寸一致、平均绝对差 `<= 0.5/255`、差值超过 4 级的像素占比 `<= 0.1%`），不作 GPU 后端或显存断言（允许合理回退 CPU）。不传 `-CeilingBytes` 时按模拟显存推算：模拟显存 × 实测预算比例（47860 / 48628）− 0.86 GiB 桌面占用，向下取整到 0.25 GiB，8 GiB 时正好 7.0 GiB；显式传入时以传入值为准。7.0 GiB 的依据：2026-12-17 在 `DESKTOP-216` 实测，系统只把专用显存的约 98%（48628 MiB 中的 47860 MiB）作为 DXGI 预算交给程序，空闲桌面（两个桌面合成进程）已占用 0.86 GiB 专用显存；8 GB 卡按同样比例约有 7.87 GiB 预算，再扣掉桌面占用约剩 7.0 GiB；超出预算后 WDDM 会开始把分配换出到共享内存。因此单进程峰值以 7.0 GiB 为上限。任何一行失败都阻断发布；输出目录中的 `results.json`、每次运行的采样 CSV 与 stderr 日志一并存档，输出的 `GATE:` 与 `PASS:` 行写入 `BUILD-PROVENANCE.json`。
   - **#928 剩余的预期失败**：局部蒙版与污点修复只能整幅常驻。#933 G2 起，含这两类编辑的配方在旧规则（每个缓冲不超过显存的 1/16）放不下时，改按计划的总占用判断：所有常驻缓冲之和不超过可用额度的 80%（可用额度 = DXGI 预算经开关截断后，再减去本进程里不属于照片渲染器的占用，例如 HDR、DirectML 设备；每次渲染前重读），且最大的单个缓冲不超过 min(max(128 MiB, 显存/4), 2 GiB)；每个阶段的占用登记在 `lutools/src/gpu/stage_footprint.h`，判断在 `lutools/src/core/gpu_execution_plan.cpp`。能分带的配方（例如 `photo` 流程）仍按旧规则选择整幅常驻或分带，像素与显存占用不变。8 GB 下常驻预算略低于 6.4 GiB，污点修复约需 36 字节/像素，带空间调整（去雾、清晰度等）的局部蒙版约需 72 字节/像素，所以 A7RM5 的 `mask` / `heal` 与 G9M2 的 `heal` 已能通过（2026-12-18 在 `DESKTOP-216` 实测峰值 4.05 / 2.03 / 3.37 GiB），只剩 G9M2（100 MP）的 `mask` 约需 6.7 GiB，在 GPU 强制模式下失败，报回退原因 14 "Pre-look linear stages require full Direct3D 11 resident buffers"。脚本仅在画面 `pixels * 12 B` 超过模拟常驻预算（`clamp(SimulatedVramBytes / 16, 16 MiB, 1 GiB)`，8 GiB 时为 512 MiB）时才给这类失败加 `[known issue #928]` 标注（`results.json` 中为 `known_issue`），避免 K-1 对照行等小图回归被误标；标注只用于显示，不改变判定，退出码仍为失败。对应的 `mask-auto` 参考行在开关打开时退回 CPU，导出成功，与开关关闭时（48 GB 卡上走 D3D11 常驻）的导出平均只差 0.0002/255，只是更慢。#933 的部分常驻与分带（G3/G4）完成后这一行应当变为通过，届时去掉本条说明。
   - 与第 6 步相同：经端口 `2222` 连接、加 `-NonInteractive`、隔离 `RAWLAB_APPDATA_ROOT`、`%LOCALAPPDATA%\RawLab` 前后指纹一致、工作目录在 `finally` 中删除、不启动 GUI。
8. **超过 128 MP 的大图门禁（#933）**：在带硬件 GPU 的 Windows 主机上执行 `python3 RawLabWindows/build-remote.py --profile <主机> --verify --ctest-filter '^large_photo_hdr$' --raw <IQ4 样张>`（样张同 4.1；通用 RAW 超过 128 MP 时 `large_photo_hdr` 直接采用它）。AI 部分 `large_photo_ai` 需要用 `build.ps1 -DualDnModel <模型包>` 构建后在同一主机运行 `ctest -R '^large_photo_ai$'`，并把样张传给 `-DSONY2FUJI_TEST_LARGE_RAW`。判定标准同 4.1。
9. **Windows 真实启动与按需下载冒烟**：在带硬件 DirectML 独显的 Windows 主机上启动正式包，确认初始无内置模型，手动触发一次应用内模型下载，随后在硬件 GPU 上完成一次 AI 降噪。

### 4.3 Android（`.apk`）
1. 在打包 worktree 执行 `bash RawLabAndroid/scripts/fetch-rum-sdk.sh` 拉取并校验 RUM AAR。
2. 如当前网络环境存在 Android SDK CMake 3.22.1 访问外网 TLS 拦截（参见 `release-hosts.md`）：
   - 将共享缓存 `.cache/shared/macos-sources/` 与 `.cache/shared/hdr-codecs/` 中已校验归档解压至临时源码目录；
   - 创建临时 `GRADLE_USER_HOME`（软链 `~/.gradle/{caches,wrapper,native,android}`）并通过 `init.d/*.gradle` 向 `android.defaultConfig.externalNativeBuild.cmake.arguments` 注入各 `-DFETCHCONTENT_SOURCE_DIR_*` 与 `-DRAWLAB_*_CACHE`；同时导出 `RAWLAB_ANDROID_SOURCE_CACHE`、`RAWLAB_SOURCE_ARCHIVE_CACHE`、`RAWLAB_HDR_SOURCE_CACHE`、`RAWLAB_LENS_SOURCE_CACHE`。
3. 导出 `JAVA_HOME`、`ANDROID_HOME`、`RAWLAB_RELEASE_KEYSTORE`、`RAWLAB_RELEASE_PASSWORD_FILE` 后运行 `bash RawLabAndroid/scripts/build-release.sh`，确认：
   - RawLab Analog 引擎已静态编入 `librawlab-jni.so`；构建脚本硬性校验 APK 中不出现独立 `/librawlab_analog.so` 或 `assets/AnalogAssets/`。
   - Release APK DEX 包含全部 RawLab 与 RUM JNI 类定义；
   - `apksigner` 证书 SHA-256 严格匹配 `$RAWLAB_ANDROID_CERT_SHA256`；
   - 全部 `.so`（Pro 包含引擎 `librawlab_analog.so`）通过 16 KiB 对齐检查。
4. 运行正式包模拟器冷启动冒烟（**严禁对真机运行以免卸载用户数据**）：
   ```bash
   ANDROID_HOME="$HOME/Library/Android/sdk" \
     bash RawLabAndroid/scripts/smoke-release-apk.sh "$DIST/RawLab-Android-$VERSION.apk" --avd rawlab-v0111-triage-android15
   ```
   （如使用默认 ADB `5037` 端口，可避免 `emulator` 未注册到自定义 ADB 端口导致等待超时。）

### 4.3.1 罕见格式 RAW 与 Android 实体 GPU 门禁（发布前必过）

托管 CI 没有 GPU，macOS 托管机也不跑 `external_raw` 标签的真实 RAW 测试；0.17.0 的 Android 驱动问题与 DNG、单色 RAW 问题都落在这块盲区。每个候选版本都要在本机桌面和实体 Android 平板上各跑一次本门禁，缺真机不能免除。

1. **样片来源**：清单固定在 `lutools/tests/fixtures/raw-gate-samples.json`，全部来自 raw.pixls.us，逐个核对过站点标注的 CC0 许可与 SHA-256（核对方法写在清单的 `license_evidence`）。样片不入库：脚本默认在主工作区 `.cache/shared/raw-gate-2026-12/` 与 `.cache/shared/raw-reference/raw-pixls-large-20261022/` 查找，新机器加 `--fetch <目录>` 从 raw.pixls.us 下载并校验。清单 `samples` 里的样片在本机缺失或校验不符直接判失败，不会跳过。清单的 `not_covered` 列出公开渠道还没有 CC0 样片的机型（目前是 Leica M11）：表格下方逐条写出机型和原因，但不计入判定和退出码，避免门禁因为拿不到的样片而常红；有了公开样片后把它移进 `samples`。
2. **桌面**：用任一 `BUILD_TESTING=ON` 的 lutools 构建目录（例如 4.1 中 arm64 的 `RAWLAB_BUILD_DIR`），脚本构建 `raw_gate_tests`，通过环境变量 `RAWLAB_TEST_RAW_GATE_DIRECTORY` 传入样片目录并执行 `ctest -L raw_gate`（`external_raw` 的子集，每个样片一个测试、各自进程）：GPU 选 Auto，渲染 1280 预览后原尺寸导出 JPEG，并核对宽高比、像素数（不低于 raw.pixls.us 登记值的 80%）和画面非纯色。
3. **Android 实体设备**：平板 Lenovo TB320FC（Adreno 730，Android 15，序列号见 `release-hosts.md`）。在 `RawLabAndroid/` 下构建独立包名 `com.rawlab.android.rawgate` 的调试包，不覆盖用户安装与数据：
   ```bash
   ./gradlew -I tests/raw-gate.gradle -Pandroid.injected.build.abi=arm64-v8a :app:assembleDebug :app:assembleDebugAndroidTest
   ```
   APK 位于 `app/build/intermediates/apk/debug/app-debug.apk` 与 `app/build/intermediates/apk/androidTest/debug/app-debug-androidTest.apk`。脚本拒绝其他包名的 APK；只用 `adb -s <serial>`，只做 `install -r -t`，从不清数据；运行结束时（包括失败和超时）只卸载 `com.rawlab.android.rawgate` 与 `com.rawlab.android.rawgate.test` 两个隔离包，用户安装的 `com.rawlab.android` 与 `com.rawlab.android.test` 绝不卸载、清数据或覆盖安装；样片逐个推到 `/data/local/tmp/rawlab-raw-gate/`，测完即删。每个样片按 GPU 模式 Auto 与 Force 各起一次独立的插桩进程（`RawGateInstrumentedTest`），经应用的 `NativeProcessor` 取缩略图、渲染 1280 预览、原尺寸导出 JPEG（含元数据写回），并记录实际后端、耗时和进程 RSS 峰值。源文件元数据读不出时（#930 起导出照常完成、只丢拍摄信息），这一行仍判 `PASS`；拍摄信息丢失由 `known issues` 列指向的问题跟踪（如 #925），不进入判定。
4. **一条命令跑完两端**（先确认平板上没有其他任务在跑）：
   ```bash
   python3 scripts/release/raw_gate.py --desktop-build "$RAWLAB_BUILD_DIR" \
     --android <serial> --app-apk <app-debug.apk> --test-apk <app-debug-androidTest.apk>
   ```
   2026-12 实测整套约 9 分钟（桌面约 1 分钟，平板约 7.5 分钟）。脚本输出逐样片的 Markdown 表格，最后一行是结论，退出码：`0` 通过（`raw gate: PASS`），`1` 有检查失败（`raw gate: FAIL`），`3` 部分运行（`raw gate: PARTIAL (<实际覆盖范围>)`，例如只跑了桌面，或 Android 模式不含 `force`），`2` 参数错误。部分运行只能用于排查，不算门禁通过。Android 收尾清理失败（隔离包没卸掉、远端样片目录没删掉）时，结论行后面会再打一行 `raw gate cleanup incomplete …`，列出没清理掉的项和可直接执行的手动命令，退出码不变；桌面日志在构建目录的 `raw-gate-ctest.log`，Android 每次运行的日志在 `--out`（默认 `.cache/tmp/raw-gate/`）。
5. **通过标准**：桌面与 Android 两端都跑、Android 模式含 `force`，表格每个单元格都是 `PASS`，结论行为 `raw gate: PASS`、退出码为 `0`；表格下方的 `Not covered` 行只作记录，不影响结论，但要随表格一起写进发布记录；Force 列的预览与导出后端必须都是 `gles`（Force 报告 CPU 视为伪造 GPU 结果，判失败）；Auto 列如实记录后端。`known issues` 列只是指向已登记的问题，不改变判定。出现 `FAIL` 时先修复；若用户明确批准带着已知问题发布，须在 `BUILD-PROVENANCE.json` 与发布说明中写明失败行、失败阶段和 issue 编号。
6. 把表格与运行环境（设备型号、Android 版本、GLES 渲染器、APK 的提交 SHA）写进 `BUILD-PROVENANCE.json`；隔离包已由脚本卸载：留在平板上会多出一个 RawLab 图标和图片打开入口，可能让用户“总是用 RawLab 打开”的默认选择失效。脚本被 `kill`、`timeout` 等信号终止时来不及卸载（只有 Ctrl-C 会正常清理），此时手动执行 `adb -s <serial> uninstall com.rawlab.android.rawgate.test` 与 `adb -s <serial> uninstall com.rawlab.android.rawgate`。

### 4.4 iOS（未签名 `.ipa`）
1. 导出 `DEVELOPER_DIR` 指向完整 Xcode（`iOS 27.1+ SDK`），运行 `bash scripts/ci/check-ios-sdk.sh` 与 `bash scripts/rum/prepare-ios.sh`。
2. 构建并校验三切片 `sony2fuji.xcframework`：`RAWLAB_RELEASE=1 bash lutools/platform/ios/build-framework.sh` + `bash lutools/platform/ios/verify-framework.sh`（需要时可传本地 `-DFETCHCONTENT_SOURCE_DIR_*`）。
   - `RAWLAB_RELEASE=1` 让每个切片在预编译 Metal 库没能全部生成时构建失败（#903）；不带它的开发构建只打印警告并写入运行时编译的桩。发布时必须用本步新构建的框架，不要沿用开发构建留下的 `lutools/build-ios/sony2fuji.xcframework`。
   - `build-framework.sh` 默认 `JOBS=6`，按 CI 托管机设定；本机发布时显式传 `JOBS="$(sysctl -n hw.ncpu)"` 缩短三切片串行编译。若同时在跑 Android 或 macOS 构建、出现内存换页，退回默认值。
3. 使用 `xcodebuild -project RawLab/RawLab.xcodeproj -scheme RawLab -configuration Release -sdk iphoneos -jobs "$(sysctl -n hw.ncpu)" CODE_SIGN_IDENTITY="" CODE_SIGNING_REQUIRED=NO CODE_SIGNING_ALLOWED=NO build` 构建未签名应用。
4. 校验 `RawLab.app` 内 `Info.plist` 版本号、构建号、`MinimumOSVersion`、`arm64` 架构及内嵌 `Frameworks/{sony2fuji,AlibabaCloudRUMSDK}.framework`，放入 `Payload/RawLab.app` 后用 `ditto -c -k --keepParent Payload "$DIST/RawLab-iOS-$VERSION-unsigned.ipa"` 打包，并校验 `unzip -Z1` 顶层目录为 `Payload/RawLab.app/`。

---

## 五、清单生成、Draft 上架与发布后线上验签

1. 生成 `$DIST/BUILD-PROVENANCE.json`（对标历史 Release 结构，如实区分本机/远端已验证项、Hosted CI 结果与未覆盖物理硬件项）。
2. 在 `$DIST/` 下生成并校验 `$DIST/SHA256SUMS.txt`（包含其余 12 个资产的 `shasum -a 256`，不含自身；运行 `shasum -a 256 -c SHA256SUMS.txt` 须 12/12 `OK`）。
3. **先创建空 Draft，再并发上传并核验全部 13 个资产**（Draft 不会影响线上 `releases/latest` 自动更新）：
   ```bash
   GH_TOKEN="$(gh auth token --user dancancer)" bash scripts/release/upload-draft-release.sh \
     --version "$VERSION" --dist "$DIST" --notes-file "$NOTES_FILE" --jobs 4
   ```
   - 先在本地核对 `$DIST/` 恰好是上表 13 个文件、`SHA256SUMS.txt` 12/12 校验通过，任何 GitHub 写操作都在此之后；
   - 空 Draft 建好后 3–4 路并发上传（`--jobs`），单个资产失败按退避重试（`--attempts`，默认 4 次，`--clobber` 覆盖半截资产）；仍失败时在 stderr 列出失败资产，直接重跑同一命令即可续传，Draft 保持未发布；
   - 同 tag 已有 Draft 时复用，已正式发布时拒绝执行；脚本从不转正。
4. 脚本最后通过 GitHub API 核对 Draft 资产数量为 `13`、文件名集合一致，且每个资产 `state=uploaded`、`size` 与 `digest`（`sha256:`）与本地逐字节一致，打印 `remote: 13/13 assets match local size and sha256`；API 未返回 `digest` 时同样判失败。**任何不一致严禁转正**。仅需复核时加 `--verify-only`。
5. 全部核验一致后正式发布：
   ```bash
   GH_TOKEN="$(gh auth token --user dancancer)" gh release edit "v$VERSION" \
     --repo dancancer/RawLab --draft=false --latest
   ```
6. **发布后必须立即执行线上拉取验签**（依据 [桌面端发布 SOP](desktop-release.md#acceptance-and-publication)）：
   - 从 `https://github.com/dancancer/RawLab/releases/latest/download/{appcast-arm64.xml,appcast-x86_64.xml,windows-stable.json}` 真实下载三份更新元数据，分别运行 `verify-sparkle.swift` 与 Windows `update-manifest verify`（校验绑定刚上传的 `.nupkg`）；
   - 使用 `curl -fsSLI` 检查全部版本化包下载链接返回 HTTP `200` 且 `content-length` 与 `BUILD-PROVENANCE.json` 匹配。
7. 全部验收完成后清理本地与远端临时构建树/目录，保留 `"$HOME/.config/rawlab/"` 与主工作区本地素材完整。
8. 主仓库正式发布并完成线上验签后，按 [RawLab 官网维护与发布操作手册](website-release-guide.md) 同步更新私有官网仓库 `dancancer/rawlab-website` 的版本元数据、下载直链与样片，并增量发布至 `https://raw-lab.io`。

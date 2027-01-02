# RawLab 统一发版与各端打包操作手册（How-to）

> 本文档是 RawLab **全平台正式发布打包、签名、门禁验收与 GitHub Release 上架的权威操作指南**。取得用户**发布与签名授权**后，直接依据本手册与本机私有配置执行，不得重复向用户索要证书路径、Sparkle 密钥位置、AI 缓存或远端主机连接方式。

---

## 1. 本机私有配置约定（权限 `600`，严禁入库）

1. **环境变量配置**：`"$HOME/.config/rawlab/release-env.sh"`（仅存路径、公开身份与 SHA-256 指纹，无明文口令/私钥）。在 `set +x` 下 `source` 加载，导出：
   - macOS：`RAWLAB_CODESIGN_IDENTITY`、`RAWLAB_CODESIGN_KEYCHAIN`、`RAWLAB_CODESIGN_KEYCHAIN_PW_FILE`、`RAWLAB_UPDATE_CERTIFICATE_SHA256`、`RAWLAB_SPARKLE_PUBLIC_KEY`、`RAWLAB_SPARKLE_CACHE`、`SPARKLE_BIN`、`SPARKLE_PRIVATE_KEY_FILE`、`RAWLAB_ONNXRUNTIME_ROOT`（若仍导出 `RAWLAB_DUALDN_MODEL_DIR`，仅用于构建期校验，不打包进正式包）。
   - Android：`RAWLAB_RELEASE_KEYSTORE`、`RAWLAB_RELEASE_PASSWORD_FILE`、`RAWLAB_RELEASE_KEY_ALIAS`、`RAWLAB_ANDROID_CERT_SHA256`。
   - Windows：`WINDOWS_TRUST_JSON`、`WINDOWS_PRIVATE_PEM`。
2. **远端主机指南**：`"$HOME/.config/rawlab/release-hosts.md"`，记录 Windows 打包机（`Paul-dev`）、Windows 物理独显测试机（`DESKTOP-216`）、macOS 二机验签机（`Mac-mini.lan`）、完整 Xcode `DEVELOPER_DIR`、Android 平板序列号（Lenovo TB320FC）及局域网缓存详情。
3. **安全红线**：
   - 严禁读取、打印或复制任何口令文件与私钥明文；仅传文件路径或在 `set +x` 下读取解锁；Windows 私钥仅在签名瞬间传入并在 `try { ... } finally { Remove-Item ... -Force }` 中销毁且核对 `Test-Path` 为 `False`。
   - GitHub 操作统一使用 `GH_TOKEN="$(gh auth token --user dancancer)"`。

---

## 2. 标准产物清单（15 个文件，不多不少）

| 序号 | 文件名 | 说明 |
| :---: | :--- | :--- |
| 1 | `RawLab-Mac-<version>-arm64.zip` | Apple Silicon macOS 应用包（Core ML 运行时 + RUM + Sparkle，不含模型权重，按需下载） |
| 2 | `RawLab-Mac-<version>-x86_64.zip` | Intel macOS 应用包（禁用 AI + RUM + Sparkle） |
| 3 | `RawLab.Desktop-stable-Setup.exe` | Windows x64 当前用户安装器（DirectML 运行时 + 自动更新，不含模型权重） |
| 4 | `RawLab.Desktop-<version>-stable-full.nupkg` | Velopack 更新包（供 `windows-stable.json` 校验与更新） |
| 5 | `RawLab-Windows-<version>-x64.zip` | Windows x64 手动免安装包（DirectML 运行时，不含模型权重） |
| 6 | `RawLab-Linux-<version>-x86_64.AppImage` | Linux x64 测试版单文件应用（ONNX Runtime + WebGPU 插件，不含模型权重；未签名，需要 glibc 2.35，支持 Ubuntu 22.04、Linux Mint 21、Debian 12 及之后版本） |
| 7 | `RawLab-Linux-<version>-third-party-sources.tar` | AppImage 内 LGPL、GPL、MPL 组件的源码，须与 AppImage 一同上传 |
| 8 | `RawLab-Android-<version>.apk` | Android 正式签名 APK（`arm64-v8a` + `x86_64`，16 KiB 对齐，含 RUM） |
| 9 | `RawLab-iOS-<version>-unsigned.ipa` | iOS 未签名正式包（含 `sony2fuji.framework` 与 RUM SDK） |
| 10 | `RawLab-<version>-source.tar.gz` | 正式 Tag 提交的源码，加上 `dependency-sources/` 里各平台依赖库的源码（约 370 MB；Adobe DNG SDK 只给官方下载地址） |
| 11 | `appcast-arm64.xml` | 已签名 macOS Apple Silicon Sparkle 更新源 |
| 12 | `appcast-x86_64.xml` | 已签名 macOS Intel Sparkle 更新源 |
| 13 | `windows-stable.json` | 已 P-256 签名 Windows 更新描述文件 |
| 14 | `BUILD-PROVENANCE.json` | 构建来源、SHA-256、CI 与硬件验证边界证明 |
| 15 | `SHA256SUMS.txt` | 涵盖 1–14 共 14 个文件的 `shasum -a 256` 清单（不含自身） |

> **关键边界**：
> - **外置 AI 模型**：桌面端正式包仅随包提供推理运行时（ONNX Runtime / DirectML）与 `ai-model-catalog.json`，**严禁**内置 DualDn / Ansel / NAFNet 权重；Intel macOS 不含 AI 运行时。
> - **RawLab Analog（A6 开源静态引擎与洁净资产）**：RawLab Analog 引擎静态编入四端 `lutools` 核心库；四端正式产物必须且仅能打包 `Shared/AnalogAssets/` 下的洁净资产 `film_pack_v4.rfilm` 与 `diffusion_catalog.roptics`（由 `scripts/ci/test_a6_license_audit.py` 校验），**严禁**出现旧版 `film_pack_v3.rfilm` 或任何独立动态库（`librawlab_analog.*`、`rawlab_analog.dll`、`librawlab_analog.so`）。
> - **严禁上传**：`RawLab.Desktop-stable-Portable.zip`、`RELEASES-stable`、`releases.stable.json`、`assets.stable.json` 严禁上传。仅更新部分平台的热修复发布须按 [desktop-release.md](desktop-release.md#acceptance-and-publication) 完整保留并校验 `appcast-arm64.xml`、`appcast-x86_64.xml` 与 `windows-stable.json`。
> - **没有 Linux 包的修复版**：从 `main` 切出的 `0.18.x` 按该 Tag 自带的手册与脚本发布 13 个文件。
> - **只更新一部分平台的修复版**（例如只有 Windows 的 `0.20.1`）：只上传有改动的平台的包、源码归档、三个更新描述文件、`BUILD-PROVENANCE.json` 与 `SHA256SUMS.txt`，没改动的平台的更新描述文件从上一版逐字节带过来。`README.md`、`docs/README*.md` 与 `docs/guides/` 的安装说明里，其余平台改指上一个完整版本，下次全平台发布时全部改回。

---

## 3. 如何隔离打包工作区并完成发版前快检

1. **检出目标 Tag 到独立 worktree 并验证版本**（不污染主工作区及未跟踪目录如 `release-artifacts/`）：

   ```bash
   git fetch origin --tags
   COMMIT_SHA="$(git rev-parse "v$VERSION^{commit}")"
   git worktree add --detach "../rawtools-worktrees/v$VERSION-pkg" "$COMMIT_SHA"
   python3 "../rawtools-worktrees/v$VERSION-pkg/scripts/version/generate.py" --check
   ```

2. **生成源码归档与 UTF-8 发布说明**：

   ```bash
   python3 "../rawtools-worktrees/v$VERSION-pkg/scripts/release/source_archive.py" "$DIST"
   ```

   **门禁判断**：退出 `0`，第一行的提交与 `$COMMIT_SHA` 一致；记下第二行的 SHA-256。不要直接用 `git archive`：`0.9.0` 到 `0.18.4` 就是这样漏掉了依赖库源码，`upload-draft-release.sh` 会拒绝这样的归档。

   发布说明里的链接要写完整地址（`https://github.com/dancancer/RawLab/blob/v<version>/docs/...`）：相对链接在 GitHub Release 页面上打不开。准备 UTF-8 格式 `$NOTES_FILE`（同时传给 `macos_appcast.py --notes`、Windows `update-manifest sign` 与 `upload-draft-release.sh --notes-file`）。

3. **在切 `release/*` 前与打包 worktree 中各跑一次发版前本机快检**：

   ```bash
   bash scripts/release/preflight.sh               # 版本/文档链接 + Metal Toolchain + RawLabMac 全量类型检查 + macOS/iOS apple-models
   bash scripts/release/preflight.sh --models none  # 仅跑前四步（约 1 分钟）
   ```

   - **门禁判断**：`version`、`docs`、`metal-toolchain`（调用 `lutools/cmake/generate_metal_libraries.py --probe`，缺失时运行 `xcodebuild -downloadComponent MetalToolchain`）、`mac-compile`（含 `RAWLAB_RUM`）与 `models-macos|ios` 须全部打印 `PASS` 并退出 `0`；SwiftPM 缓存位于 `<worktree>/.cache/tmp/release-preflight`（可用 `RAWLAB_PREFLIGHT_CACHE` 覆盖），发布后随 worktree 删除。
   - **切 `release/*` 前核对 Linux 测试版的清单**：发布说明和中英文用户手册里“还没有的功能”与“还没测过”的内容要和本次版本一致，例如“选择主体”是否已经提供。打 Tag 后手册已封进源码归档，说明也会写进更新信息，来不及再改。

4. **CI 手动 `full` 与 `build` 门禁错峰派发**（若需手动触发 `.github/workflows/ci.yml`）：
   - 先派发 `platform=macos checks=full`（`cold=true`，完成后保存原生缓存），待其 `Save successful native dependencies` 完成或跳过后再派发 `platform=macos checks=build`，避免冷编争用托管并发额度；不同 `(platform, checks)` 互不取消，同一组合重复派发会取消前次。自动触发的 `release/*` / `hotfix/*` / `-> main` PR 默认走 `checks=full`（`cold=false` 复用精确缓存）。

---

## 4. 如何执行全平台打包、签名与真机硬件门禁

### 4.1 macOS（`arm64` + `x86_64`）

详细架构与签名细节见 [desktop-release.md](desktop-release.md#2-macos-how-to-build-sign-and-generate-appcasts) 与 [macOS 文档](../../RawLabMac/README.md)。

1. **加载环境并解锁钥匙串**（在 `set +x` 下执行 `source "$HOME/.config/rawlab/release-env.sh"` 并解锁 `$RAWLAB_CODESIGN_KEYCHAIN`）。
2. **构建并签名 `arm64`**（使用独立 `RAWLAB_BUILD_DIR`）：
   ```bash
   RAWLAB_RELEASE=1 RAWLAB_ARCH=arm64 RAWLAB_DUALDN=1 \
     RAWLAB_ONNXRUNTIME_ROOT="$RAWLAB_ONNXRUNTIME_ROOT" \
     RAWLAB_RELEASE_ZIP="$DIST/RawLab-Mac-$VERSION-arm64.zip" \
     bash RawLabMac/build.sh
   ```
   - `RAWLAB_RELEASE=1` 强制启用 `SONY2FUJI_REQUIRE_EMBEDDED_METAL`（11 个核心预编译 Metal 库及 `Contents/Resources/HDRCanvas.metallib` 缺一即失败）；硬性校验 `Contents/Resources/AI/DualDn` 不存在、`Contents/Resources/ai-model-catalog.json` 存在，且 `Contents/Resources/AnalogAssets/` 仅含 `film_pack_v4.rfilm` 与 `diffusion_catalog.roptics`。
   - 生成并验签 `$DIST/appcast-arm64.xml`：
     ```bash
     python3 scripts/release/macos_appcast.py \
       --app "$SIGNED_APP" --archive "$DIST/RawLab-Mac-$VERSION-arm64.zip" --arch arm64 \
       --private-key "$SPARKLE_PRIVATE_KEY_FILE" --sparkle-bin "$SPARKLE_BIN" \
       --notes "$NOTES_FILE" --output "$DIST/appcast-arm64.xml"
     swift scripts/release/verify-sparkle.swift "$RAWLAB_SPARKLE_PUBLIC_KEY" "$DIST/appcast-arm64.xml" feed
     ```
3. **构建并签名 `x86_64`**（独立 `RAWLAB_BUILD_DIR`，显式清除 AI 环境变量）：
   ```bash
   env -u RAWLAB_DUALDN_MODEL_DIR -u RAWLAB_DUALDN_MANIFEST_SHA256 -u RAWLAB_ONNXRUNTIME_ROOT \
     RAWLAB_RELEASE=1 RAWLAB_ARCH=x86_64 RAWLAB_DUALDN=0 \
     RAWLAB_RELEASE_ZIP="$DIST/RawLab-Mac-$VERSION-x86_64.zip" \
     bash RawLabMac/build.sh
   ```
   按同样步骤生成并验签 `$DIST/appcast-x86_64.xml`。
4. **验收**：
   - 本机运行双架构冒烟与更新契约回归：
     ```bash
     bash RawLabMac/tests/workspace/smoke.sh
     bash RawLabMac/tests/updates/update-trust.sh
     bash RawLabMac/tests/updates/sparkle-adapter.sh
     ```
   - **Apple Silicon 真实硬件 Core ML AI 门禁（发布前必过）**：托管 macOS VM 无物理 GPU，必须在物理 Apple Silicon Mac 上运行以下门禁（脚本拒绝在非 `arm64`、虚拟机或发生跳过时通过）：
     ```bash
     bash RawLabMac/tests/dualdn-api-package.sh
     ```
     必须全部覆盖并真实执行 `ai_session_memory`、`dualdn_native` 与 `dualdn_api`。
   - **超过 128 MP 的大图门禁（发布前必过）**：在 `>= 36 GB` 内存的 Apple Silicon Mac 上配置 `-DSONY2FUJI_TEST_LARGE_RAW=<IQ4 样张> -DRAWLAB_DUALDN_TEST_PACKAGE=<模型包>`，运行：
     ```bash
     ctest --test-dir "$RAWLAB_BUILD_DIR" -L large_photo --output-on-failure
     ```
     样张为 raw.pixls.us #3900 Phase One IQ4 150MP IIQ（CC0，SHA-256 前缀 `c8c94e41b394`，主工作区共享缓存位于 `.cache/shared/raw-gate-2026-12/`）。`large_photo_hdr` 与 `large_photo_ai` **均须显示 `Passed`**（显示 `Skipped` 不算通过；Ultra HDR JPEG 在配额不足机型上允许返回 status 5 / reason 10 且不留文件）。
   - **真实 RAW 回归（`external_raw`，发布前必过）**：托管 CI 没有真实样张，这组测试只在本机运行。在同一构建目录追加样张配置（路径为主工作区共享缓存；`lutools/examples/DSC06251.ARW` 是指向 `.cache/shared/raw/` 的本地软链接，`sony_highlights` 固定读取它，在工作树中运行时需同样建好）：
     ```bash
     S="$MAIN/.cache/shared"   # MAIN 为主工作区
     cmake -S lutools -B "$RAWLAB_BUILD_DIR" \
       -DSONY2FUJI_TEST_RAW="$MAIN/lutools/examples/DSC06251.ARW" \
       -DSONY2FUJI_TEST_LENS_WAVELET_RAW="$MAIN/lutools/examples/DSC06251.ARW" \
       -DSONY2FUJI_TEST_SONY_ASPECT_RAW="$S/raw/071398b87e4e9886df7ffcc935f71a0162565c1c4c2db4ba9aa9ea1a9802cfe8.arw" \
       -DSONY2FUJI_TEST_NON_BAYER_RAW="$S/raw/e7fad1162b013d9e73ce659ef0aefd7c02563164028e2707f4a72ae5516a3a53.raf" \
       -DSONY2FUJI_TEST_FORMAT_DIRECTORY="$S/raw-reference" \
       -DSONY2FUJI_TEST_RAW_GATE_DIRECTORY="$S/raw-gate-2026-12"
     ctest --test-dir "$RAWLAB_BUILD_DIR" -L external_raw -E '^(raw_gate_|large_photo_)' --output-on-failure
     ```
     `raw_gate_*` 由 4.3.1 的 `raw_gate.py` 覆盖（它同时读取两个样张目录），`large_photo_*` 由上一步大图门禁覆盖，这里都排除。其余测试须全部 `Passed`，只有 `sony_arw6_photo` 例外并写入 `BUILD-PROVENANCE.json`：它需要 ARW6 压缩（Compression `32766`）的 ILCE-7M5 照片 `DSC06333.ARW`，共享缓存中没有，未配置时显示 `Skipped`，记为未覆盖。
   - **真实启动与二机验签**：启动 `arm64` 正式包确认初始无内置模型、界面触发一次下载并在 Core ML GPU 跑通 AI 降噪；`x86_64` 确认常规启动与更新。传输到 `Mac-mini.lan` 执行 `codesign --verify --deep --strict --all-architectures` 及 `DYLD_PRINT_LIBRARIES=1 "<app>/Contents/MacOS/RawLabMac" --smoke missing.raw /tmp/dyld-smoke`（切勿传 `--help`）。
   - **包内命令行验收**：核对 `"<app>/Contents/MacOS/sony2fuji" --version` 与 `Shared/version.json` 一致，并在 `Mac-mini.lan` 用空 `HOME`、无 `DYLD_*` 环境变量及 `DYLD_PRINT_LIBRARIES=1` 确认其仅加载包内 `Contents/Frameworks` 与系统库。

### 4.2 Windows（`x64`）与 `windows-stable.json`

1. **在 `Paul-dev` 准备缓存联接并构建发布包**：
   将 `RawLab-$VERSION-source.tar.gz`、`UpdateTrust.release.json` 与发布说明传至 `Paul-dev` 并解压至干净目录 `$src`（清理 `$src` 前务必先用 `cmd /c rmdir "$src\.cache\shared"` 拆联接，禁止对联接使用 `Remove-Item -Recurse`）：
   ```powershell
   New-Item -ItemType Directory -Force "$src\.cache" | Out-Null
   New-Item -ItemType Junction -Path "$src\.cache\shared" -Target 'E:\RawLabRelease\.cache\shared' | Out-Null
   $env:NUGET_PACKAGES = 'E:\RawLabRelease\.cache\shared\nuget'
   $env:RAWLAB_SOURCE_ARCHIVE_CACHE = 'E:\RawLabCI\cache\rawlab-deps'
   $env:RAWLAB_LENS_SOURCE_CACHE = 'E:\RawLabCI\cache\lens-sources'
   $env:RAWLAB_HDR_SOURCE_CACHE = 'E:\RawLabRelease\.cache\shared\hdr-codecs'

   ./RawLabWindows/build.ps1 -ReleasePackage `
     -DotNet $DotNet -UpdateTrustFile $PublicTrustJson `
     -OnnxRuntimeRoot 'E:\RawLabCI\cache\onnxruntime\windows-directml-1.23.0\installed' `
     -ReleaseOutput $NewOutputDirectory
   ```
   核对 `out\publish\RawLab.exe` 的 `FileVersion` / `ProductVersion` 与 `Shared/version.json` 一致，`AI\DualDn` 与 `rawlab_analog.dll` 不存在，`ai-model-catalog.json` 与洁净 `AnalogAssets\` 存在。
2. **签名并校验 `windows-stable.json`**（因 `UpdatePackageVerifier` 需读取 PE 版本，必须在 Windows 执行；私钥须在 `try { ... } finally { Remove-Item ... -Force }` 内临时传入并核实 `Test-Path` 为 `False`）：
   ```powershell
   $ExpirationUtc = [DateTimeOffset]::UtcNow.AddDays(365).ToString("o")
   dotnet run --project scripts/release/update-manifest -c Release -- sign `
     $PublicTrustJson $PrivatePem $FullNupkg $Version $Build 0.9.0 `
     $ExpirationUtc $NotesFile windows-stable.json
   dotnet run --project scripts/release/update-manifest -c Release -- verify `
     $PublicTrustJson windows-stable.json $FullNupkg 0.9.0
   ```
3. **取回产物与验证工具**：仅将 `RawLab.Desktop-stable-Setup.exe`、`RawLab.Desktop-$VERSION-stable-full.nupkg`、`RawLab-Windows-$VERSION-x64.zip` 与 `windows-stable.json` 放入 `$DIST/`；另取构建树中的 `dualdn_probe.exe` 与 `bin\Release\windows_vram_gate_host.exe`（由 `RawLabWindows/native/CMakeLists.txt` 编译自 `RawLabWindows/tests/native/vram_gate_host.cpp`）供下两步硬件门禁使用（不放入 `$DIST/`）。
4. **物理独显 DirectML 冒烟（`DESKTOP-216`，必做）**：
   必须经原生 Windows OpenSSH 端口 **`2222`** 连接（端口 `22` 进入 WSL2 会触发 `PreferSystem32Images` 加载 `System32\onnxruntime.dll`，脚本检测到即拒绝）。加 `-NonInteractive` 运行 [smoke-windows-gpu.ps1](../../scripts/release/smoke-windows-gpu.ps1)，从包外传入 `-ModelDir`：
   - **门禁判断**：无内置 `AI\DualDn`、含 `ai-model-catalog.json` 与 DirectML 运行库、`dualdn_probe --validate` 与强制 DirectML `pipeline`（`producer` 含 DirectML 无回退）、`sony2fuji.exe` CLI 出图、ExifTool 版本、`sony2fuji_ai_available=1` + `sony2fuji_ai_hardware_available=1` 全部 `PASS`，`%LOCALAPPDATA%\RawLab` 前后一致、临时目录已清理；将输出的 `SUMMARY:` 行写入 `BUILD-PROVENANCE.json`。
5. **8 GB 显存模拟门禁（`DESKTOP-216`，必做）**：
   经端口 `2222` 加 `-NonInteractive` 运行 [gate-windows-vram.ps1](../../scripts/release/gate-windows-vram.ps1)（利用 `SONY2FUJI_SIMULATED_VRAM_BYTES=8589934592` 按 8 GB 卡预算运行，每 50 ms 采样 `\GPU Process Memory\Dedicated Usage`，默认上限 `7.0 GiB`；三次调用共约 30 分钟）：
   - **第 1 次（全流程，默认 `-Flows`）**：Panasonic DC-G9M2（100 MP, id 7000）、Fujifilm GFX100S（id 4495）、Hasselblad X2D 100C（id 6565）、Sony ILCE-7RM5（61 MP, id 6235）、Pentax K-1（36 MP, id 2471），并加 `-BaselineRaw` 指向 G9M2 跑无开关参考行；
   - **第 2 次（`-Flows photo`）**：Phase One IQ4 150MP（id 3900）与 Panasonic DC-S1RM2（177 MP, id 7724），只跑 `photo`（v0.18.0 两者均走 `T2` 分带，峰值 0.17 GiB；>128 MP 的 HDR/AI 由第 6 步大图门禁覆盖）；
   - **第 3 次（`-Flows "mask;heal;mask-auto;heal-auto"`）**：Sony ILCE-7RM5、Panasonic DC-G9M2、Pentax K-1（对照）。
   - **门禁判断**：Force 行（`photo`、`hdr`、`ai-fast`、`ai-quality`、`mask`、`heal`）须成功且真实走 D3D11/DirectML 无回退、stderr 有开关生效行、专用显存峰值 `> 0` 且 `<= 7.0 GiB`、退出码 `0`；Auto 行（`photo-auto`、`mask-auto`、`heal-auto`）须退出码 `0` 且与参考行像素一致（平均绝对差 `<= 0.5/255`、差值 `> 4` 像素 `<= 0.1%`）。将 `GATE:` / `PASS:` 行与 `results.json` 归档写入 `BUILD-PROVENANCE.json`。
   - 本门禁只按 8 GB 卡的预算限制 RawLab 自己的显存规划，不能复现真实 8 GB 显卡上的驱动换页和显存耗尽；实体 8 GB 卡的验证跟踪见 #1038。
   - **实卡模式（`-Physical`，可选，不替代本步）**：在专用显存不超过 `-MaxPhysicalVramBytes`（默认 8 GiB）的实体卡上用同样三次调用（去掉 `-BaselineRaw`）加 `-Physical`。脚本不设模拟开关并要求 stderr 没有开关生效行；门禁宿主的 `adapters` 子命令按 RawLab 的选卡顺序列出显卡，所选显卡超过上限即拒绝；默认显存上限取该卡的 DXGI 本地预算减去运行前桌面在该卡上的专用占用，向下取整到 0.25 GiB；Auto 行改与同一编辑的 GPU Off（CPU）输出比对，阈值不变。
6. **Windows >128 MP 大图门禁与真机下载冒烟**：
   在物理 GPU Windows 主机运行：
   ```bash
   python3 RawLabWindows/build-remote.py --profile <主机> --verify --ctest-filter '^large_photo_hdr$' --raw <IQ4 样张>
   ```
   并用 `build.ps1 -DualDnModel <模型包>` 构建后运行 `ctest -R '^large_photo_ai$'`（传入 `-DSONY2FUJI_TEST_LARGE_RAW`），两项均须 `Passed`（非 `Skipped`）。随后在物理 DirectML 独显机启动正式包完成应用内模型按需下载与 GPU AI 降噪。

### 4.3 Android（`.apk`）与跨端罕见 RAW / 实体 GPU 门禁

1. **拉取 RUM 并构建签名 APK**：
   ```bash
   bash RawLabAndroid/scripts/fetch-rum-sdk.sh
   # 若局域网存在 CMake 3.22 FetchContent TLS 拦截，使用共享缓存 .cache/shared/{macos-sources,hdr-codecs}/ 并通过 init.d/*.gradle 注入 -DFETCHCONTENT_SOURCE_DIR_*
   JAVA_HOME="$JAVA_HOME" ANDROID_HOME="$ANDROID_HOME" \
     RAWLAB_RELEASE_KEYSTORE="$RAWLAB_RELEASE_KEYSTORE" \
     RAWLAB_RELEASE_PASSWORD_FILE="$RAWLAB_RELEASE_PASSWORD_FILE" \
     bash RawLabAndroid/scripts/build-release.sh
   ```
   脚本会先核对“选择主体”和“选择物体”用的 ONNX Runtime（默认在主工作区 `.cache/shared/onnxruntime-android/`，可用 `RAWLAB_ANDROID_ONNXRUNTIME_ROOT` 指定，须写绝对路径），没有时从官方源码编译，约 15 分钟，需要 cmake 3.28+、ninja、Python 3.10+ 并能访问 GitHub。
   **门禁判断**：`build-release.sh` 硬性验证包内有 `lib/arm64-v8a/libonnxruntime.so`、`assets/AnalogAssets/` 仅含校验通过的 `film_pack_v4.rfilm` 与 `diffusion_catalog.roptics`、无 `librawlab_analog.so`、DEX 含全部 RawLab/RUM JNI 类、全部 `.so` 通过 16 KiB 对齐。脚本只打印签名证书，不做比对：须人工核对指纹与 `$RAWLAB_ANDROID_CERT_SHA256` 一致。
2. **模拟器冷启动冒烟**（**严禁对真机运行以免卸载用户数据**）：
   ```bash
   ANDROID_HOME="$HOME/Library/Android/sdk" \
     bash RawLabAndroid/scripts/smoke-release-apk.sh "$DIST/RawLab-Android-$VERSION.apk" --avd rawlab-v0111-triage-android15
   ```
3. **罕见格式 RAW 与 Android 实体 GPU 门禁（4.3.1，发布前必过）**：
   - 样片清单固定在 [raw-gate-samples.json](../../lutools/tests/fixtures/raw-gate-samples.json)（CC0，默认读取 `.cache/shared/raw-gate-2026-12/` 与 `.cache/shared/raw-reference/raw-pixls-large-20261022/`，新机器加 `--fetch <dir>`；`not_covered` 仅记录不计入判定）。
   - 在 `RawLabAndroid/` 构建隔离包名 `com.rawlab.android.rawgate`（绝不覆盖用户包 `com.rawlab.android`）：
     ```bash
     ./gradlew -I tests/raw-gate.gradle -Pandroid.injected.build.abi=arm64-v8a :app:assembleDebug :app:assembleDebugAndroidTest
     ```
   - 确认平板（Lenovo TB320FC，Adreno 730）空闲后一命令跑完桌面 + 真机（约 9 分钟）：
     ```bash
     python3 scripts/release/raw_gate.py --desktop-build "$RAWLAB_BUILD_DIR" \
       --android <serial> \
       --app-apk RawLabAndroid/app/build/intermediates/apk/debug/app-debug.apk \
       --test-apk RawLabAndroid/app/build/intermediates/apk/androidTest/debug/app-debug-androidTest.apk
     ```
   - **门禁判断**：结论行必须为 `raw gate: PASS`（退出码 `0`；`3` 为 `PARTIAL` 不算通过），桌面与 Android（含 `force`）全通过，Force 模式预览与导出后端必须均为 `gles`；脚本退出前自动卸载隔离包并清理 `/data/local/tmp/rawlab-raw-gate/`（若被 `kill`/`timeout` 强杀，手动执行 `adb -s <serial> uninstall com.rawlab.android.rawgate.test` 与 `com.rawlab.android.rawgate`）。将输出表格与设备环境写入 `BUILD-PROVENANCE.json`。

### 4.4 iOS（未签名 `.ipa`）

1. 导出指向完整 Xcode（`iOS 27.1+ SDK`）的 `DEVELOPER_DIR`，检查 SDK 并准备 RUM：
   ```bash
   bash scripts/ci/check-ios-sdk.sh
   bash scripts/rum/prepare-ios.sh
   ```
2. 构建并校验三切片发布框架（必须传 `RAWLAB_RELEASE=1`，缺预编译 Metal 库直接失败；可显式设 `JOBS="$(sysctl -n hw.ncpu)"`）：
   ```bash
   RAWLAB_RELEASE=1 JOBS="$(sysctl -n hw.ncpu)" bash lutools/platform/ios/build-framework.sh
   RAWLAB_RELEASE=1 bash lutools/platform/ios/verify-framework.sh
   ```
3. 构建未签名应用并校验/打包 `.ipa`：
   ```bash
   xcodebuild -project RawLab/RawLab.xcodeproj -scheme RawLab -configuration Release \
     -sdk iphoneos -jobs "$(sysctl -n hw.ncpu)" \
     CODE_SIGN_IDENTITY="" CODE_SIGNING_REQUIRED=NO CODE_SIGNING_ALLOWED=NO build
   ```
   核对 `Info.plist` 版本/构建号、`MinimumOSVersion`、`arm64` 架构与内嵌 `Frameworks/{sony2fuji,AlibabaCloudRUMSDK}.framework`，放入 `Payload/RawLab.app` 后 `ditto -c -k --keepParent Payload "$DIST/RawLab-iOS-$VERSION-unsigned.ipa"`，并用 `unzip -Z1` 确认顶层目录为 `Payload/RawLab.app/`。

### 4.5 Linux（`x86_64`，测试版 `.AppImage` 与第三方源码包）

对外一律写明“Linux 测试版”（英文 “Linux beta”）。依赖与各环境变量见 [Linux 文档](../../RawLabLinux/README.md)。

1. **在隔离的 Ubuntu 22.04 环境一键完成编译、全套测试、打包与第三方源码归档**：在装有 `sudo`、`unshare`、`chroot`、`findmnt`、`curl`、`rsync` 的 `x86_64` Linux 机器（如 [ci.md](ci.md) 中的 Proxmox VM 105，不改动宿主机任何软件包）把 `RawLab-$VERSION-source.tar.gz` 解压到干净目录，在该目录运行：
   ```bash
   OUT="$PWD/.cache/tmp/appimage"
   APPIMAGE="$OUT/RawLab-Linux-$VERSION-x86_64.AppImage"
   bash RawLabLinux/Packaging/build-ubuntu22-appimage.sh "$OUT"
   ```
   - 脚本自动下载并按固定 SHA-256 校验官方 `ubuntu-base-22.04.5` 与构建工具，在私有挂载命名空间内拉取 `jammy-security` 最新安全补丁并写出 `$OUT/RawLab-Linux-$VERSION-ubuntu22-packages.tsv` 清单；从固定官方源码编译 `libgphoto2 2.5.31` 与 `lensfun 0.3.4`，构建带 AI 降噪的核心库与客户端并跑完全套核心与客户端测试。
   - Ubuntu 22.04 的免费安全更新到 2027 年 5 月为止（[发行周期](https://ubuntu.com/about/release-cycle)）。之后发版前先定好随包的 OpenSSL、GLib、libxml2、krb5 从哪里取修复版，不能继续打包没有修复的版本。
   - **严禁直接在 Ubuntu 24.04 宿主上调用 `build-appimage.sh` 发版**：`make_appdir.py` 默认强制校验全部 ELF 的 `GLIBC <= 2.35`、`GLIBCXX <= 3.4.30`、`CXXABI <= 1.3.13`，超限即报错拒绝。
   - **门禁判断**：命令退出 `0`，产出 `$APPIMAGE`、`$OUT/RawLab-Linux-$VERSION-third-party-sources.tar`（由 `collect_sources.py` 自动校验并生成，含 `ubuntu/`、`built/`、`qt/`、`core/`、`onnxruntime/`、`appimage-launcher/`）及软件包清单；记下 AppImage 与源码包的 SHA-256。
2. **在干净系统里启动**（需要 `podman`，不用 root；打包机没有时，把同一份源码目录和 AppImage 复制到有的机器上运行，或在私有挂载空间对各官方基础镜像逐一执行同等校验）：
   ```bash
   bash RawLabLinux/scripts/check-package.sh "$APPIMAGE"            # 用入库的小 DNG
   bash RawLabLinux/scripts/check-package.sh "$APPIMAGE" "$PHOTO"   # 再用一张相机 RAW
   ```
   **门禁判断**：两次都以 `package check passed` 结尾并退出 `0`，即干净的 Ubuntu 22.04、24.04 和 26.04、Debian 12 和 13、Fedora 43 都能冲洗照片、打开窗口，且导出结果逐字节相同；另在断网、`LANG=C`、`Xvfb` `800x600` 的干净 Ubuntu 22.04 中确认 30 秒内出现英文主窗口。
3. **真实显卡 AI 对照门禁（发布前必过）**：在有实体 GPU 和 Vulkan 驱动的机器上，用第 1 步的核心构建目录与 AppImage 随包的运行库逐个网络比对 GPU 与 CPU 结果。模型用 `catalog.json` 里的 `windows-x64` 包，只供测试，不打包：
   ```bash
   CORE="${RAWLAB_UBUNTU22_WORK:-$PWD/.cache/tmp/ubuntu22-package}/work/build/lutools/core"
   MODELS="$PWD/.cache/tmp/ai-models"
   EXTRACT="$PWD/.cache/tmp/ai-appimage"
   read -r URL SHA < <(python3 -c 'import json; p = json.load(open("Shared/ai-models/catalog.json"))["platforms"]["windows-x64"]; print(p["url"], p["archiveSha256"])')
   mkdir -p "$MODELS" "$EXTRACT"
   curl -fL -o "$MODELS.tar.gz" "$URL"
   echo "$SHA  $MODELS.tar.gz" | sha256sum -c - && tar -xzf "$MODELS.tar.gz" -C "$MODELS"
   (cd "$EXTRACT" && "$APPIMAGE" --appimage-extract 'usr/lib/*' >/dev/null)
   cmake -S lutools -B "$CORE" -DRAWLAB_DUALDN_TEST_PACKAGE="$MODELS"
   cmake --build "$CORE" --target ai_gpu_parity_tests
   env -u __EGL_VENDOR_LIBRARY_FILENAMES \
     LD_LIBRARY_PATH="$EXTRACT/squashfs-root/usr/lib" \
     RAWLAB_ORT_EP_PLUGINS="$EXTRACT/squashfs-root/usr/lib/ort-plugins/libonnxruntime_providers_webgpu.so" \
     ctest --test-dir "$CORE" -R '^ai_gpu_parity$' --verbose
   ```
   **门禁判断**：5 个网络均打印 `PASS ... on WebGPU`，测试显示 `Passed`（显示 `Skipped` 表示没有可用显卡，不算通过）。Vulkan 看到多块显卡时 AI 不启用，要按 [Linux 文档](../../RawLabLinux/README.md#ai-降噪) 指定一块。
4. **桌面真实启动**：把 AppImage 复制到带实体 GPU 的 Linux 桌面，`chmod +x` 后双击或从终端打开；确认初始无内置模型、打开 RAW、调整并导出，在界面触发一次模型下载并跑通 AI 降噪。
5. **取回产物**：把 `RawLab-Linux-$VERSION-x86_64.AppImage` 与 `RawLab-Linux-$VERSION-third-party-sources.tar` 两个文件放入 `$DIST/`，用 `shasum -a 256` 核对与第 1 步记下的值一致；显卡型号、驱动版本、`ubuntu22-packages.tsv` 摘要与各步结果写入 `BUILD-PROVENANCE.json`，本次没有测到的显卡厂商和双显卡电脑写为未覆盖。
   - AppImage 没有签名，应用也不会自动更新。发布说明里写明用户用同一发布页的 `SHA256SUMS.txt` 核对：两个文件放在同一目录后运行 `sha256sum -c --ignore-missing SHA256SUMS.txt`。

---

## 5. 如何生成证明、上架 Draft 并完成发布后线上验签

1. **生成来源证明与校验和清单**：
   - 在 `$DIST/BUILD-PROVENANCE.json` 如实记录本机/远端实测项、Hosted CI 与未覆盖物理硬件项；
   - 生成并校验 `SHA256SUMS.txt`（覆盖其余 14 个文件，不含自身）：
     ```bash
     (cd "$DIST" && shasum -a 256 RawLab-* RawLab.Desktop* appcast-*.xml windows-stable.json BUILD-PROVENANCE.json > SHA256SUMS.txt)
     (cd "$DIST" && shasum -a 256 -c SHA256SUMS.txt)   # 必须 14 行全部 OK
     ```
2. **上传全部 15 个资产至 Draft Release 并校验远端字节与 SHA-256**（本脚本只建 Draft 与核验，从不转正）：
   ```bash
   GH_TOKEN="$(gh auth token --user dancancer)" bash scripts/release/upload-draft-release.sh \
     --version "$VERSION" --dist "$DIST" --notes-file "$NOTES_FILE" --jobs 4
   ```
   **门禁判断**：输出 `remote: 15/15 assets match local size and sha256`（仅复核可加 `--verify-only`）；任何不一致严禁转正。
3. **获得最终确认后转正 Release**：
   ```bash
   GH_TOKEN="$(gh auth token --user dancancer)" gh release edit "v$VERSION" \
     --repo dancancer/RawLab --draft=false --latest
   ```
4. **发布后立即执行线上拉取验签**（依据 [desktop-release.md](desktop-release.md#acceptance-and-publication)）：
   - 真实下载 `https://github.com/dancancer/RawLab/releases/latest/download/{appcast-arm64.xml,appcast-x86_64.xml,windows-stable.json}`，分别运行 `verify-sparkle.swift` 与 Windows `update-manifest verify`；
   - 对全部版本化包下载链接运行 `curl -fsSLI`，确认均返回 HTTP `200` 且 `content-length` 与 `BUILD-PROVENANCE.json` 一致。
5. **收尾与官网同步**：清理临时打包 worktree 与远端临时目录（保留 `"$HOME/.config/rawlab/"` 与主工作区共享缓存），随后按 [website-release-guide.md](website-release-guide.md) 同步官网 `https://raw-lab.io` 与用户手册 `gh-pages`。

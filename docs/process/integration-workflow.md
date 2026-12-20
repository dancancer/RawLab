# 多功能并行开发与集成操作指南（How-to）

本指南提供 RawLab 多功能并行迭代、高风险路径审查、防腐化/性能门禁与分层验证的可执行操作步骤（分支与授权规则见 [AGENTS.md](../../AGENTS.md)）。

---

## 1. 如何开轮拆解依赖并指派共享文件 Owner

**先决条件**：已确认目标里程碑，并已拉取最新 `origin/development`。

### 操作步骤

1. **在 GitHub Issue / Project 登记迭代台账**（不在仓库内新建或维护活台账文件）：
   - 记录目标里程碑、各功能 PR、原实现 owner、接口/构建/资源依赖图、合入顺序与退出标准。
2. **基于最新 `origin/development` 创建独立 worktree**（一功能一分支一 worktree，记录创建时间 `base SHA`）：

   ```bash
   git fetch origin
   git worktree add -b feature/<short-name> ../rawtools-worktrees/<short-name> origin/development
   git -C ../rawtools-worktrees/<short-name> rev-parse HEAD
   ```

3. **按共享范围指定单一写入 Owner**（同阶段同一共享文件只允许一个写入方；跨功能改动通过明确接入请求交由该 owner 合入，交接时记录 `source SHA` 与未完成项）：

   | 共享范围 | 指定角色 | 接入责任 |
   | --- | --- | --- |
   | 色彩、decoder、C ABI（`lutools/include/`）与核心 CMake（`lutools/CMakeLists.txt`） | 共享核心 / decoder owner | 先确认语义、旧 ABI 布局与 enum 值；先拆小 PR 合入 `development`，再由各功能接入 |
   | 公共依赖、Swift native link、`RawLabMac/scripts/*`、`RawLabWindows/scripts/*` 与许可证入口 | 构建 / 依赖集成 owner | 统一维护 SDK / JXL / TIFF / Lensfun / Analog 资产与链接入口，避免重复补同一组脚本 |
   | 六语资源（`Shared/strings/`）、`scripts/localization/generate.py` 与无障碍入口 | 多语言基础设施 owner | 维护资源契约；功能 owner 随界面改动提供 keys、占位符与无障碍调用，最后统一收口 |
   | `RawLab/RawLab/Core/RawProcessing/Sony2FujiProcessor.swift`、`RawLabMac/Sources/Rendering/Engine.swift`、`RawLabAndroid/app/src/main/java/com/rawlab/android/editor/EditorViewModel.kt`、`RawLabWindows/MainWindow/MainWindow.xaml.cs`、`RawLabWindows/Rendering/RenderEngine.cs` | 对应平台接口 owner | 按依赖顺序接入，保留现有状态、缓存、保存与导出语义 |

4. **尽早建立 Draft PR**：按 [PR 模板](../../.github/PULL_REQUEST_TEMPLATE.md) 标明将改动的共享文件与前置依赖 PR；未合入依赖显式标为待接入，不把分支独立通过写成最终联合通过。

---

## 2. 如何判断并更新基线、合入前置变更

**先决条件**：前置 PR 已合入 `origin/development`，且你处于功能分支 worktree。

### 操作步骤

1. **用 `git merge-tree` 判断是否需要合入基线**（不为“保持最新”而机械 rebase/merge，避免重写历史或使已绑定 head SHA 的复核结论失效；PR CI 本身在合并结果上运行）：

   ```bash
   git fetch origin
   git merge-tree --write-tree --name-only origin/development HEAD
   git diff --name-only "$(git merge-base origin/development HEAD)" origin/development
   ```

   - **退出码 `0` 且上游改动与本 PR 文件及验证路径无重叠**：无需更新基线。
   - **退出码 `1`（有冲突）、上游与本 PR 文件/构建/CI 规则重叠，或本 PR 需要上游新接口**：执行 `git merge origin/development`（已共享分支只 merge，不重写历史）。

2. **解决冲突并做阶段定向回归**：
   - 列出实际冲突文件、保留的接口及语义风险；
   - 构建/链接改动检查实际 link 与 runtime；decoder、缓存与导出改动检查对应组合路径；
   - 按 [PR 模板](../../.github/PULL_REQUEST_TEMPLATE.md) 更新 PR 描述中的新 `head/base` SHA、验证命令、观察断言及平台限制。

---

## 3. 如何通过高风险路径、`R-GOV-1` 与防腐化门禁

`.github/CODEOWNERS` 已退役，高风险路径门禁统一由 **`R-GOV-1`**（`scripts/ci/test_contract_monotonicity.py`）与单一真相源 [high_risk_paths.py](../../scripts/ci/high_risk_paths.py) 守卫（覆盖 `lutools/include/`、`Shared/specs/`、`Shared/fixtures/`、`scripts/ci/`、`Shared/version.json`、`lutools/tools/verify_arch_dag_map.py`、`lutools/docs/edit-json-*.schema.json`，以及 `lutools/src/backends/gpu/{common,metal,gles,d3d11}/` 与 `lutools/src/analog/gpu/` 下所有 `*shader*` 文件）。

### 操作步骤

1. **检查当前分支是否触及高风险路径与 `R-GOV-1` 单调性**（使用 `-M25% -B` 重命名/拆分识别，不启用 `-C`，防止复制伪装继承旧水位线）：

   ```bash
   python3 -m pytest -p no:cacheprovider scripts/ci/test_contract_monotonicity.py
   ```

2. **运行防腐化棘轮 `R-ROT-1/2/4` 与代码治理契约**：

   ```bash
   python3 -m pytest -p no:cacheprovider \
     scripts/ci/test_source_size_ratchet.py \
     scripts/ci/test_architecture_boundaries.py \
     scripts/ci/test_directory_topology.py \
     scripts/ci/test_repo_governance_hygiene.py \
     scripts/ci/test_doc_links.py
   ```

   - `R-ROT-1`（`test_source_size_ratchet.py`）：生产文件 `<= 800` 行、函数 `<= 150` 行。
   - `R-ROT-2`（`test_architecture_boundaries.py`）：8 层 DAG、禁止生产代码引用 `experiments/`、算法单源收口在 `lutools`。
   - `R-ROT-4`（`test_directory_topology.py`）：冻结顶层/子系统目录白名单，单目录直接文件 `<= 40`。

3. **如触及 [high_risk_paths.py](../../scripts/ci/high_risk_paths.py) 中任一路径**：
   - 必须执行 `/interrogate` 对抗复核；
   - 必须由独立 / carbon reviewer 将复核结论绑定到**当前 head/base SHA**，并在 PR 描述中逐项核对受影响增量。未触及高风险路径的 PR 按常规自测与 CI 门禁合入。

---

## 4. 如何执行分层验证与性能门禁（`R-PERF-1` / `R-PERF-2`）

按改动风险从近到远逐层验证；前一层不通过不进入下一层，不用后一层替代前一层。详情参见 [CI 与验证指南](ci.md)。

### 第 1 层：本机定向回归、性能门禁与防错跳闸

1. **受影响静态契约与生成物检查**（文档-only 提交只查链接、内容与 `git diff --check`，不重跑原生构建）：
   ```bash
   python3 -m pytest -p no:cacheprovider scripts/ci
   ```
2. **原生核心与 `R-PERF-1`（`perf_invariants`，2000 ms 预算内）**：
   ```bash
   cmake -S lutools -B lutools/build-macos -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
   cmake --build lutools/build-macos --target perf_invariants -j "$(sysctl -n hw.ncpu)"
   ctest --test-dir lutools/build-macos -R '^perf_invariants$' --output-on-failure
   ```
   完整核心测试按模块运行 `lutools/tests/{analog,cli,codecs,color,denoise,geometry,gpu,hdr,hdr_codec,pipeline,store}/` 对应 CTest 或 `bash lutools/test.sh`。
3. **`R-PERF-2`（性能/内存/像素 A/B 门禁，>= 5 轮交替）** — 触及渲染、解码、缓存或通道延迟时必跑 [compare_bench.py](../../scripts/perf/compare_bench.py)：
   ```bash
   python3 -m tests.e2e_perf bench --compare \
     --base origin/development --head HEAD --rounds 5 --suite quick
   ```
   **门禁判断**：退出码 `0`（`"ok": true`），且延迟/RSS/微基准无超阈值回退、像素输出完全一致。
4. **Apple 模型与受影响定向脚本**：
   - 运行 `bash scripts/ci/apple-models.sh macos|ios`；
   - 按 [apple-shell-manifest.json](../../scripts/ci/apple-shell-manifest.json) 跑受影响的 `RawLabMac/tests/*` 与 `RawLab/tests/*`；
   - 如涉及 `AXUIElement` 套件（`RawLabMac/tests/hdr/hdr-rendition-ui.sh`、`RawLabMac/tests/ui/color-grading-input-ui.sh`、`RawLabMac/tests/ui/system-menu-language.sh`、`RawLab/tests/ios-reset-entry-ui.sh`），本机强制设为 `RAWLAB_REQUIRE_AX=1` 执行，确保不是跳过假绿；
   - 修改 `Shared/RawLabKit/` 持久化或 `EditorModel+ExternalReload.swift` 时，必须运行 `.agents/skills/verify-edit-commit-consistency/scripts/check-edit-commit-schedules`。

### 第 2 层：Windows 远端预验（触及 `RawLabWindows/` 或 Windows 原生路径时推送前必做）

```bash
python3 RawLabWindows/build-remote.py --profile <主力验证机> --verify \
  [--models] [--ctest-filter '<正则>'] [--v08-only '<套件>']
```

- 私有连接档案维护在 `~/.config/rawlab/windows-verify-hosts.json`（不入库）；涉及 DirectML/D3D11/GPU 行为时在物理独显机档案额外跑一次；
- 每次运行使用隔离的 `RAWLAB_APPDATA_ROOT`，`%LOCALAPPDATA%\RawLab` 发生变化即判失败。

### 第 3 层：PR CI 与复用规则

- 普通 PR 跑 `contracts` 与受影响平台 `models`；需额外构建或冷编证据时按 [ci.md](ci.md) 手动派发 `workflow_dispatch`，并在 PR 描述登记运行编号；
- 合并同仓库、非草稿且已通过 PR 的 merge commit 推送到 `development` 时，若代码树与精确缓存键输入（`ci.yml`、依赖脚本、`Shared/assets-manifest.json`、`lutools/x3f-bridge/` 等）均未变更，CI 自动走 `mode=reuse` 只跑 `contracts` 并复用原 PR 结果（squash/rebase 或直接推送不复用）。

### 第 4 层：发版门禁

- 切 `release/*` 前与打包 worktree 中运行 [preflight.sh](../../scripts/release/preflight.sh)，并完成 `full` 门禁与本地物理设备/UI 验收（UI 改动必须先完成本地 UI 回归；普通 Windows CI 仅运行 `batch-selection` 子集）。

---

## 5. 如何隔离验证资源与触发两轮升级规则

### 多任务并行资源隔离

- **Android**：为每个任务分配私有 ADB server 端口与显式 `--serial` / `adb -s <serial>`，仅清理本任务 PID，不重启共享 ADB。
- **iOS**：使用专属模拟器并记录 `IOS_SIMULATOR_UDID` 与 `-derivedDataPath`，不重置他人模拟器。
- **Windows VM**：每任务独立源码/构建/结果目录，不覆盖共享输出或终止他人进程。

### 两轮未过升级规则

同一问题连续两轮修复仍未通过（独立评审打回，或 CI/定向验证失败）时，**禁止在同一思路上做第三次盲试**。第三轮前必须切换至更强模型或独立根因排查，并交接前两轮的假设、改动、失败日志与撤修复变红证据。

---

## 6. 如何联合验收并冻结发布源

1. 在同一 `source SHA` 上核验依赖链接闭包、decoder 复用、缓存隔离、单张/批量 FINAL 导出、六语状态与包资源（选择最小充分矩阵，不无故重跑无关实验）。
2. 联合验收通过后冻结 source，按 Gitflow 从 `origin/development` 创建 `release/<version>` 分支；冻结后仅接收发布阻塞修复及版本/打包/文档工作，新功能进入下一轮。
3. **历史背景注记（v0.7.0 快照）**：早期并行 PR（#24/#25/#26）在 `lutools/CMakeLists.txt`、`RawLabMac/build.sh`、`Sony2FujiProcessor.swift`、`EditorViewModel.kt`、`Engine.swift`、`MainWindow.xaml.cs` 与 `RenderEngine.cs` 曾出现高重叠及链接/状态泄漏问题（`undefined dng_host`、LibRaw `recycle` Stage3 warning 泄漏），因此本规范强制实行共享入口单一 owner 与合并后语义组合回归。

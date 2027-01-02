# RawLab MCP (`rawlab_mcp`)

本地 stdio 服务，将 MCP 工具映射到 `sony2fuji` CLI（及可选桌面窗口协同 `agent-ipc-v1`）。本服务不实现像素算法、不打开网络端口、不修改 MCP 客户端全局配置。

## 安装和启动

需要 Python 3.11+、`uv` 与支持协议 v1 的 `sony2fuji` CLI 可执行文件（官方 Python MCP SDK 固定为 `2.2.0`，由 `uv.lock` 锁定）。从仓库根目录安装：

```sh
uv sync --project tools/mcp --frozen
```

客户端以 stdio 子进程启动：

```sh
/absolute/repo/tools/mcp/.venv/bin/python -m rawlab_mcp \
  --cli '/Applications/RawLab Mac.app/Contents/MacOS/sony2fuji' \
  --read-root /absolute/photos \
  --read-root '/Applications/RawLab Mac.app/Contents/Resources' \
  --lens-database '/Applications/RawLab Mac.app/Contents/Resources/Lensfun' \
  --write-root /absolute/exports \
  --timeout 120
```

- `--cli` 与所有 `--read-root` / `--write-root` 均须为已存在的绝对路径（macOS 安装包自带 `'/Applications/RawLab Mac.app/Contents/MacOS/sony2fuji'`，也可指定自行编译的 `sony2fuji`）；默认单次工具调用超时 `120` 秒（清理宽限另计最多 2 秒）。
- 当 CLI 能力协商声明 `worker_protocol == 1` 时，适配器自动拉起 `sony2fuji --worker` 常驻进程复用解码与 GPU 缓存。
- 可选 `--lens-database` 须位于已配置 `--read-root` 内（只读授权，不能用 `--write-root`）；客户端配置示例见 [macOS](examples/macos.json) 与 [Windows](examples/windows.json)。

## 工具清单

### 默认只读与导出沙盒工具（10 个）

| MCP 工具 | 参数摘要 | CLI / 数据映射 |
| --- | --- | --- |
| `capabilities` | 无 | `--capabilities --json`（启动时协商并缓存） |
| `validate_recipe` | `recipe_path` | `--recipe PATH --print-recipe --json` |
| `image_info` | `image_path` | `--info PATH --json`（含 RAW 对焦点坐标与状态） |
| `render_preview` | `recipe_path`、`output_path`、可选 `long_edge`（默认 `1280`） | `--recipe PATH --preview PATH --long-edge N --json` |
| `export_photo` | `recipe_path` | `--recipe PATH --json` |
| `diagnose_image` | `image_path` 或 `recipe_path`、可选 `samples`（`x,y[,label]`）、可选 `long_edge`（默认 `1024`） | `--input/--recipe PATH --analyze [--sample ...] [--long-edge N] --json` |
| `list_catalog_looks` | 可选 `category`、`query` | 离线读取仓内内置造型与大师配方目录 |
| `inspect_xmp` | `xmp_path`、可选 `output_look_path`、`overwrite` | 只读检查 `.xmp` 预设或 Enhanced Profile |
| `probe_camera_input_profile` | `dcp_path`、可选 `raw_path` | 验证独立 `.dcp` 相机输入配置及机型兼容性 |
| `list_dng_embedded_profiles` | `dng_path` | 枚举 DNG 内嵌相机输入配置（`IFD0` 与 Tag `50933`） |

### 持久化同步工具（需显式开启 `--enable-gui-sync`，8 个）

默认隐藏且拒绝调用；传入 `--enable-gui-sync`（及可选 `--data-dir`）并校验非符号链接逃逸后注册：

| MCP 工具 | 作用 |
| --- | --- |
| `save_preset` | 原子保存或覆盖用户预设到 `<data-dir>/Presets/presets.json` / `presets.db` |
| `sync_photo_edit` | 原子同步非破坏 SDR 编辑态到桌面 `Edits/edits.json` / `edits.db`（保留未知字段、`hdr`、`aiDenoise`、`lutID`） |
| `list_edit_snapshots` / `get_edit_snapshot` / `create_edit_snapshot` / `rename_edit_snapshot` / `delete_edit_snapshot` | 管理 `Edits/edits.db` 中的命名编辑快照（SDR/HDR） |
| `import_xmp_preset` | 将 `.xmp` 参数型预设单向导入 `Presets/presets.json` / `presets.db`（不写 sidecar） |

### 桌面窗口接管工具（需显式开启 `--enable-takeover`，8 个）

经本机换行分隔 JSON-RPC 2.0（详见 [agent-ipc-v1.md](../../docs/design/agent-ipc-v1.md)）接入运行中的桌面编辑器，支持三端桌面平台（均可用 `RAWLAB_AGENT_IPC_DIR` 覆盖发现目录）：

- **macOS**：本地 Unix 域套接字（UDS），默认发现目录 `~/Library/Application Support/RawLab/Agent/`。
- **Windows**：本地 Named Pipe（`\\.\pipe\RawLab-Agent-v1-...`），默认发现目录 `%LOCALAPPDATA%\RawLab\Agent\`。
- **Linux 测试版**：本地 Unix 域套接字（UDS），默认发现目录 `~/.local/share/RawLab/Agent/`（设了 `XDG_DATA_HOME` 时为 `$XDG_DATA_HOME/RawLab/Agent/`），在窗口内通过 **查看 → Agent 窗口接管…** 启用。

工具列表与降噪支持：

- 会话控制：`takeover_capabilities`、`takeover_get_state`、`takeover_apply_edits`、`takeover_render_preview`、`takeover_get_scopes`、`takeover_release`、`takeover_stop`。
- 编排闭环：`darkroom_assist`（强制四重安全护栏与有界自检收敛）。
- 小波降噪字段：`takeover_get_state`、`takeover_apply_edits`、`takeover_render_preview` 与 `darkroom_assist` 均支持读写四项小波降噪单项字段：`detail.denoise.enabled`（布尔开关）、`detail.denoise.luma`（`0–100`）、`detail.denoise.chroma`（`0–100`）与 `detail.denoise.coarse`（`0–100`）；仅适用于 SDR 模式，HDR 模式下传入会被忽略并记入裁剪/忽略字段列表。

不开窗口也能对单张照片运行同一套编排：`rawlab_mcp.headless_backend.run_headless_darkroom(cli=…, photo_path=…, vlm_client=…, intent=…, session_id=…)`。它从 `--auto-adjust` 的结果出发，用命令行渲染预览和读取指标，返回会话结果与最终配方，不写照片和编辑记录。目前支持曝光、影调、白平衡、饱和度、HSL 与清晰度类参数；蒙版、曲线、分级、几何和 HDR 仍需编辑窗口；模型提出这些调整时会被忽略，并列在 `clamped_or_scrubbed_fields` 里。照片打不开（文件不存在、HDR 图像、几乎全黑）时抛 `AdapterError`，会话开始后的失败写在结果里。

## 路径、发布与协议契约

- **配方版本**：支持 `recipe v1`–`v30`（[edit-json.md](../../lutools/docs/edit-json.md)），覆盖处理版本 `1–5`、`local_masks` / `spot_heal`、`raw_detail` / `capture_sharpening`、广色域 & `16-bit` TIFF、`input_profile`、双算法影调曲线（`per_channel` 单调 PCHIP + `apply_to_luminosity`；`hue_preserving` 自然三次样条、允许下降点、无 `apply_to_luminosity`、支持 `refine_saturation` `0..100`）与 Analog 扩展字段；版本能力以启动协商为准。
- **路径与符号链接安全**：所有路径参数须为绝对路径、有效 Unicode 且无 NUL；不允许借软链接逃逸 `--read-root` / `--write-root` 或覆盖 leaf 符号链接输出。
- **原子暂存发布**：preview/export 在输出父目录创建私有 `.rawlab-mcp-*` 暂存目录，Windows 用同卷 `os.rename`、POSIX 优先硬链接（不支持硬链接时独占写入），禁止覆盖既有目标、配方或输入文件；取消或超时终止子进程并清理暂存目录。
- **Envelope 与 JSON 严格性**：返回 `text` 与同内容 `structuredContent`，保留 `{protocol_version, command, ok, result, error}` envelope，序列化强制 `allow_nan=False`；日志与诊断仅输出到 stderr。

## 验证

```sh
uv run --project tools/mcp --frozen python -m unittest discover -s tools/mcp/tests -v
```

指定本机 CLI 进行端到端对照：

```sh
RAWLAB_MCP_CLI='/Applications/RawLab Mac.app/Contents/MacOS/sony2fuji' \
  uv run --project tools/mcp --frozen python -m unittest discover -s tools/mcp/tests -v
```

Linux `contracts` CI 运行协议与适配器单元测试（无原生 CLI 时跳过实机对照）；macOS 渲染套件会传入同一次编译生成的 `sony2fuji` 执行真实对照。

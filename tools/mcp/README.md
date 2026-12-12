# RawLab MCP

本地 stdio 服务，把五个 MCP 工具映射到已有的 `sony2fuji` Agent CLI。它不实现像素算法，不打开网络端口，也不会修改 MCP 客户端的全局配置。

## 安装和启动

需要 Python 3.11+、`uv` 和支持 Agent recipe v4（可额外提供 v5～v15）/ result protocol v1 的 RawLab CLI。官方 Python MCP SDK 固定为 `2.2.0`，间接依赖由 `uv.lock` 锁定。CLI 可以使用项目构建或已校验的发布包；普通桌面应用路径不能代替 CLI 可执行文件。

从仓库根目录安装：

```sh
uv sync --project tools/mcp --frozen
```

客户端以 stdio 子进程运行：

```sh
/absolute/repo/tools/mcp/.venv/bin/python -m rawlab_mcp \
  --cli '/absolute/RawLab CLI/bin/sony2fuji' \
  --read-root /absolute/photos \
  --read-root /absolute/looks \
  --read-root /absolute/lensfun \
  --lens-database /absolute/lensfun \
  --write-root /absolute/exports \
  --timeout 120
```

`--cli` 和所有根目录必须是绝对路径；根目录必须已存在。`--read-root` 与 `--write-root` 可重复。CLI 必须是自己信任的本地程序。默认单次工具调用超时 120 秒，包含配方校验与渲染；`--timeout` 接受有限正数，启动时的能力协商也使用该限制。终止进程的清理宽限可能额外占用最多 2 秒。

配置格式示例见 [macOS](examples/macos.json) 和 [Windows](examples/windows.json)，请替换占位路径后手动加入支持 `mcpServers` 的客户端。其他客户端按其配置格式填写相同 command/args。Windows 的 Python 位于 `.venv\Scripts\python.exe`，CLI 通常为 `sony2fuji.exe`。

可选 `--lens-database` 指定已有的 Lensfun XML 文件或数据库目录，必须是绝对路径，解析符号链接后的目标必须位于已配置的 `--read-root` 内。服务启动时检查该路径，preview 和 export 会将其透传给 CLI；capabilities、image_info 和 validate_recipe 不附加此参数。未指定时沿用 CLI 的系统数据库查找。数据库路径只用于读取，不能用 `--write-root` 授权。

## 工具

| MCP 工具 | 参数 | CLI 映射 |
| --- | --- | --- |
| `capabilities` | 无 | `--capabilities --json`，启动时协商并缓存 |
| `validate_recipe` | `recipe_path` | `--recipe PATH --print-recipe --json` |
| `image_info` | `image_path` | `--info PATH --json` |
| `render_preview` | `recipe_path`、`output_path`、可选 `long_edge`（默认 1280） | `--recipe PATH --preview PATH --long-edge N --json` |
| `export_photo` | `recipe_path` | `--recipe PATH --json` |
| `diagnose_image` | `image_path` 或 `recipe_path`、可选 `samples`（`x,y[,label]`）、可选 `long_edge`（默认 1024） | `--input/--recipe PATH --analyze [--sample ...] [--long-edge N] --json` |
| `list_catalog_looks` | 可选 `category`、`query` | 离线读取仓库目录内建造型目录 |
| `save_preset`（默认隐藏） | `name`、`values` 等 | 仅 `--enable-gui-sync` 开启，原子写入 `<data-dir>/Presets/presets.json` |
| `sync_photo_edit`（默认隐藏） | `photo_path`、`adjustments` 等 | 仅 `--enable-gui-sync` 开启（macOS / Windows），原子写入 `<data-dir>/Edits/edits.json` |

默认运行仅暴露 7 个只读/导出沙盒工具；`save_preset` 与 `sync_photo_edit` 默认不注册且拒绝调用，必须显式传入 `--enable-gui-sync`（以及可选 `--data-dir` 指定受控应用数据根目录）才会启用，并严格校验目录与目标文件不得为逃逸符号链接。两者接受处理版本 1～4；`sync_photo_edit` 只对 macOS 写入 v4，可用 `raw_detail`（`on`/`off`，默认 `on`）控制 RAW 细节优化，`off` 只对 v4 RAW 有效，版本改离 v4 时恢复为 `on`。Windows 记录仍限 1～3。

工具参数中的路径必须为绝对路径、有效 Unicode，且不能包含 NUL 或当前文件系统不能编码的字符；未配对的 Unicode 代理字符统一返回 `invalid_argument`。recipe 源文件本身保留调用方传入的 lexical path 交给 CLI 打开并确定相对目录；只有 recipe 内的 input/look/output 引用按 CLI 的 lexical `normpath` 规则处理，包括 recipe 本身为符号链接的情况。适配层保留 CLI 使用的 lexical absolute path 作为参数和返回字段，同时解析 canonical path 检查允许根、保护身份和创建同卷暂存目录；同一允许根内的输入符号链接与 output parent 符号链接会保留这种字段语义，leaf output 符号链接仍会拒绝。引用路径不能借软链接逃逸。`long_edge` 必须为正 uint32，多余参数会被拒绝。

`validate_recipe` 只读取 recipe，保留 CLI 标准化结果中的相对路径；不要求引用的源图、外观或输出目录已存在。引用路径仍须位于配置的允许根内。校验原 JSON 的重复键、未知字段、范围、版本和类型由原 CLI 完成，不能通过 Python 重写绕过原 parser。

preview/export 要求源图和外观文件存在，输出父目录存在。每次请求在输出目录创建私有暂存目录。CLI 成功后，Windows 通过同卷重命名发布，其他系统优先使用硬链接。已有同名目标时拒绝覆盖。对于不支持硬链接的卷（例如 macOS 上的 exFAT），MCP 独占创建目标文件，再写入已经渲染完成的内容。写入过程中目标文件可见，写入失败时清理该文件。禁止覆盖配方、输入和外观文件。

取消或超时会终止该请求的 CLI 并清理私有暂存目录。服务正常关闭也会回收仍在运行的 CLI。暂存清理失败时，服务会在 stderr 记录目录路径。强制退出或断电后可检查遗留的 `.rawlab-mcp-*` 目录。

工具返回 JSON text 和同内容的 `structuredContent`，保持 CLI 的 `protocol_version/command/ok/result/error` envelope，失败标记 `isError=true`。MCP 的 `image_info/render_preview/export_photo` 对应 envelope command `info/preview/export`。CLI 错误保留 code/status；MCP 路径/参数限制使用 `invalid_argument`，超时或协议错误使用 `processing_error`。recipe、source 和 image 在适配层预检缺失时映射为 `io_error`、`status=3`（C ABI `IO_ERROR`）；recipe 中的 look 只做 allowed-root canonical 校验，缺失 look 由已调用的 native export 原样返回其 backend error（例如 `unsupported,status=2`）。output parent 缺失属于 MCP 安全发布策略，返回 `invalid_argument`、`status=null`，不会创建 stage；这不模拟 native 各输出格式可能返回的错误（JPEG、PNG 和 DNG 经 staged writes 发布后，output 存储失败对每种格式统一为 `output_io_error,status=6`，见 [edit-json](../../lutools/docs/edit-json.md)）。source/look 的 recipe 结构仍会先由 native `validate_recipe` 读取，适配层不会把适配层预检伪称为 native render/export 已运行或返回的 backend status。允许根、leaf symlink、NUL/不可编码路径等限制仍为 `invalid_argument`、`status=null`。日志和诊断只使用 stderr。

服务按 CLI 能力协商 recipe v1～v15。v5 使用 `rawlab` 处理系列，版本 2 采用 C5，v1～v4 继续采用旧处理语义。HDR v6 和 v8～v13 使用 `rawlab_hdr`、`hdr_raster` 来源及 `hdr_jpeg` 输出。v8 增加黑白场、S 曲线和自定义曲线，v9 增加鲜艳度、八色域 HSL 和颜色分级，v10 增加 HDR 亮度上限和独立 SDR 底图调整，v11 增加暗角和颗粒，v12 增加锐化、清晰度、去朦胧和图像级降噪，v13 增加显式声明扩展线性 sRGB 的 HDR CUBE，并校验资源的 SHA-256。v14 沿用 v13 的处理版本 7，新增相机 RAW（`raw`）、ProRAW（`proraw`）和 JPEG、PNG、渲染型 DNG SDR 导出。相机 RAW 的可选 `input.camera_development` 沿用 Mac 的绝对白平衡、曝光参考、FBDD、镜头和相机配置语义；相机配置的 `camera_profile.path` 与 look 路径一样，必须在只读根内并按配方目录解析。ProRAW HDR JPEG 使用核心流式路径和系统临时目录；CLI 仅在启用 DNG SDK 的构建中宣告 ProRAW 输入能力。v15 使用 HDR 处理版本 8，保留 v14 来源和输出格式，并支持 `edits.tone.curve.channels` 中的独立 RGB 曲线。SDR v5/v7 也支持通道曲线；MCP 暂存时保留这些字段。完整字段见 [edit-json](../../lutools/docs/edit-json.md)。各版本须由 CLI 宣告才可使用。v7 在 v5 RAW 配方上保留必需的 `x3f_mode`（`legacy` 或 `normal-v1`），不会丢弃 X3F 显影身份。未知的未来版本仍不自动支持。HDR `preview` 返回编辑后的 SDR PNG，能力字段 `hdr.display` 为 false。路径限制定义本地工具的授权范围，操作系统层面的隔离需要独立配置。

## 验证

```sh
uv run --project tools/mcp --frozen python -m unittest discover -s tools/mcp/tests -v
```

默认运行 fake CLI / 真实 SDK stdio 协议测试。要运行真实 CLI 对照，请显式提供可执行文件：

```sh
RAWLAB_MCP_CLI='/absolute/RawLab CLI/bin/sony2fuji' \
  uv run --project tools/mcp --frozen python -m unittest discover -s tools/mcp/tests -v
```

该测试使用仓库已有的微型 DNG fixture，在系统临时目录验证五工具、直接 CLI 的标准化结果与 preview/export PNG 字节、源文件不变、未知字段/重复键拒绝，并在结束时清理。它验证指定 CLI 的兼容性，不代替当前 C++ 源码的构建测试。

Hosted CI 的 contracts job 使用锁文件运行协议和 adapter 回归；Mac render suite 在构建后，把同一 checkout 生成的 CLI 传入真实对照测试。两项均接入现有 `CI result` 门槛。Linux contracts 中没有原生 CLI，真实对照用例明确跳过；Mac 对照必须设置 `RAWLAB_MCP_CLI`，不能把跳过当成通过。

macOS 和 Windows 本地已覆盖真实 stdio 五工具、并发目标保护、Unicode/符号链接路径、跨平台无覆盖发布，以及当前 CLI 的 v4/v5 配方和像素对照；Windows 另以真实 RAW 验证 native CLI 取消与超时、进程退出、暂存清理和后续调用。跨批次状态见验收总账 (`docs/integration/editing-iteration/README.md` in git history `079a60a7b`)。这些本地结果不代表 Windows Hosted CI 已接入 MCP 检查。

Windows 测试中的 Python fake CLI 通过测试专用启动入口作为直接子进程执行；真实 CLI 对照仍使用未替换的生产入口。符号链接测试要求当前测试账户具备创建符号链接的权限，不修改系统策略或自动跳过。当前受信任 CLI 不应启动外部子进程；POSIX 回收进程组，Windows 当前只回收直接 CLI 子进程。

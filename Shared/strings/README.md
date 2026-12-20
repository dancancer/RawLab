# 共享文案来源 (`Shared/strings`)

四端六语的 Apple `Localizable.strings`、Windows 本地化 JSON、Android `strings.xml` 与 `editor_strings.xml` 共 **30 个生成文件**均由本目录生成，禁止手改。客户端直接读取原生资源；iOS `InfoPlist.strings` 不在本范围。

## 来源结构

- `common/catalog.json`：至少两平台共用的中性中文原文及六语译文。
- `platforms/{macos,ios,windows,android}.json`：各平台清单，含三字段：
  - `entries`：保留平台原键，指向 `source`，按零起点参数顺序记录原生 `formats`（Android 额外记录 `file` 与 `types`：`d`/`s`/`f`；同一中文原文可被多个资源名引用）。
  - `unique`：单平台独有原文及六语译文。
  - `overrides`：共享原文在特定平台的差异六语原值及明确 `reason`（禁止用于绕过普通译法或大小写统一）。
- 翻译优先级固定：**Mac > iOS > Windows > Android**，禁止以其他平台措辞反写 Mac；单条变为多端使用时移入 `common`。目录每层至多四个文件。

## 生成与检查

在仓库根目录执行（仅需 Python 3 标准库，无第三方包或网络依赖）：

```bash
python3 scripts/localization/generate.py
python3 scripts/localization/generate.py --check
```

- `--check` 逐字节校验全部 30 个输出，拒绝多余原生字符串/复数/数组资源、手写词条、缺失文件或仅改空白；同时校验六语完整性、唯一/共享归属、孤立来源、覆盖理由与参数类型。
- Linux CI 运行完整 `tests/test_localization.py`（含 `LocalizationTests`）。非 macOS 环境使用 `scripts/localization/formats.py` 纯 Python `.strings` 解析器，结果须与 `plutil` 一致。可通过 `RAWLAB_APPLE_STRINGS_PARSER` 显式指定（`plutil` / `python`；留空时 macOS 优先 `plutil`，其余用 `python`；无效值直接报错）。测试临时目录遵循 `TMPDIR`。

## 占位符与转义

来源内统一使用 `{0}`、`{1}` 等中性参数（字面花括号写 `{{`、`}}`），原生格式放在 `formats`：

| 平台 | 格式与转义规则 |
| :--- | :--- |
| **Apple** | 保留 `%@` 等原类型与 `%2$@` 调序；格式化串中字面 `%` 恢复为 `%%`（非格式化保留 `%`）；UTF-8/LF、引号/反斜杠/换行转义，按 Unicode 码点排序 |
| **Windows** | 保留 `{0}`、`{1:0.#}` 原生格式；四空格缩进无注释 JSON（`System.Text.Json` 不接受注释），按 Unicode 码点排序 |
| **Android** | 始终生成位置参数（`%1$d`、`%1$s`、`%1$+.1f`）；有参数时字面 `%` 为 `%%`（无参数保留 `%`）；执行 XML 与 Android 转义，外层引号保留首尾/连续空白 |

## 迁移审计

迁移基线 `c74e3ea`，译文机械取自原目录。历史记录见 `Shared/strings/migration.md`（git history `079a60a7b`）。本地可用基线提交时可重跑审计：

```bash
python3 scripts/localization/audit.py --base c74e3ea --output <报告目录>
```

核对键集合、参数类型/精度、Android 中文反查及译文优先级，失败即退出，输出 `value-changes.tsv`、`key-sets.tsv`、`android-reverse-lookup.tsv` 与 `migration-summary.json`（TSV 字段用 JSON 字面量表示）。

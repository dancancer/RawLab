# RawLab 官网维护与发布操作手册（Website Maintenance & Deployment Guide）

> 本文档是 **RawLab 官网（`https://raw-lab.io`）版本同步、样片更新、质量验收与 Cloudflare Workers Static Assets 发布** 的标准执行手册，与 [统一发版与四端打包规范](release-packaging-guide.md) 配套使用。每次 RawLab 主仓库发布新版本并完成线上验签后，按本手册同步更新官网。

---

## 一、架构概览与仓库边界

| 项目 | 约定 |
| --- | --- |
| 主项目仓库（公开） | `dancancer/RawLab`（本手册归档于 `docs/process/website-release-guide.md`） |
| 官网仓库（私有） | `dancancer/rawlab-website`（默认分支 `main`） |
| 技术栈 | Astro 5 静态站点（`pnpm` + TypeScript），纯静态构建产物位于 `dist/` |
| 双语路由 | 英文 `/`（`/color/`、`/download/`、`/changelog/`、`/developers/`）；简体中文 `/zh/`（对应子路由）+ 自定义 `/404.html` |
| 生产托管 | Cloudflare **Workers Static Assets**（纯静态资源型 Worker，不计 Worker CPU 调用） |
| 生产域名 | `https://raw-lab.io`（主站）与 `https://www.raw-lab.io` |

### 强制边界与内容红线

1. **双仓严格隔离**：官网代码、图片资源与构建产物一律维护在 `dancancer/rawlab-website`，不得混入 `dancancer/RawLab` 主仓库；主仓库的 `.cube` LUT、真实相机 RAW 样片（`.arw`/`.raf`/`.x3f` 等）与本地签名材料严禁拷贝进入官网仓库。
2. **品牌标语与文案红线**：
   - 主标语固定为 **`ANY CAMERA. ANY LOOK. ANYWHERE.`** / **`任何相机，任意色彩，随处显影。`**。
   - **禁止**在官网任意页面新增或恢复「零订阅 / 无订阅 / zero subscription」类永久免费承诺（项目后续保留规划收费功能点的空间）。
   - 首页首屏与核心卖点面向摄影师表达真实修图收益，避免堆砌底层工程术语（如 C++17 内存布局、ABI 细节等，技术细节统一归入 `/developers/` 与 `/zh/developers/`）。
3. **授权门禁**：执行 `git push`、部署至 Cloudflare、变更域名/DNS 或修改安全响应头前，必须先取得仓库负责人明确授权。

---

## 二、本机私有配置约定（不入库）

与主项目发版一致，官网发布所需的本机路径与 Cloudflare 账户标识统一存放在用户主目录受保护文件（权限 `600`，**严禁提交进任何 Git 仓库**）：

1. **环境变量文件**：`"$HOME/.config/rawlab/website-env.sh"`
   ```bash
   # 示例模板（仅记录标识与路径，不得写入 API Token 或私钥明文）
   export RAWLAB_WEBSITE_DIR="$HOME/mycode/rawlab-website"
   export RAWLAB_CF_ACCOUNT_ID="<cloudflare-account-id>"
   export RAWLAB_CF_ZONE_ID="<raw-lab-io-zone-id>"
   export RAWLAB_CF_WORKER_NAME="rawlab-website"
   ```
2. **凭据使用红线**：
   - GitHub 操作统一使用发布账号令牌：`GH_TOKEN="$(gh auth token --user dancancer)"`，且**不要**切换全局 `gh auth switch` 当前登录态。
   - Cloudflare 操作优先通过已授权的 Cloudflare MCP / `cf` CLI / `wrangler` 会话执行；严禁在仓库文档、脚本或日志中打印 API Token、Session JWT 或账户隐私邮箱。
   - 如需使用本地 RawLab 桌面应用或 CLI 生成新样片，禁止改写日常使用的 `"$HOME/Library/Application Support/RawLab/"` 实机数据目录（应使用独立临时目录或 CLI 参数）。

---

## 三、官网仓库核心文件地图

在 `$RAWLAB_WEBSITE_DIR` 中，日常版本更新与视觉调整主要涉及以下位置：

| 路径（位于官网仓库内） | 职责 |
| --- | --- |
| `astro.config.mjs` | 站点默认 `site: 'https://raw-lab.io'`、构建与尾斜杠策略 |
| `public/robots.txt` | 声明 `Sitemap: https://raw-lab.io/sitemap.xml` |
| `src/pages/sitemap.xml.ts` | 自动生成双语 10 条核心路由的 Sitemap |
| `src/data/releases.ts` | 当前版本号、构建号、发布日期、9 个直链下载资产及精确字节大小 |
| `src/data/showcase.ts` | Hero 与核心能力区 Before/After 对比对、2.2× 局部放大图、胶片暗房样片与实拍画廊配置 |
| `src/data/i18n.ts` | 中英文全站导航、文案、版本徽章与 SEO 元数据 |
| `src/components/HeroWipe.astro` | 首页首屏交互对比舞台（含蒙版叠层开关与场景切换） |
| `src/components/CompareSlider.astro` | 2×2 能力对比滑杆卡片（含 2.2× 放大镜切换） |
| `src/components/LookDarkroom.astro` | 胶片试色暗房与自定义 `.cube` / `.rlook` / `.dcp` 说明模块 |
| `src/components/PhotoLightbox.astro` | 画廊高清灯箱（延迟创建 `<img>`，避免空 `src` 反模式） |
| `src/components/pages/{Home,Color,Download,Changelog,Developers}Page.astro` | 双语复用页面模板 |
| `src/layouts/BaseLayout.astro` | 顶部导航（含 `GitHub ↗` 仓库跳转）、底部页脚与左侧 01–06 轨道滚动联动脚本 |
| `public/images/{compares,looks,gallery,ui}/` | 线上展示用 WebP 高精对比图、胶片样片、画廊样片与四端原生实机截图 |

---

## 四、新版本发布同步流程（Release Sync SOP）

当 [统一发版与四端打包规范](release-packaging-guide.md) 第五步完成后（GitHub Release 已正式转正并完成线上验签），按以下顺序同步官网：

### 4.1 同步最新 Release 元数据与直链资产

1. 查询最新正式 Release 的准确资产清单与字节大小：
   ```bash
   GH_TOKEN="$(gh auth token --user dancancer)" gh api repos/dancancer/RawLab/releases/latest \
     --jq '{tag: .tag_name, published_at, assets: [.assets[] | {name, size, browser_download_url}]}'
   ```
2. 更新官网仓库以下文件：
   - `package.json` 中的 `"version"`；
   - `src/data/releases.ts`：同步最新版本号、构建号、发布日期、亮点摘要以及 9 个主要用户下载资产（macOS Apple Silicon ZIP、macOS Intel ZIP、Windows Setup EXE、Windows Manual ZIP、Android APK、iOS Unsigned IPA、Source Tarball、`SHA256SUMS.txt`、`BUILD-PROVENANCE.json`）的精确 URL 与文件大小；
   - `src/data/i18n.ts` 与相关页面中的版本角标 / 标题文案；
   - `ChangelogPage.astro`：置顶最新版本的双语变更条目，并保留历史版本归档。
3. 核验全部版本化下载直链在公网可访问：
   ```bash
   # 抽检每个下载 URL 返回 200/302 且无 404
   curl -fsSI -L -o /dev/null -w '%{http_code} %{size_download}\n' "<asset_url>"
   ```

### 4.2 更新对比样片与四端实机截图规范

需要更换或新增展示样片与界面截图时，必须严格遵守以下五项视觉与技术规范：

1. **单一变量控制原则（Single-Variable Proof）**：
   - 每一组 Before / After 对比图只能隔离展示**该条目对应的单一功能**开启前后的变化。
   - Before 图必须已经完成该照片除目标功能之外的全部基础显影、白平衡、透视、裁切与基础调色；After 图仅叠加目标功能（例如污点修复对比的 Before 与 After 透视和色调完全一致，仅差别在于杂物是否消除；胶片暗房中 Neutral 与 Look 仅差别在于胶片风格与颗粒）。
   - 严禁将已修复的历史 Bug（如特定相机过曝偏色修复）当作官网主打卖点卡片展示。
2. **像素尺寸与标尺居中强一致**：
   - 同一对比组内的 `before`、`after`、`overlay` 必须具备**完全相同的像素宽高**；对应 `loupe-before` 与 `loupe-after` 同样严格同尺寸。
   - `src/data/showcase.ts` 中所有对比项的 `initialSplit` 及 `HeroWipe.astro`、`LookDarkroom.astro` 默认分割线一律设为 **`50`**（`--split: 50%`、`aria-valuenow="50"`），确保多列网格中上下卡片标尺严格垂直对齐（允许误差 `0.00px`）。
3. **画廊与胶片样片规范**：
   - 高精样片画廊与灯箱中**不显示**相机原始文件名（如 `DSC0xxxx.ARW`）。
   - 胶片模拟暗房样片结合 135 非对称胶片颗粒与对应题材风格呈现，不罗列全部内置 LUT 清单，仅呈现精选代表。
4. **四端实机截图规范**：
   - 统一使用当前最新正式版本抓取 macOS、Windows、iPadOS、iPhone 与 Android 实机界面截图，去除外加灰色边框或假机壳装饰。
   - 页面容器按每张截图的原生宽高比锁定展示尺寸，保证桌面端与移动端均 **0% 拉伸、0% 裁切**。
5. **格式与产物清理**：
   - 线上展示图统一编码为高画质 WebP 放入 `public/images/`，避免把超大无损 PNG 直接部署到公网。
   - 若本地工作流生成了 `.webp.json` / `.png.json` 提示词或审计 sidecar 文件，发布清单元数据构建时必须过滤排除，避免泄露无关本地元数据到 `raw-lab.io`。

---

## 五、本地构建与上线前验收清单

在 `$RAWLAB_WEBSITE_DIR` 中执行以下全部检查，任意一项失败均不得推送或上线：

1. **类型检查与静态构建**：
   ```bash
   cd "$RAWLAB_WEBSITE_DIR"
   pnpm install --frozen-lockfile
   pnpm build   # 执行 astro check && astro build，要求 0 errors / 0 warnings / 0 hints
   ```
2. **本地预览与自动化视觉/功能核验**（Playwright + `pnpm preview`）：
   - 覆盖桌面端（`1440×900`、`1280×720`）与移动端（`390×844`）；
   - 验证全部 10 条中英文路由（`/`、`/color/`、`/download/`、`/changelog/`、`/developers/` 及对应 `/zh/*`）与 `/404.html` 均无 Console Error、无未加载图片（`naturalWidth > 0`）、无横向溢出（`scrollWidth <= clientWidth`）；
   - 验证所有对比滑杆默认位于 `50%`（`aria-valuenow="50"`），2×2 网格上下列分割线横向坐标误差为 `0.00px`；
   - 验证左侧 01–06 轨道导航在滚动与点击跳转时 6/6 精准高亮当前章节；
   - 验证顶部与移动端 `GitHub ↗` 链接指向 `https://github.com/dancancer/RawLab`，且页面不存在「零订阅」文案与画廊原始文件名。
3. **提交与推送官网仓库**：
   ```bash
   cd "$RAWLAB_WEBSITE_DIR"
   git status -sb
   git commit -m "<type>: <concise summary>"
   # 获得用户明确授权后执行推送：
   GH_TOKEN="$(gh auth token --user dancancer)" \
     git -c credential.helper= \
         -c http.https://github.com/.extraheader="AUTHORIZATION: basic $(printf 'x-access-token:%s' "$GH_TOKEN" | base64)" \
         push origin main
   ```

---

## 六、Cloudflare Workers Static Assets 增量发布 SOP

官网以纯静态资产 Worker（`$RAWLAB_CF_WORKER_NAME`，默认 `rawlab-website`）托管在 Cloudflare，并绑定自定义域 `raw-lab.io` 与 `www.raw-lab.io`。发布采用 **Workers Assets Direct Upload 增量协议**，Cloudflare 会按内容哈希自动跳过未变更的图片与字体，仅上传发生改动的少数 HTML/CSS 文件（通常数秒完成）。

### 6.1 构建过滤后的静态资源清单

从 `dist/` 递归枚举所有文件，**排除** `.webp.json`、`.png.json` 与 `.DS_Store`，为每个相对路径（以 `/` 开头）计算 `hash = sha256(bytes)[:32]`（前 32 位十六进制）与精确字节数 `size`：

```json
{
  "/index.html": { "hash": "<32-hex>", "size": 122108 },
  "/zh/index.html": { "hash": "<32-hex>", "size": 122876 }
}
```

### 6.2 发起上传会话（哈希去重）

向 Cloudflare API 发起上传会话：

- **Endpoint**：`POST /accounts/$RAWLAB_CF_ACCOUNT_ID/workers/scripts/$RAWLAB_CF_WORKER_NAME/assets-upload-session`
- **Body**：`{ "manifest": { ... } }`
- **返回**：
  - `result.jwt`：本次上传会话临时 JWT（`cfwau_...`）；
  - `result.buckets`：仅包含 Cloudflare 尚未缓存的缺失/变更文件哈希分组。如果 `buckets` 为空且直接返回 `completion_jwt`，可跳过 6.3 直接进入 6.4。

### 6.3 分片上传变更资产

将 `buckets` 中需要上传的文件按每个请求约 **≤ 2.5 MB** 合理分批（避免单次超大 multipart 写入超时），将文件内容做 Base64 编码后以 `multipart/form-data` 提交：

- **Endpoint**：`POST https://api.cloudflare.com/client/v4/accounts/$RAWLAB_CF_ACCOUNT_ID/workers/assets/upload?base64=true`
- **Header**：`Authorization: Bearer <upload_jwt>`
- **Form 字段**：每个文件 `-F "<hash>=@<b64_file>;filename=<hash>;type=<mime>"`（常见 MIME：`text/html; charset=utf-8`、`text/css; charset=utf-8`、`image/webp`、`font/woff2`、`image/png`、`application/xml`、`text/plain; charset=utf-8`）
- **重试建议**：使用 `curl --max-time 180 --retry 3`；所有批次完成后，最后一次请求返回 HTTP `201` 并在 `result.jwt` 中给出 `completion_jwt`。上传完成后立即清理临时 Base64 目录。

### 6.4 提交新版本并保留响应头配置

使用 `completion_jwt` 提交纯静态资源 Worker 部署（无需 `main_module`）：

- **Endpoint**：`PUT /accounts/$RAWLAB_CF_ACCOUNT_ID/workers/scripts/$RAWLAB_CF_WORKER_NAME`
- **Body**：`multipart/form-data`，包含 `metadata` 字段（`application/json`）：
  ```json
  {
    "compatibility_date": "2026-04-01",
    "observability": { "enabled": true },
    "assets": {
      "jwt": "<completion_jwt>",
      "config": {
        "html_handling": "force-trailing-slash",
        "not_found_handling": "404-page",
        "_headers": "/*\n  Cache-Control: public, max-age=0, must-revalidate\n  Referrer-Policy: strict-origin-when-cross-origin\n  X-Content-Type-Options: nosniff\n/_astro/*\n  Cache-Control: public, max-age=31536000, immutable\n/fonts/*\n  Cache-Control: public, max-age=31536000, immutable\n/images/*\n  Cache-Control: public, max-age=86400, stale-while-revalidate=604800"
      }
    }
  }
  ```

> **域名绑定说明**：已绑定的自定义域 `raw-lab.io` 与 `www.raw-lab.io` 会自动指向 `$RAWLAB_CF_WORKER_NAME` 的最新生效部署，常规更新无需重新创建域名绑定或修改 DNS 记录。如首次在新区域初始化绑定，需确保 Zone 状态为 `active` 并通过 Workers Custom Domains 同时绑定根域与 `www` 子域，等待 TLS 证书变为 `active`。

---

## 七、发布后线上验收与回滚预案

### 7.1 线上验收清单

每次发布完成后立即执行以下核验：

1. **全路由状态码与关键内容核对**：
   - 验证 `https://raw-lab.io/`、`/zh/`、`/color/`、`/zh/color/`、`/download/`、`/zh/download/`、`/changelog/`、`/zh/changelog/`、`/developers/`、`/zh/developers/`、`/robots.txt`、`/sitemap.xml` 与 `https://www.raw-lab.io/zh/` 均返回 HTTP `200`；
   - 验证不存在路径（如 `https://raw-lab.io/non-existent-check/`）返回 HTTP `404` 且展示自定义双语 404 页面；
   - 核对线上 HTML 中的版本号、下载链接与所有对比滑杆默认 `--split: 50%` 均已更新为本次发布内容。
2. **缓存与安全响应头抽检**：
   - HTML 页面：`Cache-Control: public, max-age=0, must-revalidate`、`X-Content-Type-Options: nosniff`、`Referrer-Policy: strict-origin-when-cross-origin`；
   - `/_astro/*` 与 `/fonts/*`：`Cache-Control: public, max-age=31536000, immutable`；
   - `/images/*`：`Cache-Control: public, max-age=86400, stale-while-revalidate=604800`。
3. **本地 DNS 负缓存排查**：
   - 若刚绑定新域名后本机解析短暂出现 `NXDOMAIN`，可先通过 Cloudflare DoH（`https://cloudflare-dns.com/dns-query?name=raw-lab.io&type=A`）确认全球边缘解析记录，再用 `curl --resolve raw-lab.io:443:<edge-ip>` 独立验证边缘节点响应；必要时在 macOS 执行 `sudo dscacheutil -flushcache && sudo killall -HUP mDNSResponder` 刷新本机缓存。

### 7.2 快速回滚预案

若线上验收发现页面异常或资源错位：

1. **即时回滚（推荐）**：在 Cloudflare Dashboard → Workers & Pages → `rawlab-website` → **Deployments** 中一键回滚到上一个已知良好的 `deployment_id`。
2. **代码回滚再部署**：在 `$RAWLAB_WEBSITE_DIR` 检出或 `git revert` 至上一个稳定提交，重新执行 `pnpm build` 并按第六节增量上传覆盖。

---

## 八、交互式用户操作手册构建与 GitHub Pages 发布

面向用户的中英双语操作手册源码维护在主仓库 [user-manual.zh-CN.md](../guides/user-manual.zh-CN.md) 与 [user-manual.md](../guides/user-manual.md)，并由零外部依赖脚本 [build_manual_html.py](../guides/manual-builder/build_manual_html.py) 组装为单文件离线交互式 HTML，托管在主仓库的 GitHub Pages（`https://dancancer.github.io/RawLab/`），由官网 `raw-lab.io` 顶部与页脚直接链出。

### 8.1 本地组装与质量门禁

```bash
OUT_DIR=".cache/tmp/manual-pages"
python3 docs/guides/manual-builder/build_manual_html.py \
  --out-dir "$OUT_DIR" \
  --report-json "$OUT_DIR/build-report.json"
```

- 脚本自动内嵌 `docs/images/readme/*-{zh,en}.jpg` 实机截图与 `RawLabMac/Resources/AppIcon.png`（缩至 96×96），零外部 CDN 依赖，生成 `index.html`（自动语言路由）、`zh/index.html`、`en/index.html` 与 `.nojekyll`。
- 内置 `software-manual` 四维质量门禁（完整性、一致性、深度、可读性均分 `>= 80%` 且单文件 `< 10 MB`）；未达标返回非零退出码。

### 8.2 同步发布至 `gh-pages` 分支（需先获得发布授权）

1. 将 `$OUT_DIR/` 中的 `index.html`、`zh/index.html`、`en/index.html`、`.nojekyll`（排除 `build-report.json`）提交至独立孤立分支 `gh-pages`（不向 `development`/`main` 提交多兆 Base64 产物，保持主干仓库轻量化）。
2. 使用授权令牌推送 `gh-pages` 分支，确认 `dancancer/RawLab` 仓库的 GitHub Pages 来源配置为 `gh-pages` 根目录 `/`：
   - 根入口：`https://dancancer.github.io/RawLab/`
   - 中文手册：`https://dancancer.github.io/RawLab/zh/`
   - 英文手册：`https://dancancer.github.io/RawLab/en/`
3. 发布后用 `curl -fsSI` 确认上述三个地址均返回 HTTP `200`，且在浏览器中抽检全文搜索、分类筛选、暗亮切换与截图灯箱正常，随后清理 `.cache/tmp/manual-pages`。

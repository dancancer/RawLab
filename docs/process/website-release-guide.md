# RawLab 官网维护与发布操作手册（How-to）

> 本文档指导如何将已正式发布的 RawLab 版本同步至官网 `https://raw-lab.io`（私有仓库 `dancancer/rawlab-website`，Astro 5 + Cloudflare Workers Static Assets）以及更新主仓库 GitHub Pages 交互式用户操作手册，需配合 [release-packaging-guide.md](release-packaging-guide.md) 使用。

---

## 1. 先决条件、仓库边界与本机私有配置

### 仓库与内容边界

- **双仓严格隔离**：官网源码、对比图与构建产物全部维护在私有仓库 `dancancer/rawlab-website`（`main` 分支）；主仓库 `dancancer/RawLab` 仅保存本操作手册与用户手册。**严禁**将 `.cube` LUT、真实相机 RAW（`.arw`/`.raf`/`.x3f` 等）或本地签名材料拷贝进入官网仓库。
- **文案红线**：
  - 主标语固定为 **`ANY CAMERA. ANY LOOK. ANYWHERE.`** / **`任何相机，任意色彩，随处显影。`**。
  - **禁止**新增或恢复「零订阅 / 无订阅 / zero subscription」类永久免费承诺。
  - 首页首屏与卖点面向摄影师表达修图收益，C++17 / ABI 等工程细节统一归入 `/developers/` 与 `/zh/developers/`。
- **授权门禁**：执行 `git push`、部署至 Cloudflare、修改域名/DNS 或调整响应头前，必须取得仓库负责人明确授权。

### 加载本机配置（权限 `600`，严禁入库或打印 Token）

在执行官网发布前加载 `"$HOME/.config/rawlab/website-env.sh"`（仅含路径与账户/Zone/Worker 标识，无明文 Token）：

```bash
source "$HOME/.config/rawlab/website-env.sh"
# 预期导出：RAWLAB_WEBSITE_DIR、RAWLAB_CF_ACCOUNT_ID、RAWLAB_CF_ZONE_ID、RAWLAB_CF_WORKER_NAME="rawlab-website"
```

- GitHub 操作统一使用 `GH_TOKEN="$(gh auth token --user dancancer)"`（不切换全局 `gh auth switch`）；
- 如用本地 RawLab 应用或 CLI 生成样片，必须使用独立临时目录，严禁改写 `"$HOME/Library/Application Support/RawLab/"`。

---

## 2. 如何同步新版本 Release 元数据与直链资产

**先决条件**：主仓库 GitHub Release 已正式转正并完成线上验签（见 [release-packaging-guide.md](release-packaging-guide.md) 第 4 节）。

### 操作步骤

1. 查询最新正式 Release 的标签、发布时间及全部下载资产大小：

   ```bash
   GH_TOKEN="$(gh auth token --user dancancer)" gh api repos/dancancer/RawLab/releases/latest \
     --jq '{tag: .tag_name, published_at, assets: [.assets[] | {name, size, browser_download_url}]}'
   ```

2. 在 `$RAWLAB_WEBSITE_DIR` 更新以下文件：
   - `package.json`：更新 `"version"`；
   - `src/data/releases.ts`：同步版本号、构建号、发布日期、亮点摘要及 10 个用户下载资产（macOS `arm64` ZIP、macOS `x86_64` ZIP、Windows Setup EXE、Windows Manual ZIP、Linux AppImage（标注“测试版 / beta”）、Android APK、iOS Unsigned IPA、Source Tarball、`SHA256SUMS.txt`、`BUILD-PROVENANCE.json`）的精确 URL 与字节数；
   - `src/data/i18n.ts` 及相关页面模板（`src/components/pages/{Home,Color,Download,Changelog,Developers}Page.astro`）中的版本角标与标题；
   - `ChangelogPage.astro`：置顶最新版本的双语变更条目，保留历史归档。

3. 验证全部版本化下载直链公网可达：

   ```bash
   curl -fsSI -L -o /dev/null -w '%{http_code} %{size_download}\n' "<asset_url>"
   ```

   **预期结果**：每个直链均返回 `200` 且 `size_download` 与 `releases.ts` 完全一致。

---

## 3. 如何准备对比样片与四端实机截图（如本次需更新视觉素材）

新增或替换 `public/images/{compares,looks,gallery,ui}/` 素材时，必须同时满足以下规则：

1. **单一变量控制**：Before/After 仅隔离展示该条目对应的单一功能（Before 已完成除目标功能外的全部基础显影与调色；严禁拿历史 Bug 修复做卖点卡片）。
2. **像素尺寸与标尺居中**：同组 `before`、`after`、`overlay`（及对应 `loupe-*`）像素宽高严格一致；`src/data/showcase.ts`、`HeroWipe.astro`、`LookDarkroom.astro` 默认 `initialSplit` 一律为 **`50`**（`--split: 50%`、`aria-valuenow="50"`），确保多列卡片标尺横向误差 `0.00px`。
3. **画廊与胶片暗房**：画廊与 `PhotoLightbox.astro` 禁止暴露相机原始文件名（如 `DSC0xxxx.ARW`）；暗房仅展示精选代表风格与 135 颗粒效果，不罗列完整 LUT 清单。
4. **实机截图与 WebP 清理**：使用当前最新正式版抓取 macOS、Windows、iPadOS、iPhone 与 Android 实机截图（无外加灰框/假机壳，按原生宽高比 0% 拉伸/裁切）；统一输出高画质 WebP，禁止部署超大无损 PNG 或携带 `.webp.json` / `.png.json` sidecar 文件。

---

## 4. 如何在本地构建、验收并推送官网仓库

### 操作步骤

1. 执行类型检查与静态构建：

   ```bash
   cd "$RAWLAB_WEBSITE_DIR"
   pnpm install --frozen-lockfile
   pnpm build
   ```

   **门禁判断**：`astro check && astro build` 必须实现 `0 errors / 0 warnings / 0 hints`。

2. 启动 `pnpm preview` 并运行 Playwright 多视口核验（桌面端 `1440×900`、`1280×720` 与移动端 `390×844`）：
   - 全部 10 条中英文路由（`/`、`/color/`、`/download/`、`/changelog/`、`/developers/` 及 `/zh/*`）与 `/404.html` 无 Console Error、无未加载图片（`naturalWidth > 0`）、无横向溢出（`scrollWidth <= clientWidth`）；
   - 所有对比滑杆默认 `50%`，2×2 网格上下列分割线横向坐标差 `0.00px`；
   - 左侧 01–06 轨道导航滚动与点击 6/6 高亮准确；
   - `GitHub ↗` 指向 `https://github.com/dancancer/RawLab`，全站无「零订阅」文案与画廊原始文件名。

3. 确认无误并取得用户推送授权后提交推送：

   ```bash
   cd "$RAWLAB_WEBSITE_DIR"
   git status -sb
   git commit -m "<type>: <concise summary>"
   GH_TOKEN="$(gh auth token --user dancancer)" \
     git -c credential.helper= \
         -c http.https://github.com/.extraheader="AUTHORIZATION: basic $(printf 'x-access-token:%s' "$GH_TOKEN" | base64)" \
         push origin main
   ```

---

## 5. 如何增量发布至 Cloudflare Workers Static Assets

官网以纯静态资产 Worker（`$RAWLAB_CF_WORKER_NAME`）托管并绑定 `raw-lab.io` 与 `www.raw-lab.io`（已绑定的自定义域自动指向最新部署，常规更新无需调整 DNS）。

### 操作步骤

1. **生成过滤后的静态资源清单**：递归扫描 `dist/`，**排除** `.webp.json`、`.png.json` 与 `.DS_Store`，对每个以 `/` 开头的相对路径计算 `hash = sha256(bytes)[:32]` 与精确字节数 `size`。
2. **发起上传会话（哈希去重）**：调用 `POST /accounts/$RAWLAB_CF_ACCOUNT_ID/workers/scripts/$RAWLAB_CF_WORKER_NAME/assets-upload-session`，传入 `{"manifest": { ... }}`，获取 `result.jwt`（`cfwau_...`）与缺失分片 `result.buckets`（若 `buckets` 为空且直接返回 `completion_jwt`，跳至第 4 步）。
3. **分片上传变更资产**：按单次请求 `<= 2.5 MB` 将文件 Base64 编码后以 `multipart/form-data` 提交至：
   `POST https://api.cloudflare.com/client/v4/accounts/$RAWLAB_CF_ACCOUNT_ID/workers/assets/upload?base64=true`（`Authorization: Bearer <upload_jwt>`，字段 `-F "<hash>=@<b64_file>;filename=<hash>;type=<mime>"`，建议 `curl --max-time 180 --retry 3`）。最后一批返回 HTTP `201` 及 `completion_jwt`，随即清理临时 Base64 目录。
4. **提交新版本并锁定响应头**：使用 `completion_jwt` 调用 `PUT /accounts/$RAWLAB_CF_ACCOUNT_ID/workers/scripts/$RAWLAB_CF_WORKER_NAME`（`multipart/form-data` 的 `metadata` 字段，`application/json`）：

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

---

## 6. 如何做发布后线上验收与回滚

1. **验证全路由与版本更新**：
   - 检查 `https://raw-lab.io/`、`/zh/`、`/color/`、`/zh/color/`、`/download/`、`/zh/download/`、`/changelog/`、`/zh/changelog/`、`/developers/`、`/zh/developers/`、`/robots.txt`、`/sitemap.xml` 与 `https://www.raw-lab.io/zh/` 均返回 HTTP `200`；
   - 检查不存在路径（如 `https://raw-lab.io/non-existent-check/`）返回 HTTP `404` 并展示自定义双语 404；
   - 核对线上 HTML 版本号、下载直链与滑杆默认 `--split: 50%`。
2. **抽检缓存与安全响应头**：
   - HTML：`Cache-Control: public, max-age=0, must-revalidate`、`X-Content-Type-Options: nosniff`、`Referrer-Policy: strict-origin-when-cross-origin`；
   - `/_astro/*` 与 `/fonts/*`：`Cache-Control: public, max-age=31536000, immutable`；
   - `/images/*`：`Cache-Control: public, max-age=86400, stale-while-revalidate=604800`。
   - 若本机刚初始化域名后 DNS 短暂 `NXDOMAIN`，先查 DoH（`https://cloudflare-dns.com/dns-query?name=raw-lab.io&type=A`）与 `curl --resolve raw-lab.io:443:<edge-ip>`，必要时在 macOS 执行 `sudo dscacheutil -flushcache && sudo killall -HUP mDNSResponder`。
3. **异常回滚**：
   - **即时回滚**：在 Cloudflare Dashboard → Workers & Pages → `rawlab-website` → **Deployments** 一键回退至上一已知良好 `deployment_id`；
   - **源码回滚再发布**：在 `$RAWLAB_WEBSITE_DIR` `git revert` 后重跑第 4、5 节流程。

---

## 7. 如何构建并发布交互式用户操作手册至 `gh-pages`

双语操作手册源码位于主仓库 [user-manual.zh-CN.md](../guides/user-manual.zh-CN.md) 与 [user-manual.md](../guides/user-manual.md)，由 [build_manual_html.py](../guides/manual-builder/build_manual_html.py) 组装为离线单文件 HTML 并发布至 `https://dancancer.github.io/RawLab/`。

1. **在主仓库本地组装并跑通四维质量门禁**：

   ```bash
   OUT_DIR=".cache/tmp/manual-pages"
   python3 docs/guides/manual-builder/build_manual_html.py \
     --out-dir "$OUT_DIR" \
     --report-json "$OUT_DIR/build-report.json"
   ```

   **预期输出**：生成 `index.html`、`zh/index.html`、`en/index.html`、`assets/*` 与 `.nojekyll`；内置 `software-manual` 四维门禁（完整性、一致性、深度、可读性均分 `>= 80%`）通过并退出 `0`。

2. **取得发布授权后同步至 `gh-pages` 分支**：
   - 将 `$OUT_DIR/` 中除 `build-report.json` 外的全部文件提交到独立孤立分支 `gh-pages`，使用 `GH_TOKEN="$(gh auth token --user dancancer)"` 推送（确认仓库 GitHub Pages 来源为 `gh-pages` `/`）。
   - 用 `curl -fsSI` 确认 `https://dancancer.github.io/RawLab/`、`/zh/`、`/en/` 均返回 HTTP `200`，在浏览器抽检搜索、筛选、暗亮切换与截图灯箱正常后清理 `.cache/tmp/manual-pages`。

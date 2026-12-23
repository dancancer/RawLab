#!/usr/bin/env bash
# RawLab AI Denoise v2 one-click downloader & offline installer for macOS (Apple Silicon).
# Supports automatic China GitHub Release mirror fallback, direct GitHub download,
# and offline installation from a local .tar.gz archive (e.g. Baidu Pan / Quark Pan).

set -euo pipefail

# Pinned defaults from Shared/ai-models/catalog.json (macos-arm64)
DEFAULT_PLATFORM="macos-arm64"
DEFAULT_URL="https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-macos-arm64-03eb83b91343.tar.gz"
DEFAULT_ARCHIVE_NAME="rawlab-ai-macos-arm64-03eb83b91343.tar.gz"
DEFAULT_ARCHIVE_SHA256="03eb83b9134304f0795d9b6ac5ddf970f0cea20c7dbd4f6378a166574e0516ec"
DEFAULT_ARCHIVE_BYTES="123823298"
DEFAULT_MANIFEST_SHA256="01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4"
DEFAULT_UNPACKED_BYTES="135375107"

DEFAULT_MIRRORS=(
  "https://gh-proxy.org/"
  "https://hk.gh-proxy.org/"
  "https://gh-proxy.com/"
  "https://ghproxy.net/"
)

ARCHIVE_PATH=""
CUSTOM_MIRROR=""
CUSTOM_URL=""
DIRECT_ONLY=0
CUSTOM_DEST=""
STORAGE_ROOT="$HOME/Library/Application Support/RawLab/AI/DualDn"
CATALOG_PATH=""
CHECK_ONLY=0
FORCE=0
DRY_RUN=0
FORCE_PLATFORM=0
ALLOW_HTTP=0

usage() {
  cat <<'EOF'
RawLab AI 降噪模型一键下载 / 离线安装工具 (macOS Apple Silicon)

用法 / Usage:
  bash install-ai-models.sh [选项]

常用示例:
  1) 自动通过国内镜像加速下载并安装到标准目录（推荐）:
     bash install-ai-models.sh

  2) 使用网盘手动下载好的本地 .tar.gz 文件一键校验并安装:
     bash install-ai-models.sh --archive ~/Downloads/rawlab-ai-macos-arm64-03eb83b91343.tar.gz

  3) 仅从 GitHub Releases 直连下载:
     bash install-ai-models.sh --direct

  4) 安装到自定义目录（配合 RAWLAB_AI_MODEL_OVERRIDE 环境变量）:
     bash install-ai-models.sh --dest ~/Models/RawLabAI

选项 / Options:
  --archive <path>       使用本地已下载的 .tar.gz 压缩包离线安装（适合百度网盘/夸克网盘）
  --mirror <prefix>      优先使用指定的 GitHub 镜像前缀（如 https://gh-proxy.org/）
  --url <url>            从指定的完整 HTTPS 地址下载模型压缩包
  --direct               跳过镜像，直接从 GitHub Releases 下载
  --dest <dir>           安装到自定义目录（方法 2：需配合 RAWLAB_AI_MODEL_OVERRIDE 启动）
  --storage-root <dir>   覆盖标准模型根目录（默认 ~/Library/Application Support/RawLab/AI/DualDn）
  --catalog <path>       指定 catalog.json / ai-model-catalog.json 路径
  --check                仅检查目标目录是否已安装并通过基本校验（不下载）
  --force                即使已安装也强制重新校验并覆盖安装
  --dry-run              仅打印解析后的元数据、候选下载地址与目标目录，不写入磁盘
  --force-platform       跳过 macOS arm64 架构检查（仅用于调试）
  --allow-http           允许 http:// 回环或测试地址（仅用于测试）
  -h, --help             显示此帮助信息
EOF
}

log() { printf '[RawLab AI] %s\n' "$*"; }
warn() { printf '[RawLab AI] 警告: %s\n' "$*" >&2; }
die() { printf '[RawLab AI] 错误: %s\n' "$*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --archive) [[ $# -ge 2 ]] || die "--archive 需要参数"; ARCHIVE_PATH="$2"; shift 2 ;;
    --mirror) [[ $# -ge 2 ]] || die "--mirror 需要参数"; CUSTOM_MIRROR="$2"; shift 2 ;;
    --url) [[ $# -ge 2 ]] || die "--url 需要参数"; CUSTOM_URL="$2"; shift 2 ;;
    --direct) DIRECT_ONLY=1; shift ;;
    --dest) [[ $# -ge 2 ]] || die "--dest 需要参数"; CUSTOM_DEST="$2"; shift 2 ;;
    --storage-root) [[ $# -ge 2 ]] || die "--storage-root 需要参数"; STORAGE_ROOT="$2"; shift 2 ;;
    --catalog) [[ $# -ge 2 ]] || die "--catalog 需要参数"; CATALOG_PATH="$2"; shift 2 ;;
    --check) CHECK_ONLY=1; shift ;;
    --force) FORCE=1; shift ;;
    --dry-run) DRY_RUN=1; shift ;;
    --force-platform) FORCE_PLATFORM=1; shift ;;
    --allow-http) ALLOW_HTTP=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) die "未知参数: $1（使用 --help 查看用法）" ;;
  esac
done

check_platform() {
  if [[ "$FORCE_PLATFORM" -eq 1 ]]; then return 0; fi
  local os arch
  os="$(uname -s)"
  arch="$(uname -m)"
  if [[ "$os" != "Darwin" ]]; then
    die "此脚本用于 macOS，当前系统为 $os。Windows 请使用 install-ai-models.ps1。"
  fi
  if [[ "$arch" != "arm64" ]]; then
    die "RawLab AI 降噪仅支持 Apple Silicon (arm64) Mac，当前架构为 $arch（Intel Mac 不含 AI 降噪运行时）。"
  fi
}

discover_catalog() {
  if [[ -n "$CATALOG_PATH" ]]; then
    [[ -f "$CATALOG_PATH" ]] || die "找不到指定的 catalog 文件: $CATALOG_PATH"
    return 0
  fi
  local script_dir=""
  if [[ -n "${BASH_SOURCE[0]:-}" && -f "${BASH_SOURCE[0]}" ]]; then
    script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
  fi
  local candidates=()
  if [[ -n "$script_dir" ]]; then
    candidates+=("$script_dir/../../Shared/ai-models/catalog.json")
  fi
  candidates+=(
    "/Applications/RawLab Mac.app/Contents/Resources/ai-model-catalog.json"
    "$HOME/Applications/RawLab Mac.app/Contents/Resources/ai-model-catalog.json"
  )
  local c
  for c in "${candidates[@]}"; do
    if [[ -f "$c" ]]; then
      CATALOG_PATH="$c"
      return 0
    fi
  done
}

# Parse catalog.json without triggering macOS Xcode CLT python3 popup.
parse_catalog_json() {
  local json_file="$1"
  local platform="$2"
  local py_bin=""
  if command -v python3 >/dev/null 2>&1; then
    local py_path
    py_path="$(command -v python3)"
    if [[ "$py_path" != "/usr/bin/python3" ]] || xcode-select -p >/dev/null 2>&1; then
      py_bin="$py_path"
    fi
  fi

  if [[ -n "$py_bin" ]]; then
    "$py_bin" - "$json_file" "$platform" <<'PY'
import json, sys
data = json.load(open(sys.argv[1], encoding="utf-8"))
d = data["platforms"][sys.argv[2]]
for key in ("url", "archiveName", "archiveSha256", "archiveBytes", "manifestSha256", "unpackedBytes"):
    print(f"{key}={d[key]}")
for entry in d.get("entries", []):
    print(f"entry={entry['kind']}|{entry['bytes']}|{entry.get('sha256') or ''}|{entry['path']}")
PY
    return $?
  fi

  if [[ -x "/usr/bin/osascript" ]]; then
    /usr/bin/osascript -l JavaScript - "$json_file" "$platform" <<'JXA'
ObjC.import("Foundation");
function run(argv) {
  var raw = $.NSString.stringWithContentsOfFileEncodingError(argv[0], $.NSUTF8StringEncoding, null);
  var data = JSON.parse(ObjC.unwrap(raw));
  var d = data.platforms[argv[1]];
  if (!d) { throw new Error("Missing platform: " + argv[1]); }
  var out = [
    "url=" + d.url,
    "archiveName=" + d.archiveName,
    "archiveSha256=" + d.archiveSha256,
    "archiveBytes=" + d.archiveBytes,
    "manifestSha256=" + d.manifestSha256,
    "unpackedBytes=" + d.unpackedBytes
  ];
  (d.entries || []).forEach(function(e) {
    out.push("entry=" + e.kind + "|" + e.bytes + "|" + (e.sha256 || "") + "|" + e.path);
  });
  return out.join("\n");
}
JXA
    return $?
  fi

  return 1
}

MODEL_URL="$DEFAULT_URL"
ARCHIVE_NAME="$DEFAULT_ARCHIVE_NAME"
ARCHIVE_SHA256="$DEFAULT_ARCHIVE_SHA256"
ARCHIVE_BYTES="$DEFAULT_ARCHIVE_BYTES"
MANIFEST_SHA256="$DEFAULT_MANIFEST_SHA256"
UNPACKED_BYTES="$DEFAULT_UNPACKED_BYTES"
CATALOG_ENTRIES=()
CATALOG_ENTRY_COUNT=0
CLEANUP_PART_FILE=""
CLEANUP_STAGING_DIR=""

cleanup_temp() {
  if [[ -n "${CLEANUP_PART_FILE:-}" ]]; then
    rm -f "$CLEANUP_PART_FILE" 2>/dev/null || true
  fi
  if [[ -n "${CLEANUP_STAGING_DIR:-}" ]]; then
    rm -rf "$CLEANUP_STAGING_DIR" 2>/dev/null || true
  fi
}

load_descriptor() {
  discover_catalog
  if [[ -z "$CATALOG_PATH" ]]; then
    log "未发现本地 catalog.json，使用内置模型元数据（$ARCHIVE_NAME）。"
    return 0
  fi
  local parsed
  if ! parsed="$(parse_catalog_json "$CATALOG_PATH" "$DEFAULT_PLATFORM" 2>/dev/null)"; then
    warn "解析 $CATALOG_PATH 失败，回退至内置模型元数据。"
    return 0
  fi
  CATALOG_ENTRIES=()
  CATALOG_ENTRY_COUNT=0
  local line
  while IFS= read -r line; do
    case "$line" in
      url=*) MODEL_URL="${line#url=}" ;;
      archiveName=*) ARCHIVE_NAME="${line#archiveName=}" ;;
      archiveSha256=*) ARCHIVE_SHA256="${line#archiveSha256=}" ;;
      archiveBytes=*) ARCHIVE_BYTES="${line#archiveBytes=}" ;;
      manifestSha256=*) MANIFEST_SHA256="${line#manifestSha256=}" ;;
      unpackedBytes=*) UNPACKED_BYTES="${line#unpackedBytes=}" ;;
      entry=*)
        CATALOG_ENTRIES+=("${line#entry=}")
        CATALOG_ENTRY_COUNT=$((CATALOG_ENTRY_COUNT + 1))
        ;;
    esac
  done <<< "$parsed"
  log "已读取模型清单: $CATALOG_PATH"
}

file_size_bytes() {
  stat -f%z "$1" 2>/dev/null || stat -c%s "$1"
}

sha256_file() {
  shasum -a 256 "$1" | awk '{print tolower($1)}'
}

validate_url_scheme() {
  local u="$1"
  if [[ "$u" == https://* ]]; then return 0; fi
  if [[ "$ALLOW_HTTP" -eq 1 && "$u" == http://* ]]; then return 0; fi
  die "拒绝不安全的下载地址（仅允许 HTTPS）: $u"
}

verify_installed_dir() {
  local dir="$1"
  local verify_hashes="${2:-0}"
  [[ -d "$dir" && ! -L "$dir" ]] || return 1
  local manifest="$dir/manifest.json"
  [[ -f "$manifest" && ! -L "$manifest" ]] || return 1
  local actual_manifest_sha
  actual_manifest_sha="$(sha256_file "$manifest")"
  [[ "$actual_manifest_sha" == "$MANIFEST_SHA256" ]] || return 1

  # Reject symlinks and macOS Finder/AppleDouble junk files anywhere in package.
  if [[ -n "$(find "$dir" -type l -print -quit 2>/dev/null)" ]]; then
    warn "检测到符号链接，目录不符合校验要求: $dir"
    return 1
  fi
  if [[ -n "$(find "$dir" \( -name '.DS_Store' -o -name '._*' -o -name 'Thumbs.db' \) -print -quit 2>/dev/null)" ]]; then
    warn "检测到多余系统文件（如 .DS_Store 或 ._*），RawLab 会拒绝加载: $dir"
    return 1
  fi

  if [[ "$CATALOG_ENTRY_COUNT" -gt 0 ]]; then
    local entry kind bytes expected_sha rel full actual_bytes actual_sha
    for entry in "${CATALOG_ENTRIES[@]}"; do
      IFS='|' read -r kind bytes expected_sha rel <<< "$entry"
      full="$dir/$rel"
      if [[ "$kind" == "directory" ]]; then
        [[ -d "$full" && ! -L "$full" ]] || return 1
      else
        [[ -f "$full" && ! -L "$full" ]] || return 1
        actual_bytes="$(file_size_bytes "$full")"
        [[ "$actual_bytes" == "$bytes" ]] || return 1
        if [[ "$verify_hashes" -eq 1 && -n "$expected_sha" ]]; then
          actual_sha="$(sha256_file "$full")"
          [[ "$actual_sha" == "$expected_sha" ]] || return 1
        fi
      fi
    done
    local actual_count
    actual_count="$(find "$dir" -mindepth 1 | wc -l | tr -d ' ')"
    if [[ "$actual_count" -ne "$CATALOG_ENTRY_COUNT" ]]; then
      warn "目录包含未登记或缺失条目（实际 $actual_count，期望 $CATALOG_ENTRY_COUNT）: $dir"
      return 1
    fi
  fi
  return 0
}

verify_archive() {
  local archive="$1"
  [[ -f "$archive" && ! -L "$archive" ]] || die "压缩包不存在或不是常规文件: $archive"
  local actual_bytes actual_sha
  actual_bytes="$(file_size_bytes "$archive")"
  if [[ "$actual_bytes" != "$ARCHIVE_BYTES" ]]; then
    warn "压缩包大小不匹配: 实际 ${actual_bytes} B，期望 ${ARCHIVE_BYTES} B"
    return 1
  fi
  log "正在校验压缩包 SHA-256..."
  actual_sha="$(sha256_file "$archive")"
  if [[ "$actual_sha" != "$ARCHIVE_SHA256" ]]; then
    warn "压缩包 SHA-256 不匹配: 实际 $actual_sha，期望 $ARCHIVE_SHA256"
    return 1
  fi
  log "压缩包 SHA-256 校验通过。"
  return 0
}

build_candidate_urls() {
  CANDIDATE_URLS=()
  if [[ -n "$CUSTOM_URL" ]]; then
    validate_url_scheme "$CUSTOM_URL"
    CANDIDATE_URLS+=("$CUSTOM_URL")
    return 0
  fi
  validate_url_scheme "$MODEL_URL"
  if [[ "$DIRECT_ONLY" -eq 0 ]]; then
    if [[ -n "$CUSTOM_MIRROR" ]]; then
      local prefix="${CUSTOM_MIRROR%/}/"
      validate_url_scheme "$prefix"
      CANDIDATE_URLS+=("${prefix}${MODEL_URL}")
    fi
    local m
    for m in "${DEFAULT_MIRRORS[@]}"; do
      CANDIDATE_URLS+=("${m}${MODEL_URL}")
    done
  fi
  CANDIDATE_URLS+=("$MODEL_URL")
}

download_archive() {
  local part_file="$1"
  build_candidate_urls
  local url
  for url in "${CANDIDATE_URLS[@]}"; do
    log "尝试下载: $url"
    rm -f "$part_file"
    if curl -fL \
      --connect-timeout 15 \
      --speed-limit 10240 \
      --speed-time 20 \
      --retry 1 \
      --progress-bar \
      -o "$part_file" \
      "$url"; then
      if verify_archive "$part_file"; then
        return 0
      fi
      warn "该下载源返回内容校验失败，切换下一个源..."
    else
      warn "该下载源连接失败或中断，切换下一个源..."
    fi
  done
  rm -f "$part_file"
  die "所有在线下载源均失败。可从百度网盘 / 夸克网盘手动下载 ${ARCHIVE_NAME} 后，使用 --archive <路径> 离线安装。"
}

main() {
  check_platform
  load_descriptor

  local target_dir parent_dir is_custom_dest=0
  if [[ -n "$CUSTOM_DEST" ]]; then
    target_dir="$CUSTOM_DEST"
    parent_dir="$(dirname "$target_dir")"
    is_custom_dest=1
  else
    target_dir="$STORAGE_ROOT/$MANIFEST_SHA256"
    parent_dir="$STORAGE_ROOT"
  fi

  if [[ "$DRY_RUN" -eq 1 ]]; then
    build_candidate_urls
    log "平台: $DEFAULT_PLATFORM"
    log "压缩包: $ARCHIVE_NAME ($ARCHIVE_BYTES bytes)"
    log "Archive SHA-256: $ARCHIVE_SHA256"
    log "Manifest SHA-256: $MANIFEST_SHA256"
    log "目标目录: $target_dir"
    if [[ -n "$ARCHIVE_PATH" ]]; then
      log "来源: 本地离线包 $ARCHIVE_PATH"
    else
      log "候选下载源:"
      local u
      for u in "${CANDIDATE_URLS[@]}"; do
        printf '  - %s\n' "$u"
      done
    fi
    exit 0
  fi

  if [[ "$CHECK_ONLY" -eq 1 ]]; then
    if verify_installed_dir "$target_dir" 0; then
      log "已安装且校验通过: $target_dir"
      exit 0
    else
      log "未安装或校验未通过: $target_dir"
      exit 1
    fi
  fi

  if [[ "$FORCE" -eq 0 ]] && verify_installed_dir "$target_dir" 0; then
    log "检测到 AI 降噪模型已安装且完整: $target_dir"
    log "无需重复下载（如需强制重装请加 --force）。"
    exit 0
  fi

  mkdir -p "$parent_dir"
  local token="$$-$(date +%s)"
  local part_file="$parent_dir/.download-${token}.part"
  local staging_dir="$parent_dir/.staging-${token}"
  local backup_dir=""
  CLEANUP_PART_FILE="$part_file"
  CLEANUP_STAGING_DIR="$staging_dir"
  trap cleanup_temp EXIT INT TERM

  local archive_to_extract=""
  if [[ -n "$ARCHIVE_PATH" ]]; then
    log "使用本地离线包: $ARCHIVE_PATH"
    verify_archive "$ARCHIVE_PATH" || die "本地离线包校验失败，请确认文件完整且与当前版本匹配（应为 $ARCHIVE_NAME）。"
    archive_to_extract="$ARCHIVE_PATH"
  else
    download_archive "$part_file"
    archive_to_extract="$part_file"
  fi

  log "正在解压到临时目录..."
  mkdir -p "$staging_dir"
  chmod 700 "$staging_dir"
  /usr/bin/tar -xzf "$archive_to_extract" \
    -C "$staging_dir" \
    --no-same-permissions \
    --no-same-owner \
    --no-xattrs \
    --no-acls \
    --no-fflags \
    --no-mac-metadata

  log "正在校验解压目录结构与文件哈希..."
  verify_installed_dir "$staging_dir" 1 || die "解压后文件校验失败，已中止安装。"
  chmod 755 "$staging_dir"

  if [[ -e "$target_dir" ]]; then
    backup_dir="$parent_dir/.replacing-${token}"
    mv "$target_dir" "$backup_dir"
  fi
  if ! mv "$staging_dir" "$target_dir"; then
    if [[ -n "$backup_dir" && -e "$backup_dir" ]]; then
      mv "$backup_dir" "$target_dir" || true
    fi
    die "提交安装目录失败: $target_dir"
  fi
  if [[ -n "$backup_dir" && -e "$backup_dir" ]]; then
    rm -rf "$backup_dir"
  fi

  log "安装完成！"
  log "模型目录: $target_dir"
  if [[ "$is_custom_dest" -eq 1 ]]; then
    printf '\n'
    log "你使用了自定义目录（方法 2），请通过环境变量 RAWLAB_AI_MODEL_OVERRIDE 启动 RawLab："
    printf '  RAWLAB_AI_MODEL_OVERRIDE="%s" open -a "RawLab Mac"\n' "$target_dir"
  else
    log "请重启 RawLab，即可在「细节 → 降噪」或「设置 → 性能与 AI」中直接使用 AI 降噪。"
    log "提示：请勿用 Finder 打开该模型目录，以免生成 .DS_Store 导致校验失败。"
  fi
}

main "$@"

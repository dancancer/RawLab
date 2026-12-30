#!/usr/bin/env bash
# RawLab AI models one-click downloader & offline installer for macOS (Apple Silicon) and Linux (x86_64).
# Covers AI Denoise v2, Select Object (SAM 2.1 small), and Select Subject (BiRefNet lite on Linux).
# Supports automatic China GitHub Release mirror fallback, direct GitHub download,
# and offline installation from a local .tar.gz file or folder (e.g. Baidu Pan / Quark Pan).

set -euo pipefail

DEFAULT_MIRRORS=(
  "https://gh-proxy.org/"
  "https://hk.gh-proxy.org/"
  "https://gh-proxy.com/"
  "https://ghproxy.net/"
)

MODEL_SPEC=""
ARCHIVE_PATH=""
CUSTOM_MIRROR=""
CUSTOM_URL=""
DIRECT_ONLY=0
CUSTOM_DEST=""
AI_ROOT=""
STORAGE_ROOT=""
CATALOG_PATH=""
TARGET_OS=""
CHECK_ONLY=0
FORCE=0
DRY_RUN=0
FORCE_PLATFORM=0
ALLOW_HTTP=0

usage() {
  cat <<'EOF'
RawLab AI 模型一键下载 / 离线安装工具 (macOS Apple Silicon & Linux x86_64)

支持模型:
  - AI 降噪 (denoise): macOS (macos-arm64) / Linux (windows-x64)
  - 选择物体 (object): macOS (object-mask-coreml) / Linux (object-mask-onnx-mixed)
  - 选择主体 (subject): macOS 使用系统自带 Vision 免下载；Linux 使用 BiRefNet lite
                        (subject / subject-1024 默认细致档，subject-768，subject-512，subject-all)

用法 / Usage:
  bash install-ai-models.sh [选项]

常用示例:
  1) 一键通过国内镜像下载并安装当前系统的默认全套模型（推荐）:
     # macOS: AI 降噪 + 选择物体；Linux: AI 降噪 + 选择物体 + 选择主体 (1024 细致档)
     bash install-ai-models.sh

  2) 仅安装指定模型（支持逗号分隔）:
     bash install-ai-models.sh --model object
     bash install-ai-models.sh --model denoise,object
     bash install-ai-models.sh --model subject-all    # Linux 下载选择主体全部 3 档

  3) 使用网盘手动下载好的单个 .tar.gz（自动识别模型类型）或整个文件夹离线安装:
     bash install-ai-models.sh --archive ~/Downloads/rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz
     bash install-ai-models.sh --archive ~/Downloads/RawLabModels

  4) 仅从 GitHub Releases 直连下载:
     bash install-ai-models.sh --direct

  5) 将 AI 降噪模型安装到自定义目录（仅限 AI 降噪，配合 RAWLAB_AI_MODEL_OVERRIDE）:
     bash install-ai-models.sh --model denoise --dest ~/Models/RawLabAI

选项 / Options:
  --model <spec>         要安装的模型，逗号分隔：all（默认）、all-tiers、denoise、object、
                         subject（等同 subject-1024）、subject-768、subject-512、subject-all，
                         或 catalog.json 中的精确键名
  --archive <path>       本地离线 .tar.gz 文件（省略 --model 时自动识别）或包含多个 .tar.gz 的目录
  --mirror <prefix>      优先使用指定的 GitHub 镜像前缀（如 https://gh-proxy.org/）
  --url <url>            从指定的完整 HTTPS 地址下载单个模型压缩包
  --direct               跳过镜像，直接从 GitHub Releases 下载
  --dest <dir>           安装到自定义目录（仅支持 AI 降噪，需配合 RAWLAB_AI_MODEL_OVERRIDE）
  --ai-root <dir>        覆盖标准 AI 根目录（macOS 默认 ~/Library/Application Support/RawLab/AI；
                         Linux 默认 ~/.local/share/RawLab/AI）
  --storage-root <dir>   覆盖单个模型包的直接父目录（仅单模型兼容选项）
  --catalog <path>       指定 catalog.json / ai-model-catalog.json 路径
  --check                仅检查所选模型是否已安装并通过结构校验（不下载）
  --force                即使已安装也强制重新校验并覆盖安装
  --dry-run              仅打印解析后的元数据、候选下载地址与目标目录，不写入磁盘
  --target-os <os>       覆盖目标平台（macos-arm64 或 linux-x64，用于调试/测试）
  --force-platform       跳过架构检查（未指定 --target-os 时按 macos-arm64 处理）
  --allow-http           允许 http:// 回环或测试地址（仅用于测试）
  -h, --help             显示此帮助信息
EOF
}

log() { printf '[RawLab AI] %s\n' "$*"; }
warn() { printf '[RawLab AI] 警告: %s\n' "$*" >&2; }
die() { printf '[RawLab AI] 错误: %s\n' "$*" >&2; exit 1; }

to_lower() {
  printf '%s' "$1" | tr '[:upper:]' '[:lower:]'
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --model) [[ $# -ge 2 ]] || die "--model 需要参数"; MODEL_SPEC="$2"; shift 2 ;;
    --archive) [[ $# -ge 2 ]] || die "--archive 需要参数"; ARCHIVE_PATH="$2"; shift 2 ;;
    --mirror) [[ $# -ge 2 ]] || die "--mirror 需要参数"; CUSTOM_MIRROR="$2"; shift 2 ;;
    --url) [[ $# -ge 2 ]] || die "--url 需要参数"; CUSTOM_URL="$2"; shift 2 ;;
    --direct) DIRECT_ONLY=1; shift ;;
    --dest) [[ $# -ge 2 ]] || die "--dest 需要参数"; CUSTOM_DEST="$2"; shift 2 ;;
    --ai-root) [[ $# -ge 2 ]] || die "--ai-root 需要参数"; AI_ROOT="$2"; shift 2 ;;
    --storage-root) [[ $# -ge 2 ]] || die "--storage-root 需要参数"; STORAGE_ROOT="$2"; shift 2 ;;
    --catalog) [[ $# -ge 2 ]] || die "--catalog 需要参数"; CATALOG_PATH="$2"; shift 2 ;;
    --target-os) [[ $# -ge 2 ]] || die "--target-os 需要参数"; TARGET_OS="$2"; shift 2 ;;
    --check) CHECK_ONLY=1; shift ;;
    --force) FORCE=1; shift ;;
    --dry-run) DRY_RUN=1; shift ;;
    --force-platform) FORCE_PLATFORM=1; shift ;;
    --allow-http) ALLOW_HTTP=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) die "未知参数: ${1}（使用 --help 查看用法）" ;;
  esac
done

detect_target_os() {
  if [[ -n "$TARGET_OS" ]]; then
    case "$TARGET_OS" in
      macos-arm64|linux-x64) return 0 ;;
      *) die "不支持的 --target-os: ${TARGET_OS}（仅支持 macos-arm64 或 linux-x64）" ;;
    esac
  fi

  local os arch
  os="$(uname -s)"
  arch="$(uname -m)"
  if [[ "$os" == "Darwin" ]]; then
    if [[ "$arch" == "arm64" ]]; then
      TARGET_OS="macos-arm64"
      return 0
    fi
    if [[ "$FORCE_PLATFORM" -eq 1 ]]; then
      TARGET_OS="macos-arm64"
      return 0
    fi
    die "Intel Mac 的「选择主体」使用系统自带 Vision 无需下载，且不含 AI 降噪与「选择物体」硬件加速运行时（需要 Apple Silicon arm64 Mac）。"
  elif [[ "$os" == "Linux" ]]; then
    if [[ "$arch" == "x86_64" || "$arch" == "amd64" || "$FORCE_PLATFORM" -eq 1 ]]; then
      TARGET_OS="linux-x64"
      return 0
    fi
    die "Linux 测试版目前仅支持 x86_64，当前架构为 ${arch}。"
  elif [[ "$FORCE_PLATFORM" -eq 1 ]]; then
    TARGET_OS="macos-arm64"
    return 0
  else
    die "此脚本用于 macOS 与 Linux，当前系统为 ${os}。Windows 请使用 install-ai-models.ps1。"
  fi
}

resolve_default_ai_root() {
  if [[ -n "$AI_ROOT" ]]; then
    return 0
  fi
  if [[ "$TARGET_OS" == "macos-arm64" ]]; then
    AI_ROOT="$HOME/Library/Application Support/RawLab/AI"
  else
    if [[ -n "${RAWLAB_DATA_DIR:-}" ]]; then
      AI_ROOT="${RAWLAB_DATA_DIR%/}/AI"
    elif [[ -n "${XDG_DATA_HOME:-}" ]]; then
      AI_ROOT="${XDG_DATA_HOME%/}/RawLab/AI"
    else
      AI_ROOT="$HOME/.local/share/RawLab/AI"
    fi
  fi
}

# Pinned defaults from Shared/ai-models/catalog.json for macOS and Linux.
load_builtin_descriptor() {
  local key="$1"
  CATALOG_ENTRIES=()
  CATALOG_ENTRY_COUNT=0
  case "$key" in
    macos-arm64)
      MODEL_LABEL="AI 降噪 (DualDn v2 Core ML)"
      MODEL_SUBDIR="DualDn"
      MODEL_URL="https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-macos-arm64-03eb83b91343.tar.gz"
      ARCHIVE_NAME="rawlab-ai-macos-arm64-03eb83b91343.tar.gz"
      ARCHIVE_SHA256="03eb83b9134304f0795d9b6ac5ddf970f0cea20c7dbd4f6378a166574e0516ec"
      ARCHIVE_BYTES="123823298"
      MANIFEST_SHA256="01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4"
      UNPACKED_BYTES="135375107"
      ;;
    windows-x64)
      MODEL_LABEL="AI 降噪 (DualDn v2 ONNX)"
      MODEL_SUBDIR="DualDn"
      MODEL_URL="https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-windows-x64-1b821f236e91.tar.gz"
      ARCHIVE_NAME="rawlab-ai-windows-x64-1b821f236e91.tar.gz"
      ARCHIVE_SHA256="1b821f236e91122b6abdbe7e67d860a73735cb36b31789c35b58ab0d7475dbdd"
      ARCHIVE_BYTES="248803849"
      MANIFEST_SHA256="2e42c4e3525b10d7d342413695c695247bd69177c614b730ccba976dc66f9d2a"
      UNPACKED_BYTES="269209881"
      ;;
    object-mask-coreml)
      MODEL_LABEL="选择物体 (SAM 2.1 small Core ML)"
      MODEL_SUBDIR="ObjectMask"
      MODEL_URL="https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz"
      ARCHIVE_NAME="rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz"
      ARCHIVE_SHA256="c5877e89e4109b20bbcca459c44879781ca6231c40325f700912345f9f35579e"
      ARCHIVE_BYTES="84502314"
      MANIFEST_SHA256="2590a84ad2532dc53d4230cce70379e04ad8ff9f7f882ca5d90bc61c1c65e893"
      UNPACKED_BYTES="92177753"
      ;;
    object-mask-onnx-mixed)
      MODEL_LABEL="选择物体 (SAM 2.1 small ONNX)"
      MODEL_SUBDIR="ObjectMask"
      MODEL_URL="https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz"
      ARCHIVE_NAME="rawlab-ai-object-mask-onnx-mixed-18eb3d2d6008.tar.gz"
      ARCHIVE_SHA256="18eb3d2d600815bf7fa75bf6c0b041d3ef6d7d53e5535a8bc632899094714117"
      ARCHIVE_BYTES="73439778"
      MANIFEST_SHA256="b8e6c1ec722ceb840bae4f9b7fff888bf8a6dd78f1f19bf9d299a1e3aee821cd"
      UNPACKED_BYTES="79629093"
      ;;
    subject-mask-webgpu-1024)
      MODEL_LABEL="选择主体 (BiRefNet lite 细致 1024)"
      MODEL_SUBDIR="SubjectMask/subject-mask-webgpu-1024"
      MODEL_URL="https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-webgpu-1024-eb12ebaa5e8b.tar.gz"
      ARCHIVE_NAME="rawlab-ai-subject-mask-webgpu-1024-eb12ebaa5e8b.tar.gz"
      ARCHIVE_SHA256="eb12ebaa5e8b0b65d68482bab62521a9c563fdddd4b7f8ee949c97c278ecff22"
      ARCHIVE_BYTES="81862212"
      MANIFEST_SHA256="720355b0bd757f02764c19ec4426bd260f95dca7557a46eb5904b51918d3878a"
      UNPACKED_BYTES="101602498"
      ;;
    subject-mask-webgpu-768)
      MODEL_LABEL="选择主体 (BiRefNet lite 均衡 768)"
      MODEL_SUBDIR="SubjectMask/subject-mask-webgpu-768"
      MODEL_URL="https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-webgpu-768-cd555cd0a04a.tar.gz"
      ARCHIVE_NAME="rawlab-ai-subject-mask-webgpu-768-cd555cd0a04a.tar.gz"
      ARCHIVE_SHA256="cd555cd0a04aba58bcac802bb4268cdf123031983fced03dc0aeeab06e4188a1"
      ARCHIVE_BYTES="81853078"
      MANIFEST_SHA256="97141abcd90e4536f0e80b3a995cd7d0c2e54f68711e5e5ee4bc21a8ebed8e8c"
      UNPACKED_BYTES="96595931"
      ;;
    subject-mask-webgpu-512)
      MODEL_LABEL="选择主体 (BiRefNet lite 快速 512)"
      MODEL_SUBDIR="SubjectMask/subject-mask-webgpu-512"
      MODEL_URL="https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-subject-mask-webgpu-512-c0c3bfd82c56.tar.gz"
      ARCHIVE_NAME="rawlab-ai-subject-mask-webgpu-512-c0c3bfd82c56.tar.gz"
      ARCHIVE_SHA256="c0c3bfd82c560efa3cb18f9793bcc832c3846b370caa6deb304f01fa933936ae"
      ARCHIVE_BYTES="81848257"
      MANIFEST_SHA256="5e4a741e1026f4a0fdf5249d6349f35b2c683bc8d19bd3f0237b44d260532f44"
      UNPACKED_BYTES="93332805"
      ;;
    *)
      return 1
      ;;
  esac
}

is_denoise_key() {
  [[ "$1" == "macos-arm64" || "$1" == "windows-x64" ]]
}

host_all_candidate_keys() {
  HOST_CANDIDATE_KEYS=()
  if [[ "$TARGET_OS" == "macos-arm64" ]]; then
    HOST_CANDIDATE_KEYS=("macos-arm64" "object-mask-coreml")
  else
    HOST_CANDIDATE_KEYS=(
      "windows-x64"
      "object-mask-onnx-mixed"
      "subject-mask-webgpu-1024"
      "subject-mask-webgpu-768"
      "subject-mask-webgpu-512"
    )
  fi
}

discover_catalog() {
  if [[ -n "$CATALOG_PATH" ]]; then
    [[ -f "$CATALOG_PATH" ]] || die "找不到指定的 catalog 文件: ${CATALOG_PATH}"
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
  if [[ "$TARGET_OS" == "macos-arm64" ]]; then
    candidates+=(
      "/Applications/RawLab Mac.app/Contents/Resources/ai-model-catalog.json"
      "$HOME/Applications/RawLab Mac.app/Contents/Resources/ai-model-catalog.json"
    )
  fi
  local c
  for c in ${candidates[@]+"${candidates[@]}"}; do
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
    if [[ "$(uname -s)" != "Darwin" || "$py_path" != "/usr/bin/python3" ]] || xcode-select -p >/dev/null 2>&1; then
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

MODEL_LABEL=""
MODEL_SUBDIR=""
MODEL_URL=""
ARCHIVE_NAME=""
ARCHIVE_SHA256=""
ARCHIVE_BYTES=""
MANIFEST_SHA256=""
UNPACKED_BYTES=""
CATALOG_ENTRIES=()
CATALOG_ENTRY_COUNT=0
CATALOG_ANNOUNCED=0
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
  local key="$1"
  load_builtin_descriptor "$key" || die "未知模型键: ${key}"
  if [[ -z "$CATALOG_PATH" ]]; then
    if [[ "$CATALOG_ANNOUNCED" -eq 0 ]]; then
      log "未发现本地 catalog.json，使用内置模型元数据。"
      CATALOG_ANNOUNCED=1
    fi
    return 0
  fi
  local parsed
  if ! parsed="$(parse_catalog_json "$CATALOG_PATH" "$key" 2>/dev/null)"; then
    warn "解析 ${CATALOG_PATH} 中的 ${key} 失败，回退至内置模型元数据。"
    return 0
  fi
  CATALOG_ENTRIES=()
  CATALOG_ENTRY_COUNT=0
  local line
  while IFS= read -r line; do
    case "$line" in
      url=*) MODEL_URL="${line#url=}" ;;
      archiveName=*) ARCHIVE_NAME="${line#archiveName=}" ;;
      archiveSha256=*) ARCHIVE_SHA256="$(to_lower "${line#archiveSha256=}")" ;;
      archiveBytes=*) ARCHIVE_BYTES="${line#archiveBytes=}" ;;
      manifestSha256=*) MANIFEST_SHA256="$(to_lower "${line#manifestSha256=}")" ;;
      unpackedBytes=*) UNPACKED_BYTES="${line#unpackedBytes=}" ;;
      entry=*)
        CATALOG_ENTRIES+=("${line#entry=}")
        CATALOG_ENTRY_COUNT=$((CATALOG_ENTRY_COUNT + 1))
        ;;
    esac
  done <<< "$parsed"
  if [[ "$CATALOG_ANNOUNCED" -eq 0 ]]; then
    log "已读取模型清单: ${CATALOG_PATH}"
    CATALOG_ANNOUNCED=1
  fi
}

file_size_bytes() {
  if [[ "$(uname -s)" == "Darwin" ]]; then
    /usr/bin/stat -f%z "$1"
  else
    stat -c%s "$1"
  fi
}

sha256_file() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print tolower($1)}'
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print tolower($1)}'
  elif command -v openssl >/dev/null 2>&1; then
    openssl dgst -sha256 "$1" | awk '{print tolower($NF)}'
  else
    die "未找到 SHA-256 校验工具（需要 sha256sum、shasum 或 openssl）。"
  fi
}

validate_url_scheme() {
  local u="$1"
  if [[ "$u" == https://* ]]; then return 0; fi
  if [[ "$ALLOW_HTTP" -eq 1 && "$u" == http://* ]]; then return 0; fi
  die "拒绝不安全的下载地址（仅允许 HTTPS）: ${u}"
}

SELECTED_KEYS=()
MAC_SUBJECT_NOTED=0

add_selected_key() {
  local key="$1"
  local existing
  for existing in ${SELECTED_KEYS[@]+"${SELECTED_KEYS[@]}"}; do
    if [[ "$existing" == "$key" ]]; then
      return 0
    fi
  done
  SELECTED_KEYS+=("$key")
}

expand_model_spec() {
  local spec="$1"
  local old_ifs="$IFS"
  IFS=','
  local tokens=($spec)
  IFS="$old_ifs"

  local raw token
  for raw in ${tokens[@]+"${tokens[@]}"}; do
    token="$(to_lower "${raw// /}")"
    [[ -n "$token" ]] || continue
    case "$token" in
      all)
        if [[ "$TARGET_OS" == "macos-arm64" ]]; then
          add_selected_key "macos-arm64"
          add_selected_key "object-mask-coreml"
        else
          add_selected_key "windows-x64"
          add_selected_key "object-mask-onnx-mixed"
          add_selected_key "subject-mask-webgpu-1024"
        fi
        ;;
      all-tiers)
        if [[ "$TARGET_OS" == "macos-arm64" ]]; then
          add_selected_key "macos-arm64"
          add_selected_key "object-mask-coreml"
        else
          add_selected_key "windows-x64"
          add_selected_key "object-mask-onnx-mixed"
          add_selected_key "subject-mask-webgpu-1024"
          add_selected_key "subject-mask-webgpu-768"
          add_selected_key "subject-mask-webgpu-512"
        fi
        ;;
      denoise)
        if [[ "$TARGET_OS" == "macos-arm64" ]]; then
          add_selected_key "macos-arm64"
        else
          add_selected_key "windows-x64"
        fi
        ;;
      object)
        if [[ "$TARGET_OS" == "macos-arm64" ]]; then
          add_selected_key "object-mask-coreml"
        else
          add_selected_key "object-mask-onnx-mixed"
        fi
        ;;
      subject|subject-1024|subject-768|subject-512|subject-all)
        if [[ "$TARGET_OS" == "macos-arm64" ]]; then
          if [[ "$MAC_SUBJECT_NOTED" -eq 0 ]]; then
            log "macOS 的「选择主体」使用系统自带的 Vision 框架，无需下载模型。"
            MAC_SUBJECT_NOTED=1
          fi
        else
          case "$token" in
            subject|subject-1024) add_selected_key "subject-mask-webgpu-1024" ;;
            subject-768) add_selected_key "subject-mask-webgpu-768" ;;
            subject-512) add_selected_key "subject-mask-webgpu-512" ;;
            subject-all)
              add_selected_key "subject-mask-webgpu-1024"
              add_selected_key "subject-mask-webgpu-768"
              add_selected_key "subject-mask-webgpu-512"
              ;;
          esac
        fi
        ;;
      macos-arm64|object-mask-coreml)
        [[ "$TARGET_OS" == "macos-arm64" ]] || die "模型 ${token} 仅用于 Apple Silicon macOS，当前目标平台为 ${TARGET_OS}。"
        add_selected_key "$token"
        ;;
      windows-x64|object-mask-onnx-mixed|subject-mask-webgpu-1024|subject-mask-webgpu-768|subject-mask-webgpu-512)
        [[ "$TARGET_OS" == "linux-x64" ]] || die "模型 ${token} 不适用于 ${TARGET_OS}。"
        add_selected_key "$token"
        ;;
      *)
        die "未知模型选项: ${raw}（可选: all, all-tiers, denoise, object, subject, subject-1024, subject-768, subject-512, subject-all）"
        ;;
    esac
  done
}

detect_key_for_archive_file() {
  local file="$1"
  local base
  base="$(basename "$file")"
  local key
  for key in ${HOST_CANDIDATE_KEYS[@]+"${HOST_CANDIDATE_KEYS[@]}"}; do
    load_descriptor "$key"
    if [[ "$base" == "$ARCHIVE_NAME" ]]; then
      add_selected_key "$key"
      return 0
    fi
  done

  local actual_bytes actual_sha=""
  actual_bytes="$(file_size_bytes "$file")"
  for key in ${HOST_CANDIDATE_KEYS[@]+"${HOST_CANDIDATE_KEYS[@]}"}; do
    load_descriptor "$key"
    if [[ "$actual_bytes" == "$ARCHIVE_BYTES" ]]; then
      if [[ -z "$actual_sha" ]]; then
        actual_sha="$(sha256_file "$file")"
      fi
      if [[ "$actual_sha" == "$ARCHIVE_SHA256" ]]; then
        add_selected_key "$key"
        return 0
      fi
    fi
  done

  die "无法自动识别离线包所属模型（平台 ${TARGET_OS}）: ${file}。请确认文件与当前平台匹配，或显式传入 --model。"
}

detect_keys_for_archive_dir() {
  local dir="$1"
  local key
  for key in ${HOST_CANDIDATE_KEYS[@]+"${HOST_CANDIDATE_KEYS[@]}"}; do
    load_descriptor "$key"
    if [[ -f "$dir/$ARCHIVE_NAME" && ! -L "$dir/$ARCHIVE_NAME" ]]; then
      add_selected_key "$key"
    fi
  done
  if [[ ${#SELECTED_KEYS[@]} -eq 0 ]]; then
    die "目录中未找到适用于 ${TARGET_OS} 的模型 .tar.gz 压缩包: ${dir}"
  fi
}

detect_key_for_custom_url() {
  local clean_url="${1%%\?*}"
  clean_url="${clean_url%%\#*}"
  local base="${clean_url##*/}"
  local key
  for key in ${HOST_CANDIDATE_KEYS[@]+"${HOST_CANDIDATE_KEYS[@]}"}; do
    load_descriptor "$key"
    if [[ "$base" == "$ARCHIVE_NAME" ]]; then
      add_selected_key "$key"
      return 0
    fi
  done
  die "使用 --url 时无法从链接文件名识别模型，请同时指定 --model（如 --model denoise 或 --model object）。"
}

resolve_selection() {
  host_all_candidate_keys
  SELECTED_KEYS=()

  if [[ -n "$ARCHIVE_PATH" && ! -e "$ARCHIVE_PATH" ]]; then
    die "离线路径不存在: ${ARCHIVE_PATH}"
  fi

  if [[ -n "$MODEL_SPEC" ]]; then
    expand_model_spec "$MODEL_SPEC"
    if [[ ${#SELECTED_KEYS[@]} -eq 0 ]]; then
      if [[ "$MAC_SUBJECT_NOTED" -eq 1 ]]; then
        exit 0
      fi
      die "未解析到任何待安装模型。"
    fi
  elif [[ -n "$CUSTOM_DEST" ]]; then
    expand_model_spec "denoise"
  elif [[ -n "$ARCHIVE_PATH" ]]; then
    if [[ -d "$ARCHIVE_PATH" ]]; then
      detect_keys_for_archive_dir "$ARCHIVE_PATH"
    elif [[ -f "$ARCHIVE_PATH" && ! -L "$ARCHIVE_PATH" ]]; then
      detect_key_for_archive_file "$ARCHIVE_PATH"
    else
      die "离线路径不是常规文件或目录: ${ARCHIVE_PATH}"
    fi
  elif [[ -n "$CUSTOM_URL" ]]; then
    detect_key_for_custom_url "$CUSTOM_URL"
  else
    expand_model_spec "all"
  fi

  if [[ -n "$CUSTOM_DEST" ]]; then
    if [[ ${#SELECTED_KEYS[@]} -ne 1 ]] || ! is_denoise_key "${SELECTED_KEYS[0]}"; then
      die "--dest（对应环境变量 RAWLAB_AI_MODEL_OVERRIDE）仅支持 AI 降噪模型（--model denoise）；选择主体与选择物体必须安装到标准应用数据目录。"
    fi
  fi

  if [[ -n "$STORAGE_ROOT" && ${#SELECTED_KEYS[@]} -gt 1 ]]; then
    die "--storage-root 仅适用于单模型；同时安装多个模型时请使用 --ai-root。"
  fi

  if [[ -n "$CUSTOM_URL" && ${#SELECTED_KEYS[@]} -gt 1 ]]; then
    die "--url 一次只能对应单个模型，请通过 --model 指定其中一个模型。"
  fi

  if [[ -n "$ARCHIVE_PATH" && -f "$ARCHIVE_PATH" && ${#SELECTED_KEYS[@]} -gt 1 ]]; then
    die "传入单个压缩包文件时只能对应一个模型；如需一次安装多个包，请将 --archive 指向包含多个 .tar.gz 的目录。"
  fi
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

  if [[ -n "$(find "$dir" -type l -print -quit 2>/dev/null)" ]]; then
    warn "检测到符号链接，目录不符合校验要求: ${dir}"
    return 1
  fi
  if [[ -n "$(find "$dir" \( -name '.DS_Store' -o -name '._*' -o -name 'Thumbs.db' -o -name 'desktop.ini' \) -print -quit 2>/dev/null)" ]]; then
    warn "检测到多余系统文件（如 .DS_Store 或 ._*），RawLab 会拒绝加载: ${dir}"
    return 1
  fi

  if [[ "$CATALOG_ENTRY_COUNT" -gt 0 ]]; then
    local entry kind bytes expected_sha rel full actual_bytes actual_sha
    for entry in ${CATALOG_ENTRIES[@]+"${CATALOG_ENTRIES[@]}"}; do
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
      warn "目录包含未登记或缺失条目（实际 ${actual_count}，期望 ${CATALOG_ENTRY_COUNT}）: ${dir}"
      return 1
    fi
  fi
  return 0
}

verify_archive() {
  local archive="$1"
  [[ -f "$archive" && ! -L "$archive" ]] || die "压缩包不存在或不是常规文件: ${archive}"
  local actual_bytes actual_sha
  actual_bytes="$(file_size_bytes "$archive")"
  if [[ "$actual_bytes" != "$ARCHIVE_BYTES" ]]; then
    warn "压缩包大小不匹配: 实际 ${actual_bytes} B，期望 ${ARCHIVE_BYTES} B"
    return 1
  fi
  log "正在校验压缩包 SHA-256..."
  actual_sha="$(sha256_file "$archive")"
  if [[ "$actual_sha" != "$ARCHIVE_SHA256" ]]; then
    warn "压缩包 SHA-256 不匹配: 实际 ${actual_sha}，期望 ${ARCHIVE_SHA256}"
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
    log "尝试下载: ${url}"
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

extract_archive() {
  local archive="$1"
  local staging_dir="$2"
  if [[ "$(uname -s)" == "Darwin" ]]; then
    COPYFILE_DISABLE=1 /usr/bin/tar -xzf "$archive" \
      -C "$staging_dir" \
      --no-same-permissions \
      --no-same-owner \
      --no-xattrs \
      --no-acls \
      --no-fflags \
      --no-mac-metadata
  else
    tar -xzf "$archive" \
      -C "$staging_dir" \
      --no-same-permissions \
      --no-same-owner
  fi
}

install_one_model() {
  local key="$1"
  load_descriptor "$key"

  local target_dir parent_dir is_custom_dest=0
  if [[ -n "$CUSTOM_DEST" ]]; then
    target_dir="$CUSTOM_DEST"
    parent_dir="$(dirname "$target_dir")"
    is_custom_dest=1
  elif [[ -n "$STORAGE_ROOT" ]]; then
    parent_dir="$STORAGE_ROOT"
    target_dir="$parent_dir/$MANIFEST_SHA256"
  else
    parent_dir="$AI_ROOT/$MODEL_SUBDIR"
    target_dir="$parent_dir/$MANIFEST_SHA256"
  fi

  local resolved_archive=""
  if [[ -n "$ARCHIVE_PATH" ]]; then
    if [[ -d "$ARCHIVE_PATH" ]]; then
      resolved_archive="${ARCHIVE_PATH%/}/$ARCHIVE_NAME"
      [[ -f "$resolved_archive" && ! -L "$resolved_archive" ]] || die "在目录 ${ARCHIVE_PATH} 中找不到 ${ARCHIVE_NAME}（模型 ${key}）。"
    else
      resolved_archive="$ARCHIVE_PATH"
    fi
  fi

  if [[ "$DRY_RUN" -eq 1 ]]; then
    build_candidate_urls
    log "=== ${MODEL_LABEL} (${key}) ==="
    log "目标平台: ${TARGET_OS}"
    log "压缩包: ${ARCHIVE_NAME} (${ARCHIVE_BYTES} bytes)"
    log "Archive SHA-256: ${ARCHIVE_SHA256}"
    log "Manifest SHA-256: ${MANIFEST_SHA256}"
    log "目标目录: ${target_dir}"
    if [[ -n "$resolved_archive" ]]; then
      log "来源: 本地离线包 ${resolved_archive}"
    else
      log "候选下载源:"
      local u
      for u in "${CANDIDATE_URLS[@]}"; do
        printf '  - %s\n' "$u"
      done
    fi
    return 0
  fi

  if [[ "$CHECK_ONLY" -eq 1 ]]; then
    if verify_installed_dir "$target_dir" 0; then
      log "[${key}] 已安装且校验通过: ${target_dir}"
      return 0
    else
      log "[${key}] 未安装或校验未通过: ${target_dir}"
      return 1
    fi
  fi

  if [[ "$FORCE" -eq 0 ]] && verify_installed_dir "$target_dir" 0; then
    log "[${key}] ${MODEL_LABEL} 已安装且完整: ${target_dir}"
    log "无需重复下载（如需强制重装请加 --force）。"
    return 0
  fi

  log "开始安装 [${key}] ${MODEL_LABEL}..."
  mkdir -p "$parent_dir"
  local token="$$-$(date +%s)-$RANDOM"
  local part_file="$parent_dir/.download-${token}.part"
  local staging_dir="$parent_dir/.staging-${token}"
  local backup_dir=""
  CLEANUP_PART_FILE="$part_file"
  CLEANUP_STAGING_DIR="$staging_dir"

  local archive_to_extract=""
  if [[ -n "$resolved_archive" ]]; then
    log "使用本地离线包: ${resolved_archive}"
    verify_archive "$resolved_archive" || die "本地离线包校验失败，请确认文件完整且与当前版本匹配（应为 ${ARCHIVE_NAME}）。"
    archive_to_extract="$resolved_archive"
  else
    download_archive "$part_file"
    archive_to_extract="$part_file"
  fi

  log "正在解压到临时目录..."
  mkdir -p "$staging_dir"
  chmod 700 "$staging_dir"
  extract_archive "$archive_to_extract" "$staging_dir"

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
    die "提交安装目录失败: ${target_dir}"
  fi
  if [[ -n "$backup_dir" && -e "$backup_dir" ]]; then
    rm -rf "$backup_dir"
  fi

  rm -f "$part_file" 2>/dev/null || true
  CLEANUP_PART_FILE=""
  CLEANUP_STAGING_DIR=""

  log "[${key}] 安装完成: ${target_dir}"
  if [[ "$is_custom_dest" -eq 1 ]]; then
    printf '\n'
    log "你使用了自定义目录（方法 2，仅限 AI 降噪），请通过环境变量 RAWLAB_AI_MODEL_OVERRIDE 启动 RawLab："
    if [[ "$TARGET_OS" == "macos-arm64" ]]; then
      printf '  RAWLAB_AI_MODEL_OVERRIDE="%s" open -a "RawLab Mac"\n' "$target_dir"
    else
      printf '  RAWLAB_AI_MODEL_OVERRIDE="%s" ./RawLab-Linux-*-x86_64.AppImage\n' "$target_dir"
    fi
  fi
  return 0
}

main() {
  detect_target_os
  resolve_default_ai_root
  discover_catalog
  resolve_selection

  trap cleanup_temp EXIT INT TERM

  local any_missing=0
  local key
  for key in "${SELECTED_KEYS[@]}"; do
    if [[ "$CHECK_ONLY" -eq 1 ]]; then
      if ! install_one_model "$key"; then
        any_missing=1
      fi
    else
      install_one_model "$key"
    fi
  done

  if [[ "$CHECK_ONLY" -eq 1 ]]; then
    exit "$any_missing"
  fi

  if [[ "$DRY_RUN" -eq 0 && -z "$CUSTOM_DEST" ]]; then
    log "全部所选模型已就绪。请重启 RawLab 生效。"
    if [[ "$TARGET_OS" == "macos-arm64" ]]; then
      log "提示：请勿用 Finder 打开模型目录（尤其是 .mlmodelc 子目录），以免生成 .DS_Store 导致校验失败。"
    fi
  fi
}

main "$@"

#!/usr/bin/env bash
# 下载并核对 Linux 版 AI 运行库：ONNX Runtime 主库，加在 Vulkan 上运行的 WebGPU 插件。
# 用法：fetch-ai-runtime.sh <目录>。核心用 -DONNXRUNTIME_ROOT=<目录> 编译，打包时设 RAWLAB_ONNXRUNTIME_ROOT=<目录>。
set -euo pipefail

# 不要直接升级：官方包从 ONNX Runtime 1.29、插件 0.3 起会默认向微软上报使用统计，make_appdir.py 会拒绝打包。
ORT_VERSION=1.28.3
ORT_SHA256=db14e4863bd37893fc59729d986ab2a0d043d10b7d44da1913c4982b7e3d009c
WEBGPU_VERSION=0.2.1
WEBGPU_SHA256=3ba8e49e09bac60501e71e66a5d8376f5e5fa71b94d71fe90330c4487eb0bd82
WEBGPU_URL=https://files.pythonhosted.org/packages/f4/c4/f7de789c43f8a25468c0e5d4a69c28cfb3c29c84c2556c1e6e7dd4c4cee4/onnxruntime_ep_webgpu-$WEBGPU_VERSION-py3-none-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl

DEST="${1:?usage: fetch-ai-runtime.sh <dir>}"
[[ "$(uname -m)" == x86_64 ]] || { echo "only x86_64 is supported" >&2; exit 2; }
stamp="$ORT_SHA256 $WEBGPU_SHA256"
[[ "$(cat "$DEST/.complete" 2>/dev/null)" == "$stamp" ]] && exit 0
[[ ! -e "$DEST" ]] || { echo "$DEST exists and is not this runtime; choose another folder" >&2; exit 1; }

mkdir -p "$(dirname "$DEST")"
WORK="$(mktemp -d -p "$(dirname "$DEST")")"
trap 'rm -rf "$WORK"' EXIT
fetch() {
    curl -fL --retry 3 --max-time 600 -o "$WORK/$1" "$2"
    echo "$3  $WORK/$1" | sha256sum --check --quiet
}
fetch ort.tgz "https://github.com/microsoft/onnxruntime/releases/download/v$ORT_VERSION/onnxruntime-linux-x64-$ORT_VERSION.tgz" "$ORT_SHA256"
fetch webgpu.whl "$WEBGPU_URL" "$WEBGPU_SHA256"

mkdir "$WORK/root" "$WORK/webgpu"
tar -xzf "$WORK/ort.tgz" -C "$WORK/root" --strip-components=1
python3 -I -m zipfile -e "$WORK/webgpu.whl" "$WORK/webgpu"
mkdir "$WORK/root/ort-plugins"
mv "$WORK/webgpu/onnxruntime_ep_webgpu/libonnxruntime_providers_webgpu.so" "$WORK/root/ort-plugins/"
notices="$WORK/webgpu/onnxruntime_ep_webgpu-$WEBGPU_VERSION.dist-info/licenses"
mv "$notices/LICENSE" "$WORK/root/WebGPU-LICENSE"
mv "$notices/ThirdPartyNotices.txt" "$WORK/root/WebGPU-ThirdPartyNotices.txt"
echo "$stamp" > "$WORK/root/.complete"
mv -T "$WORK/root" "$DEST"

#!/usr/bin/env bash
# 下载并核对 Linux 版 AI 运行库：ONNX Runtime 主库，加在 Vulkan 上运行的 WebGPU 插件。
# 用法：fetch-ai-runtime.sh <目录>。核心用 -DONNXRUNTIME_ROOT=<目录> 编译，打包时设 RAWLAB_ONNXRUNTIME_ROOT=<目录>。
set -euo pipefail

ORT_VERSION=1.32.0
ORT_SHA256=bb169b7e374731730d2ae406fb39de7be4b315f413a9132efe896261c31bb503
WEBGPU_VERSION=0.6.0
WEBGPU_SHA256=791d991f2779ae23cdd273d4689413e798080cfa4b736012ec53da8cd14a7c79
WEBGPU_URL=https://files.pythonhosted.org/packages/98/57/656e7b4071d754674fc9f749bcd9dc0229efc685b084ca71932a34d7cad4/onnxruntime_ep_webgpu-$WEBGPU_VERSION-py3-none-manylinux_2_28_x86_64.whl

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
mv "$WORK/root" "$DEST"

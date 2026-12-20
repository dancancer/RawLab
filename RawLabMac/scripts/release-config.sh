#!/bin/bash
if [ "${RAWLAB_RELEASE:-0}" = 1 ]; then
    _rawlab_version="$("${PYTHON_EXECUTABLE:-python3}" "$ROOT/scripts/version/generate.py" --print version)"
    _rawlab_build="$("${PYTHON_EXECUTABLE:-python3}" "$ROOT/scripts/version/generate.py" --print build)"
    export RAWLAB_RELEASE_VERSION="${RAWLAB_RELEASE_VERSION:-$_rawlab_version}"
    export RAWLAB_RELEASE_BUILD="${RAWLAB_RELEASE_BUILD:-$_rawlab_build}"
    unset _rawlab_version _rawlab_build
    : "${RAWLAB_CODESIGN_IDENTITY:?Set RAWLAB_CODESIGN_IDENTITY to the fixed signing certificate}"
    : "${RAWLAB_SPARKLE_PUBLIC_KEY:?Set RAWLAB_SPARKLE_PUBLIC_KEY to the persistent EdDSA public key}"
    if [ "$ARCH" = arm64 ]; then
        : "${RAWLAB_ONNXRUNTIME_ROOT:?Apple Silicon release builds require ONNX Runtime 1.23.2}"
        if [ "${RAWLAB_DUALDN:-1}" != 1 ]; then echo 'Apple Silicon release builds require GPU AI denoise.' >&2; exit 2; fi
        export RAWLAB_DUALDN=1
    else
        if [ "${RAWLAB_DUALDN:-0}" != 0 ]; then echo 'Intel release builds do not include AI denoise.' >&2; exit 2; fi
        export RAWLAB_DUALDN=0
    fi
    "${PYTHON_EXECUTABLE:-python3}" "$ROOT/scripts/release/macos_config.py" validate "$ARCH"
fi

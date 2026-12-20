#pragma once

#include "sony2fuji/ffi/sony2fuji_c.h"

#include <cstddef>
#include <istream>
#include <string>

namespace sony2fuji {

struct FileDetection {
    sony2fuji_status status = SONY2FUJI_STATUS_OK;
    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
};

bool hasDngVersionTag(const std::string& path) noexcept;

FileDetection detectFileKind(
    const char* path,
    const char* hintName = nullptr,
    const char* hintMime = nullptr
) noexcept;

FileDetection detectStreamKind(
    std::istream& input,
    size_t totalSize,
    const char* hintName = nullptr,
    const char* hintMime = nullptr
) noexcept;

FileDetection detectBytesKind(
    const void* data,
    size_t sizeBytes,
    const char* hintName = nullptr,
    const char* hintMime = nullptr
) noexcept;

}

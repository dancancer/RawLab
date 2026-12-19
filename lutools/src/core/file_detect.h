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

// Returns true when `path` is a classic TIFF or BigTIFF whose IFD0 contains DNGVersion (0xC612).
bool hasDngVersionTag(const std::string& path) noexcept;

// Classifies a file on disk by content first, using optional `hintName` (defaults to path basename)
// and `hintMime` to resolve TIFF-container RAW vs raster TIFF and extension/MIME fallback.
FileDetection detectFileKind(
    const char* path,
    const char* hintName = nullptr,
    const char* hintMime = nullptr
) noexcept;

// Classifies a seekable byte stream (e.g., an already-opened file or POSIX fd wrapper) by content.
FileDetection detectStreamKind(
    std::istream& input,
    size_t totalSize,
    const char* hintName = nullptr,
    const char* hintMime = nullptr
) noexcept;

// Classifies an in-memory buffer or streaming prefix by content. For TIFF buffers whose IFD0 lies
// beyond `sizeBytes`, returns kind=UNKNOWN, container=TIFF unless CR2 or RAW hint already identifies RAW.
FileDetection detectBytesKind(
    const void* data,
    size_t sizeBytes,
    const char* hintName = nullptr,
    const char* hintMime = nullptr
) noexcept;

} // namespace sony2fuji

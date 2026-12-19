#pragma once

#include <cstddef>
#include <filesystem>

namespace sony2fuji {

// Returns 0 without an MPF index (or when all auxiliary streams after primary EOI were stripped),
// -1 for an invalid or unsupported index, or the number of indexed JPEGs for an SDR primary and its previews.
int inspectSdrJpegMpf(const std::filesystem::path& path);
int inspectSdrJpegMpf(const void* data, size_t size);

// Returns true when [data, data + size) is a complete primary JPEG (SOI..SOS..EOI) with no
// secondary JPEG stream after primary EOI (ignoring trailing zero padding and non-JPEG trailers).
bool isCompleteSingleStreamJpeg(const void* data, size_t size);

// Returns true when a primary JPEG file reaches EOI and is followed by a secondary JPEG stream
// (or non-empty multi-image MPF tail).
bool jpegHasSecondaryStream(const std::filesystem::path& path);
bool jpegHasSecondaryStream(const void* data, size_t size);

} // namespace sony2fuji

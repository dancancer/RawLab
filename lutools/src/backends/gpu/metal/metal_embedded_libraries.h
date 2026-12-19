#pragma once

#include <cstddef>
#include <cstdint>

namespace sony2fuji {

// Returns embedded precompiled `.metallib` bytes for the named library (`photo_core`,
// `photo_spatial`, `photo_effects`, `photo_dcp`, `photo_film_optics`, `denoise`,
// `sharpen`, `lut`, `stats`) when built with MetalToolchain; otherwise returns nullptr / 0
// so callers fall back cleanly to `newLibraryWithSource:` + persistent `MTLBinaryArchive`.
const uint8_t* embeddedMetalLibraryData(const char* name, size_t& outSize) noexcept;
bool hasEmbeddedMetalLibraries() noexcept;

} // namespace sony2fuji

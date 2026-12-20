#pragma once

#include <cstddef>
#include <cstdint>

namespace sony2fuji {

const uint8_t* embeddedMetalLibraryData(const char* name, size_t& outSize) noexcept;
bool hasEmbeddedMetalLibraries() noexcept;

}

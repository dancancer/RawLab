#pragma once

#include <cstddef>
#include <filesystem>

namespace sony2fuji {

int inspectSdrJpegMpf(const std::filesystem::path& path);
int inspectSdrJpegMpf(const void* data, size_t size);

bool isCompleteSingleStreamJpeg(const void* data, size_t size);

bool jpegHasSecondaryStream(const std::filesystem::path& path);
bool jpegHasSecondaryStream(const void* data, size_t size);

}

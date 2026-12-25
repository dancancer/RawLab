#pragma once

#include <cstddef>
#include <filesystem>

namespace sony2fuji {

// 默认拒绝带增益图的文件（返回 -1）。传入 gainMap 时只放过这一项并报告是否带增益图；索引和范围照常校验。
int inspectSdrJpegMpf(const std::filesystem::path& path, bool* gainMap = nullptr);
int inspectSdrJpegMpf(const void* data, size_t size);

bool isCompleteSingleStreamJpeg(const void* data, size_t size);

bool jpegHasSecondaryStream(const std::filesystem::path& path);
bool jpegHasSecondaryStream(const void* data, size_t size);

}

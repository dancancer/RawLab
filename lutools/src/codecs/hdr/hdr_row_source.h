#pragma once

#include "sony2fuji/common.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace sony2fuji {

struct HDRRowSource {
    uint32_t width = 0, height = 0;
    std::function<void(bool hdr, uint32_t row, uint32_t count, RGB* output)> read;
    std::function<void()> finish;
};

struct HDRStreamResult {
    uint32_t width = 0, height = 0;
    uint32_t outputNativeWidth = 0, outputNativeHeight = 0;
    float sourceHeadroom = 1, editedHeadroom = 0;
    std::vector<uint8_t> jpeg;
};

namespace hdr {
namespace storage { class Directory; }

struct HDRStreamFiles {
    std::shared_ptr<storage::Directory> directory;
    HDRStreamResult result;
    std::filesystem::path hdr, sdr;
    float rgbHeadroom = 1.001f;
};

}
}

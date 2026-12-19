#pragma once

#include "core/hdr_jpeg.h"
#include "core/hdr_rendering.h"
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace sony2fuji {

struct HDRRowSource {
    uint32_t width = 0, height = 0;
    // 完整已定向画布，按 HDR、SDR 顺序读取，每个呈现从第 0 行开始。
    std::function<void(bool hdr, uint32_t row, uint32_t count, RGB* output)> read;
    // 完成两份呈现后释放解码器并确认原片仍为冻结的来源；失败可抛异常。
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

// 完整渲染结果保存在任务私有文件中；析构后删除，消费者只按行或块读取。
struct HDRStreamFiles {
    std::shared_ptr<storage::Directory> directory;
    HDRStreamResult result;
    std::filesystem::path hdr, sdr;
    float rgbHeadroom = 1.001f;
};

#include <functional>

HDRStreamFiles renderStreamFiles(const HDRRowSource& source, const HDRRenderOptions& options,
    bool includeHDR, const std::filesystem::path& temporaryRoot);
uint64_t streamScratchBytes(uint32_t width, uint32_t height, const HDRRenderOptions& options, bool hdr);
HDRStreamResult encodeStream(const HDRRowSource& source, const HDRRenderOptions& options,
    bool hdr, uint32_t quality, uint32_t baseColor, const std::filesystem::path& temporaryRoot,
    const std::function<JPEGTransformBase(uint32_t width, uint32_t height)>& makeTransformBase = {});

// Row-streaming HDR JPEG decoder (ISO 21496-1, XMP, ISO+XMP, Apple gain maps).
// Releases compressed bytes and decoder state in finish() before downstream encoding.
HDRRowSource openJPEGRows(std::shared_ptr<std::vector<uint8_t>> bytes,
    uint32_t orientation, uint32_t protocol,
    float headroom, const AppleGainMapMetadata& apple,
    uint32_t declaredColor,
    std::function<void()> onFinish = {});
}
}

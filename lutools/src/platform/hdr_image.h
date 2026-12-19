#pragma once

#include "core/hdr_rendering.h"
#include "core/hdr_stream.h"
#include "core/pinned_source_file.h"
#include "core/pixel_buffer.h"
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "core/hdr_jpeg.h"

namespace sony2fuji::hdr {

inline std::string formatMemoryUnit(uint64_t bytes, bool useGiB, int roundMode) {
    constexpr uint64_t kMiB = 1024ull * 1024ull;
    constexpr uint64_t kGiB = 1024ull * kMiB;
    if (useGiB) {
        const uint64_t whole = bytes / kGiB;
        const uint64_t rem = bytes % kGiB;
        uint64_t remTenths = 0;
        if (roundMode > 0) remTenths = (rem * 10u + kGiB - 1u) / kGiB;
        else if (roundMode == 0) remTenths = (rem * 10u + kGiB / 2u) / kGiB;
        else remTenths = (rem * 10u) / kGiB;
        const uint64_t carry = remTenths / 10u;
        const uint64_t frac = remTenths % 10u;
        return std::to_string(whole + carry) + "." + std::to_string(frac) + " GiB";
    }
    const uint64_t whole = bytes / kMiB;
    const uint64_t rem = bytes % kMiB;
    uint64_t carry = 0;
    if (roundMode > 0) carry = rem != 0 ? 1u : 0u;
    else if (roundMode == 0) carry = (rem + kMiB / 2u) / kMiB;
    return std::to_string(whole + carry) + " MiB";
}

inline std::pair<std::string, std::string> formatMemoryPair(uint64_t neededBytes, uint64_t availableBytes) {
    constexpr uint64_t kGiB = 1024ull * 1024ull * 1024ull;
    std::string needed = formatMemoryUnit(neededBytes, neededBytes >= kGiB, 0);
    std::string available = formatMemoryUnit(availableBytes, availableBytes >= kGiB, 0);
    if (neededBytes > availableBytes &&
        (needed == available || (needed == "1.0 GiB" && available == "1024 MiB"))) {
        needed = formatMemoryUnit(neededBytes, false, 1);
        available = formatMemoryUnit(availableBytes, false, -1);
    }
    return {std::move(needed), std::move(available)};
}

class Error : public std::runtime_error {
public:
    RenderStatus status;
    uint32_t reason, field;
    uint64_t neededBytes = 0;
    uint64_t availableBytes = 0;
    bool hasMemoryBudget = false;
    Error(RenderStatus status, uint32_t reason, uint32_t field, const char* message)
        : std::runtime_error(message), status(status), reason(reason), field(field) {}
    Error(RenderStatus status, uint32_t reason, uint32_t field, const std::string& message,
          uint64_t needed, uint64_t available)
        : std::runtime_error(message), status(status), reason(reason), field(field),
          neededBytes(needed), availableBytes(available), hasMemoryBudget(true) {}
};

[[noreturn]] inline void throwOutOfMemory(const char* task, uint64_t neededBytes, uint64_t availableBytes) {
    const auto [needed, available] = formatMemoryPair(neededBytes, availableBytes);
    const std::string message = std::string(task) + " needs " + needed + " but only " + available +
        " is available; try SDR export or a smaller size";
    throw Error(RenderStatus::OutOfMemory, kHdrReasonOutOfMemory, kHdrFieldPath,
        message, neededBytes, availableBytes);
}

struct DecodedImage {
    HDRImagePair pixels;
    HDRSourceInfo info{};
};

// 分阶段估算新增临时内存，当前工作图已计入进程占用；预算不足须在分配前返回。
void admitMemory(uint64_t additionalBytes);
// 流式导出按已释放解码器后的 codec 峰值估算，并保留进程/系统余量。
void admitStreamingMemory(uint64_t additionalBytes);

HDRSourceInfo probeFile(const char* path);
DecodedImage decodeFile(const char* path, const HDRDecodeOptions& options);
DecodedImage decodeFileROI(const char* path, const RoiSubRect& rect);
void exportJPEG(const HDRImagePair& image, const HDRExportConfig& config, const char* path);
void exportJPEGPlanes(uint32_t width, uint32_t height, const JPEGPlaneProducer& produce,
    const HDRExportConfig& config, const char* path);
bool heifExportAvailable();
void exportHEIF(const HDRImagePair& image, const HDRExportConfig& config, const char* path);
void exportHEIFPlanes(uint32_t width, uint32_t height, const JPEGPlaneProducer& produce,
    const HDRExportConfig& config, const char* path);
void exportSDR(const HDRImagePair& image, const HDRSdrExportConfig& config, const char* path);
void exportSDRPlane(ImageData sdr, const HDRSdrExportConfig& config, const char* path);
// 流式导出在 validate 冻结一次源（单次整文件摘要），publish 阶段复用同一快照/摘要，
// 不再按路径重开重算。Apple 实现以 impl 持有源快照；digest 为冻结时实际计算的摘要，
// 供调用方在 config.source_sha256 全零（内部自采）时取用；可移植实现忽略快照。
struct StreamSourcePin {
    void* impl = nullptr;
    uint8_t digest[32]{};
    StreamSourcePin() = default;
    StreamSourcePin(const StreamSourcePin&) = delete;
    StreamSourcePin& operator=(const StreamSourcePin&) = delete;
    ~StreamSourcePin();
};
void validateStreamSource(const HDRExportConfig& config, uint32_t width, uint32_t height,
    const char* path, StreamSourcePin& pin);
JPEGTransformBase makeStreamBaseTransform(const HDRExportConfig& config, uint32_t width, uint32_t height,
    const char* path, const StreamSourcePin& pin);
void publishStreamJPEG(std::vector<uint8_t> data, uint32_t width, uint32_t height,
    const HDRExportConfig& config, bool hdr, const char* path, const StreamSourcePin& pin,
    bool baseMetadataApplied = false);
HDRRowSource openRasterRows(const char* path, const uint8_t expectedSHA[32], StreamSourcePin& pin, uint64_t& decodeRevision);

#if defined(__APPLE__)
inline constexpr uint64_t appleProRAWRevision = 1;
HDRSourceInfo probeAppleProRAW(const char* path);
HDRSourceInfo probeFileOrAppleProRAW(const char* path);
HDRRowSource openAppleProRAWRows(const char* path, const uint8_t expectedSHA[32], StreamSourcePin& pin, uint64_t& decodeRevision);
void freezeStreamSourceFile(const char* path, StreamSourcePin& pin);
void verifyStreamSource(const StreamSourcePin& pin);
void publishTiledHEIF(const HDRStreamFiles& image, const HDRExportConfig& config,
    const char* path, const StreamSourcePin& pin);
#endif

// 平台适配器对元数据源执行整文件摘要的累计次数（由 core/pinned_source_file 统一维护）。
using sony2fuji::sourceHashPassCount;
using sony2fuji::resetSourceHashPassCount;

// 测试注入缝：非空时，元数据源首块数据读取完成后恰好触发一次并置空，
// 用于模拟「读后、快照夹逼前」路径被原子替换（B1 红锚）。生产恒为空。
using sony2fuji::sourceReadTestHook;

// 测试注入缝：非空时，覆盖 admitMemory / admitStreamingMemory 观察到的可用主机内存（字节），
// 用于在单元测试中稳定触发内存准入拒绝与流式回退，不改动生产准入规则。生产恒为空。
inline uint64_t (*availableMemoryTestOverride)() = nullptr;

} // namespace sony2fuji::hdr

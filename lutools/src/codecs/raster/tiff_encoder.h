#pragma once

#include "base/atomic_output_transaction.h"
#include "codecs/raster/icc_profiles.h"
#include "codecs/raster/tiff_metadata.h"
#include "sony2fuji/common.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace sony2fuji {

enum class TiffCompression : uint32_t {
    Deflate = 0,
    Lzw = 1
};

inline constexpr bool validTiffCompression(TiffCompression comp) noexcept {
    return comp == TiffCompression::Deflate || comp == TiffCompression::Lzw;
}

inline const char* tiffCompressionName(TiffCompression comp) noexcept {
    return comp == TiffCompression::Lzw ? "lzw" : "deflate";
}

inline sony2fuji_tiff_compression tiffCompressionToNative(TiffCompression comp) noexcept {
    return comp == TiffCompression::Lzw ? SONY2FUJI_TIFF_COMPRESSION_LZW
                                        : SONY2FUJI_TIFF_COMPRESSION_DEFLATE;
}

enum class TiffWriteStatus {
    Ok = 0,
    InvalidArgument,
    Unsupported,
    IoError,
    OutOfMemory,
    Cancelled,
    PreCommitRejected
};

struct TiffWriteOptions {
    TiffCompression compression = TiffCompression::Deflate;
    ExportColorSpace colorSpace = ExportColorSpace::sRGB;
    std::filesystem::path metadataSourcePath;
    std::optional<TiffCaptureMetadata> metadata;
    bool includeLocation = false;
    bool includeSerialNumbers = false;
    AtomicOutputOptions atomicOptions{};
    std::function<bool()> cancelRequested;
    std::optional<uint64_t> androidAvailableMemoryBytesOverride;
    uint64_t classicTiffLimitBytesOverride = 0;
};

inline constexpr uint32_t kTiffMaxRowsPerStrip = 32u;
inline constexpr uint64_t kClassicTiffHardLimitBytes = 0x100000000ULL;

uint64_t classicTiffPreflightEstimateBytes(
    uint32_t width,
    uint32_t height,
    size_t iccBytes = 4096u,
    size_t xmpBytes = 0u) noexcept;

bool exceedsClassicTiffLimit(
    uint32_t width,
    uint32_t height,
    size_t iccBytes = 4096u,
    size_t xmpBytes = 0u,
    uint64_t limitOverride = 0u) noexcept;

uint64_t estimateTiffWriteWorkingSetBytes(
    uint32_t width,
    uint32_t height,
    size_t iccBytes,
    size_t xmpBytes) noexcept;

std::optional<uint64_t> queryProcessAvailableMemoryBytes();

TiffWriteStatus writeTiff16(
    const std::filesystem::path& outputPath,
    uint32_t width,
    uint32_t height,
    const float* rgbFloatInterleaved,
    const TiffWriteOptions& options = {},
    std::string* outError = nullptr);

TiffWriteStatus writeTiff16FromImageData(
    const std::filesystem::path& outputPath,
    const ImageData& image,
    const TiffWriteOptions& options = {},
    std::string* outError = nullptr);

TiffWriteStatus writeTiff16Uint16(
    const std::filesystem::path& outputPath,
    uint32_t width,
    uint32_t height,
    const uint16_t* rgb16Interleaved,
    const TiffWriteOptions& options = {},
    std::string* outError = nullptr);

}

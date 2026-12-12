#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace sony2fuji::ai {
inline constexpr const char* dualdnSourceRevision = "7ec5f6a21c04321beb0d3297d6e9ac5f50635555";
inline constexpr const char* dualdnWeightsSHA256 = "9bd36c18afd6148d3b5d50c215d77cc17a745851ed2735f1b655013e71c38e1d";
inline constexpr const char* dualdnLicenseSHA256 = "566b84c659cfed1d2e6ca015e86c0db07e68b70a607161885fcccbad8ae27a5f";
inline constexpr const char* restormerSourceRevision = "b19fa6e7104cb946ac8c5d6368117962ed0e751b";
inline constexpr const char* restormerWeightsSHA256 = "4cae18bed8a291b9a5deeeab48756bbe6f61fcf7f31a4cca0969b24608601387";
inline constexpr const char* restormerLicenseSHA256 = "50fdf21f3caa7c42c51e0145d6cdb70a4f0d456955797d1f94de14c640a2c702";
inline constexpr const char* anselSourceRevision = "c2b4034f8df17a1af171fa5dee5ef9d17a3afccf";
inline constexpr const char* anselWeightsSHA256 = "a12925b6cf3d7f31fafcbd05d13fd99a13e64ce8bd09cf18d7abc7e3eda03ad1";
inline constexpr const char* anselLicenseSHA256 = "8ceb4b9ee5adedde47b31e975c1d90c73ad27b6b165a1dcd80c7c545eb65b903";
inline constexpr const char* nafnetWeightsSHA256 = "89c70e808d1783b6c07911306e106aaf0d4f7f3da8c61078b99ff7f8929a26f4";
inline constexpr const char* nafnetLicenseSHA256 = "47e516d920e1fdd93cbb2a6a3992bfe4c7313b95a0b9f033bf6a39f1e170e9b4";

enum class PackageProtocol : uint8_t { DualDnV1 = 1, UnifiedV2 = 2 };

struct ModelPackage {
    PackageProtocol protocol = PackageProtocol::DualDnV1;
    std::string modelID, digest;
    int tileSize = 0; // Legacy v1 (=640) or v2 rawTileSize (=320)
    int rawTileSize = 0, rawHalo = 128;
    int blindRGBTileSize = 0, blindRGBHalo = 64;
    int anselTileSize = 0, anselHalo = 0, anselBayerBin = 4, anselXTransBin = 6;
    int anselCoarseBayerSize = 0, anselCoarseXTransSize = 0;
    float anselSigmaScale = 1.0f;
    std::array<std::string, 3> paths; // v1: RAW, ISP, RGB; v2: paths[0] = optional raw.onnx
    std::array<std::string, 2> coreMLPaths; // v1: raw, rgb; v2: coreMLPaths[0] = optional raw.mlmodelc
    std::string blindRGBPath, blindRGBCoreMLPath;
    // v2 Ansel paths (per-platform optional: macOS has Core ML, Windows has ONNX, dev source has both)
    std::string anselCoarseBayerPath, anselCoarseXTransPath, anselFinePath;
    std::string anselCoarseBayerCoreMLPath, anselCoarseXTransCoreMLPath, anselFineCoreMLPath;

    bool isV2() const noexcept { return protocol == PackageProtocol::UnifiedV2; }
    bool hasAnsel() const noexcept { return isV2() && (!anselFineCoreMLPath.empty() || !anselFinePath.empty()); }
    bool hasDualDnRaw() const noexcept { return !paths[0].empty() || !coreMLPaths[0].empty(); }
};
std::string sha256File(const std::string& path);
std::string sha256Bytes(const void* data, size_t size);
ModelPackage loadModelPackage(const std::string& directory);
// 进程级校验计数：每次对包内容做全量 SHA-256 验证（缓存未命中）时递增；供测试证明重复加载不重算。
std::uint64_t modelPackageValidationCount();
} // namespace sony2fuji::ai

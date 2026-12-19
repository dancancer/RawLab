#include "pipeline/hdr/hdr_pipeline.h"
#include "sony2fuji/pixel_limits.h"

#include "domain/hdr/hdr_look.h"
#include "base/hdr_progress.h"
#include "base/hdr_resample.h"
#include "base/hdr_srgb_lut.h"
#include "codecs/hdr/hdr_storage.h"
#include "base/parallel_pixels.h"
#include "base/parsed_resource_cache.h"
#include "domain/color/photo_color.h"
#include "domain/color/photo_rendering.h"
#include "base/processing_cancellation.h"
#include "codecs/raw/proraw_source.h"
#include "codecs/raw/raw_processor_roi.h"
#include "codecs/raw/rendered_dng.h"
#include "base/sha256.h"
#include "backends/gpu/common/hdr_gpu.h"
#include "codecs/hdr/hdr_image.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <unordered_map>

namespace sony2fuji::hdr {
namespace {

std::atomic<uint64_t> nextCameraRevision{1};
std::mutex ownersMutex;
std::unordered_map<uint64_t, std::shared_ptr<OwnedPairRecord>> owners;
std::atomic<uint64_t> nextOwnerToken{1};

[[noreturn]] void fail(uint32_t reason, uint32_t field, const char* message,
                       RenderStatus status = RenderStatus::InvalidArgument) {
    throw Error(status, reason, field, message);
}

bool isLowerHex64(const char* hex) {
    return hex && hex[64] == '\0' && std::all_of(hex, hex + 64, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

inline void atomicMaxFloat(std::atomic<float>& target, float value) noexcept {
    float cur = target.load(std::memory_order_relaxed);
    while (value > cur && !target.compare_exchange_weak(cur, value, std::memory_order_relaxed)) {}
}

float decodeSRGB(uint8_t component) {
    const float x = component / 255.0f;
    return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
}

void cameraRawStatus(ErrorCode code) {
    switch (code) {
        case ErrorCode::Success:
            return;
        case ErrorCode::OutOfMemory:
            throw std::bad_alloc();
        case ErrorCode::FileNotFound:
            fail(kHdrReasonInputIo, kHdrFieldPath, "Cannot read camera RAW", RenderStatus::IoError);
        case ErrorCode::InvalidFormat:
            fail(kHdrReasonUnsupportedRaw, kHdrFieldSource, "Unsupported camera RAW for HDR",
                 RenderStatus::Unsupported);
        default:
            fail(kHdrReasonInvalidBuffer, kHdrFieldSource, "Camera RAW development failed",
                 RenderStatus::ProcessingError);
    }
}

float cameraLuminance(const RGB& pixel) {
    return 0.2126f * pixel.r + 0.7152f * pixel.g + 0.0722f * pixel.b;
}

void requireFinalSource(const HDRImagePair& image) {
    if (image.isProxy || image.sourceQuality != HDRQuality::Final || image.renderQuality != HDRQuality::Final) {
        fail(kHdrReasonPreviewSource, kHdrFieldSource, "FINAL requires a full source and render");
    }
}

void ensureExportTargetsSafe(const ExportSourceMetadata& meta, const char* target) {
    ensureDifferentFile(meta.sourcePath, target);
    ensureDifferentFile(meta.lookPath, target);
    ensureDifferentFile(meta.cameraProfilePath, target);
}

void validateMetadataSourceMatch(const ExportSourceMetadata& meta, const char* file, const uint8_t sha[32]) {
    if (!file) {
        return;
    }
    if (!*file) {
        fail(kHdrReasonInvalidArgument, kHdrFieldPath, "Missing HDR file path");
    }
    if (std::memcmp(meta.sourceSha256.data(), sha, 32) != 0) {
        fail(kHdrReasonSourceChanged, kHdrFieldExport,
             "Metadata source identity differs from the decoded image");
    }
}

void exportSDRDNG(const ImageData& plane, bool deriveSdr, uint32_t quality, const char* metadataSourcePath,
                  const uint8_t sourceSha256[32], const char* file) {
    if (quality > 100) {
        fail(kHdrReasonInvalidArgument, kHdrFieldExport, "Invalid SDR quality");
    }
    if (metadataSourcePath) {
        ensureDifferentFile(std::string(metadataSourcePath), file);
        const auto info = probeFile(metadataSourcePath);
        if (std::memcmp(info.sourceSha256, sourceSha256, 32) != 0) {
            fail(kHdrReasonSourceChanged, kHdrFieldExport, "HDR metadata source changed");
        }
    }
    // 既有 DNG writer 消费显示编码 sRGB，并自行转成中性的 16 位整数 LinearRaw。
    // 只烘焙 SDR 呈现，不给成片复制来源相机的 RAW 白平衡/校准标签；按行零拷贝编码免去全图副本。
    std::vector<RGB> row(static_cast<size_t>(plane.width));
    const uint32_t sdrWidth = static_cast<uint32_t>(plane.width);
    const uint32_t sdrHeight = static_cast<uint32_t>(plane.height);
    RenderedDNGRows image{sdrWidth, sdrHeight, [&](uint32_t y) -> const RGB* {
        const RGB* srcRow = plane.pixels.data() + static_cast<size_t>(y) * sdrWidth;
        for (uint32_t x = 0; x < sdrWidth; ++x) {
            const RGB p = deriveSdr ? cameraSdrPixel(srcRow[x]) : srcRow[x];
            row[x] = {
                linearToSrgbUnit(p.r),
                linearToSrgbUnit(p.g),
                linearToSrgbUnit(p.b)
            };
        }
        return row.data();
    }};
    const auto status = saveRenderedDNGRows(image, file);
    if (status == ErrorCode::OutOfMemory) {
        throw std::bad_alloc();
    }
    if (status != ErrorCode::Success) {
        fail(kHdrReasonOutputIo, kHdrFieldExport, "Cannot write SDR DNG", RenderStatus::OutputIoError);
    }
}

std::atomic<uint32_t> gLiveEditedPlanes{0};
std::atomic<uint32_t> gMaxConcurrentEditedPlanes{0};
std::atomic<uint32_t> gHdrEditedPlanesProduced{0};
std::atomic<uint32_t> gSdrEditedPlanesProduced{0};
std::atomic<uint32_t> gStreamedFallbackCount{0};

struct TrackedEditedPlane {
    ImageData image;
    bool active = false;
    TrackedEditedPlane() = default;
    TrackedEditedPlane(ImageData img, bool hdr) : image(std::move(img)), active(true) {
        if (hdr) gHdrEditedPlanesProduced.fetch_add(1, std::memory_order_relaxed);
        else gSdrEditedPlanesProduced.fetch_add(1, std::memory_order_relaxed);
        const uint32_t live = gLiveEditedPlanes.fetch_add(1, std::memory_order_relaxed) + 1;
        uint32_t prev = gMaxConcurrentEditedPlanes.load(std::memory_order_relaxed);
        while (live > prev && !gMaxConcurrentEditedPlanes.compare_exchange_weak(prev, live, std::memory_order_relaxed)) {}
    }
    TrackedEditedPlane(const TrackedEditedPlane&) = delete;
    TrackedEditedPlane& operator=(const TrackedEditedPlane&) = delete;
    TrackedEditedPlane(TrackedEditedPlane&& other) noexcept : image(std::move(other.image)), active(other.active) {
        other.active = false;
    }
    TrackedEditedPlane& operator=(TrackedEditedPlane&& other) noexcept {
        if (this != &other) {
            release();
            image = std::move(other.image);
            active = other.active;
            other.active = false;
        }
        return *this;
    }
    void release() noexcept {
        if (active) {
            active = false;
            image = {};
            gLiveEditedPlanes.fetch_sub(1, std::memory_order_relaxed);
        }
    }
    ~TrackedEditedPlane() { release(); }
};

void requireFinalRenderSource(const HDRImagePair& source, const HDRRenderOptions& options) {
    if (options.intent != HDRQuality::Final) {
        fail(kHdrReasonPreviewSource, kHdrFieldRequest, "Export requires FINAL render intent");
    }
    requireFinalSource(source);
    if (source.hdr.width != int(source.nativeWidth) || source.hdr.height != int(source.nativeHeight)) {
        fail(kHdrReasonPreviewSource, kHdrFieldSource, "FINAL export requires the complete decoded source canvas");
    }
}

uint64_t planeExtraMemory(const std::pair<int, int>& size, const HDRRenderOptions& options) {
    if (!options.hasDetail()) return 0;
    const auto halo = options.detail.halo(size.first, size.second);
    return uint64_t(size.first) * size.second * sizeof(RGB) +
        uint64_t(size.first) * std::min(size.second, hdrDetailBandHeight + 2 * halo) * sizeof(float);
}

std::filesystem::path resolveStreamScratchRoot(const char* targetFile, uint64_t requiredBytes) {
    std::error_code tmpErr;
    const auto tempDir = std::filesystem::temp_directory_path(tmpErr);
    const auto targetParent = targetFile ? std::filesystem::u8path(targetFile).parent_path() : std::filesystem::path{};
#if defined(__ANDROID__)
    const std::array<std::filesystem::path, 2> candidates = {targetParent, tmpErr ? std::filesystem::path{} : tempDir};
#else
    const std::array<std::filesystem::path, 2> candidates = {tmpErr ? std::filesystem::path{} : tempDir, targetParent};
#endif
    std::filesystem::path fallback;
    for (const auto& candidate : candidates) {
        if (candidate.empty()) continue;
        std::error_code dirErr;
        if (!std::filesystem::is_directory(candidate, dirErr) || dirErr) continue;
        if (fallback.empty()) fallback = candidate;
        std::error_code spaceErr;
        const auto info = std::filesystem::space(candidate, spaceErr);
        if (!spaceErr && info.available >= requiredBytes) {
            return candidate;
        }
    }
    return fallback.empty() ? std::filesystem::current_path() : fallback;
}

void streamPairToJPEG(const HDRImagePair& source, const HDRRenderOptions& options,
                      const HDRExportConfig& config, const char* targetFile,
                      float* outEditedHeadroom) {
    if ((config.metadataPolicy & kHdrMetadataPolicyMask) != kHdrMetadataIsoXmp ||
        (config.metadataPolicy & ~(kHdrMetadataPolicyMask | kHdrMetadataPrivacyMask)) != 0 ||
        config.jpegQuality > 100 ||
        (config.baseColor != kHdrColorSrgb && config.baseColor != kHdrColorDisplayP3)) {
        throw std::invalid_argument("HDR JPEG requires ISO and XMP metadata");
    }
    HDRRowSource rows;
    rows.width = uint32_t(source.hdr.width);
    rows.height = uint32_t(source.hdr.height);
    rows.read = [&source](bool isHdr, uint32_t first, uint32_t count, RGB* output) {
        if (!isHdr && source.sdr.pixels.empty() && source.derivedSdr) {
            const auto& hdrPlane = source.hdr;
            if (!output || !count || first > uint32_t(hdrPlane.height) || count > uint32_t(hdrPlane.height) - first) {
                throw std::invalid_argument("Invalid decoded HDR row range");
            }
            deriveCameraSdrPixels(hdrPlane.pixels.data() + size_t(first) * hdrPlane.width,
                                  output, size_t(count) * hdrPlane.width);
            return;
        }
        const auto& plane = isHdr ? source.hdr : source.sdr;
        if (!output || !count || first > uint32_t(plane.height) || count > uint32_t(plane.height) - first) {
            throw std::invalid_argument("Invalid decoded HDR row range");
        }
        std::copy_n(plane.pixels.data() + size_t(first) * plane.width, size_t(count) * plane.width, output);
    };
    rows.finish = [] {};

    StreamSourcePin pin;
    if (config.metadataSourcePath && *config.metadataSourcePath &&
        source.hdr.width == int(source.nativeWidth) && source.hdr.height == int(source.nativeHeight)) {
        validateStreamSource(config, rows.width, rows.height, targetFile, pin);
    }
    const uint64_t scratchBytes = streamScratchBytes(rows.width, rows.height, options, true);
    const auto scratchRoot = resolveStreamScratchRoot(targetFile, scratchBytes);
    reportHdrProgress(50, 1000);
    HDRStreamResult encoded;
    {
        HdrProgressSubrangeScope sub(50, 950);
        auto makeTransform = [&](uint32_t w, uint32_t h) {
            return makeStreamBaseTransform(config, w, h, targetFile, pin);
        };
        encoded = encodeStream(rows, options, /*hdr=*/true,
                               config.jpegQuality ? config.jpegQuality : 95,
                               config.baseColor, scratchRoot, makeTransform);
    }
    reportHdrProgress(950, 1000);
    publishStreamJPEG(std::move(encoded.jpeg), encoded.width, encoded.height, config, /*hdr=*/true,
                      targetFile, pin, /*baseMetadataApplied=*/true);
    if (outEditedHeadroom) {
        *outEditedHeadroom = encoded.editedHeadroom;
    }
    gStreamedFallbackCount.fetch_add(1, std::memory_order_relaxed);
    setLastHdrRenderBackend(HdrGpuBackend::None);
    reportHdrProgress(1000, 1000);
}

} // namespace

void validateHeadroomIdentity(float value, uint32_t kind, uint32_t field) {
    if (!std::isfinite(value) || kind > kHdrHeadroomMeasured || (kind == 0 ? value != 0.0f : value < 1.0f)) {
        fail(kHdrReasonInvalidBuffer, field, "Invalid HDR headroom identity");
    }
}

void validateBufferDescriptor(const BufferViewDescriptor& b, bool isHDR) {
    const uint32_t field = isHDR ? kHdrFieldHdrBuffer : kHdrFieldSdrBuffer;
    validateHeadroomIdentity(b.contentHeadroom, b.headroomKind, field);
    const bool linear = b.isLinearFloat;
    const bool srgb8 = !isHDR && b.isDisplaySrgb8;
    const uint64_t row = uint64_t(b.width) * (linear ? 12 : 3);
    if ((!linear && !srgb8) || !b.data || !b.width || !b.height ||
        uint64_t(b.width) * b.height > kMaxSourcePixels || b.strideBytes < row ||
        (b.height > 1 && b.strideBytes > (std::numeric_limits<uint64_t>::max() - row) / (b.height - 1))) {
        fail(kHdrReasonInvalidBuffer, field, "Invalid HDR pixels, dimensions, format or stride");
    }
    const uint64_t required = uint64_t(b.height - 1) * b.strideBytes + row;
    if (required > b.sizeBytes || b.sizeBytes > std::numeric_limits<size_t>::max() ||
        required > std::numeric_limits<uintptr_t>::max() - reinterpret_cast<uintptr_t>(b.data)) {
        fail(kHdrReasonInvalidBuffer, field, "HDR buffer size overflows or is truncated");
    }
    if (linear) {
        const auto* data = static_cast<const uint8_t*>(b.data);
        std::atomic<bool> nonfinite{false};
        parallelRowRanges(int(b.height), int(b.width), [&](int firstRow, int lastRow) {
            for (int y = firstRow; y < lastRow; ++y) {
                if (nonfinite.load(std::memory_order_relaxed)) return;
                const uint8_t* rowPtr = data + uint64_t(y) * b.strideBytes;
                for (uint32_t x = 0; x < b.width; ++x) {
                    float values[3];
                    std::memcpy(values, rowPtr + x * 12, 12);
                    if (!std::isfinite(values[0]) || !std::isfinite(values[1]) || !std::isfinite(values[2])) {
                        nonfinite.store(true, std::memory_order_relaxed);
                        return;
                    }
                }
            }
        });
        if (nonfinite.load(std::memory_order_relaxed)) {
            fail(kHdrReasonNonfinite, field, "Nonfinite HDR input");
        }
    }
}

ImageData readPixelBuffer(const BufferViewDescriptor& buffer) {
    ImageData result(int(buffer.width), int(buffer.height));
    const auto* bytes = static_cast<const uint8_t*>(buffer.data);
    parallelRowRanges(int(buffer.height), int(buffer.width), [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const uint8_t* rowSrc = bytes + uint64_t(y) * buffer.strideBytes;
            RGB* rowDst = result.pixels.data() + size_t(y) * buffer.width;
            if (buffer.isLinearFloat) {
                std::memcpy(rowDst, rowSrc, size_t(buffer.width) * 12);
            } else {
                for (uint32_t x = 0; x < buffer.width; ++x) {
                    const auto* c = rowSrc + x * 3;
                    rowDst[x] = {decodeSRGB(c[0]), decodeSRGB(c[1]), decodeSRGB(c[2])};
                }
            }
        }
    });
    return result;
}

void validateDecodeSize(uint32_t intent, uint32_t longEdge, bool requirePositivePreviewEdge) {
    const bool preview = intent == kHdrIntentPreview;
    if (intent > 1 || longEdge > 65535 || (preview ? (requirePositivePreviewEdge && !longEdge) : longEdge != 0)) {
        fail(kHdrReasonInvalidArgument, kHdrFieldRequest,
             requirePositivePreviewEdge ? "Invalid camera RAW HDR decode size" : "FINAL decode cannot use a proxy size");
    }
}

void validatePairInputs(const BufferViewDescriptor& hdrBuffer, const BufferViewDescriptor& sdrBuffer,
                        const PairIdentitySpec& identity) {
    validateBufferDescriptor(hdrBuffer, true);
    validateBufferDescriptor(sdrBuffer, false);
    validateHeadroomIdentity(identity.sourceHeadroom, identity.sourceHeadroomKind, kHdrFieldSource);
    if (hdrBuffer.width != sdrBuffer.width || hdrBuffer.height != sdrBuffer.height ||
        identity.orientationApplied != 1 || !identity.nativeWidth || !identity.nativeHeight ||
        uint64_t(identity.nativeWidth) * identity.nativeHeight > kMaxSourcePixels ||
        identity.sourceIntent > 1 || identity.renderIntent > 1 || identity.isProxy > 1) {
        fail(kHdrReasonInvalidBuffer, kHdrFieldSource, "Invalid HDR pair identity or canvases");
    }
}

bool sameBufferSnapshot(const BufferViewDescriptor& a, const BufferViewDescriptor& b) {
    return a.version == b.version && a.structSize == b.structSize && a.data == b.data &&
        a.sizeBytes == b.sizeBytes && a.width == b.width && a.height == b.height &&
        a.strideBytes == b.strideBytes && a.pixelFormat == b.pixelFormat &&
        a.colorEncoding == b.colorEncoding && a.contentHeadroom == b.contentHeadroom &&
        a.headroomKind == b.headroomKind;
}

bool samePairIdentity(const PairIdentitySpec& a, const PairIdentitySpec& b) {
    return a.nativeWidth == b.nativeWidth && a.nativeHeight == b.nativeHeight &&
        a.outputNativeWidth == b.outputNativeWidth && a.outputNativeHeight == b.outputNativeHeight &&
        a.orientationApplied == b.orientationApplied && a.sourceIntent == b.sourceIntent &&
        a.renderIntent == b.renderIntent && a.isProxy == b.isProxy &&
        a.decodeRevision == b.decodeRevision && a.sourceHeadroom == b.sourceHeadroom &&
        a.sourceHeadroomKind == b.sourceHeadroomKind;
}

std::shared_ptr<OwnedPairRecord> acquirePairRecord(const PairSnapshot& snapshot) {
    std::shared_ptr<OwnedPairRecord> owned;
    if (snapshot.ownerToken) {
        std::lock_guard<std::mutex> lock(ownersMutex);
        const auto found = owners.find(snapshot.ownerToken);
        if (found == owners.end()) {
            fail(kHdrReasonInvalidBuffer, kHdrFieldSource, "Released HDR owner");
        }
        owned = found->second;
        const auto& exp = owned->published;
        if (!sameBufferSnapshot(exp.hdr, snapshot.hdr) || !sameBufferSnapshot(exp.sdr, snapshot.sdr) ||
            !samePairIdentity(exp.identity, snapshot.identity) ||
            exp.sourceSha256 != snapshot.sourceSha256) {
            fail(kHdrReasonInvalidBuffer, kHdrFieldSource, "Owned HDR pair was modified");
        }
        // 已发布的不可变 owned pair 在构造与渲染时已完成全像素有限性及规格校验，免去重复 288M float 扫描。
        return owned;
    }
    validatePairInputs(snapshot.hdr, snapshot.sdr, snapshot.identity);
    auto record = std::make_shared<OwnedPairRecord>();
    record->pixels.hdr = readPixelBuffer(snapshot.hdr);
    record->pixels.sdr = readPixelBuffer(snapshot.sdr);
    record->pixels.nativeWidth = snapshot.identity.nativeWidth;
    record->pixels.nativeHeight = snapshot.identity.nativeHeight;
    record->pixels.outputNativeWidth = snapshot.identity.outputNativeWidth;
    record->pixels.outputNativeHeight = snapshot.identity.outputNativeHeight;
    record->pixels.sourceQuality = static_cast<HDRQuality>(snapshot.identity.sourceIntent);
    record->pixels.renderQuality = static_cast<HDRQuality>(snapshot.identity.renderIntent);
    record->pixels.isProxy = snapshot.identity.isProxy != 0;
    record->pixels.decodeRevision = snapshot.identity.decodeRevision;
    record->pixels.sourceHeadroom = snapshot.identity.sourceHeadroom;
    record->sourceHeadroomKind = snapshot.identity.sourceHeadroomKind;
    record->meta.sourceSha256 = snapshot.sourceSha256;
    return record;
}

uint64_t registerPairRecord(std::shared_ptr<OwnedPairRecord> record, const PairSnapshot& published) {
    const uint64_t token = nextOwnerToken.fetch_add(1);
    record->published = published;
    record->published.ownerToken = token;
    std::lock_guard<std::mutex> lock(ownersMutex);
    owners.emplace(token, std::move(record));
    return token;
}

void releasePairRecord(uint64_t ownerToken) {
    std::lock_guard<std::mutex> lock(ownersMutex);
    owners.erase(ownerToken);
}

float measureContentHeadroom(const ImageData& image, float measuredContentHeadroom) {
    if (measuredContentHeadroom >= 1.0f) {
        return measuredContentHeadroom;
    }
    std::atomic<float> peak{1.0f};
    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        float localPeak = 1.0f;
        for (size_t i = first; i < last; ++i) {
            localPeak = std::max(localPeak, cameraLuminance(image.pixels[i]));
        }
        atomicMaxFloat(peak, localPeak);
    });
    return peak.load(std::memory_order_relaxed);
}

std::shared_ptr<const HDRLook> loadLookResource(const char* file, std::string_view expected) {
    if (!file || !*file) {
        fail(kHdrReasonLookResource, kHdrFieldLook, "Missing HDR look path");
    }
    try {
        return HDRLook::load(file, expected);
    } catch (const std::invalid_argument& error) {
        fail(kHdrReasonLookResource, kHdrFieldLook, error.what());
    }
}

std::shared_ptr<const HDRLook> loadLookForRequest(const char* lookPath, float lookStrength,
                                                  const char sha256[65], std::string* outLookPath) {
    if (lookPath) {
        if (!isLowerHex64(sha256)) {
            fail(kHdrReasonLookResource, kHdrFieldLook, "Invalid HDR look fingerprint");
        }
        auto look = loadLookResource(lookPath, {sha256, 64});
        if (outLookPath) {
            *outLookPath = lookPath;
        }
        return look;
    }
    if (lookStrength != 0.0f || !std::all_of(sha256, sha256 + 65, [](char c) { return c == '\0'; })) {
        fail(kHdrReasonLookResource, kHdrFieldLook, "Missing HDR look resource");
    }
    return nullptr;
}

CameraProfileResource loadCameraProfileResource(const char* file, std::string_view expected) {
    if (!file || !*file) {
        fail(kHdrReasonCameraProfile, kHdrFieldCameraDevelopment, "Missing HDR camera profile");
    }
    const auto profilePath = std::filesystem::u8path(file);
    std::error_code error;
    if (!std::filesystem::is_regular_file(profilePath, error)) {
        fail(kHdrReasonCameraProfile, kHdrFieldCameraDevelopment, "HDR camera profile is unavailable");
    }
    std::ifstream stream(profilePath, std::ios::binary | std::ios::ate);
    const auto length = stream.tellg();
    if (length <= 0 || length > std::streamoff(maxDcpSourceBytes)) {
        fail(kHdrReasonCameraProfile, kHdrFieldCameraDevelopment, "Invalid HDR camera profile size");
    }
    admitMemory(static_cast<uint64_t>(length));
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    stream.seekg(0);
    checkProcessingCancellation();
    if (!stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())) ||
        stream.peek() != std::char_traits<char>::eof() || stream.bad()) {
        fail(kHdrReasonCameraProfile, kHdrFieldCameraDevelopment, "HDR camera profile changed during reading");
    }
    auto digest = hash::sha256Bytes(bytes.data(), bytes.size());
    static ParsedResourceCache<CameraProfileResource> cache;
    if (!expected.empty() && expected != digest) {
        cache.evict(file);
        fail(kHdrReasonCameraProfile, kHdrFieldCameraDevelopment, "HDR camera profile fingerprint changed");
    }
    checkProcessingCancellation();
    if (auto cached = cache.find(file, digest)) {
        return *cached;
    }
    auto profile = readHDRCameraProfile(bytes.data(), bytes.size());
    checkProcessingCancellation();
    if (!profile) {
        fail(kHdrReasonCameraProfile, kHdrFieldCameraDevelopment,
             "Unsupported HDR camera calibration", RenderStatus::Unsupported);
    }
    return cache.put(file, digest, {std::move(*profile), digest});
}

CameraRawStamp stampCameraRawFile(const std::filesystem::path& file) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error)) {
        cameraRawStatus(ErrorCode::FileNotFound);
    }
    const auto size = std::filesystem::file_size(file, error);
    if (error || !size) {
        cameraRawStatus(ErrorCode::FileNotFound);
    }
    if (size > 512ull * 1024 * 1024) {
        fail(kHdrReasonUnsupportedRaw, kHdrFieldPath, "Camera RAW exceeds the source file limit",
             RenderStatus::Unsupported);
    }
    const auto modified = std::filesystem::last_write_time(file, error);
    if (error) {
        cameraRawStatus(ErrorCode::FileNotFound);
    }
    return {size, modified};
}

CameraRawProbeResult probeCameraRaw(const char* file, ProcessingVersion version) {
    if (!validProcessingVersion(version)) {
        fail(kHdrReasonInvalidArgument, kHdrFieldRequest, "Invalid camera RAW processing version");
    }
    stampCameraRawFile(std::filesystem::u8path(file));
    RAWProcessor processor(usesLegacySonyCrop(version));
    CameraRawProbeResult result;
    uint64_t sensorPixels = 0;
    cameraRawStatus(processor.inspectCameraHDR(file, result.width, result.height, sensorPixels));
    result.supportsNoiseReduction = processor.supportsNoiseReduction();
    result.supportsCaptureSharpening = processor.supportsCameraHDRCaptureSharpening();
    result.supportsDualDemosaic = processor.supportsDualDemosaicSource();
    return result;
}

CameraRawDecodedPair decodeCameraRawInternal(const char* file, const CameraRawDevelopmentSpec& spec,
    bool generateSdr, bool useHalfSizePreview) {
    RAWProcessOptions raw;
    raw.outputLinear = true;
    raw.applyBaselineExposure = false;
    bool useMetadataExposure = true;
    std::optional<CameraProfileResource> profile;
    if (spec.hasDevelopment) {
        const uint32_t flags = spec.lensFlags;
        const bool temperatureWB = spec.whiteBalance == 1;
        const bool validWB = temperatureWB
            ? spec.temperature >= 2000.0f && spec.temperature <= 50000.0f &&
              spec.tint >= -150.0f && spec.tint <= 150.0f
            : spec.whiteBalance == 0 && spec.temperature == 0.0f && spec.tint == 0.0f;
        raw.lensCorrection.distortion = (flags & kHdrCameraLensDistortion) != 0;
        raw.lensCorrection.tca = (flags & kHdrCameraLensTca) != 0;
        raw.lensCorrection.autoCrop = (flags & kHdrCameraLensAutoCrop) != 0;
        raw.lensCorrection.vignetting = (flags & kHdrCameraLensVignetting) != 0;
        if (!validWB || spec.exposureReference > 1 || spec.fbddLevel > 2 || (flags & ~15u) ||
            (!raw.lensCorrection.active() && (flags || spec.lensProfileId))) {
            fail(kHdrReasonInvalidArgument, kHdrFieldCameraDevelopment,
                 "Invalid camera RAW HDR development parameters");
        }
        if (raw.lensCorrection.active()) {
            raw.lensDatabase = spec.getLensDatabase ? spec.getLensDatabase() : nullptr;
            if (!raw.lensDatabase) {
                fail(kHdrReasonCameraDevelopment, kHdrFieldCameraDevelopment,
                     "Camera RAW HDR lens database is unavailable", RenderStatus::Unsupported);
            }
            if (spec.lensProfileId) {
                raw.lensCorrection.profileID = spec.lensProfileId;
            }
        }
        raw.useCameraWhiteBalance = !temperatureWB;
        raw.useTemperatureWhiteBalance = temperatureWB;
        if (temperatureWB) {
            raw.temperature = spec.temperature;
            raw.tint = spec.tint;
        }
        raw.rawNoiseReduction = static_cast<int>(spec.fbddLevel);
        useMetadataExposure = spec.exposureReference == 0;
        if (spec.hasCameraProfile) {
            if (!isLowerHex64(spec.cameraProfileSha256)) {
                fail(kHdrReasonCameraProfile, kHdrFieldCameraDevelopment,
                     "Invalid HDR camera profile fingerprint");
            }
            profile = loadCameraProfileResource(spec.cameraProfilePath, {spec.cameraProfileSha256, 64});
            raw.hdrCameraProfile = &profile->profile;
        }
    }
    if (spec.useAi && raw.rawNoiseReduction != 0) {
        fail(kHdrReasonCameraAi, kHdrFieldCameraDevelopment, "FBDD and HDR AI cannot be combined");
    }
    const bool v4FrontEnd = spec.processingVersion == ProcessingVersion::FrontEndV4;
    raw.bayerDemosaic = v4FrontEnd ? BayerDemosaicMethod::DualAAHDVNG : BayerDemosaicMethod::Legacy;
    raw.captureSharpening = v4FrontEnd && spec.rawDetail && !spec.useAi;
    raw.halfSize = useHalfSizePreview && raw.rawNoiseReduction == 0 && !spec.useAi;

    const auto filePath = std::filesystem::u8path(file);
    const auto before = stampCameraRawFile(filePath);
    const auto aiKey = spec.useAi ? spec.aiKeyForFile(file) : std::string{};

    CameraRawDecodedPair result;
    auto& pair = result.pixels;
    {
        RAWProcessor processor(spec.legacySonyCrop);
        int width = 0;
        int height = 0;
        uint64_t sensorPixels = 0;
        cameraRawStatus(processor.inspectCameraHDR(file, width, height, sensorPixels));
        if (profile && !processor.supportsHDRCameraProfile(profile->profile)) {
            fail(kHdrReasonCameraProfile, kHdrFieldCameraDevelopment,
                 "HDR profile does not match the camera calibration", RenderStatus::Unsupported);
        }
        const uint64_t developedPixels = raw.halfSize
            ? uint64_t((width + 1) / 2) * ((height + 1) / 2)
            : uint64_t(width) * height;
        // The mosaic still unpacks at sensor size. LibRaw's working RGBA16
        // and the float RGB development are smaller in half-size mode.
        // HDR AI holds the mosaic, sensor backup, and on-demand highlight-ROI reference.
        const uint64_t xTransSourceCopy = !raw.halfSize && !processor.supportsNoiseReduction()
            ? developedPixels * 8 : 0;
        // v4 双去马赛克在插值期间多存一份插值前图像（仅普通三色 Bayer 启用；X-Trans 走 xTransSourceCopy）。
        const uint64_t dualDemosaicCopy = !raw.halfSize &&
            raw.bayerDemosaic == BayerDemosaicMethod::DualAAHDVNG &&
            processor.supportsDualDemosaicSource()
            ? developedPixels * 8 : 0;
        // v4 捕获锐化在去马赛克结束、释放双插值暂存之后，且在 output.pixels 分配之前运行；
        // 按 capture_sharpening.cpp 的位图与条带缓冲区上限独立核算两阶段峰值。
        uint64_t captureSharpeningBytes = 0;
        if (raw.captureSharpening && !raw.halfSize && processor.supportsCameraHDRCaptureSharpening()) {
            const uint64_t clipMaskBytes = ((uint64_t(width) + 7u) / 8u) * uint64_t(height);
            constexpr uint64_t kCaptureHalo = 32u;
            const int fitBand = int((40.0 * 1024.0 * 1024.0) / (20.0 * double(width))) - int(2u * kCaptureHalo);
            const uint64_t bandRows = uint64_t(std::clamp(fitBand, 64, 256));
            const uint64_t totalBandRows = std::min(uint64_t(height), bandRows + 2u * kCaptureHalo);
            const uint64_t bandFloatPlanes = totalBandRows * uint64_t(width) * 20u + kCaptureHalo * uint64_t(width) * 4u;
            const uint64_t dilatedGuardBytes = (totalBandRows + 6u) * uint64_t(width) * 4u;
            captureSharpeningBytes = clipMaskBytes + bandFloatPlanes + dilatedGuardBytes;
        }
        const uint64_t demosaicPhasePeak = developedPixels * (spec.useAi ? 30 : 24) + xTransSourceCopy + dualDemosaicCopy;
        const uint64_t sharpenPhasePeak = developedPixels * 12 + captureSharpeningBytes;
        admitMemory(before.size + sensorPixels * 4 + std::max(demosaicPhasePeak, sharpenPhasePeak));
        cameraRawStatus(processor.unpackInspectedCameraHDR());
        if (raw.useTemperatureWhiteBalance && !profile) {
            float temperature = 0.0f;
            float tint = 0.0f;
            if (!processor.getAsShotWhiteBalance(temperature, tint)) {
                fail(kHdrReasonCameraDevelopment, kHdrFieldCameraDevelopment,
                     "Camera RAW HDR custom white balance calibration is unavailable", RenderStatus::Unsupported);
            }
        }
        pair.nativeWidth = static_cast<uint32_t>(width);
        pair.nativeHeight = static_cast<uint32_t>(height);
        // Camera RAW HDR v1 anchors reference white at one quarter of the
        // baseline-adjusted scene scale, with two stops above diffuse white.
        raw.exposure = (useMetadataExposure ? processor.getMetadataExposureEV() : 0.0f) + 2.0f;
        if (spec.useAi) {
            RAWBayerSource bayer;
            if (!processor.getBayerMetadata(bayer)) {
                cameraRawStatus(ErrorCode::InvalidFormat);
            }
            const auto replacement = spec.loadAiOverride(aiKey, bayer);
            raw.bayerOverride = &replacement;
            cameraRawStatus(processor.process(raw, pair.hdr));
            cameraRawStatus(sony2fuji::detail::applyCameraAIHighlightProtectionROI(
                processor, raw, pair.hdr, [](uint64_t bytes) { admitMemory(bytes); }));
        } else {
            cameraRawStatus(processor.process(raw, pair.hdr));
        }
        if (raw.lensCorrection.active()) {
            const auto report = processor.getLensCorrectionReport();
            if ((raw.lensCorrection.distortion && !report.appliedDistortion) ||
                (raw.lensCorrection.tca && !report.appliedTCA) ||
                (raw.lensCorrection.vignetting && !report.appliedVignetting)) {
                fail(kHdrReasonCameraDevelopment, kHdrFieldCameraDevelopment,
                     "Requested camera RAW HDR lens calibration is unavailable", RenderStatus::Unsupported);
            }
        }
    }

    if (spec.preview && useHalfSizePreview) {
        const auto longest = std::max(pair.hdr.width, pair.hdr.height);
        if (spec.longEdge && uint32_t(longest) > spec.longEdge) {
            const double scale = double(spec.longEdge) / longest;
            const auto width = std::max(1l, std::lround(pair.hdr.width * scale));
            const auto height = std::max(1l, std::lround(pair.hdr.height * scale));
            admitMemory(uint64_t(width) * height * sizeof(RGB));
            pair.hdr = resample(pair.hdr, uint32_t(width), uint32_t(height));
        }
    } else if (!useHalfSizePreview &&
               (uint32_t(pair.hdr.width) != pair.nativeWidth || uint32_t(pair.hdr.height) != pair.nativeHeight)) {
        cameraRawStatus(ErrorCode::InvalidFormat);
    }

    if (generateSdr) {
        admitMemory(pair.hdr.pixels.size() * sizeof(RGB));
        pair.sdr = ImageData(pair.hdr.width, pair.hdr.height);
        pair.derivedSdr = false;
    } else {
        pair.derivedSdr = true;
    }
    std::atomic<bool> nonfinite{false};
    std::atomic<float> fusedHeadroom{1.0f};
    parallelPixelRanges(pair.hdr.pixels.size(), [&](size_t first, size_t last) {
        float localHeadroom = 1.0f;
        for (size_t i = first; i < last; ++i) {
            const auto& pixel = pair.hdr.pixels[i];
            if (!std::isfinite(pixel.r) || !std::isfinite(pixel.g) || !std::isfinite(pixel.b)) {
                nonfinite.store(true, std::memory_order_relaxed);
                return;
            }
            if (!useHalfSizePreview) {
                localHeadroom = std::max(localHeadroom, cameraLuminance(pixel));
            }
            if (generateSdr) {
                pair.sdr.pixels[i] = cameraSdrPixel(pixel);
            }
        }
        if (!useHalfSizePreview) {
            atomicMaxFloat(fusedHeadroom, localHeadroom);
        }
    });
    if (nonfinite.load(std::memory_order_relaxed)) {
        fail(kHdrReasonNonfinite, kHdrFieldSource, "Nonfinite camera RAW pixel", RenderStatus::ProcessingError);
    }
    if (!useHalfSizePreview) {
        pair.sourceHeadroom = fusedHeadroom.load(std::memory_order_relaxed);
        result.sourceHeadroomKind = kHdrHeadroomMeasured;
    }

    const auto after = stampCameraRawFile(filePath);
    if (before.size != after.size || before.modified != after.modified ||
        (spec.useAi && aiKey != spec.aiKeyForFile(file))) {
        fail(kHdrReasonSourceChanged, kHdrFieldSource, "Camera RAW source changed during decode");
    }
    checkProcessingCancellation();
    pair.sourceQuality = pair.renderQuality = useHalfSizePreview ? HDRQuality::Preview : HDRQuality::Final;
    pair.isProxy = useHalfSizePreview;
    pair.decodeRevision = nextCameraRevision.fetch_add(1);
    result.usedCameraProfile = profile.has_value();
    return result;
}

CameraRawDecodedPair decodeCameraRaw(const char* file, const CameraRawDevelopmentSpec& spec,
                                     bool generateSdr) {
    return decodeCameraRawInternal(file, spec, generateSdr, spec.preview);
}

float estimateAutoExposureEV(const ImageData& hdrImage, float temperature, float tint) {
    HDRRenderOptions options;
    options.temperature = temperature;
    options.tint = tint;
    validateHDRRenderOptions(options);
    const RGB gain = hdrRelativeWhiteBalance(temperature, tint);
    float ev = 0.0f;
    if (!estimateAutoExposure(hdrImage, ColorSpace::sRGB, gain, ev, true)) {
        fail(kHdrReasonInvalidArgument, kHdrFieldSource,
             "HDR metering requires measurable light", RenderStatus::Unsupported);
    }
    return std::abs(ev) < 1e-6f ? 0.0f : ev;
}

std::pair<uint32_t, uint32_t> computeGeometryOutputSize(uint32_t nativeWidth, uint32_t nativeHeight,
                                                        const GeometryOptions& geometry) {
    const auto size = geometryOutputSize(int(nativeWidth), int(nativeHeight), geometry);
    if (size.first <= 0 || size.second <= 0) {
        fail(kHdrReasonInvalidArgument, kHdrFieldRequest, "Invalid HDR geometry");
    }
    return {uint32_t(size.first), uint32_t(size.second)};
}

void requireCompleteFinalSource(const HDRImagePair& source, const char* message) {
    requireFinalSource(source);
    if (source.hdr.width != int(source.nativeWidth) || source.hdr.height != int(source.nativeHeight)) {
        fail(kHdrReasonPreviewSource, kHdrFieldSource, message);
    }
}

HDRImagePair renderPair(HDRImagePair& source, bool ownedSource, const HDRRenderOptions& options) {
    if (options.intent == HDRQuality::Final) {
        requireCompleteFinalSource(source, "FINAL render requires the complete decoded source canvas");
    }
    const uint64_t pixels = uint64_t(source.hdr.width) * source.hdr.height;
    const auto native = geometryOutputSize(source.hdr.width, source.hdr.height, options.geometry);
    const auto size = hdrResizeSize(native.first, native.second, options.longEdge);
    const bool integerGeometry = options.geometry.active() &&
        options.geometry.straighten_degrees == 0 &&
        options.geometry.perspective_horizontal == 0 &&
        options.geometry.perspective_vertical == 0;
    const uint64_t editPixels = integerGeometry ? uint64_t(native.first) * native.second : pixels;
    uint64_t extra = 0;
    if (options.hasDetail()) {
        const auto halo = options.detail.halo(size.first, size.second);
        extra = uint64_t(size.first) * size.second * sizeof(RGB) +
            uint64_t(size.first) * std::min(size.second, hdrDetailBandHeight + 2 * halo) * sizeof(float);
    }
    const bool lazySdr = source.sdr.pixels.empty() && source.derivedSdr;
    const uint64_t required = lazySdr
        ? (ownedSource ? editPixels * 24 : pixels * 12) + extra
        : (ownedSource ? (pixels + editPixels) * 24 : pixels * 24) + extra;
    admitMemory(required);
    const GpuMode gpuMode = currentHdrGpuMode();
    return ownedSource ? renderHDRPair(source, options, gpuMode) : renderHDRPair(std::move(source), options, gpuMode);
}

RoiRenderOutput renderPairROI(HDRImagePair& source, const std::string& lookPath,
    const ExportSourceMetadata& sourceMeta, uint32_t headroomKind,
    const HDRRenderOptions& options, const HDRRoiSpec& roi) {
    const bool isPreCropped = roi.fullSourceWidth > 0 && roi.fullSourceHeight > 0;
    const uint32_t fullW = isPreCropped
        ? roi.fullSourceWidth
        : (source.nativeWidth ? source.nativeWidth : uint32_t(source.hdr.width));
    const uint32_t fullH = isPreCropped
        ? roi.fullSourceHeight
        : (source.nativeHeight ? source.nativeHeight : uint32_t(source.hdr.height));
    const auto bounds = computeHDRRoiSourceBounds(fullW, fullH, options, roi);
    admitMemory(uint64_t(bounds.paddedOutWidth) * bounds.paddedOutHeight * 48);
    HDRRoiSourceBounds actualBounds;
    auto rendered = renderHDRPairROI(source, options, roi, &actualBounds);
    RoiRenderOutput out;
    out.hdrHeadroom = rendered.editedHeadroom;
    out.sdrHeadroom = rendered.editedSdrHeadroom;
    out.sourceHeadroomKind = headroomKind;
    out.meta = sourceMeta;
    out.meta.lookPath = lookPath;
    out.bounds = actualBounds;
    out.isProxy = source.isProxy;
    out.pixels = std::move(rendered);
    return out;
}

RoiRenderOutput renderCameraRawROI(RoiSessionCache& cache, const char* file,
    const CameraRawDevelopmentSpec& devSpec, const std::string& lookPath,
    const HDRRenderOptions& options, const HDRRoiSpec& roi) {
    validateHDRRenderOptions(options);
    const auto filePath = std::filesystem::u8path(file);
    const auto stamp = stampCameraRawFile(filePath);
    const std::string aiKey = devSpec.useAi && devSpec.aiKeyForFile ? devSpec.aiKeyForFile(file) : std::string{};
    const std::string lensId = devSpec.lensProfileId ? devSpec.lensProfileId : "";
    const std::string profilePath = devSpec.hasCameraProfile && devSpec.cameraProfilePath ? devSpec.cameraProfilePath : "";
    const std::string profileSha = devSpec.hasCameraProfile && devSpec.cameraProfileSha256 ? devSpec.cameraProfileSha256 : "";

    auto& entry = cache.cameraRaw;
    const bool cacheMatches = !entry.hdr.pixels.empty() &&
        entry.file == file &&
        entry.fileSize == stamp.size &&
        entry.modified == stamp.modified &&
        entry.hasDevelopment == devSpec.hasDevelopment &&
        entry.processingVersion == devSpec.processingVersion &&
        entry.legacySonyCrop == devSpec.legacySonyCrop &&
        entry.rawDetail == devSpec.rawDetail &&
        entry.whiteBalance == devSpec.whiteBalance &&
        entry.exposureReference == devSpec.exposureReference &&
        entry.temperature == devSpec.temperature &&
        entry.tint == devSpec.tint &&
        entry.fbddLevel == devSpec.fbddLevel &&
        entry.lensFlags == devSpec.lensFlags &&
        entry.lensProfileId == lensId &&
        entry.hasCameraProfile == devSpec.hasCameraProfile &&
        entry.cameraProfilePath == profilePath &&
        entry.cameraProfileSha256 == profileSha &&
        entry.useAi == devSpec.useAi &&
        entry.aiKey == aiKey;

    if (!cacheMatches) {
        entry = {};
        CameraRawDecodedPair decoded;
        auto fullSpec = devSpec;
        fullSpec.preview = false;
        fullSpec.longEdge = 0;
        bool isProxy = false;
        try {
            decoded = decodeCameraRawInternal(file, fullSpec, false, false);
        } catch (const Error& err) {
            if (err.reason == kHdrReasonOutOfMemory && devSpec.fbddLevel == 0 && !devSpec.useAi) {
                isProxy = true;
                decoded = decodeCameraRawInternal(file, fullSpec, false, true);
            } else {
                throw;
            }
        } catch (const std::bad_alloc&) {
            if (devSpec.fbddLevel == 0 && !devSpec.useAi) {
                isProxy = true;
                decoded = decodeCameraRawInternal(file, fullSpec, false, true);
            } else {
                throw;
            }
        }
        entry.file = file;
        entry.fileSize = stamp.size;
        entry.modified = stamp.modified;
        entry.hasDevelopment = devSpec.hasDevelopment;
        entry.processingVersion = devSpec.processingVersion;
        entry.legacySonyCrop = devSpec.legacySonyCrop;
        entry.rawDetail = devSpec.rawDetail;
        entry.whiteBalance = devSpec.whiteBalance;
        entry.exposureReference = devSpec.exposureReference;
        entry.temperature = devSpec.temperature;
        entry.tint = devSpec.tint;
        entry.fbddLevel = devSpec.fbddLevel;
        entry.lensFlags = devSpec.lensFlags;
        entry.lensProfileId = lensId;
        entry.hasCameraProfile = devSpec.hasCameraProfile;
        entry.cameraProfilePath = profilePath;
        entry.cameraProfileSha256 = profileSha;
        entry.useAi = devSpec.useAi;
        entry.aiKey = aiKey;
        entry.hdr = std::move(decoded.pixels.hdr);
        entry.nativeWidth = decoded.pixels.nativeWidth;
        entry.nativeHeight = decoded.pixels.nativeHeight;
        entry.sourceHeadroomKind = decoded.sourceHeadroomKind;
        entry.sourceHeadroom = decoded.pixels.sourceHeadroom;
        entry.decodeRevision = decoded.pixels.decodeRevision;
        entry.isProxy = isProxy;
        entry.usedCameraProfile = decoded.usedCameraProfile;
    }

    const auto bounds = computeHDRRoiSourceBounds(entry.nativeWidth, entry.nativeHeight, options, roi);
    ImageData subHdr = extractHDRPlaneForROI(entry.hdr, entry.nativeWidth, entry.nativeHeight, bounds.sourceRect);
    admitMemory(subHdr.pixels.size() * sizeof(RGB) + uint64_t(bounds.paddedOutWidth) * bounds.paddedOutHeight * 48);
    ImageData subSdr = materializeCameraSdr(subHdr);

    ImageData tinyVeilSdr;
    const ImageData* veilSdrPtr = nullptr;
    if (options.hasDetail() && options.detail.dehaze != 0) {
        const int step = std::max(1, (std::max(entry.hdr.width, entry.hdr.height) + 127) / 128);
        const int sw = std::max(1, (entry.hdr.width + step - 1) / step);
        const int sh = std::max(1, (entry.hdr.height + step - 1) / step);
        tinyVeilSdr = ImageData(sw, sh);
        for (int y = 0; y < sh; ++y) {
            for (int x = 0; x < sw; ++x) {
                tinyVeilSdr.at(x, y) = cameraSdrPixel(entry.hdr.at(
                    std::min(x * step, entry.hdr.width - 1),
                    std::min(y * step, entry.hdr.height - 1)));
            }
        }
        veilSdrPtr = &tinyVeilSdr;
    }

    auto rendered = renderHDRSubRectROI(std::move(subHdr), std::move(subSdr),
        entry.nativeWidth, entry.nativeHeight, entry.sourceHeadroom, entry.decodeRevision,
        entry.isProxy ? HDRQuality::Preview : HDRQuality::Final,
        options, roi, bounds, &entry.hdr, veilSdrPtr);

    RoiRenderOutput out;
    out.hdrHeadroom = rendered.editedHeadroom;
    out.sdrHeadroom = rendered.editedSdrHeadroom;
    out.sourceHeadroomKind = entry.sourceHeadroomKind;
    out.meta = ExportSourceMetadata{{}, file, lookPath, entry.usedCameraProfile ? entry.cameraProfilePath : ""};
    out.bounds = bounds;
    out.isProxy = entry.isProxy;
    out.pixels = std::move(rendered);
    return out;
}

RoiRenderOutput renderFileROI(RoiSessionCache& cache, const char* file,
    const std::string& lookPath, const HDRRenderOptions& options, const HDRRoiSpec& roi) {
    validateHDRRenderOptions(options);
#if defined(__APPLE__)
    (void)cache;
    const auto info = probeFileOrAppleProRAW(file);
    const bool swapped = info.orientation >= 5;
    const uint32_t nativeWidth = swapped ? info.height : info.width;
    const uint32_t nativeHeight = swapped ? info.width : info.height;
    const auto bounds = computeHDRRoiSourceBounds(nativeWidth, nativeHeight, options, roi);
    auto decoded = decodeFileROI(file, bounds.sourceRect);
    admitMemory(uint64_t(bounds.paddedOutWidth) * bounds.paddedOutHeight * 48);
    auto rendered = renderHDRSubRectROI(std::move(decoded.pixels.hdr), std::move(decoded.pixels.sdr),
        nativeWidth, nativeHeight, decoded.pixels.sourceHeadroom, decoded.pixels.decodeRevision,
        decoded.pixels.sourceQuality, options, roi, bounds, nullptr, nullptr);
    RoiRenderOutput out;
    out.hdrHeadroom = rendered.editedHeadroom;
    out.sdrHeadroom = rendered.editedSdrHeadroom;
    out.sourceHeadroomKind = decoded.info.headroomKind;
    out.meta = ExportSourceMetadata{{}, file, lookPath, {}};
    std::copy_n(decoded.info.sourceSha256, 32, out.meta.sourceSha256.begin());
    out.bounds = bounds;
    out.isProxy = false;
    out.pixels = std::move(rendered);
    return out;
#else
    const auto stamp = stampCameraRawFile(std::filesystem::u8path(file));
    auto& entry = cache.file;
    const bool cacheMatches = !entry.pixels.hdr.pixels.empty() &&
        entry.file == file && entry.fileSize == stamp.size && entry.modified == stamp.modified;
    if (!cacheMatches) {
        entry = {};
        DecodedImage decoded;
        try {
            decoded = decodeFile(file, {kHdrIntentFinal, 0});
        } catch (const Error& err) {
            if (err.reason == kHdrReasonOutOfMemory) {
                decoded = decodeFile(file, {kHdrIntentPreview, 3200});
            } else {
                throw;
            }
        } catch (const std::bad_alloc&) {
            decoded = decodeFile(file, {kHdrIntentPreview, 3200});
        }
        entry.file = file;
        entry.fileSize = stamp.size;
        entry.modified = stamp.modified;
        entry.pixels = std::move(decoded.pixels);
        entry.sourceHeadroomKind = decoded.info.headroomKind;
        entry.meta = ExportSourceMetadata{{}, file, {}, {}};
        std::copy_n(decoded.info.sourceSha256, 32, entry.meta.sourceSha256.begin());
    }
    return renderPairROI(entry.pixels, lookPath, entry.meta, entry.sourceHeadroomKind, options, roi);
#endif
}

ImageData createHslProbeImage(HDRImagePair& source, bool ownedSource, const HDRRenderOptions& options) {
    if (options.intent == HDRQuality::Final) {
        requireCompleteFinalSource(source, "FINAL probe requires the complete decoded source canvas");
    }
    admitMemory(uint64_t(source.hdr.width) * source.hdr.height * (ownedSource ? 12 : 24));
    auto image = ownedSource ? source.hdr : std::move(source.hdr);
    auto probe = renderHDRHslProbe(std::move(image), options);
    checkProcessingCancellation();
    return probe;
}

void prepareHEIFExport(const HDRExportConfig& config,
                       const BufferViewDescriptor* borrowedHdr,
                       const BufferViewDescriptor* borrowedSdr) {
    if (!heifExportAvailable()) {
        fail(kHdrReasonUnsupportedProtocol, kHdrFieldExport,
             "HDR HEIF encoding is unavailable", RenderStatus::Unsupported);
    }
    if ((config.metadataPolicy & kHdrMetadataPolicyMask) != kHdrMetadataIso ||
        (config.metadataPolicy & ~(kHdrMetadataPolicyMask | kHdrMetadataPrivacyMask)) != 0 ||
        config.jpegQuality > 100 ||
        (config.baseColor != kHdrColorSrgb && config.baseColor != kHdrColorDisplayP3)) {
        fail(kHdrReasonInvalidArgument, kHdrFieldExport, "Invalid HDR HEIF export configuration");
    }
    if (borrowedHdr && borrowedSdr) {
        validateBufferDescriptor(*borrowedHdr, true);
        validateBufferDescriptor(*borrowedSdr, false);
        const uint64_t hdrPixels = uint64_t(borrowedHdr->width) * borrowedHdr->height;
        const uint64_t sdrPixels = uint64_t(borrowedSdr->width) * borrowedSdr->height;
        admitMemory((hdrPixels + sdrPixels) * sizeof(RGB) + hdrPixels * 64);
    }
}

void ensureDifferentFile(const std::string& sourcePath, const char* target) {
    if (sourcePath.empty()) {
        return;
    }
    std::error_code aError;
    std::error_code bError;
    std::error_code equivalentError;
    const auto a = std::filesystem::weakly_canonical(std::filesystem::u8path(sourcePath), aError);
    const auto b = std::filesystem::weakly_canonical(std::filesystem::u8path(target), bError);
    if ((!aError && !bError && a == b) || std::filesystem::equivalent(a, b, equivalentError)) {
        fail(kHdrReasonSameFile, kHdrFieldPath, "HDR export cannot replace its source");
    }
}

void exportImagePairJPEG(const HDRImagePair& pixels, const ExportSourceMetadata& meta,
                         const HDRExportConfig& config, const char* targetFile) {
    requireFinalSource(pixels);
    ensureExportTargetsSafe(meta, targetFile);
    validateMetadataSourceMatch(meta, config.metadataSourcePath, config.sourceSha256);
    bool useStreaming = false;
    try {
        admitMemory(uint64_t(pixels.hdr.width) * pixels.hdr.height * 64);
    } catch (const Error& err) {
        if (err.reason == kHdrReasonOutOfMemory) {
            useStreaming = true;
        } else {
            throw;
        }
    }
    if (useStreaming) {
        HDRRenderOptions identity;
        identity.intent = HDRQuality::Final;
        streamPairToJPEG(pixels, identity, config, targetFile, nullptr);
        return;
    }
    reportHdrProgress(50, 1000);
    {
        HdrProgressSubrangeScope sub(50, 950);
        exportJPEG(pixels, config, targetFile);
    }
    reportHdrProgress(1000, 1000);
}

void exportImagePairHEIF(const HDRImagePair& pixels, const ExportSourceMetadata& meta,
                         const HDRExportConfig& config, const char* targetFile, bool preAdmitted) {
    requireFinalSource(pixels);
    ensureExportTargetsSafe(meta, targetFile);
    validateMetadataSourceMatch(meta, config.metadataSourcePath, config.sourceSha256);
    if (!preAdmitted) {
        admitMemory(uint64_t(pixels.hdr.width) * pixels.hdr.height * 64);
    }
    reportHdrProgress(50, 1000);
    {
        HdrProgressSubrangeScope sub(50, 950);
        exportHEIF(pixels, config, targetFile);
    }
    reportHdrProgress(1000, 1000);
}

void exportImagePairSDR(const HDRImagePair& pixels, const ExportSourceMetadata& meta,
                        const HDRSdrExportConfig& config, const char* targetFile) {
    requireFinalSource(pixels);
    ensureExportTargetsSafe(meta, targetFile);
    validateMetadataSourceMatch(meta, config.metadataSourcePath, config.sourceSha256);
    const bool lazySdr = pixels.sdr.pixels.empty() && pixels.derivedSdr;
    const ImageData& plane = lazySdr ? pixels.hdr : pixels.sdr;
    admitMemory(uint64_t(plane.width) * plane.height * 24);
    reportHdrProgress(50, 1000);
    if (config.outputFormat == kHdrSdrOutputDng) {
        exportSDRDNG(plane, lazySdr, config.quality, config.metadataSourcePath, config.sourceSha256, targetFile);
    } else {
        HdrProgressSubrangeScope sub(50, 950);
        exportSDR(pixels, config, targetFile);
    }
    reportHdrProgress(1000, 1000);
}

void resetExportPlaneTelemetry() noexcept {
    gLiveEditedPlanes.store(0, std::memory_order_relaxed);
    gMaxConcurrentEditedPlanes.store(0, std::memory_order_relaxed);
    gHdrEditedPlanesProduced.store(0, std::memory_order_relaxed);
    gSdrEditedPlanesProduced.store(0, std::memory_order_relaxed);
    gStreamedFallbackCount.store(0, std::memory_order_relaxed);
}

ExportPlaneTelemetry exportPlaneTelemetry() noexcept {
    return {
        gHdrEditedPlanesProduced.load(std::memory_order_relaxed),
        gSdrEditedPlanesProduced.load(std::memory_order_relaxed),
        gMaxConcurrentEditedPlanes.load(std::memory_order_relaxed),
        gStreamedFallbackCount.load(std::memory_order_relaxed),
    };
}

void renderAndExportJPEG(const HDRImagePair& source, const ExportSourceMetadata& meta,
                         const HDRRenderOptions& options, const HDRExportConfig& config,
                         const char* targetFile, float* outEditedHeadroom) {
    requireFinalRenderSource(source, options);
    ensureExportTargetsSafe(meta, targetFile);
    validateMetadataSourceMatch(meta, config.metadataSourcePath, config.sourceSha256);
    const auto native = geometryOutputSize(source.hdr.width, source.hdr.height, options.geometry);
    const auto size = hdrResizeSize(native.first, native.second, options.longEdge);
    const uint64_t outPixels = uint64_t(size.first) * uint64_t(size.second);
    const GpuMode gpuMode = currentHdrGpuMode();
    bool useStreaming = false;
    try {
        admitMemory(outPixels * 64 + planeExtraMemory(size, options));
    } catch (const Error& err) {
        if (err.reason == kHdrReasonOutOfMemory && gpuMode != GpuMode::Force) {
            useStreaming = true;
        } else {
            throw;
        }
    }
    if (outEditedHeadroom) {
        *outEditedHeadroom = 0.0f;
    }
    if (useStreaming) {
        streamPairToJPEG(source, options, config, targetFile, outEditedHeadroom);
        return;
    }
    auto lastBackend = HdrGpuBackend::None;
    float hdrPeak = 0.0f;
    reportHdrProgress(50, 1000);
    {
        HdrProgressSubrangeScope sub(50, 950);
        exportJPEGPlanes(uint32_t(size.first), uint32_t(size.second),
            [&](bool hdr, const std::function<void(ImageData)>& consume) {
                checkProcessingCancellation();
                float contentPeak = 0.0f;
                TrackedEditedPlane tracked(
                    renderHDRPlane(source, options, hdr, gpuMode, hdr ? &contentPeak : nullptr), hdr);
                if (hdr) {
                    hdrPeak = contentPeak;
                }
                lastBackend = lastHdrRenderBackend();
                consume(std::move(tracked.image));
            },
            config, targetFile);
    }
    if (outEditedHeadroom) {
        *outEditedHeadroom = hdrPeak;
    }
    setLastHdrRenderBackend(lastBackend);
    reportHdrProgress(1000, 1000);
}

void renderAndExportHEIF(const HDRImagePair& source, const ExportSourceMetadata& meta,
                         const HDRRenderOptions& options, const HDRExportConfig& config,
                         const char* targetFile, float* outEditedHeadroom) {
    requireFinalRenderSource(source, options);
    ensureExportTargetsSafe(meta, targetFile);
    validateMetadataSourceMatch(meta, config.metadataSourcePath, config.sourceSha256);
    if (!heifExportAvailable()) {
        fail(kHdrReasonUnsupportedProtocol, kHdrFieldExport,
             "HDR HEIF encoding is unavailable", RenderStatus::Unsupported);
    }
    if ((config.metadataPolicy & kHdrMetadataPolicyMask) != kHdrMetadataIso ||
        (config.metadataPolicy & ~(kHdrMetadataPolicyMask | kHdrMetadataPrivacyMask)) != 0 ||
        config.jpegQuality > 100 ||
        (config.baseColor != kHdrColorSrgb && config.baseColor != kHdrColorDisplayP3)) {
        fail(kHdrReasonInvalidArgument, kHdrFieldExport, "Invalid HDR HEIF export configuration");
    }
    const auto native = geometryOutputSize(source.hdr.width, source.hdr.height, options.geometry);
    const auto size = hdrResizeSize(native.first, native.second, options.longEdge);
    const uint64_t outPixels = uint64_t(size.first) * uint64_t(size.second);
    admitMemory(outPixels * 64 + planeExtraMemory(size, options));
    const GpuMode gpuMode = currentHdrGpuMode();
    auto lastBackend = HdrGpuBackend::None;
    float hdrPeak = 0.0f;
    if (outEditedHeadroom) {
        *outEditedHeadroom = 0.0f;
    }
    reportHdrProgress(50, 1000);
    {
        HdrProgressSubrangeScope sub(50, 950);
        exportHEIFPlanes(uint32_t(size.first), uint32_t(size.second),
            [&](bool hdr, const std::function<void(ImageData)>& consume) {
                checkProcessingCancellation();
                float contentPeak = 0.0f;
                TrackedEditedPlane tracked(
                    renderHDRPlane(source, options, hdr, gpuMode, hdr ? &contentPeak : nullptr), hdr);
                if (hdr) {
                    hdrPeak = contentPeak;
                }
                lastBackend = lastHdrRenderBackend();
                consume(std::move(tracked.image));
            },
            config, targetFile);
    }
    if (outEditedHeadroom) {
        *outEditedHeadroom = hdrPeak;
    }
    setLastHdrRenderBackend(lastBackend);
    reportHdrProgress(1000, 1000);
}

void renderAndExportSDR(const HDRImagePair& source, const ExportSourceMetadata& meta,
                        const HDRRenderOptions& options, const HDRSdrExportConfig& config,
                        const char* targetFile) {
    requireFinalRenderSource(source, options);
    ensureExportTargetsSafe(meta, targetFile);
    validateMetadataSourceMatch(meta, config.metadataSourcePath, config.sourceSha256);
    const auto native = geometryOutputSize(source.hdr.width, source.hdr.height, options.geometry);
    const auto size = hdrResizeSize(native.first, native.second, options.longEdge);
    const uint64_t outPixels = uint64_t(size.first) * uint64_t(size.second);
    admitMemory(outPixels * 24 + planeExtraMemory(size, options));
    const GpuMode gpuMode = currentHdrGpuMode();
    reportHdrProgress(50, 1000);
    TrackedEditedPlane sdrPlane(renderHDRPlane(source, options, false, gpuMode), false);
    reportHdrProgress(500, 1000);
    if (config.outputFormat == kHdrSdrOutputDng) {
        exportSDRDNG(sdrPlane.image, false, config.quality, config.metadataSourcePath, config.sourceSha256, targetFile);
    } else {
        HdrProgressSubrangeScope sub(500, 950);
        ImageData owned = std::move(sdrPlane.image);
        sdrPlane.release();
        exportSDRPlane(std::move(owned), config, targetFile);
    }
    reportHdrProgress(1000, 1000);
}

RasterStreamExportResult exportRasterStream(const char* sourceFile, const HDRRenderOptions& options,
                                            const std::string& lookPath, const HDRExportConfig& config,
                                            bool keepHDR, const char* temporaryRoot, const char* targetFile) {
    if (options.intent != HDRQuality::Final ||
        (config.metadataPolicy & kHdrMetadataPolicyMask) != kHdrMetadataIsoXmp ||
        (config.metadataPolicy & ~(kHdrMetadataPolicyMask | kHdrMetadataPrivacyMask)) != 0 ||
        config.jpegQuality > 100 ||
        (config.baseColor != kHdrColorSrgb && config.baseColor != kHdrColorDisplayP3)) {
        fail(kHdrReasonInvalidArgument, kHdrFieldExport, "Invalid raster stream export configuration");
    }
    if (!config.metadataSourcePath || !*config.metadataSourcePath ||
        std::filesystem::weakly_canonical(std::filesystem::u8path(sourceFile)) !=
            std::filesystem::weakly_canonical(std::filesystem::u8path(config.metadataSourcePath))) {
        fail(kHdrReasonSourceChanged, kHdrFieldSource, "Raster stream export requires its frozen original");
    }
    ensureDifferentFile(std::string(sourceFile), targetFile);
    ensureDifferentFile(lookPath, targetFile);
    checkProcessingCancellation();
    StreamSourcePin pin;
    uint64_t decodeRevision = 0;
    reportHdrProgress(20, 1000);
    HDRRowSource source = openRasterRows(sourceFile, config.sourceSha256, pin, decodeRevision);
    reportHdrProgress(50, 1000);
    HDRStreamResult encoded;
    {
        HdrProgressSubrangeScope sub(50, 950);
        auto makeTransform = [&](uint32_t w, uint32_t h) {
            return keepHDR ? makeStreamBaseTransform(config, w, h, targetFile, pin) : JPEGTransformBase{};
        };
        encoded = encodeStream(source, options, keepHDR, config.jpegQuality ? config.jpegQuality : 95,
                               config.baseColor, std::filesystem::u8path(temporaryRoot), makeTransform);
    }
    reportHdrProgress(950, 1000);
    publishStreamJPEG(std::move(encoded.jpeg), encoded.width, encoded.height, config, keepHDR, targetFile, pin, keepHDR);
    reportHdrProgress(1000, 1000);
    return {std::move(encoded), source.width, source.height, decodeRevision};
}

ProRAWStreamExportResult exportProRAWStream(const char* sourceFile, const HDRRenderOptions& options,
                                            const std::string& lookPath, const HDRExportConfig& config,
                                            bool keepHDR, const char* temporaryRoot, const char* targetFile) {
    if (options.intent != HDRQuality::Final ||
        (config.metadataPolicy & kHdrMetadataPolicyMask) != kHdrMetadataIsoXmp ||
        (config.metadataPolicy & ~(kHdrMetadataPolicyMask | kHdrMetadataPrivacyMask)) != 0) {
        fail(kHdrReasonInvalidArgument, kHdrFieldExport, "Invalid ProRAW export configuration");
    }
    if (std::filesystem::weakly_canonical(std::filesystem::u8path(sourceFile)) !=
        std::filesystem::weakly_canonical(std::filesystem::u8path(config.metadataSourcePath))) {
        fail(kHdrReasonSourceChanged, kHdrFieldSource, "ProRAW export requires a frozen source");
    }
    ensureDifferentFile(std::string(sourceFile), targetFile);
    ensureDifferentFile(lookPath, targetFile);
    checkProcessingCancellation();
    const bool internalDigest = std::all_of(config.sourceSha256, config.sourceSha256 + 32,
                                            [](uint8_t value) { return value == 0; });
    const auto info = probeProRAW(sourceFile);
    StreamSourcePin pin;
    reportHdrProgress(20, 1000);
    validateStreamSource(config, info.width, info.height, targetFile, pin);
    const uint8_t* frozen = internalDigest ? pin.digest : config.sourceSha256;
    const auto streamBytes = streamScratchBytes(info.width, info.height, options, keepHDR);
    storage::requireSpace(std::filesystem::u8path(temporaryRoot),
                          proRAWStageBytes(uint64_t(info.width) * info.height) + streamBytes);
    reportHdrProgress(50, 1000);
    HDRRowSource source;
    {
        HdrProgressSubrangeScope sub(50, 350);
        source = openProRAW(sourceFile, std::filesystem::u8path(temporaryRoot), frozen);
    }
    HDRStreamResult encoded;
    {
        HdrProgressSubrangeScope sub(350, 950);
        auto makeTransform = [&](uint32_t w, uint32_t h) {
            return keepHDR ? makeStreamBaseTransform(config, w, h, targetFile, pin) : JPEGTransformBase{};
        };
        encoded = encodeStream(source, options, keepHDR, config.jpegQuality ? config.jpegQuality : 95,
                               config.baseColor, std::filesystem::u8path(temporaryRoot), makeTransform);
    }
    reportHdrProgress(950, 1000);
    publishStreamJPEG(std::move(encoded.jpeg), encoded.width, encoded.height, config, keepHDR, targetFile, pin, keepHDR);
    reportHdrProgress(1000, 1000);
    return {std::move(encoded), info.width, info.height};
}

HDRStreamResult exportRowStream(const StreamSourceSpec& source, const HDRRenderOptions& options,
                                const std::string& lookPath, const HDRExportConfig& config,
                                bool keepHDR, const char* temporaryRoot, const char* targetFile) {
    ensureDifferentFile(lookPath, targetFile);
    if (source.sourceIntent != kHdrIntentFinal || source.orientationApplied != 1 ||
        options.intent != HDRQuality::Final) {
        fail(kHdrReasonPreviewSource, kHdrFieldSource, "Stream export requires a complete oriented FINAL source");
    }
    if (!source.nativeWidth || !source.nativeHeight ||
        uint64_t(source.nativeWidth) * source.nativeHeight > kMaxSourcePixels ||
        !source.decodeRevision || !source.decoderIdentifier || !*source.decoderIdentifier ||
        !source.rows.read || !source.rows.finish ||
        (config.metadataPolicy & kHdrMetadataPolicyMask) != kHdrMetadataIsoXmp ||
        (config.metadataPolicy & ~(kHdrMetadataPolicyMask | kHdrMetadataPrivacyMask)) != 0) {
        fail(kHdrReasonInvalidArgument, kHdrFieldSource, "Incomplete stream source or export configuration");
    }
    if (std::memcmp(source.sourceSha256.data(), config.sourceSha256, 32) != 0 ||
        std::all_of(source.sourceSha256.begin(), source.sourceSha256.end(), [](uint8_t value) { return value == 0; })) {
        fail(kHdrReasonSourceChanged, kHdrFieldSource, "Stream source digest does not match the frozen file");
    }
    ensureDifferentFile(std::string(config.metadataSourcePath), targetFile);
    checkProcessingCancellation();
    StreamSourcePin pin;
    reportHdrProgress(20, 1000);
    validateStreamSource(config, source.nativeWidth, source.nativeHeight, targetFile, pin);
    reportHdrProgress(50, 1000);
    HDRStreamResult encoded;
    {
        HdrProgressSubrangeScope sub(50, 950);
        auto makeTransform = [&](uint32_t w, uint32_t h) {
            return keepHDR ? makeStreamBaseTransform(config, w, h, targetFile, pin) : JPEGTransformBase{};
        };
        encoded = encodeStream(source.rows, options, keepHDR, config.jpegQuality ? config.jpegQuality : 95,
                               config.baseColor, std::filesystem::u8path(temporaryRoot), makeTransform);
    }
    reportHdrProgress(950, 1000);
    publishStreamJPEG(std::move(encoded.jpeg), encoded.width, encoded.height, config, keepHDR, targetFile, pin, keepHDR);
    reportHdrProgress(1000, 1000);
    return encoded;
}

#if defined(__APPLE__)
ProRAWStreamExportResult exportAppleProRAWStream(const char* sourceFile, const HDRRenderOptions& options,
                                                 const std::string& lookPath, const HDRExportConfig& config,
                                                 bool keepHDR, const char* temporaryRoot, const char* targetFile) {
    if (options.intent != HDRQuality::Final ||
        (config.metadataPolicy & kHdrMetadataPolicyMask) != kHdrMetadataIsoXmp ||
        (config.metadataPolicy & ~(kHdrMetadataPolicyMask | kHdrMetadataPrivacyMask)) != 0) {
        fail(kHdrReasonInvalidArgument, kHdrFieldExport, "Invalid ProRAW export configuration");
    }
    if (!config.metadataSourcePath || !*config.metadataSourcePath ||
        std::filesystem::weakly_canonical(std::filesystem::u8path(sourceFile)) !=
            std::filesystem::weakly_canonical(std::filesystem::u8path(config.metadataSourcePath))) {
        fail(kHdrReasonSourceChanged, kHdrFieldSource, "ProRAW export requires a frozen source");
    }
    ensureDifferentFile(std::string(sourceFile), targetFile);
    ensureDifferentFile(lookPath, targetFile);
    checkProcessingCancellation();
    const auto info = probeAppleProRAW(sourceFile);
    StreamSourcePin pin;
    uint64_t decodeRevision = 0;
    reportHdrProgress(20, 1000);
    HDRRowSource source = openAppleProRAWRows(sourceFile, config.sourceSha256, pin, decodeRevision);
    reportHdrProgress(50, 1000);
    HDRStreamResult encoded;
    {
        HdrProgressSubrangeScope sub(50, 950);
        auto makeTransform = [&](uint32_t w, uint32_t h) {
            return keepHDR ? makeStreamBaseTransform(config, w, h, targetFile, pin) : JPEGTransformBase{};
        };
        encoded = encodeStream(source, options, keepHDR, config.jpegQuality ? config.jpegQuality : 95,
                               config.baseColor, std::filesystem::u8path(temporaryRoot), makeTransform);
    }
    reportHdrProgress(950, 1000);
    publishStreamJPEG(std::move(encoded.jpeg), encoded.width, encoded.height, config, keepHDR, targetFile, pin, keepHDR);
    reportHdrProgress(1000, 1000);
    return {std::move(encoded), info.width, info.height};
}

TiledExportOutput exportTiledStream(const TiledSourceInput& input, const char* sourceFile,
                                    const HDRRenderOptions& options, const std::string& lookPath,
                                    const HDRExportConfig& config, bool encodeHeif,
                                    const char* temporaryRoot, const char* targetFile) {
    if (options.intent != HDRQuality::Final) {
        fail(kHdrReasonPreviewSource, kHdrFieldRequest, "Tiled export requires FINAL processing");
    }
    if ((config.metadataPolicy & kHdrMetadataPolicyMask) != kHdrMetadataIso ||
        (config.metadataPolicy & ~(kHdrMetadataPolicyMask | kHdrMetadataPrivacyMask)) != 0 ||
        config.jpegQuality > 100 ||
        (config.baseColor != kHdrColorSrgb && config.baseColor != kHdrColorDisplayP3)) {
        fail(kHdrReasonInvalidArgument, kHdrFieldExport, "Invalid tiled export configuration");
    }
    if (encodeHeif && !heifExportAvailable()) {
        fail(kHdrReasonUnsupportedProtocol, kHdrFieldExport,
             "HDR HEIF encoding is unavailable", RenderStatus::Unsupported);
    }
    ensureDifferentFile(std::string(sourceFile), targetFile);
    ensureDifferentFile(lookPath, targetFile);
    checkProcessingCancellation();

    StreamSourcePin pin;
    HDRRowSource rows;
    uint64_t decodeRevision = 0;
    if (input.ownedCameraPixels) {
        const auto& pixels = *input.ownedCameraPixels;
        const auto& meta = *input.ownedCameraMeta;
        if (config.metadataSourcePath) {
            fail(kHdrReasonInvalidArgument, kHdrFieldSource,
                 "Tiled RAW export requires an owned camera source without copied metadata");
        }
        requireFinalSource(pixels);
        if (pixels.hdr.width != int(pixels.nativeWidth) || pixels.hdr.height != int(pixels.nativeHeight)) {
            fail(kHdrReasonPreviewSource, kHdrFieldSource, "Tiled export requires the complete decoded source canvas");
        }
        if (meta.sourcePath.empty() ||
            !std::all_of(meta.sourceSha256.begin(), meta.sourceSha256.end(), [](uint8_t value) { return value == 0; }) ||
            std::filesystem::weakly_canonical(std::filesystem::u8path(sourceFile)) !=
                std::filesystem::weakly_canonical(std::filesystem::u8path(meta.sourcePath))) {
            fail(kHdrReasonSourceChanged, kHdrFieldSource, "Tiled camera source does not match its original file");
        }
        ensureExportTargetsSafe(meta, targetFile);
        freezeStreamSourceFile(sourceFile, pin);
        rows.width = pixels.nativeWidth;
        rows.height = pixels.nativeHeight;
        rows.read = [&pixels](bool isHdr, uint32_t first, uint32_t count, RGB* output) {
            if (!isHdr && pixels.sdr.pixels.empty() && pixels.derivedSdr) {
                const auto& hdrPlane = pixels.hdr;
                if (!output || !count || first > uint32_t(hdrPlane.height) || count > uint32_t(hdrPlane.height) - first) {
                    throw std::invalid_argument("Invalid decoded camera row range");
                }
                deriveCameraSdrPixels(hdrPlane.pixels.data() + size_t(first) * hdrPlane.width,
                                      output, size_t(count) * hdrPlane.width);
                return;
            }
            const auto& plane = isHdr ? pixels.hdr : pixels.sdr;
            if (!output || !count || first > uint32_t(plane.height) || count > uint32_t(plane.height) - first) {
                throw std::invalid_argument("Invalid decoded camera row range");
            }
            std::copy_n(plane.pixels.data() + size_t(first) * plane.width, size_t(count) * plane.width, output);
        };
        rows.finish = [&pin] { verifyStreamSource(pin); };
        decodeRevision = pixels.decodeRevision;
    } else {
        if (!config.metadataSourcePath || !*config.metadataSourcePath) {
            fail(kHdrReasonInvalidArgument, kHdrFieldPath, "Missing HDR file path");
        }
        if (std::filesystem::weakly_canonical(std::filesystem::u8path(sourceFile)) !=
                std::filesystem::weakly_canonical(std::filesystem::u8path(config.metadataSourcePath)) ||
            (input.stream && std::all_of(config.sourceSha256, config.sourceSha256 + 32, [](uint8_t value) { return value == 0; }))) {
            fail(kHdrReasonSourceChanged, kHdrFieldSource, "Tiled raster export requires its frozen original");
        }
        if (input.stream) {
            const auto& stream = *input.stream;
            if (stream.sourceIntent != kHdrIntentFinal || stream.orientationApplied != 1) {
                fail(kHdrReasonPreviewSource, kHdrFieldSource, "Tiled export requires complete oriented FINAL rows");
            }
            if (!stream.nativeWidth || !stream.nativeHeight || !stream.decodeRevision ||
                !stream.decoderIdentifier || !*stream.decoderIdentifier ||
                !stream.rows.read || !stream.rows.finish) {
                fail(kHdrReasonInvalidArgument, kHdrFieldSource, "Incomplete tiled row source");
            }
            if (std::memcmp(stream.sourceSha256.data(), config.sourceSha256, 32) != 0) {
                fail(kHdrReasonSourceChanged, kHdrFieldSource, "Tiled row source digest differs from the frozen file");
            }
            validateStreamSource(config, stream.nativeWidth, stream.nativeHeight, targetFile, pin);
            rows = stream.rows;
            decodeRevision = stream.decodeRevision;
        } else {
            rows = openRasterRows(sourceFile, config.sourceSha256, pin, decodeRevision);
        }
    }

    HDRStreamFiles rendered;
    reportHdrProgress(50, 1000);
    {
        HdrProgressSubrangeScope sub(50, 750);
        rendered = renderStreamFiles(rows, options, encodeHeif, std::filesystem::u8path(temporaryRoot));
    }
    reportHdrProgress(750, 1000);
    if (encodeHeif) {
        publishTiledHEIF(rendered, config, targetFile, pin);
    } else {
        storage::File pixels(rendered.sdr);
        std::vector<RGB> row(rendered.result.width);
        const uint32_t dngHeight = rendered.result.height;
        RenderedDNGRows image{rendered.result.width, dngHeight, [&](uint32_t y) {
            pixels.read(uint64_t(y) * row.size() * sizeof(RGB), row.data(), row.size() * sizeof(RGB));
            for (auto& px : row) {
                px.r = linearToSrgbUnit(px.r);
                px.g = linearToSrgbUnit(px.g);
                px.b = linearToSrgbUnit(px.b);
            }
            if ((y & 63u) == 0 || y + 1 == dngHeight) {
                reportHdrProgress(750 + uint32_t((uint64_t(y + 1) * 240) / std::max(1u, dngHeight)), 1000);
            }
            return row.data();
        }};
        const auto status = saveRenderedDNGRows(image, targetFile, [&] {
            verifyStreamSource(pin);
            ensureDifferentFile(std::string(sourceFile), targetFile);
            checkProcessingCancellation();
        });
        if (status == ErrorCode::OutOfMemory) {
            throw std::bad_alloc();
        }
        if (status != ErrorCode::Success) {
            fail(kHdrReasonOutputIo, kHdrFieldExport, "Cannot write tiled SDR DNG", RenderStatus::OutputIoError);
        }
    }
    reportHdrProgress(1000, 1000);
    return {std::move(rendered.result), rows.width, rows.height, decodeRevision};
}
#endif

} // namespace sony2fuji::hdr

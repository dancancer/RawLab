#include "codecs/raster/display_image.h"
#include "codecs/raster/file_detect.h"
#include "sony2fuji/pixel_limits.h"
#include "codecs/hdr/jpeg_mpf.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <system_error>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <TargetConditionals.h>
#include <tiffio.h>
#include <unistd.h>
#include <vector>
#endif

namespace {

#if defined(__APPLE__) && TARGET_OS_IPHONE && !(defined(TARGET_OS_MACCATALYST) && TARGET_OS_MACCATALYST)
constexpr bool kMobileRasterHost = true;
#else
constexpr bool kMobileRasterHost = false;
#endif
constexpr uint64_t kMaxDisplayPixels = sony2fuji::displayImagePixelLimit(kMobileRasterHost);

#if defined(__APPLE__)

template <typename T>
struct CFReleaseDeleter {
    void operator()(T value) const noexcept {
        if (value) CFRelease(value);
    }
};

template <typename T>
using CFUnique = std::unique_ptr<std::remove_pointer_t<T>, CFReleaseDeleter<T>>;

bool equalUTI(CFStringRef actual, CFStringRef expected) {
    return actual && CFStringCompare(actual, expected, 0) == kCFCompareEqualTo;
}

bool supportedUTI(CFStringRef type) {
    return equalUTI(type, CFSTR("public.jpeg")) ||
        equalUTI(type, CFSTR("public.png")) ||
        equalUTI(type, CFSTR("public.tiff")) ||
        equalUTI(type, CFSTR("public.heif")) ||
        equalUTI(type, CFSTR("public.heic"));
}

bool numberValue(CFDictionaryRef dictionary, CFStringRef key, int64_t* value) {
    if (!dictionary || !value) return false;
    const auto candidate = static_cast<CFTypeRef>(CFDictionaryGetValue(dictionary, key));
    if (!candidate || CFGetTypeID(candidate) != CFNumberGetTypeID()) return false;
    return CFNumberGetValue(static_cast<CFNumberRef>(candidate), kCFNumberSInt64Type, value);
}

bool stringContains(CFStringRef value, CFStringRef needle) {
    if (!value || !needle) return false;
    return CFStringFind(value, needle, kCFCompareCaseInsensitive).location != kCFNotFound;
}

bool isHDRColorSpace(CGColorSpaceRef colorSpace) {
    if (!colorSpace) return false;
    if (CGColorSpaceUsesITUR_2100TF(colorSpace) || CGColorSpaceUsesExtendedRange(colorSpace)) return true;
    CFUnique<CFStringRef> name(CGColorSpaceCopyName(colorSpace));
    return stringContains(name.get(), CFSTR("extended")) ||
        stringContains(name.get(), CFSTR("hdr")) ||
        stringContains(name.get(), CFSTR("pq")) ||
        stringContains(name.get(), CFSTR("hlg"));
}

sony2fuji::RenderStatus pngColorMetadataStatus(const char* path, CFStringRef* colorSpaceName) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return sony2fuji::RenderStatus::IoError;
    file.seekg(8);
    while (file) {
        std::array<uint8_t, 8> header{};
        if (!file.read(reinterpret_cast<char*>(header.data()), header.size()))
            return sony2fuji::RenderStatus::ProcessingError;
        const uint32_t length = (uint32_t(header[0]) << 24) | (uint32_t(header[1]) << 16) |
            (uint32_t(header[2]) << 8) | header[3];
        const auto is = [&](const char* type) { return std::memcmp(header.data() + 4, type, 4) == 0; };
        // ImageIO 可能忽略这些块；拒绝规则不能只依赖解码后的色彩空间。
        if (is("mDCv") || is("mDCV") || is("cLLi") || is("cLLI")) return sony2fuji::RenderStatus::Unsupported;
        if (is("cICP")) {
            if (length != 4) return sony2fuji::RenderStatus::Unsupported;
            std::array<uint8_t, 4> cicp{};
            if (!file.read(reinterpret_cast<char*>(cicp.data()), cicp.size()))
                return sony2fuji::RenderStatus::ProcessingError;
            if (cicp == std::array<uint8_t, 4>{1, 13, 0, 1}) *colorSpaceName = kCGColorSpaceSRGB;
            else if (cicp == std::array<uint8_t, 4>{12, 13, 0, 1}) *colorSpaceName = kCGColorSpaceDisplayP3;
            else if (cicp == std::array<uint8_t, 4>{1, 1, 0, 1}) *colorSpaceName = kCGColorSpaceITUR_709;
            else return sony2fuji::RenderStatus::Unsupported;
        } else {
            file.seekg(static_cast<std::streamoff>(length), std::ios::cur);
        }
        std::array<char, 4> crc{};
        if (!file.read(crc.data(), crc.size())) return sony2fuji::RenderStatus::ProcessingError;
        if (is("IEND")) return length == 0 ? sony2fuji::RenderStatus::Ok : sony2fuji::RenderStatus::ProcessingError;
    }
    return sony2fuji::RenderStatus::ProcessingError;
}

bool hasAlpha(CGImageAlphaInfo alpha) {
    return alpha != kCGImageAlphaNone && alpha != kCGImageAlphaNoneSkipFirst &&
        alpha != kCGImageAlphaNoneSkipLast;
}

bool regularFile(const char* path) {
    try {
        std::error_code error;
        const auto file = std::filesystem::u8path(path);
        return std::filesystem::is_regular_file(file, error) && !error;
    } catch (...) {
        return false;
    }
}

bool hasHDRGainMap(CGImageSourceRef source) {
    CFUnique<CFDictionaryRef> hdrGainMap(CGImageSourceCopyAuxiliaryDataInfoAtIndex(
        source, 0, kCGImageAuxiliaryDataTypeHDRGainMap));
    if (hdrGainMap) return true;
#if (defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000) || \
    (defined(__IPHONE_OS_VERSION_MAX_ALLOWED) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 180000)
    if (__builtin_available(macOS 15.0, iOS 18.0, *)) {
        CFUnique<CFDictionaryRef> isoGainMap(CGImageSourceCopyAuxiliaryDataInfoAtIndex(
            source, 0, kCGImageAuxiliaryDataTypeISOGainMap));
        if (isoGainMap) return true;
    }
#endif
    return false;
}

bool tiffDirectoryHasNoPageMarker(TIFF* tiff) {
    // libtiff locates the IFD, but discards OldSubfileType. Read the page
    // entries directly so a legacy tag cannot be mistaken for an absent one.
    const bool bigTIFF = TIFFIsBigTIFF(tiff);
    const bool bigEndian = TIFFIsBigEndian(tiff);
    const size_t countSize = bigTIFF ? 8 : 2;
    const size_t entrySize = bigTIFF ? 20 : 12;
    const size_t valueOffset = bigTIFF ? 12 : 8;
    const auto readUnsigned = [bigEndian](const uint8_t* bytes, size_t size) {
        uint64_t value = 0;
        for (size_t i = 0; i < size; ++i)
            value = (value << 8) | bytes[bigEndian ? i : size - 1 - i];
        return value;
    };
    const uint64_t offset = TIFFCurrentDirOffset(tiff);
    constexpr uint64_t maxOffset = std::numeric_limits<off_t>::max();
    if (offset == 0 || offset > maxOffset - countSize) return false;
    const int fd = TIFFFileno(tiff);
    uint8_t countBytes[8];
    if (pread(fd, countBytes, countSize, static_cast<off_t>(offset)) != static_cast<ssize_t>(countSize))
        return false;
    const uint64_t count = readUnsigned(countBytes, countSize);
    if (count == 0 || count > UINT16_MAX) return false;
    const size_t length = static_cast<size_t>(count) * entrySize;
    if (offset > maxOffset - countSize - length) return false;
    std::vector<uint8_t> entries(length);
    if (pread(fd, entries.data(), length, static_cast<off_t>(offset + countSize)) !=
        static_cast<ssize_t>(length)) return false;

    for (size_t i = 0; i < length; i += entrySize) {
        const uint8_t* entry = entries.data() + i;
        const uint64_t tag = readUnsigned(entry, 2);
        if (tag == TIFFTAG_PAGENUMBER) return false;
        const bool legacy = tag == TIFFTAG_OSUBFILETYPE;
        if (!legacy && tag != TIFFTAG_SUBFILETYPE) continue;
        if (readUnsigned(entry + 2, 2) != (legacy ? TIFF_SHORT : TIFF_LONG) ||
            readUnsigned(entry + 4, valueOffset - 4) != 1) return false;
        const uint64_t type = readUnsigned(entry + valueOffset, legacy ? 2 : 4);
        if (legacy ? type == OFILETYPE_PAGE : (type & FILETYPE_PAGE) != 0) return false;
    }
    return true;
}

bool hasUnpaginatedTIFFPair(const char* path) {
    // ImageIO's TIFF properties omit the page tags. Check the two IFDs
    // without decoding their pixels.
    std::unique_ptr<TIFFOpenOptions, decltype(&TIFFOpenOptionsFree)> options(
        TIFFOpenOptionsAlloc(), TIFFOpenOptionsFree);
    if (!options) return false;
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(options.get(), 16 * 1024 * 1024);
    const auto ignoreDiagnostic = [](TIFF*, void*, const char*, const char*, va_list) { return 1; };
    TIFFOpenOptionsSetErrorHandlerExtR(options.get(), ignoreDiagnostic, nullptr);
    TIFFOpenOptionsSetWarningHandlerExtR(options.get(), ignoreDiagnostic, nullptr);
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(
        TIFFOpenExt(path, "rm", options.get()), TIFFClose);
    return tiff && tiffDirectoryHasNoPageMarker(tiff.get()) && TIFFReadDirectory(tiff.get()) &&
        TIFFLastDirectory(tiff.get()) && tiffDirectoryHasNoPageMarker(tiff.get());
}

bool hasSigmaTIFFPreview(const char* path, CGImageSourceRef source, CFDictionaryRef properties,
                        int64_t width, int64_t height) {
    // Sigma Photo Pro writes its 160-pixel thumbnail as a second IFD without
    // the TIFF reduced-resolution flag. Check both writer and preview geometry
    // before treating the second IFD as anything other than a separate page.
    if (CGImageSourceGetCount(source) != 2) return false;
    const auto tiff = static_cast<CFDictionaryRef>(
        CFDictionaryGetValue(properties, kCGImagePropertyTIFFDictionary));
    if (!tiff || CFGetTypeID(tiff) != CFDictionaryGetTypeID()) return false;
    const auto writer = static_cast<CFStringRef>(CFDictionaryGetValue(tiff, kCGImagePropertyTIFFSoftware));
    if (!writer || CFGetTypeID(writer) != CFStringGetTypeID() ||
        !CFStringHasPrefix(writer, CFSTR("SIGMA Photo Pro "))) return false;
    CFUnique<CFDictionaryRef> preview(CGImageSourceCopyPropertiesAtIndex(source, 1, nullptr));
    int64_t previewWidth = 0, previewHeight = 0, previewDepth = 0;
    return numberValue(preview.get(), kCGImagePropertyPixelWidth, &previewWidth) &&
        numberValue(preview.get(), kCGImagePropertyPixelHeight, &previewHeight) &&
        numberValue(preview.get(), kCGImagePropertyDepth, &previewDepth) && previewDepth == 8 &&
        previewWidth > 0 && previewHeight > 0 && previewWidth < width && previewHeight < height &&
        std::max(previewWidth, previewHeight) == 160 &&
        std::abs(width * previewHeight - height * previewWidth) <= std::max(width, height) &&
        hasUnpaginatedTIFFPair(path);
}

CGAffineTransform displayOrientation(int64_t orientation, CGFloat width, CGFloat height) {
    switch (orientation) {
        case 2: return CGAffineTransformMake(-1, 0, 0, 1, width, 0);
        case 3: return CGAffineTransformMake(-1, 0, 0, -1, width, height);
        case 4: return CGAffineTransformMake(1, 0, 0, -1, 0, height);
        case 5: return CGAffineTransformMake(0, -1, -1, 0, height, width);
        case 6: return CGAffineTransformMake(0, -1, 1, 0, 0, width);
        case 7: return CGAffineTransformMake(0, 1, 1, 0, 0, 0);
        case 8: return CGAffineTransformMake(0, 1, -1, 0, height, 0);
        default: return CGAffineTransformIdentity;
    }
}

std::atomic<uint64_t> gDisplayImageDecodeCount{0};

bool isHighBitRgbRaster(CFStringRef type, int64_t depth, bool& outTiff16, bool& outHeifHighBit) {
    const bool heif = equalUTI(type, CFSTR("public.heif")) || equalUTI(type, CFSTR("public.heic"));
    outHeifHighBit = heif && (depth == 10 || depth == 12);
    outTiff16 = depth == 16 && equalUTI(type, CFSTR("public.tiff"));
    return outTiff16 || (depth == 16 && equalUTI(type, CFSTR("public.png"))) || outHeifHighBit;
}

bool validDecodedRasterBits(size_t decodedBits, size_t expectedBits, int64_t sourceDepth,
                            bool heifHighBit, bool isPreview) {
    if (!heifHighBit) return decodedBits == expectedBits;
    return decodedBits == static_cast<size_t>(sourceDepth) || decodedBits == 16 ||
        (isPreview && decodedBits == 8);
}

bool canUseBoundedThumbnailDecode(CFDictionaryRef properties) {
    if (!properties) return false;
    const auto model = static_cast<CFTypeRef>(CFDictionaryGetValue(properties, kCGImagePropertyColorModel));
    if (!model || CFGetTypeID(model) != CFStringGetTypeID() ||
        !equalUTI(static_cast<CFStringRef>(model), kCGImagePropertyColorModelRGB)) {
        return false;
    }
    const auto isFloat = static_cast<CFTypeRef>(CFDictionaryGetValue(properties, kCGImagePropertyIsFloat));
    if (isFloat && CFGetTypeID(isFloat) == CFBooleanGetTypeID() &&
        CFBooleanGetValue(static_cast<CFBooleanRef>(isFloat))) {
        return false;
    }
    return true;
}

void previewTargetSize(uint32_t orientedWidth, uint32_t orientedHeight, uint32_t edge,
                       uint32_t& outWidth, uint32_t& outHeight) {
    if (edge == 0 || edge >= std::max(orientedWidth, orientedHeight)) {
        outWidth = orientedWidth;
        outHeight = orientedHeight;
        return;
    }
    const uint64_t longEdge = std::max(orientedWidth, orientedHeight);
    const uint64_t shortEdge = std::min(orientedWidth, orientedHeight);
    const uint64_t scaledShort = std::max<uint64_t>(1, (shortEdge * edge + longEdge / 2) / longEdge);
    if (orientedWidth >= orientedHeight) {
        outWidth = edge;
        outHeight = static_cast<uint32_t>(scaledShort);
    } else {
        outWidth = static_cast<uint32_t>(scaledShort);
        outHeight = edge;
    }
}

sony2fuji::RenderStatus loadDisplayImageApple(const char* path,
                                              bool isPreview,
                                              uint32_t previewEdge,
                                              sony2fuji::OwnedPixelBuffer& output,
                                              uint32_t* orientedSourceWidth = nullptr,
                                              uint32_t* orientedSourceHeight = nullptr) {
    if (orientedSourceWidth) *orientedSourceWidth = 0;
    if (orientedSourceHeight) *orientedSourceHeight = 0;
    output.reset();
    if (!path || path[0] == '\0') return sony2fuji::RenderStatus::InvalidArgument;
    if (isPreview && previewEdge == 0) return sony2fuji::RenderStatus::InvalidArgument;
    if (!regularFile(path)) return sony2fuji::RenderStatus::IoError;
    const auto detected = sony2fuji::detectFileKind(path);
    if (detected.status == SONY2FUJI_STATUS_IO_ERROR) return sony2fuji::RenderStatus::IoError;
    if (detected.kind == SONY2FUJI_FILE_KIND_RAW) return sony2fuji::RenderStatus::Unsupported;

    CFUnique<CFURLRef> url(CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(path), std::strlen(path), false));
    if (!url) return sony2fuji::RenderStatus::IoError;

    CFUnique<CGImageSourceRef> source(CGImageSourceCreateWithURL(url.get(), nullptr));
    if (!source) return sony2fuji::RenderStatus::ProcessingError;
    const CFStringRef type = CGImageSourceGetType(source.get());
    if (!supportedUTI(type)) return sony2fuji::RenderStatus::Unsupported;
    CFStringRef pngColorSpaceName = nullptr;
    if (equalUTI(type, CFSTR("public.png"))) {
        const auto status = pngColorMetadataStatus(path, &pngColorSpaceName);
        if (status != sony2fuji::RenderStatus::Ok) return status;
    }
    const size_t imageCount = CGImageSourceGetCount(source.get());
    const bool tiffPair = imageCount == 2 && equalUTI(type, CFSTR("public.tiff"));
    const int mpfCount = equalUTI(type, CFSTR("public.jpeg")) ?
        sony2fuji::inspectSdrJpegMpf(std::filesystem::u8path(path)) : 0;
    if (mpfCount < 0 || (imageCount != 1 && !tiffPair &&
        (mpfCount == 0 || imageCount != static_cast<size_t>(mpfCount))))
        return sony2fuji::RenderStatus::Unsupported;

    if (hasHDRGainMap(source.get())) return sony2fuji::RenderStatus::Unsupported;

    CFUnique<CFDictionaryRef> properties(CGImageSourceCopyPropertiesAtIndex(source.get(), 0, nullptr));
    if (!properties) return sony2fuji::RenderStatus::ProcessingError;

    int64_t width = 0, height = 0;
    if (!numberValue(properties.get(), kCGImagePropertyPixelWidth, &width) ||
        !numberValue(properties.get(), kCGImagePropertyPixelHeight, &height) ||
        width <= 0 || height <= 0) {
        return sony2fuji::RenderStatus::ProcessingError;
    }
    if (static_cast<uint64_t>(width) > kMaxDisplayPixels / static_cast<uint64_t>(height))
        return sony2fuji::RenderStatus::Unsupported;
    const uint64_t pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (pixels > kMaxDisplayPixels || width > std::numeric_limits<uint32_t>::max() / 4 ||
        height > std::numeric_limits<uint32_t>::max() / 4)
        return sony2fuji::RenderStatus::Unsupported;

    int64_t depth = 8;
    numberValue(properties.get(), kCGImagePropertyDepth, &depth);
    bool tiff16 = false;
    bool heifHighBit = false;
    const bool rgb16 = isHighBitRgbRaster(type, depth, tiff16, heifHighBit);
    if (depth != 8 && !rgb16) return sony2fuji::RenderStatus::Unsupported;
    if (tiffPair && (!tiff16 || !hasSigmaTIFFPreview(path, source.get(), properties.get(), width, height)))
        return sony2fuji::RenderStatus::Unsupported;

    int64_t orientation = 1;
    if (numberValue(properties.get(), kCGImagePropertyOrientation, &orientation)) {
        if (orientation == 0) orientation = 1;
        else if (orientation < 1 || orientation > 8) return sony2fuji::RenderStatus::Unsupported;
    }

    const bool swapAxes = orientation >= 5;
    const uint32_t sourceOrientedWidth = static_cast<uint32_t>(swapAxes ? height : width);
    const uint32_t sourceOrientedHeight = static_cast<uint32_t>(swapAxes ? width : height);
    const size_t bits = rgb16 ? 16 : 8;

    CFUnique<CGImageRef> image;
    bool orientationAlreadyApplied = false;
    if (isPreview && (!rgb16 || heifHighBit) && static_cast<uint64_t>(previewEdge) < static_cast<uint64_t>(std::max(width, height)) &&
        canUseBoundedThumbnailDecode(properties.get())) {
        const int maxPixelSize = static_cast<int>(previewEdge);
        CFUnique<CFNumberRef> maxSize(CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &maxPixelSize));
        if (!maxSize) return sony2fuji::RenderStatus::OutOfMemory;
        const void* keys[] = {
            kCGImageSourceCreateThumbnailFromImageAlways,
            kCGImageSourceCreateThumbnailWithTransform,
            kCGImageSourceThumbnailMaxPixelSize,
            kCGImageSourceShouldCacheImmediately
        };
        const void* values[] = {kCFBooleanTrue, kCFBooleanTrue, maxSize.get(), kCFBooleanTrue};
        CFUnique<CFDictionaryRef> options(CFDictionaryCreate(
            kCFAllocatorDefault, keys, values, 4,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
        if (!options) return sony2fuji::RenderStatus::OutOfMemory;
        gDisplayImageDecodeCount.fetch_add(1, std::memory_order_relaxed);
        image.reset(CGImageSourceCreateThumbnailAtIndex(source.get(), 0, options.get()));
        orientationAlreadyApplied = true;
    } else {
        const void* decodeKeys[] = {kCGImageSourceShouldCacheImmediately};
        const void* decodeValues[] = {kCFBooleanTrue};
        CFUnique<CFDictionaryRef> decodeOptions(CFDictionaryCreate(
            kCFAllocatorDefault, decodeKeys, decodeValues, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
        if (!decodeOptions) return sony2fuji::RenderStatus::OutOfMemory;
        gDisplayImageDecodeCount.fetch_add(1, std::memory_order_relaxed);
        image.reset(CGImageSourceCreateImageAtIndex(source.get(), 0, decodeOptions.get()));
    }
    if (!image) return sony2fuji::RenderStatus::ProcessingError;
    if (!validDecodedRasterBits(CGImageGetBitsPerComponent(image.get()), bits, depth, heifHighBit, isPreview) ||
        (CGImageGetBitmapInfo(image.get()) & kCGBitmapFloatComponents) != 0) {
        return sony2fuji::RenderStatus::Unsupported;
    }

    CGColorSpaceRef sourceSpace = CGImageGetColorSpace(image.get());
    if (!sourceSpace || CGColorSpaceGetModel(sourceSpace) != kCGColorSpaceModelRGB)
        return sony2fuji::RenderStatus::Unsupported;
    if (pngColorSpaceName) {
        // 旧版 ImageIO 若忽略 cICP，不能把非 sRGB 像素误当作 sRGB 接受。
        CFUnique<CGColorSpaceRef> expected(CGColorSpaceCreateWithName(pngColorSpaceName));
        if (!expected || !CFEqual(sourceSpace, expected.get())) return sony2fuji::RenderStatus::Unsupported;
    }
    if (isHDRColorSpace(sourceSpace)) return sony2fuji::RenderStatus::Unsupported;

    const bool hasProfile = CFDictionaryGetValue(properties.get(), kCGImagePropertyProfileName) != nullptr;
    if (!hasProfile && !pngColorSpaceName) {
        CFUnique<CGColorSpaceRef> sRGB(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
        if (!sRGB) return sony2fuji::RenderStatus::ProcessingError;
        CFUnique<CGImageRef> retagged(CGImageCreateCopyWithColorSpace(image.get(), sRGB.get()));
        if (!retagged) return sony2fuji::RenderStatus::ProcessingError;
        image = std::move(retagged);
    }

    const size_t imageWidth = CGImageGetWidth(image.get());
    const size_t imageHeight = CGImageGetHeight(image.get());
    const bool applyRotation = !orientationAlreadyApplied && orientation != 1;
    const bool swapImageAxes = !orientationAlreadyApplied && swapAxes;
    const size_t orientedImageWidth = swapImageAxes ? imageHeight : imageWidth;
    const size_t orientedImageHeight = swapImageAxes ? imageWidth : imageHeight;
    size_t outputWidth = orientedImageWidth;
    size_t outputHeight = orientedImageHeight;
    if (isPreview && !orientationAlreadyApplied) {
        uint32_t scaledWidth = 0, scaledHeight = 0;
        previewTargetSize(static_cast<uint32_t>(orientedImageWidth),
                          static_cast<uint32_t>(orientedImageHeight),
                          previewEdge, scaledWidth, scaledHeight);
        outputWidth = scaledWidth;
        outputHeight = scaledHeight;
    }
    const bool preserve16Bit = rgb16 && !isPreview;
    const size_t outputBits = preserve16Bit ? 16 : 8;
    const size_t pixelBytes = preserve16Bit ? 8 : 4;
    if (outputWidth == 0 || outputHeight == 0 || outputWidth > UINT32_MAX / pixelBytes ||
        static_cast<uint64_t>(outputWidth) > kMaxDisplayPixels / outputHeight)
        return sony2fuji::RenderStatus::Unsupported;
    const size_t stride = outputWidth * pixelBytes;
    if (outputHeight > std::numeric_limits<size_t>::max() / stride)
        return sony2fuji::RenderStatus::Unsupported;
    const size_t total = stride * outputHeight;
    std::unique_ptr<void, decltype(&std::free)> pixelsData(std::malloc(total), &std::free);
    if (!pixelsData) return sony2fuji::RenderStatus::OutOfMemory;

    CFUnique<CGColorSpaceRef> sRGB(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
    if (!sRGB) return sony2fuji::RenderStatus::ProcessingError;
    const CGBitmapInfo bitmapInfo = CGBitmapInfo(kCGImageAlphaPremultipliedLast) |
        CGBitmapInfo(preserve16Bit ? kCGBitmapByteOrder16Little : kCGBitmapByteOrder32Big);
    CFUnique<CGContextRef> context(CGBitmapContextCreate(
        pixelsData.get(), outputWidth, outputHeight, outputBits, stride, sRGB.get(), bitmapInfo));
    if (!context) return sony2fuji::RenderStatus::ProcessingError;
    const bool scaled = outputWidth != orientedImageWidth || outputHeight != orientedImageHeight;
    if (scaled || applyRotation) {
        CGContextSetInterpolationQuality(context.get(), scaled ? kCGInterpolationHigh : kCGInterpolationNone);
        if (scaled) {
            CGContextScaleCTM(context.get(),
                static_cast<CGFloat>(outputWidth) / static_cast<CGFloat>(orientedImageWidth),
                static_cast<CGFloat>(outputHeight) / static_cast<CGFloat>(orientedImageHeight));
        }
        if (applyRotation) {
            CGContextConcatCTM(context.get(), displayOrientation(orientation, imageWidth, imageHeight));
        }
    }
    const bool checkAlpha = hasAlpha(CGImageGetAlphaInfo(image.get()));
    CGContextSetBlendMode(context.get(), kCGBlendModeCopy);
    CGContextDrawImage(context.get(), CGRectMake(0, 0, imageWidth, imageHeight), image.get());
    context.reset();
    image.reset();

    const auto* bytes = static_cast<const uint8_t*>(pixelsData.get());
    if (checkAlpha) {
        for (size_t offset = pixelBytes - 1; offset < total; offset += pixelBytes) {
            if (bytes[offset] != 255 || (preserve16Bit && bytes[offset - 1] != 255))
                return sony2fuji::RenderStatus::Unsupported;
        }
    }

    output.data = pixelsData.release();
    output.sizeBytes = total;
    output.width = static_cast<uint32_t>(outputWidth);
    output.height = static_cast<uint32_t>(outputHeight);
    output.strideBytes = static_cast<uint32_t>(stride);
    output.format = preserve16Bit ? sony2fuji::PixelBufferFormat::RGBA16 : sony2fuji::PixelBufferFormat::RGBA8;
    if (orientedSourceWidth) *orientedSourceWidth = sourceOrientedWidth;
    if (orientedSourceHeight) *orientedSourceHeight = sourceOrientedHeight;
    return sony2fuji::RenderStatus::Ok;
}

#endif

}

namespace sony2fuji {

uint64_t displayImageDecodeCount() {
#if defined(__APPLE__)
    return gDisplayImageDecodeCount.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

void resetDisplayImageDecodeCount() {
#if defined(__APPLE__)
    gDisplayImageDecodeCount.store(0, std::memory_order_relaxed);
#endif
}

RenderStatus loadDisplayImage(const char* path, OwnedPixelBuffer& output) {
#if defined(__APPLE__)
    try {
        return loadDisplayImageApple(path, false, 0, output);
    } catch (const std::bad_alloc&) {
        output.reset();
        return RenderStatus::OutOfMemory;
    } catch (...) {
        output.reset();
        return RenderStatus::ProcessingError;
    }
#else
    output.reset();
    (void)path;
    return RenderStatus::Unsupported;
#endif
}

RenderStatus loadDisplayPreview(const char* path,
                                uint32_t edge,
                                OwnedPixelBuffer& output,
                                uint32_t* orientedSourceWidth,
                                uint32_t* orientedSourceHeight) {
#if defined(__APPLE__)
    try {
        return loadDisplayImageApple(path, true, edge, output, orientedSourceWidth, orientedSourceHeight);
    } catch (const std::bad_alloc&) {
        if (orientedSourceWidth) *orientedSourceWidth = 0;
        if (orientedSourceHeight) *orientedSourceHeight = 0;
        output.reset();
        return RenderStatus::OutOfMemory;
    } catch (...) {
        if (orientedSourceWidth) *orientedSourceWidth = 0;
        if (orientedSourceHeight) *orientedSourceHeight = 0;
        output.reset();
        return RenderStatus::ProcessingError;
    }
#else
    if (orientedSourceWidth) *orientedSourceWidth = 0;
    if (orientedSourceHeight) *orientedSourceHeight = 0;
    output.reset();
    (void)path;
    (void)edge;
    return RenderStatus::Unsupported;
#endif
}

RenderStatus loadDisplaySdrBase(const char*, uint32_t, OwnedPixelBuffer& output, uint32_t*, uint32_t*, bool&) {
    output.reset();
    return RenderStatus::Unsupported;
}

}

#include "codecs/raw/rendered_dng.h"

#include "base/atomic_output_transaction.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"
#include "base/simd_float.h"

#include <cstddef>
#include <cstdio>
#include <jpeglib.h>
#include <jerror.h>
#include <tiffio.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csetjmp>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace sony2fuji {
namespace {

constexpr uint16_t kLinearRaw = 34892;
constexpr uint32_t kWhiteLevel = std::numeric_limits<uint16_t>::max();
constexpr uint32_t kRowsPerStrip = 64;
constexpr uint64_t kMaxClassicTiffBytes = (uint64_t{1} << 32) - 1;
constexpr uint32_t kThumbnailLongEdge = 160;
constexpr int kPreviewJpegQuality = 95;

// The reservation covers the classic TIFF header/IFD, DNG value arrays, and
// the neutral XMP packet. It is deliberately conservative so libtiff never
// has to fall back to a BigTIFF layout after this preflight.
constexpr uint64_t kMetadataReservation = 64 * 1024;

// These are the D65 sRGB primaries adapted to the D50 PCS with Bradford, as
// defined by the rendered-DNG experiment. DNG stores the inverse in
// ColorMatrix1 and the forward matrix in ForwardMatrix1.
constexpr float kColorMatrix[9] = {
    3.1341358529001178f, -1.6173859980180429f, -0.49066221791109732f,
    -0.97879547655577737f, 1.9162543773959879f, 0.033442873390366848f,
    0.071955392557947362f, -0.22897675981518195f, 1.4053860351131175f,
};
constexpr float kForwardMatrix[9] = {
    0.43606574687426941f, 0.38515150959015992f, 0.1430784199651387f,
    0.22249317711056515f, 0.71688701309448266f, 0.060619809794952378f,
    0.013923921463169377f, 0.097081324231410165f, 0.71409935681588099f,
};

// Keep the neutral Adobe Camera Raw settings identical to the verified
// experiment. This prevents a second tone, sharpening, noise, or effects pass.
constexpr char kNeutralXmp[] =
    "<x:xmpmeta xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\" "
    "xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\" "
    "xmlns:x=\"adobe:ns:meta/\"><rdf:RDF><rdf:Description rdf:about=\"\" "
    "crs:Version=\"16.0\" crs:ProcessVersion=\"11.0\" crs:HasSettings=\"True\" "
    "crs:AlreadyApplied=\"False\" crs:WhiteBalance=\"As Shot\" crs:AutoTone=\"False\" "
    "crs:Exposure2012=\"0.00\" crs:Contrast2012=\"0\" crs:Highlights2012=\"0\" "
    "crs:Shadows2012=\"0\" crs:Whites2012=\"0\" crs:Blacks2012=\"0\" "
    "crs:Clarity2012=\"0\" crs:Texture=\"0\" crs:Dehaze=\"0\" crs:Vibrance=\"0\" "
    "crs:Saturation=\"0\" crs:Sharpness=\"0\" crs:LuminanceSmoothing=\"0\" "
    "crs:ColorNoiseReduction=\"0\" crs:VignetteAmount=\"0\" "
    "crs:PostCropVignetteAmount=\"0\" crs:GrainAmount=\"0\" "
    "crs:LensProfileEnable=\"0\" crs:AutoLateralCA=\"0\" "
    "crs:ToneCurveName2012=\"Linear\"><crs:ToneCurvePV2012><rdf:Seq>"
    "<rdf:li>0, 0</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq>"
    "</crs:ToneCurvePV2012><crs:ToneCurvePV2012Red><rdf:Seq>"
    "<rdf:li>0, 0</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq>"
    "</crs:ToneCurvePV2012Red><crs:ToneCurvePV2012Green><rdf:Seq>"
    "<rdf:li>0, 0</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq>"
    "</crs:ToneCurvePV2012Green><crs:ToneCurvePV2012Blue><rdf:Seq>"
    "<rdf:li>0, 0</rdf:li><rdf:li>255, 255</rdf:li></rdf:Seq>"
    "</crs:ToneCurvePV2012Blue></rdf:Description></rdf:RDF></x:xmpmeta>";

constexpr TIFFFieldInfo kCustomFields[] = {
    {TIFFTAG_COLORIMETRICREFERENCE, 1, 1, TIFF_SHORT, FIELD_CUSTOM, 1, 0,
     const_cast<char*>("ColorimetricReference")},
    {TIFFTAG_PROFILENAME, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_ASCII, FIELD_CUSTOM, 1, 0,
     const_cast<char*>("ProfileName")},
    {TIFFTAG_PROFILETONECURVE, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_FLOAT, FIELD_CUSTOM, 1, 1,
     const_cast<char*>("ProfileToneCurve")},
    {TIFFTAG_FORWARDMATRIX1, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_SRATIONAL, FIELD_CUSTOM, 1, 1,
     const_cast<char*>("ForwardMatrix1")},
    {TIFFTAG_BASELINEEXPOSUREOFFSET, 1, 1, TIFF_SRATIONAL, FIELD_CUSTOM, 1, 0,
     const_cast<char*>("BaselineExposureOffset")},
    {TIFFTAG_DEFAULTBLACKRENDER, 1, 1, TIFF_LONG, FIELD_CUSTOM, 1, 0,
     const_cast<char*>("DefaultBlackRender")},
    {TIFFTAG_PREVIEWAPPLICATIONNAME, TIFF_VARIABLE, TIFF_VARIABLE, TIFF_ASCII, FIELD_CUSTOM, 1, 0,
     const_cast<char*>("PreviewApplicationName")},
    {TIFFTAG_PREVIEWCOLORSPACE, 1, 1, TIFF_LONG, FIELD_CUSTOM, 1, 0,
     const_cast<char*>("PreviewColorSpace")},
};

bool registerCustomFields(TIFF* tif) {
    return TIFFMergeFieldInfo(tif, kCustomFields,
                              static_cast<uint32_t>(std::size(kCustomFields))) == 0;
}

uint16_t linear16(float encoded, const simd::SrgbTransferLut& srgbLut) noexcept {
    const float clamped = !(encoded > 0.0f) ? 0.0f : (encoded >= 1.0f ? 1.0f : encoded);
    const float lin = srgbLut.decode(clamped);
    return static_cast<uint16_t>(std::lround(static_cast<double>(lin) * kWhiteLevel));
}

bool validImage(const ImageData& image) {
    if (image.width <= 0 || image.height <= 0) return false;
    const uint64_t pixelCount = static_cast<uint64_t>(image.width) *
        static_cast<uint64_t>(image.height);
    if (pixelCount != image.pixels.size()) return false;
    if (pixelCount < 65536) {
        for (const RGB& pixel : image.pixels) {
            if (!std::isfinite(pixel.r) || !std::isfinite(pixel.g) || !std::isfinite(pixel.b)) {
                return false;
            }
        }
        return true;
    }
    std::atomic<bool> nonfinite{false};
    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            if (nonfinite.load(std::memory_order_relaxed)) return;
            const RGB& pixel = image.pixels[i];
            if (!std::isfinite(pixel.r) || !std::isfinite(pixel.g) || !std::isfinite(pixel.b)) {
                nonfinite.store(true, std::memory_order_relaxed);
                return;
            }
        }
    });
    return !nonfinite.load(std::memory_order_relaxed);
}

struct PreviewSize {
    uint32_t width;
    uint32_t height;
};

PreviewSize previewSize(uint32_t width, uint32_t height, uint32_t maxLongEdge) {
    const uint32_t longEdge = std::max(width, height);
    if (longEdge <= maxLongEdge) return {width, height};
    return {
        std::max(1u, static_cast<uint32_t>(static_cast<uint64_t>(width) * maxLongEdge / longEdge)),
        std::max(1u, static_cast<uint32_t>(static_cast<uint64_t>(height) * maxLongEdge / longEdge)),
    };
}

bool setPreviewFields(TIFF* tif, PreviewSize size, bool orientation) {
    bool ok = registerCustomFields(tif);
    ok = ok && TIFFSetField(tif, TIFFTAG_SUBFILETYPE, uint32_t{1});
    ok = ok && TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, size.width);
    ok = ok && TIFFSetField(tif, TIFFTAG_IMAGELENGTH, size.height);
    ok = ok && TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8});
    ok = ok && TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{3});
    ok = ok && TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t{COMPRESSION_JPEG});
    ok = ok && TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, uint16_t{PHOTOMETRIC_YCBCR});
    ok = ok && TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t{PLANARCONFIG_CONTIG});
    ok = ok && TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, size.height);
    ok = ok && TIFFSetField(tif, TIFFTAG_YCBCRSUBSAMPLING, uint16_t{2}, uint16_t{2});
    ok = ok && TIFFSetField(tif, TIFFTAG_YCBCRPOSITIONING, uint16_t{YCBCRPOSITION_CENTERED});
    float referenceBlackWhite[6] = {0, 255, 128, 255, 128, 255};
    ok = ok && TIFFSetField(tif, TIFFTAG_REFERENCEBLACKWHITE, referenceBlackWhite);
    if (orientation) ok = ok && TIFFSetField(tif, TIFFTAG_ORIENTATION, uint16_t{ORIENTATION_TOPLEFT});
    ok = ok && TIFFSetField(tif, TIFFTAG_XRESOLUTION, 1.0f);
    ok = ok && TIFFSetField(tif, TIFFTAG_YRESOLUTION, 1.0f);
    ok = ok && TIFFSetField(tif, TIFFTAG_RESOLUTIONUNIT, uint16_t{RESUNIT_NONE});
    ok = ok && TIFFSetField(tif, TIFFTAG_IMAGEDESCRIPTION, "Baked display-sRGB render; not sensor RAW.");
    ok = ok && TIFFSetField(tif, TIFFTAG_MAKE, "RawLab");
    ok = ok && TIFFSetField(tif, TIFFTAG_MODEL, "Rendered sRGB");
    ok = ok && TIFFSetField(tif, TIFFTAG_SOFTWARE, "RawLab rendered DNG");
    ok = ok && TIFFSetField(tif, TIFFTAG_PREVIEWAPPLICATIONNAME, "RawLab");
    ok = ok && TIFFSetField(tif, TIFFTAG_PREVIEWCOLORSPACE, uint32_t{2});
    return ok;
}

struct JpegError {
    jpeg_error_mgr manager{};
    std::jmp_buf jump;
};

struct JpegDestination {
    jpeg_destination_mgr manager{};
    TIFF* tif = nullptr;
    uint64_t* remaining = nullptr;
    bool tooLarge = false;
    bool ioError = false;
    std::array<JOCTET, 65536> buffer{};

    bool write(size_t count) {
        if (count > *remaining) {
            tooLarge = true;
            return false;
        }
        if (count && TIFFWriteRawStrip(tif, 0, buffer.data(), static_cast<tmsize_t>(count)) !=
                         static_cast<tmsize_t>(count)) {
            ioError = true;
            return false;
        }
        *remaining -= count;
        return true;
    }

    static void init(j_compress_ptr codec) {
        auto& dest = *reinterpret_cast<JpegDestination*>(codec->dest);
        dest.manager.next_output_byte = dest.buffer.data();
        dest.manager.free_in_buffer = dest.buffer.size();
    }

    static boolean flush(j_compress_ptr codec) {
        auto& dest = *reinterpret_cast<JpegDestination*>(codec->dest);
        if (!dest.write(dest.buffer.size())) ERREXIT(codec, JERR_FILE_WRITE);
        dest.manager.next_output_byte = dest.buffer.data();
        dest.manager.free_in_buffer = dest.buffer.size();
        return TRUE;
    }

    static void finish(j_compress_ptr codec) {
        auto& dest = *reinterpret_cast<JpegDestination*>(codec->dest);
        if (!dest.write(dest.buffer.size() - dest.manager.free_in_buffer))
            ERREXIT(codec, JERR_FILE_WRITE);
    }
};

class RowReader {
    const RenderedDNGRows& source_;
    uint32_t previous_ = UINT32_MAX;
    const RGB* pixels_ = nullptr;
public:
    const uint32_t width, height;
    explicit RowReader(const RenderedDNGRows& source) : source_(source), width(source.width), height(source.height) {}
    const RGB* row(uint32_t y) {
        if (y >= height) throw std::invalid_argument("DNG row is outside the rendered image");
        if (previous_ != y) {
            const RGB* pixels = source_.read(y);
            if (!pixels) throw std::invalid_argument("Missing rendered DNG row");
            for (uint32_t x = 0; x < width; ++x)
                if (!std::isfinite(pixels[x].r) || !std::isfinite(pixels[x].g) || !std::isfinite(pixels[x].b))
                    throw std::invalid_argument("Nonfinite rendered DNG row");
            pixels_ = pixels; previous_ = y;
        }
        return pixels_;
    }
};

void makePreviewRow(RowReader& image, PreviewSize size, uint32_t y, std::vector<uint8_t>& row) {
    const uint64_t sourceWidth = static_cast<uint64_t>(image.width);
    const uint64_t sourceHeight = static_cast<uint64_t>(image.height);
    if (sourceWidth == size.width && sourceHeight == size.height) {
        const RGB* pixels = image.row(y);
        for (uint32_t x = 0; x < size.width; ++x) {
            const RGB& pixel = pixels[x];
            const size_t offset = static_cast<size_t>(x) * 3;
            row[offset] = static_cast<uint8_t>(std::lround(std::clamp(pixel.r, 0.0f, 1.0f) * 255));
            row[offset + 1] = static_cast<uint8_t>(std::lround(std::clamp(pixel.g, 0.0f, 1.0f) * 255));
            row[offset + 2] = static_cast<uint8_t>(std::lround(std::clamp(pixel.b, 0.0f, 1.0f) * 255));
        }
        return;
    }

    // Integrate each output pixel's source area to avoid aliasing fine detail.
    // Coordinates use integer units of the destination dimensions, so partial
    // edge pixels receive their exact proportional weight.
    const uint64_t top = static_cast<uint64_t>(y) * sourceHeight;
    const uint64_t bottom = static_cast<uint64_t>(y + 1) * sourceHeight;
    const uint64_t firstY = top / size.height;
    const uint64_t endY = (bottom - 1) / size.height + 1;
    const double scale = 255.0 / static_cast<double>(sourceWidth * sourceHeight);
    std::vector<double> sums(size_t(size.width) * 3, 0);
    for (uint64_t sourceY = firstY; sourceY < endY; ++sourceY) {
        const RGB* pixels = image.row(uint32_t(sourceY));
        const uint64_t weightY = std::min(bottom, (sourceY + 1) * size.height) -
            std::max(top, sourceY * size.height);
        for (uint32_t x = 0; x < size.width; ++x) {
            const uint64_t left = static_cast<uint64_t>(x) * sourceWidth;
            const uint64_t right = static_cast<uint64_t>(x + 1) * sourceWidth;
            const uint64_t firstX = left / size.width;
            const uint64_t endX = (right - 1) / size.width + 1;
            for (uint64_t sourceX = firstX; sourceX < endX; ++sourceX) {
                const uint64_t weightX = std::min(right, (sourceX + 1) * size.width) -
                    std::max(left, sourceX * size.width);
                const double weight = static_cast<double>(weightX * weightY);
                const RGB& pixel = pixels[sourceX];
                sums[size_t(x) * 3] += std::clamp(pixel.r, 0.0f, 1.0f) * weight;
                sums[size_t(x) * 3 + 1] += std::clamp(pixel.g, 0.0f, 1.0f) * weight;
                sums[size_t(x) * 3 + 2] += std::clamp(pixel.b, 0.0f, 1.0f) * weight;
            }
        }
    }
    for (uint32_t x = 0; x < size.width; ++x) {
        const size_t offset = static_cast<size_t>(x) * 3;
        row[offset] = static_cast<uint8_t>(std::lround(std::clamp(sums[offset] * scale, 0.0, 255.0)));
        row[offset + 1] = static_cast<uint8_t>(std::lround(std::clamp(sums[offset + 1] * scale, 0.0, 255.0)));
        row[offset + 2] = static_cast<uint8_t>(std::lround(std::clamp(sums[offset + 2] * scale, 0.0, 255.0)));
    }
}

ErrorCode writeJpegPreview(TIFF* tif, RowReader& image, PreviewSize size, uint64_t& remaining) {
    struct State {
        jpeg_compress_struct codec{};
        JpegError error{};
        JpegDestination destination{};
        std::vector<uint8_t> row;
        ~State() { jpeg_destroy_compress(&codec); }
    };
    auto state = std::make_unique<State>();
    state->row.resize(static_cast<size_t>(size.width) * 3);
    state->codec.err = jpeg_std_error(&state->error.manager);
    state->error.manager.error_exit = [](j_common_ptr codec) {
        std::longjmp(reinterpret_cast<JpegError*>(codec->err)->jump, 1);
    };
    if (setjmp(state->error.jump)) {
        if (state->destination.tooLarge) return ErrorCode::ProcessingError;
        if (state->destination.ioError) return ErrorCode::IOError;
        return state->error.manager.msg_code == JERR_OUT_OF_MEMORY ? ErrorCode::OutOfMemory : ErrorCode::ProcessingError;
    }
    jpeg_create_compress(&state->codec);
    auto& dest = state->destination;
    dest.tif = tif;
    dest.remaining = &remaining;
    dest.manager.init_destination = JpegDestination::init;
    dest.manager.empty_output_buffer = JpegDestination::flush;
    dest.manager.term_destination = JpegDestination::finish;
    state->codec.dest = &dest.manager;
    state->codec.image_width = size.width;
    state->codec.image_height = size.height;
    state->codec.input_components = 3;
    state->codec.in_color_space = JCS_RGB;
    jpeg_set_defaults(&state->codec);
    jpeg_set_quality(&state->codec, kPreviewJpegQuality, TRUE);
    jpeg_start_compress(&state->codec, TRUE);
    constexpr size_t kCancelCheckPixels = 65536;
    size_t pixelsSinceCheck = 0;
    if (static_cast<uint64_t>(image.width) == size.width &&
        static_cast<uint64_t>(image.height) == size.height &&
        size.height > 0) {
        const uint32_t stripCap = std::min(kRowsPerStrip, size.height);
        std::vector<RGB> stripRgb(size_t(size.width) * stripCap);
        std::vector<uint8_t> stripOut(size_t(size.width) * 3u * stripCap);
        while (state->codec.next_scanline < size.height) {
            const uint32_t stripStart = state->codec.next_scanline;
            const uint32_t stripRows = std::min(stripCap, size.height - stripStart);
            for (uint32_t r = 0; r < stripRows; ++r) {
                pixelsSinceCheck += static_cast<size_t>(size.width);
                if (pixelsSinceCheck >= kCancelCheckPixels) {
                    pixelsSinceCheck = 0;
                    checkProcessingCancellation();
                }
                const RGB* pixels = image.row(stripStart + r);
                std::copy_n(pixels, size.width, stripRgb.data() + size_t(r) * size.width);
            }
            const size_t stripPixels = size_t(stripRows) * size.width;
            auto convertJpegRange = [&](size_t first, size_t last) {
                for (size_t i = first; i < last; ++i) {
                    const RGB& pixel = stripRgb[i];
                    const size_t offset = i * 3u;
                    stripOut[offset] = static_cast<uint8_t>(std::lround(std::clamp(pixel.r, 0.0f, 1.0f) * 255));
                    stripOut[offset + 1] = static_cast<uint8_t>(std::lround(std::clamp(pixel.g, 0.0f, 1.0f) * 255));
                    stripOut[offset + 2] = static_cast<uint8_t>(std::lround(std::clamp(pixel.b, 0.0f, 1.0f) * 255));
                }
            };
            if (stripPixels >= 65536) {
                parallelPixelRanges(stripPixels, convertJpegRange);
            } else {
                convertJpegRange(0, stripPixels);
            }
            for (uint32_t r = 0; r < stripRows; ++r) {
                JSAMPROW row = stripOut.data() + size_t(r) * size.width * 3u;
                jpeg_write_scanlines(&state->codec, &row, 1);
            }
        }
    } else {
        while (state->codec.next_scanline < size.height) {
            pixelsSinceCheck += static_cast<size_t>(size.width);
            if (pixelsSinceCheck >= kCancelCheckPixels) {
                pixelsSinceCheck = 0;
                checkProcessingCancellation();
            }
            makePreviewRow(image, size, state->codec.next_scanline, state->row);
            JSAMPROW row = state->row.data();
            jpeg_write_scanlines(&state->codec, &row, 1);
        }
    }
    jpeg_finish_compress(&state->codec);
    return ErrorCode::Success;
}

} // namespace

bool exceedsRenderedDngCapacity(uint32_t width, uint32_t height, uint64_t* remainingPreviewBytes) {
    if (remainingPreviewBytes) *remainingPreviewBytes = 0;
    const uint64_t rowSampleCount = static_cast<uint64_t>(width) * 3u;
    const uint64_t rowBytes = rowSampleCount * sizeof(uint16_t);
    if (rowSampleCount > std::numeric_limits<size_t>::max() ||
        rowSampleCount > std::vector<uint16_t>().max_size() ||
        rowBytes > static_cast<uint64_t>(std::numeric_limits<size_t>::max()) ||
        rowBytes > static_cast<uint64_t>(std::numeric_limits<tmsize_t>::max())) {
        return true;
    }
    if (rowBytes != 0 && static_cast<uint64_t>(height) >
            std::numeric_limits<uint64_t>::max() / rowBytes) {
        return true;
    }
    const uint64_t pixelBytes = rowBytes * static_cast<uint64_t>(height);
    const uint64_t stripCount =
        (static_cast<uint64_t>(height) + kRowsPerStrip - 1u) / kRowsPerStrip;
    const uint64_t stripTableBytes = stripCount * sizeof(uint32_t) * 2u;
    const uint64_t metadataBytes = kMetadataReservation + (sizeof(kNeutralXmp) - 1u);
    if (pixelBytes > kMaxClassicTiffBytes ||
        stripTableBytes > kMaxClassicTiffBytes - pixelBytes ||
        metadataBytes > kMaxClassicTiffBytes - pixelBytes - stripTableBytes) {
        return true;
    }
    if (remainingPreviewBytes) {
        *remainingPreviewBytes = kMaxClassicTiffBytes - pixelBytes - stripTableBytes - metadataBytes;
    }
    return false;
}

ErrorCode saveRenderedDNG(const ImageData& image, const std::string& filepath) {
    if (filepath.empty() || !validImage(image)) return ErrorCode::ProcessingError;
    return saveRenderedDNGRows({uint32_t(image.width), uint32_t(image.height), [&](uint32_t row) {
        return image.pixels.data() + size_t(row) * image.width;
    }}, filepath);
}

ErrorCode saveRenderedDNGRows(const RenderedDNGRows& source, const std::string& filepath,
    const std::function<void()>& beforePublish) {
    if (filepath.empty() || !source.width || !source.height || !source.read) return ErrorCode::ProcessingError;
    RowReader image(source);

    const uint32_t width = static_cast<uint32_t>(image.width);
    const uint32_t height = static_cast<uint32_t>(image.height);
    uint64_t previewBytesRemaining = 0;
    if (exceedsRenderedDngCapacity(width, height, &previewBytesRemaining))
        return ErrorCode::ProcessingError;

    const size_t rowSamples = static_cast<size_t>(width) * 3u;

    std::filesystem::path outputPath;
    try {
        outputPath = std::filesystem::u8path(filepath);
    } catch (...) {
        return ErrorCode::IOError;
    }

    AtomicOutputOptions txOptions;
    txOptions.stagingPrefix = ".rawlab-rendered-dng";
    txOptions.includeDestinationFilename = true;
    txOptions.modePolicy = OutputModePolicy::PreserveDestinationOrUmask;
    txOptions.rejectSymlinkTarget = false;
    txOptions.syncFile = false;
    txOptions.openReadWrite = true;
    txOptions.fileAttributeTemporary = true;
    AtomicOutputTransaction tx(outputPath, txOptions);
    struct TiffHandleGuard {
        AtomicOutputTransaction& tx;
        TIFF* tif = nullptr;
        ~TiffHandleGuard() { close(); }
        void close() noexcept {
            if (tif) {
                TIFFClose(tif);
                tif = nullptr;
                tx.markExternalOwnerClosed();
            }
        }
    } tiffGuard{tx};

    try {
        if (tx.begin() != AtomicOutputStatus::Ok) return ErrorCode::IOError;
#ifdef _WIN32
        HANDLE h = static_cast<HANDLE>(tx.releaseWin32HandleForExternalOwner());
        if (h == INVALID_HANDLE_VALUE) return ErrorCode::IOError;
        // Win32 libtiff expects the native HANDLE's significant 32 bits,
        // not a CRT descriptor produced by _open_osfhandle.
        TIFF* opened = TIFFFdOpen(static_cast<int>(reinterpret_cast<intptr_t>(h)),
                                  "rawlab-rendered-dng-staging", "w");
        if (!opened) {
            ::CloseHandle(h);
            tx.markExternalOwnerClosed();
            return ErrorCode::IOError;
        }
#else
        const int fd = tx.releasePosixFdForExternalOwner();
        if (fd < 0) return ErrorCode::IOError;
        TIFF* opened = TIFFFdOpen(fd, tx.stagingPath().c_str(), "w");
        if (!opened) {
            ::close(fd);
            tx.markExternalOwnerClosed();
            return ErrorCode::IOError;
        }
#endif
        tiffGuard.tif = opened;
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        return ErrorCode::IOError;
    }
    TIFF* tif = tiffGuard.tif;

    const PreviewSize thumbnail = previewSize(width, height, kThumbnailLongEdge);
    const PreviewSize fullPreview = previewSize(width, height, static_cast<uint32_t>(JPEG_MAX_DIMENSION));
    uint64_t subIfdOffsets[2] = {0, 0};
    bool ok = setPreviewFields(tif, thumbnail, true);
    ok = ok && TIFFSetField(tif, TIFFTAG_SUBIFD, uint16_t{2}, subIfdOffsets);

    uint8_t dngVersion[4] = {1, 4, 0, 0};
    uint16_t blackLevelRepeatDim[2] = {1, 1};
    float blackLevel[3] = {0, 0, 0};
    uint32_t whiteLevel[3] = {kWhiteLevel, kWhiteLevel, kWhiteLevel};
    float defaultScale[2] = {1, 1};
    float defaultCropOrigin[2] = {0, 0};
    float defaultCropSize[2] = {static_cast<float>(width), static_cast<float>(height)};
    float analogBalance[3] = {1, 1, 1};
    float asShotWhiteXY[2] = {0.3457f, 0.3585f};
    uint32_t activeArea[4] = {0, 0, height, width};
    float profileToneCurve[4] = {0, 0, 1, 1};
    const uint16_t colorimetricReference = 1;
    const float baselineExposure = 0;
    const float baselineNoise = 1;
    const float baselineSharpness = 1;
    const uint16_t calibrationIlluminant = 23;
    const double baselineExposureOffset = 0.0;
    const uint32_t defaultBlackRender = 1;

    const uint16_t count3 = 3;
    const uint16_t count9 = 9;
    ok = ok && TIFFSetField(tif, TIFFTAG_DNGVERSION, dngVersion);
    ok = ok && TIFFSetField(tif, TIFFTAG_DNGBACKWARDVERSION, dngVersion);
    ok = ok && TIFFSetField(tif, TIFFTAG_UNIQUECAMERAMODEL, "RawLab Rendered sRGB");
    ok = ok && TIFFSetField(tif, TIFFTAG_COLORMATRIX1, count9, kColorMatrix);
    ok = ok && TIFFSetField(tif, TIFFTAG_ANALOGBALANCE, count3, analogBalance);
    ok = ok && TIFFSetField(tif, TIFFTAG_ASSHOTWHITEXY, asShotWhiteXY);
    ok = ok && TIFFSetField(tif, TIFFTAG_BASELINEEXPOSURE, baselineExposure);
    ok = ok && TIFFSetField(tif, TIFFTAG_BASELINENOISE, baselineNoise);
    ok = ok && TIFFSetField(tif, TIFFTAG_BASELINESHARPNESS, baselineSharpness);
    ok = ok && TIFFSetField(tif, TIFFTAG_CALIBRATIONILLUMINANT1, calibrationIlluminant);
    ok = ok && TIFFSetField(tif, TIFFTAG_COLORIMETRICREFERENCE, colorimetricReference);
    ok = ok && TIFFSetField(tif, TIFFTAG_PROFILENAME, "RawLab Baked sRGB");
    ok = ok && TIFFSetField(tif, TIFFTAG_PROFILETONECURVE, count3 + 1, profileToneCurve);
    ok = ok && TIFFSetField(tif, TIFFTAG_FORWARDMATRIX1, count9, kForwardMatrix);
    ok = ok && TIFFSetField(tif, TIFFTAG_BASELINEEXPOSUREOFFSET, baselineExposureOffset);
    ok = ok && TIFFSetField(tif, TIFFTAG_DEFAULTBLACKRENDER, defaultBlackRender);

    const std::string_view xmp(kNeutralXmp, sizeof(kNeutralXmp) - 1);
    ok = ok && TIFFSetField(tif, TIFFTAG_XMLPACKET,
                            static_cast<uint32_t>(xmp.size()),
                            const_cast<char*>(xmp.data()));
    if (!ok) return ErrorCode::IOError;

    try {
        const ErrorCode result = writeJpegPreview(tif, image, thumbnail, previewBytesRemaining);
        if (result != ErrorCode::Success) return result;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        return ErrorCode::ProcessingError;
    }
    if (!TIFFWriteDirectory(tif)) return ErrorCode::IOError;

    ok = TIFFSetField(tif, TIFFTAG_SUBFILETYPE, uint32_t{0});
    ok = ok && TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width);
    ok = ok && TIFFSetField(tif, TIFFTAG_IMAGELENGTH, height);
    ok = ok && TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{16});
    ok = ok && TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{3});
    ok = ok && TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t{COMPRESSION_NONE});
    ok = ok && TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, uint16_t{kLinearRaw});
    ok = ok && TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t{PLANARCONFIG_CONTIG});
    ok = ok && TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, uint16_t{SAMPLEFORMAT_UINT});
    ok = ok && TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kRowsPerStrip);
    ok = ok && TIFFSetField(tif, TIFFTAG_BLACKLEVELREPEATDIM, blackLevelRepeatDim);
    ok = ok && TIFFSetField(tif, TIFFTAG_BLACKLEVEL, count3, blackLevel);
    ok = ok && TIFFSetField(tif, TIFFTAG_WHITELEVEL, count3, whiteLevel);
    ok = ok && TIFFSetField(tif, TIFFTAG_DEFAULTSCALE, defaultScale);
    ok = ok && TIFFSetField(tif, TIFFTAG_DEFAULTCROPORIGIN, defaultCropOrigin);
    ok = ok && TIFFSetField(tif, TIFFTAG_DEFAULTCROPSIZE, defaultCropSize);
    ok = ok && TIFFSetField(tif, TIFFTAG_ACTIVEAREA, activeArea);

    const uint32_t stripCap = std::min(kRowsPerStrip, height);
    std::vector<RGB> stripRgb;
    std::vector<uint16_t> stripOut;
    try {
        stripRgb.resize(static_cast<size_t>(width) * stripCap);
        stripOut.resize(rowSamples * stripCap);
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    }
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    try { if (ok) {
        constexpr size_t kCancelCheckPixels = 65536;
        size_t pixelsSinceCheck = 0;
        for (uint32_t stripStart = 0; stripStart < height && ok; stripStart += stripCap) {
            const uint32_t stripRows = std::min(stripCap, height - stripStart);
            for (uint32_t r = 0; r < stripRows; ++r) {
                pixelsSinceCheck += static_cast<size_t>(width);
                if (pixelsSinceCheck >= kCancelCheckPixels) {
                    pixelsSinceCheck = 0;
                    checkProcessingCancellation();
                }
                const RGB* pixels = image.row(stripStart + r);
                std::copy_n(pixels, width, stripRgb.data() + static_cast<size_t>(r) * width);
            }
            const size_t stripPixels = static_cast<size_t>(stripRows) * width;
            auto convertLinear16Range = [&](size_t first, size_t last) {
                for (size_t i = first; i < last; ++i) {
                    const RGB& pixel = stripRgb[i];
                    const size_t offset = i * 3u;
                    stripOut[offset] = linear16(pixel.r, srgbLut);
                    stripOut[offset + 1] = linear16(pixel.g, srgbLut);
                    stripOut[offset + 2] = linear16(pixel.b, srgbLut);
                }
            };
            if (stripPixels >= 65536) {
                parallelPixelRanges(stripPixels, convertLinear16Range);
            } else {
                convertLinear16Range(0, stripPixels);
            }
            for (uint32_t r = 0; r < stripRows && ok; ++r) {
                ok = TIFFWriteScanline(tif, stripOut.data() + static_cast<size_t>(r) * rowSamples, stripStart + r, 0) >= 0;
            }
        }
    } } catch (const ProcessingCancelled&) {
        throw;
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        return ErrorCode::ProcessingError;
    }

    if (ok) ok = TIFFFlushData(tif) == 1;
    if (ok) ok = TIFFWriteDirectory(tif) == 1;
    if (!ok) return ErrorCode::IOError;

    if (!setPreviewFields(tif, fullPreview, false)) return ErrorCode::IOError;
    try {
        const ErrorCode result = writeJpegPreview(tif, image, fullPreview, previewBytesRemaining);
        if (result != ErrorCode::Success) return result;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        return ErrorCode::ProcessingError;
    }
    if (!TIFFWriteDirectory(tif) || !TIFFFlush(tif)) return ErrorCode::IOError;
#ifndef _WIN32
    const int tiffFd = TIFFFileno(tif);
    if (tiffFd >= 0) {
        while (::fsync(tiffFd) < 0) {
            if (errno == EINTR) continue;
            return ErrorCode::IOError;
        }
    }
#else
    const HANDLE tiffHandle = reinterpret_cast<HANDLE>(static_cast<intptr_t>(TIFFFileno(tif)));
    if (tiffHandle != INVALID_HANDLE_VALUE && !::FlushFileBuffers(tiffHandle)) {
        return ErrorCode::IOError;
    }
#endif
    tiffGuard.close();
    // 提交点：编码完成后、替换目标文件之前再看一次取消。
    checkProcessingCancellation();
    if (beforePublish) beforePublish();
    try {
        if (tx.commit() != AtomicOutputStatus::Ok) return ErrorCode::IOError;
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        return ErrorCode::IOError;
    }
    return ErrorCode::Success;
}

} // namespace sony2fuji

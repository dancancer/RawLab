#include "sony2fuji/raw_processor.h"
#include "sony2fuji/pixel_limits.h"

#include "atomic_output_transaction.h"
#include "core/icc_profiles.h"
#include "core/tiff_encoder.h"
#include "core/sdr_memory_admission.h"
#include "parallel_pixels.h"
#include "processing_cancellation.h"
#include "quantize_dither.h"
#include "rendered_dng.h"

#include <algorithm>
#include <csetjmp>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <limits>
#include <new>
#include <system_error>
#include <vector>

#include <jerror.h>
#include <jpeglib.h>
#include <spng.h>

// ============================================================================
// ImageEncoder Implementation
// ============================================================================

namespace sony2fuji {

uint8_t ImageEncoder::floatToUint8(float value) {
    value = std::max(0.0f, std::min(1.0f, value));
    return static_cast<uint8_t>(value * 255.0f + 0.5f);
}

uint16_t ImageEncoder::floatToUint16(float value) {
    value = std::max(0.0f, std::min(1.0f, value));
    return static_cast<uint16_t>(value * 65535.0f + 0.5f);
}

ErrorCode ImageEncoder::saveImage(
    const ImageData& image,
    const std::string& filepath,
    OutputFormat format,
    int quality
) {
    return saveImage(image, filepath, format, quality, ExportColorSpace::sRGB);
}

ErrorCode ImageEncoder::saveImage(
    const ImageData& image,
    const std::string& filepath,
    OutputFormat format,
    int quality,
    ExportColorSpace colorSpace
) {
    switch (format) {
        case OutputFormat::JPEG:
            return saveJPEG(image, filepath, quality, colorSpace);
        case OutputFormat::PNG:
            return savePNG(image, filepath, nullptr, colorSpace);
        case OutputFormat::DNG:
            if (colorSpace != ExportColorSpace::sRGB) return ErrorCode::Unsupported;
            return saveRenderedDNG(image, filepath);
        case OutputFormat::TIFF: {
            TiffWriteOptions tiffOpts;
            tiffOpts.compression = TiffCompression::Deflate;
            tiffOpts.colorSpace = colorSpace;
            const TiffWriteStatus st = writeTiff16FromImageData(
                std::filesystem::u8path(filepath), image, tiffOpts);
            switch (st) {
                case TiffWriteStatus::Ok: return ErrorCode::Success;
                case TiffWriteStatus::Cancelled: throw ProcessingCancelled();
                case TiffWriteStatus::InvalidArgument: return ErrorCode::InvalidFormat;
                case TiffWriteStatus::Unsupported: return ErrorCode::Unsupported;
                case TiffWriteStatus::OutOfMemory: return ErrorCode::OutOfMemory;
                case TiffWriteStatus::PreCommitRejected:
                case TiffWriteStatus::IoError:
                default: return ErrorCode::IOError;
            }
        }
        default:
            return ErrorCode::InvalidFormat;
    }
}

namespace {

const std::vector<uint8_t>& cachedIccProfileBytes(ExportColorSpace cs) {
    static const std::vector<uint8_t> kSrgb = iccProfileBytes(ExportColorSpace::sRGB);
    static const std::vector<uint8_t> kP3 = iccProfileBytes(ExportColorSpace::DisplayP3);
    static const std::vector<uint8_t> kAdobe = iccProfileBytes(ExportColorSpace::AdobeRGB);
    static const std::vector<uint8_t> kProPhoto = iccProfileBytes(ExportColorSpace::ProPhotoRGB);
    switch (cs) {
        case ExportColorSpace::DisplayP3: return kP3;
        case ExportColorSpace::AdobeRGB: return kAdobe;
        case ExportColorSpace::ProPhotoRGB: return kProPhoto;
        case ExportColorSpace::sRGB:
        default:
            return kSrgb;
    }
}

// libjpeg-turbo 扫描线编码器：写入 EncodedStagingFile 的暂存 FILE（stdio 目标管理器），
// 取消信号在扫描线边界即时中止（ProcessingCancelled 沿栈展开，析构删 .tmp），
// ERREXIT 经 setjmp 分类为 IO/内存/处理错误；流式写出，无整帧偏移量索引。
struct TurboJpegEncoder {
    jpeg_compress_struct codec{};
    jpeg_error_mgr manager{};
    std::jmp_buf jump{};
    std::FILE* file = nullptr;
    bool outOfMemory = false;

    explicit TurboJpegEncoder(std::FILE* destination) : file(destination) {}
    ~TurboJpegEncoder() { jpeg_destroy_compress(&codec); }

    static void fail(j_common_ptr codec) {
        auto* self = reinterpret_cast<TurboJpegEncoder*>(
            reinterpret_cast<char*>(codec->err) - offsetof(TurboJpegEncoder, manager));
        self->outOfMemory = codec->err->msg_code == JERR_OUT_OF_MEMORY;
        std::longjmp(self->jump, 1);
    }

    // 返回 false 表示 libjpeg 报错：按 outOfMemory 或 FILE 错误位分类。
    bool encode(int width, int height, const uint8_t* data, int quality, ExportColorSpace colorSpace) {
        const auto& icc = cachedIccProfileBytes(colorSpace);
        if (icc.empty()) return false;
        codec.err = jpeg_std_error(&manager);
        manager.error_exit = &TurboJpegEncoder::fail;
        if (setjmp(jump) != 0) return false;
        jpeg_create_compress(&codec);
        jpeg_stdio_dest(&codec, file);
        codec.image_width = static_cast<JDIMENSION>(width);
        codec.image_height = static_cast<JDIMENSION>(height);
        codec.input_components = 3;
        codec.in_color_space = JCS_RGB;
        jpeg_set_defaults(&codec);
        const int effectiveQuality = std::clamp(quality, 1, 100);
        // 基线表，与旧 stb 写出同语义。
        jpeg_set_quality(&codec, effectiveQuality, TRUE);
        // stb 参考语义：q<=90 用 4:2:0，q>90 用 4:4:4；对齐采样因子，
        // 避免高质量导出的色彩细节相对旧管线回退。
        const bool subsample = effectiveQuality <= 90;
        codec.comp_info[0].h_samp_factor = subsample ? 2 : 1;
        codec.comp_info[0].v_samp_factor = subsample ? 2 : 1;
        for (int component = 1; component < codec.num_components; ++component) {
            codec.comp_info[component].h_samp_factor = 1;
            codec.comp_info[component].v_samp_factor = 1;
        }
        jpeg_start_compress(&codec, TRUE);
        jpeg_write_icc_profile(&codec, icc.data(), static_cast<unsigned int>(icc.size()));
        // 行首指针用 size_t 步长：>2GiB 输入缓冲（约 715.8MP 上限 × 3B）无 int 溢出。
        const size_t rowBytes = static_cast<size_t>(width) * 3u;
        while (codec.next_scanline < static_cast<JDIMENSION>(height)) {
            checkProcessingCancellation();
            JSAMPROW row = const_cast<JSAMPLE*>(data) + static_cast<size_t>(codec.next_scanline) * rowBytes;
            jpeg_write_scanlines(&codec, &row, 1);
        }
        jpeg_finish_compress(&codec);
        return true;
    }
};

} // namespace
static_assert(JPEG_MAX_DIMENSION == kMaxJpegSide, "libjpeg-turbo dimension ceiling matches SDR JPEG contract");
ErrorCode ImageEncoder::saveJPEG(
    const ImageData& image,
    const std::string& filepath,
    int quality
) {
    return saveJPEG(image, filepath, quality, ExportColorSpace::sRGB);
}

ErrorCode ImageEncoder::saveJPEG(
    const ImageData& image,
    const std::string& filepath,
    int quality,
    ExportColorSpace colorSpace
) {
    if (!validExportColorSpace(colorSpace)) {
        return ErrorCode::InvalidFormat;
    }
    if (filepath.empty() || filepath.find('\0') != std::string::npos ||
        image.width <= 0 || image.height <= 0 ||
        image.width > kMaxJpegSide || image.height > kMaxJpegSide ||
        image.pixels.empty() ||
        image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return ErrorCode::ProcessingError;
    }

    const uint64_t rgbBytes =
        static_cast<uint64_t>(image.width) * static_cast<uint64_t>(image.height) * 3u;
    if (rgbBytes > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        return ErrorCode::ProcessingError;
    }

    std::filesystem::path destination;
    try {
#ifdef _WIN32
        destination = std::filesystem::u8path(filepath);
#else
        destination = std::filesystem::path(filepath);
#endif
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        return ErrorCode::IOError;
    }

    std::error_code directoryError;
    if (!destination.has_filename() || std::filesystem::is_directory(destination, directoryError)) {
        std::cerr << "保存 JPEG 失败: " << filepath << std::endl;
        return ErrorCode::IOError;
    }

    try {
        const size_t pixelCount =
            static_cast<size_t>(image.width) * static_cast<size_t>(image.height);
        admitSdrMemory(sdrFrameBytes(
            static_cast<uint64_t>(image.width),
            static_cast<uint64_t>(image.height),
            3u));
        std::vector<uint8_t> data(pixelCount * 3);

        parallelRowRanges(image.height, image.width, [&](int firstRow, int lastRow) {
            for (int y = firstRow; y < lastRow; ++y) {
                const size_t rowBase = static_cast<size_t>(y) * static_cast<size_t>(image.width);
                for (int x = 0; x < image.width; ++x) {
                    const size_t index = rowBase + static_cast<size_t>(x);
                    const auto& pixel = image.pixels[index];
                    data[index * 3 + 0] = quantizeFloatToUint8Dithered(pixel.r, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                    data[index * 3 + 1] = quantizeFloatToUint8Dithered(pixel.g, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                    data[index * 3 + 2] = quantizeFloatToUint8Dithered(pixel.b, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                }
            }
        });

        AtomicOutputOptions txOptions;
        txOptions.stagingPrefix = ".rawlab-jpeg";
        txOptions.modePolicy = OutputModePolicy::PreserveDestinationOrUmask;
        txOptions.rejectSymlinkTarget = false;
        txOptions.syncFile = true;
        AtomicOutputTransaction staging(destination, txOptions);
        std::FILE* stagingFile = nullptr;
        if (staging.begin() != AtomicOutputStatus::Ok || !(stagingFile = staging.openStdioWrite())) {
            std::cerr << "保存 JPEG 失败: " << filepath << std::endl;
            return ErrorCode::IOError;
        }

        TurboJpegEncoder encoder(stagingFile);
        if (!encoder.encode(image.width, image.height, data.data(), quality, colorSpace)) {
            std::cerr << "保存 JPEG 失败: " << filepath << std::endl;
            if (encoder.outOfMemory) return ErrorCode::OutOfMemory;
            return std::ferror(stagingFile) != 0 ? ErrorCode::IOError : ErrorCode::ProcessingError;
        }
        // 提交点：编码完成后、替换目标文件之前再看一次取消。
        checkProcessingCancellation();
        if (staging.commit() != AtomicOutputStatus::Ok) {
            std::cerr << "保存 JPEG 失败: " << filepath << std::endl;
            return ErrorCode::IOError;
        }
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const hdr::Error&) {
        return ErrorCode::OutOfMemory;
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        std::cerr << "保存 JPEG 失败: " << filepath << std::endl;
        return ErrorCode::IOError;
    }

    std::cout << "成功保存: " << filepath << std::endl;
    return ErrorCode::Success;
}

ErrorCode ImageEncoder::savePNG(
    const ImageData& image,
    const std::string& filepath,
    const PngMetadata* metadata
) {
    return savePNG(image, filepath, metadata, ExportColorSpace::sRGB);
}

ErrorCode ImageEncoder::savePNG(
    const ImageData& image,
    const std::string& filepath,
    const PngMetadata* metadata,
    ExportColorSpace colorSpace
) {
    if (!validExportColorSpace(colorSpace)) {
        return ErrorCode::InvalidFormat;
    }
    if (filepath.empty() || filepath.find('\0') != std::string::npos ||
        image.width <= 0 || image.height <= 0 ||
        image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return ErrorCode::ProcessingError;
    }

    const uint64_t rowBytes64 = static_cast<uint64_t>(image.width) * 3u * sizeof(uint16_t);
    if (rowBytes64 > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        return ErrorCode::OutOfMemory;
    }

    std::filesystem::path destination;
    try {
#ifdef _WIN32
        destination = std::filesystem::u8path(filepath);
#else
        destination = std::filesystem::path(filepath);
#endif
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        return ErrorCode::IOError;
    }
    std::error_code directoryError;
    if (!destination.has_filename() || std::filesystem::is_directory(destination, directoryError)) {
        return ErrorCode::IOError;
    }

    try {
        AtomicOutputOptions txOptions;
        txOptions.stagingPrefix = ".rawlab-png";
        txOptions.modePolicy = OutputModePolicy::PreserveDestinationOrUmask;
        txOptions.rejectSymlinkTarget = false;
        txOptions.syncFile = true;
        AtomicOutputTransaction staging(destination, txOptions);
        std::FILE* stagingFile = nullptr;
        if (staging.begin() != AtomicOutputStatus::Ok || !(stagingFile = staging.openStdioWrite())) {
            return ErrorCode::IOError;
        }

        struct SpngEncoderGuard {
            spng_ctx* ctx = nullptr;
            explicit SpngEncoderGuard(spng_ctx* c) : ctx(c) {}
            ~SpngEncoderGuard() {
                if (ctx) spng_ctx_free(ctx);
            }
        };
        spng_ctx* ctx = spng_ctx_new(SPNG_CTX_ENCODER);
        if (!ctx) return ErrorCode::OutOfMemory;
        SpngEncoderGuard ctxGuard(ctx);

        auto mapSpngError = [&](int err) -> ErrorCode {
            if (std::ferror(stagingFile) != 0) return ErrorCode::IOError;
            if (err == SPNG_EMEM) return ErrorCode::OutOfMemory;
            return ErrorCode::ProcessingError;
        };

        if (int err = spng_set_png_file(ctx, stagingFile); err != 0) {
            return mapSpngError(err);
        }

        spng_ihdr ihdr{};
        ihdr.width = static_cast<uint32_t>(image.width);
        ihdr.height = static_cast<uint32_t>(image.height);
        ihdr.bit_depth = 16;
        ihdr.color_type = SPNG_COLOR_TYPE_TRUECOLOR;
        if (int err = spng_set_ihdr(ctx, &ihdr); err != 0) {
            return mapSpngError(err);
        }

        if (int err = spng_set_option(ctx, SPNG_FILTER_CHOICE, SPNG_FILTER_CHOICE_SUB); err != 0) {
            return mapSpngError(err);
        }
        if (int err = spng_set_option(ctx, SPNG_IMG_COMPRESSION_LEVEL, 1); err != 0) {
            return mapSpngError(err);
        }

        std::vector<uint8_t> pngIccStorage;
        const std::vector<uint8_t>* customIcc = (metadata && !metadata->iccProfile.empty())
            ? &metadata->iccProfile
            : nullptr;
        const char* customProfileName = (metadata && !metadata->iccProfileName.empty())
            ? metadata->iccProfileName.c_str()
            : "ICC Profile";
        if (!applyPngColorProfile(ctx, colorSpace, pngIccStorage, customIcc, customProfileName)) {
            return ErrorCode::ProcessingError;
        }

        if (metadata && !metadata->exif.empty()) {
            spng_exif exif{};
            exif.length = metadata->exif.size();
            exif.data = reinterpret_cast<char*>(const_cast<uint8_t*>(metadata->exif.data()));
            if (int err = spng_set_exif(ctx, &exif); err != 0) {
                return mapSpngError(err);
            }
        }

        if (int err = spng_encode_image(
                ctx, nullptr, 0, SPNG_FMT_PNG, SPNG_ENCODE_PROGRESSIVE | SPNG_ENCODE_FINALIZE);
            err != 0) {
            return mapSpngError(err);
        }

        std::vector<uint16_t> row(static_cast<size_t>(image.width) * 3u);
        const size_t rowBytes = static_cast<size_t>(rowBytes64);
        constexpr size_t kCancelCheckPixels = 65536;
        size_t pixelsSinceCheck = 0;
        for (int y = 0; y < image.height; ++y) {
            pixelsSinceCheck += static_cast<size_t>(image.width);
            if (pixelsSinceCheck >= kCancelCheckPixels) {
                pixelsSinceCheck = 0;
                checkProcessingCancellation();
            }
            for (int x = 0; x < image.width; ++x) {
                const auto& p = image.at(x, y);
                const size_t base = static_cast<size_t>(x) * 3u;
                row[base + 0] = floatToUint16(p.r);
                row[base + 1] = floatToUint16(p.g);
                row[base + 2] = floatToUint16(p.b);
            }
            const int err = spng_encode_row(ctx, row.data(), rowBytes);
            const bool lastRow = (y == image.height - 1);
            const bool rowOk = lastRow ? (err == SPNG_EOI || err == 0) : (err == 0);
            if (!rowOk) {
                return mapSpngError(err);
            }
        }

        if (std::fflush(stagingFile) != 0 || std::ferror(stagingFile) != 0) {
            return ErrorCode::IOError;
        }
        // 提交点：编码完成后、替换目标文件之前再看一次取消。
        checkProcessingCancellation();
        if (staging.commit() != AtomicOutputStatus::Ok) return ErrorCode::IOError;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const hdr::Error&) {
        return ErrorCode::OutOfMemory;
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        return ErrorCode::IOError;
    }

    return ErrorCode::Success;
}

} // namespace sony2fuji

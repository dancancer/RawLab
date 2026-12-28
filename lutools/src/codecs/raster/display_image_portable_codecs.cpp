#include "codecs/raster/display_image_portable_internal.h"
#include "codecs/hdr/jpeg_mpf.h"

#include <jpeglib.h>
#include <jerror.h>
#include <spng.h>

#include <algorithm>
#include <array>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <vector>

namespace sony2fuji::portable_raster {
namespace {

uint16_t readU16BE(const uint8_t* data) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(data[0]) << 8) | data[1]);
}

uint32_t readU32BE(const uint8_t* data) noexcept {
    return (static_cast<uint32_t>(data[0]) << 24) |
           (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) |
           static_cast<uint32_t>(data[3]);
}

struct JpegMetadata {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t orientation = 1;
    bool orientationSpecified = false;
    bool primaryGainMap = false;
    bool hasIccMarker = false;
    std::vector<uint8_t> iccProfile;
    std::vector<uint8_t> exifFallbackIcc;
};

struct IccSegmentCollector {
    uint8_t totalSegments = 0;
    std::vector<std::vector<uint8_t>> segments;
    std::vector<bool> seen;

    RenderStatus add(const uint8_t* payload, size_t size) {
        if (size < 14) return RenderStatus::Unsupported;
        const uint8_t seq = payload[12];
        const uint8_t total = payload[13];
        if (seq == 0 || total == 0 || seq > total) return RenderStatus::Unsupported;
        if (totalSegments == 0) {
            totalSegments = total;
            segments.resize(total);
            seen.assign(total, false);
        } else if (total != totalSegments) {
            return RenderStatus::Unsupported;
        }
        const size_t idx = static_cast<size_t>(seq - 1);
        if (seen[idx]) return RenderStatus::Unsupported;
        seen[idx] = true;
        segments[idx].assign(payload + 14, payload + size);
        return RenderStatus::Ok;
    }

    RenderStatus finalize(std::vector<uint8_t>& out) const {
        if (totalSegments == 0) return RenderStatus::Ok;
        size_t totalBytes = 0;
        for (size_t i = 0; i < totalSegments; ++i) {
            if (!seen[i]) return RenderStatus::Unsupported;
            if (segments[i].size() > kMetadataChunkLimit - totalBytes) return RenderStatus::Unsupported;
            totalBytes += segments[i].size();
        }
        out.clear();
        out.reserve(totalBytes);
        for (const auto& part : segments) {
            out.insert(out.end(), part.begin(), part.end());
        }
        return RenderStatus::Ok;
    }
};

RenderStatus scanJpegHeaders(const char* path, JpegMetadata& meta) {
    std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
    if (!file) return RenderStatus::IoError;
    uint8_t soi[2]{};
    if (!file.read(reinterpret_cast<char*>(soi), 2) || soi[0] != 0xff || soi[1] != 0xd8) {
        return RenderStatus::ProcessingError;
    }

    IccSegmentCollector iccCollector;
    size_t metadataBytes = 0;
    bool seenFrame = false;

    while (file) {
        int prefix = file.get();
        while (prefix != EOF && prefix != 0xff) prefix = file.get();
        if (prefix == EOF) return RenderStatus::ProcessingError;
        int marker = file.get();
        while (marker == 0xff) marker = file.get();
        if (marker == EOF) return RenderStatus::ProcessingError;

        if (marker == 0xda || marker == 0xd9) {
            if (!seenFrame) return RenderStatus::ProcessingError;
            return iccCollector.finalize(meta.iccProfile);
        }
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (marker == 0x00 || marker < 0xc0) return RenderStatus::ProcessingError;

        uint8_t lenBytes[2]{};
        if (!file.read(reinterpret_cast<char*>(lenBytes), 2)) return RenderStatus::ProcessingError;
        const uint16_t length = readU16BE(lenBytes);
        if (length < 2) return RenderStatus::ProcessingError;
        const size_t payloadLen = static_cast<size_t>(length - 2);

        const bool isFrame = marker >= 0xc0 && marker <= 0xcf &&
                             marker != 0xc4 && marker != 0xc8 && marker != 0xcc;
        if (isFrame) {
            if (seenFrame || payloadLen < 6) return RenderStatus::ProcessingError;
            if (marker != 0xc0 && marker != 0xc1 && marker != 0xc2) return RenderStatus::Unsupported;
            uint8_t sof[6]{};
            if (!file.read(reinterpret_cast<char*>(sof), 6)) return RenderStatus::ProcessingError;
            const uint8_t precision = sof[0];
            const uint16_t height = readU16BE(sof + 1);
            const uint16_t width = readU16BE(sof + 3);
            const uint8_t components = sof[5];
            if (precision != 8 || components != 3) return RenderStatus::Unsupported;
            if (width == 0 || height == 0 || payloadLen != 6u + static_cast<size_t>(components) * 3u) {
                return RenderStatus::ProcessingError;
            }
            if (static_cast<uint64_t>(width) > kMaxDisplayPixels / height) {
                return RenderStatus::Unsupported;
            }
            file.seekg(static_cast<std::streamoff>(payloadLen - 6), std::ios::cur);
            if (!file) return RenderStatus::ProcessingError;
            meta.width = width;
            meta.height = height;
            seenFrame = true;
            continue;
        }

        if (marker >= 0xe0 && marker <= 0xef) {
            if (payloadLen > kMetadataChunkLimit - metadataBytes) return RenderStatus::Unsupported;
            metadataBytes += payloadLen;
            std::vector<uint8_t> payload(payloadLen);
            if (payloadLen > 0 && !file.read(reinterpret_cast<char*>(payload.data()),
                                             static_cast<std::streamsize>(payloadLen))) {
                return RenderStatus::ProcessingError;
            }
            if (marker == 0xe2 && equalBytes(payload.data(), payload.size(), "ICC_PROFILE\0", 12)) {
                meta.hasIccMarker = true;
                const auto st = iccCollector.add(payload.data(), payload.size());
                if (st != RenderStatus::Ok) return st;
            }
            if (marker == 0xe2 && containsInsensitive(payload.data(), payload.size(), "urn:iso:std:iso:ts:21496")) {
                meta.primaryGainMap = true;
            }
            if (marker == 0xe1 && equalBytes(payload.data(), payload.size(), "Exif\0\0", 6)) {
                uint32_t ori = 1;
                bool spec = false;
                std::vector<uint8_t> fallbackIcc;
                const auto st = parseExifMetadata(payload.data() + 6, payload.size() - 6, ori, spec, fallbackIcc);
                if (st != RenderStatus::Ok) return st;
                if (spec && !meta.orientationSpecified) {
                    meta.orientation = ori;
                    meta.orientationSpecified = true;
                }
                if (!fallbackIcc.empty() && meta.exifFallbackIcc.empty()) {
                    meta.exifFallbackIcc = std::move(fallbackIcc);
                }
            }
            if (marker == 0xe1 &&
                equalBytes(payload.data(), payload.size(), "http://ns.adobe.com/xap/1.0/\0", 29) &&
                hasGainMapXmpMarker(payload.data(), payload.size())) {
                meta.primaryGainMap = true;
            }
            continue;
        }

        file.seekg(static_cast<std::streamoff>(payloadLen), std::ios::cur);
        if (!file) return RenderStatus::ProcessingError;
    }
    return RenderStatus::ProcessingError;
}

struct JpegErrorMgr {
    jpeg_error_mgr pub{};
    std::jmp_buf jmp{};
    int lastCode = 0;
};

struct JpegDecodeState {
    jpeg_decompress_struct cinfo{};
    JpegErrorMgr jerr{};
    std::unique_ptr<FILE, decltype(&std::fclose)> file{nullptr, std::fclose};
    std::vector<uint8_t> scanline;
    OwnedPixelBuffer rawRgba;
    ~JpegDecodeState() { jpeg_destroy_decompress(&cinfo); }
};

uint32_t chooseJpegScaleNum(uint32_t srcW, uint32_t srcH, uint32_t preTargetW, uint32_t preTargetH) noexcept {
    if (std::min(srcW, srcH) < 512) return 8;
    for (uint32_t num = 1; num < 8; ++num) {
        const uint32_t scaledW = (srcW * num + 7u) / 8u;
        const uint32_t scaledH = (srcH * num + 7u) / 8u;
        if (scaledW >= preTargetW && scaledH >= preTargetH) return num;
    }
    return 8;
}

RenderStatus decodeJpegPixels(const char* path,
                              const JpegMetadata& meta,
                              bool isPreview,
                              uint32_t previewEdge,
                              OwnedPixelBuffer& outRawRgba) {
    auto state = std::make_unique<JpegDecodeState>();
    state->file.reset(std::fopen(path, "rb"));
    if (!state->file) return RenderStatus::IoError;

    state->cinfo.err = jpeg_std_error(&state->jerr.pub);
    state->jerr.pub.error_exit = [](j_common_ptr ptr) {
        auto* mgr = reinterpret_cast<JpegErrorMgr*>(ptr->err);
        mgr->lastCode = ptr->err->msg_code;
        std::longjmp(mgr->jmp, 1);
    };
    state->jerr.pub.output_message = [](j_common_ptr) {};

    if (setjmp(state->jerr.jmp) != 0) {
        return state->jerr.lastCode == JERR_OUT_OF_MEMORY
            ? RenderStatus::OutOfMemory
            : RenderStatus::ProcessingError;
    }

    jpeg_create_decompress(&state->cinfo);
    jpeg_stdio_src(&state->cinfo, state->file.get());
    if (jpeg_read_header(&state->cinfo, TRUE) != JPEG_HEADER_OK) {
        return RenderStatus::ProcessingError;
    }
    if (state->cinfo.num_components != 3 ||
        state->cinfo.jpeg_color_space == JCS_CMYK ||
        state->cinfo.jpeg_color_space == JCS_YCCK ||
        state->cinfo.jpeg_color_space == JCS_GRAYSCALE) {
        return RenderStatus::Unsupported;
    }
    if (state->cinfo.image_width == 0 || state->cinfo.image_height == 0 ||
        static_cast<uint64_t>(state->cinfo.image_width) > kMaxDisplayPixels / state->cinfo.image_height) {
        return RenderStatus::Unsupported;
    }

    state->cinfo.out_color_space = JCS_RGB;
    state->cinfo.dct_method = JDCT_ISLOW;

    if (isPreview && previewEdge > 0) {
        const bool swapAxes = meta.orientation >= 5;
        const uint32_t orientedW = swapAxes ? state->cinfo.image_height : state->cinfo.image_width;
        const uint32_t orientedH = swapAxes ? state->cinfo.image_width : state->cinfo.image_height;
        uint32_t targetW = orientedW, targetH = orientedH;
        previewTargetSize(orientedW, orientedH, previewEdge, targetW, targetH);
        const uint32_t preW = swapAxes ? targetH : targetW;
        const uint32_t preH = swapAxes ? targetW : targetH;
        const uint32_t scaleNum = chooseJpegScaleNum(state->cinfo.image_width, state->cinfo.image_height, preW, preH);
        if (scaleNum < 8) {
            state->cinfo.scale_num = scaleNum;
            state->cinfo.scale_denom = 8;
        }
    }

    jpeg_calc_output_dimensions(&state->cinfo);
    const uint32_t outW = state->cinfo.output_width;
    const uint32_t outH = state->cinfo.output_height;
    const auto allocStatus = allocatePixelBuffer(outW, outH, PixelBufferFormat::RGBA8, state->rawRgba);
    if (allocStatus != RenderStatus::Ok) return allocStatus;
    state->scanline.resize(static_cast<size_t>(outW) * 3u);

    incrementDisplayImageDecodeCount();
    jpeg_start_decompress(&state->cinfo);

    auto* dstBase = static_cast<uint8_t*>(state->rawRgba.data);
    while (state->cinfo.output_scanline < outH) {
        const uint32_t y = state->cinfo.output_scanline;
        JSAMPROW rowPtr = state->scanline.data();
        if (jpeg_read_scanlines(&state->cinfo, &rowPtr, 1) != 1) {
            return RenderStatus::ProcessingError;
        }
        uint8_t* dst = dstBase + static_cast<size_t>(y) * state->rawRgba.strideBytes;
        const uint8_t* src = state->scanline.data();
        for (uint32_t x = 0; x < outW; ++x) {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
            dst[3] = 255;
            src += 3;
            dst += 4;
        }
    }
    jpeg_finish_decompress(&state->cinfo);
    outRawRgba = std::move(state->rawRgba);
    return RenderStatus::Ok;
}

struct PngMetadata {
    uint32_t width = 0;
    uint32_t height = 0;
    uint8_t bitDepth = 0;
    uint8_t colorType = 0;
    uint32_t orientation = 1;
    bool orientationSpecified = false;
    bool hasIccp = false;
    CicpColorSpace cicp = CicpColorSpace::None;
};

RenderStatus scanPngChunks(const char* path, PngMetadata& meta) {
    std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
    if (!file) return RenderStatus::IoError;
    static constexpr uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    uint8_t sig[8]{};
    if (!file.read(reinterpret_cast<char*>(sig), 8) || std::memcmp(sig, kSig, 8) != 0) {
        return RenderStatus::ProcessingError;
    }

    bool seenHeader = false;
    bool seenEnd = false;
    size_t metadataBytes = 0;
    while (!seenEnd) {
        uint8_t header[8]{};
        if (!file.read(reinterpret_cast<char*>(header), 8)) return RenderStatus::ProcessingError;
        const uint32_t length = readU32BE(header);
        const auto is = [&](const char* tag) { return std::memcmp(header + 4, tag, 4) == 0; };
        if (!is("IDAT") && !is("fdAT")) {
            if (length > kMetadataChunkLimit - metadataBytes) return RenderStatus::Unsupported;
            metadataBytes += length;
        }
        if (is("IHDR")) {
            if (seenHeader || length != 13) return RenderStatus::ProcessingError;
            uint8_t ihdr[13]{};
            if (!file.read(reinterpret_cast<char*>(ihdr), 13)) return RenderStatus::ProcessingError;
            meta.width = readU32BE(ihdr);
            meta.height = readU32BE(ihdr + 4);
            meta.bitDepth = ihdr[8];
            meta.colorType = ihdr[9];
            if (meta.width == 0 || meta.height == 0) return RenderStatus::ProcessingError;
            if (static_cast<uint64_t>(meta.width) > kMaxDisplayPixels / meta.height) {
                return RenderStatus::Unsupported;
            }
            if (meta.colorType == 0 || meta.colorType == 4) return RenderStatus::Unsupported;
            if (meta.colorType == 2 || meta.colorType == 6) {
                if (meta.bitDepth != 8 && meta.bitDepth != 16) return RenderStatus::Unsupported;
            } else if (meta.colorType == 3) {
                if (meta.bitDepth != 1 && meta.bitDepth != 2 && meta.bitDepth != 4 && meta.bitDepth != 8) {
                    return RenderStatus::Unsupported;
                }
            } else {
                return RenderStatus::Unsupported;
            }
            seenHeader = true;
        } else if (is("acTL") || is("fcTL") || is("mDCv") || is("mDCV") || is("cLLi") || is("cLLI")) {
            return RenderStatus::Unsupported;
        } else if (is("cICP")) {
            if (length != 4) return RenderStatus::Unsupported;
            std::array<uint8_t, 4> cicp{};
            if (!file.read(reinterpret_cast<char*>(cicp.data()), 4)) return RenderStatus::ProcessingError;
            if (cicp == std::array<uint8_t, 4>{1, 13, 0, 1}) meta.cicp = CicpColorSpace::Srgb;
            else if (cicp == std::array<uint8_t, 4>{12, 13, 0, 1}) meta.cicp = CicpColorSpace::DisplayP3;
            else if (cicp == std::array<uint8_t, 4>{1, 1, 0, 1}) meta.cicp = CicpColorSpace::Rec709;
            else return RenderStatus::Unsupported;
        } else if (is("sRGB")) {
            if (length != 1) return RenderStatus::Unsupported;
            const int intent = file.get();
            if (intent == EOF) return RenderStatus::ProcessingError;
            if (intent > 3) return RenderStatus::Unsupported;
        } else if (is("iCCP")) {
            meta.hasIccp = true;
            file.seekg(static_cast<std::streamoff>(length), std::ios::cur);
            if (!file) return RenderStatus::ProcessingError;
        } else if (is("eXIf")) {
            std::vector<uint8_t> exif(length);
            if (length > 0 && !file.read(reinterpret_cast<char*>(exif.data()), static_cast<std::streamsize>(length))) {
                return RenderStatus::ProcessingError;
            }
            uint32_t ori = 1;
            bool spec = false;
            const auto st = parseExifOrientation(exif.data(), exif.size(), ori, spec);
            if (st != RenderStatus::Ok) return st;
            if (spec && !meta.orientationSpecified) {
                meta.orientation = ori;
                meta.orientationSpecified = true;
            }
        } else if (is("iTXt")) {
            std::vector<uint8_t> text(length);
            if (length > 0 && !file.read(reinterpret_cast<char*>(text.data()), static_cast<std::streamsize>(length))) {
                return RenderStatus::ProcessingError;
            }
            if (hasGainMapXmpMarker(text.data(), text.size())) return RenderStatus::Unsupported;
        } else {
            file.seekg(static_cast<std::streamoff>(length), std::ios::cur);
            if (!file) return RenderStatus::ProcessingError;
        }
        char crc[4]{};
        if (!file.read(crc, 4)) return RenderStatus::ProcessingError;
        if (is("IEND")) {
            if (length != 0) return RenderStatus::ProcessingError;
            seenEnd = true;
        }
    }
    return seenHeader ? RenderStatus::Ok : RenderStatus::ProcessingError;
}

bool checkBufferOpaque(const OwnedPixelBuffer& buf) noexcept {
    if (buf.format == PixelBufferFormat::RGBA16) {
        const auto* px = static_cast<const uint16_t*>(buf.data);
        const size_t count = static_cast<size_t>(buf.width) * buf.height;
        for (size_t i = 0; i < count; ++i) {
            if (px[i * 4 + 3] != 65535u) return false;
        }
        return true;
    }
    const auto* px = static_cast<const uint8_t*>(buf.data);
    for (size_t i = 3; i < buf.sizeBytes; i += 4) {
        if (px[i] != 255u) return false;
    }
    return true;
}

RenderStatus finishRgba8Output(OwnedPixelBuffer&& raw,
                               uint32_t orientation,
                               const std::vector<uint8_t>& iccProfile,
                               bool isPreview,
                               uint32_t previewEdge,
                               uint32_t sourceOrientedW,
                               uint32_t sourceOrientedH,
                               PortableDecodeResult& out) {
    if (!iccProfile.empty()) {
        const auto st = convertRgba8ToSrgbStatus(
            static_cast<uint8_t*>(raw.data), raw.width, raw.height, raw.strideBytes,
            iccProfile.data(), iccProfile.size());
        if (st != RenderStatus::Ok) return st;
    }
    OwnedPixelBuffer oriented;
    if (orientation != 1) {
        const auto st = orientRgba8(static_cast<const uint8_t*>(raw.data), raw.width, raw.height, orientation, oriented);
        if (st != RenderStatus::Ok) return st;
    } else {
        oriented = std::move(raw);
    }

    if (isPreview) {
        uint32_t targetW = sourceOrientedW, targetH = sourceOrientedH;
        previewTargetSize(sourceOrientedW, sourceOrientedH, previewEdge, targetW, targetH);
        if (oriented.width != targetW || oriented.height != targetH) {
            OwnedPixelBuffer scaled;
            const auto st = downsampleRgba8(oriented, targetW, targetH, scaled);
            if (st != RenderStatus::Ok) return st;
            oriented = std::move(scaled);
        }
    }
    out.buffer = std::move(oriented);
    out.orientedSourceWidth = sourceOrientedW;
    out.orientedSourceHeight = sourceOrientedH;
    return RenderStatus::Ok;
}

}

RenderStatus decodeJpegPortable(const char* path, bool isPreview, uint32_t previewEdge,
                                PortableDecodeResult& out, bool* gainMap) {
    JpegMetadata meta;
    auto st = scanJpegHeaders(path, meta);
    if (st != RenderStatus::Ok) return st;

    const auto fsPath = std::filesystem::u8path(path);
    const int mpfCount = sony2fuji::inspectSdrJpegMpf(fsPath, gainMap);
    if (mpfCount < 0) return RenderStatus::Unsupported;
    if (meta.primaryGainMap && sony2fuji::jpegHasSecondaryStream(fsPath)) {
        if (!gainMap) return RenderStatus::Unsupported;
        *gainMap = true;
    }
    if (meta.hasIccMarker) {
        st = validateIccProfileStatus(meta.iccProfile.data(), meta.iccProfile.size());
        if (st != RenderStatus::Ok) return st;
    } else if (!meta.exifFallbackIcc.empty()) {
        st = validateIccProfileStatus(meta.exifFallbackIcc.data(), meta.exifFallbackIcc.size());
        if (st != RenderStatus::Ok) return st;
    }

    OwnedPixelBuffer raw;
    st = decodeJpegPixels(path, meta, isPreview, previewEdge, raw);
    if (st != RenderStatus::Ok) return st;

    const bool swapAxes = meta.orientation >= 5;
    const uint32_t sourceOrientedW = swapAxes ? meta.height : meta.width;
    const uint32_t sourceOrientedH = swapAxes ? meta.width : meta.height;
    const auto& effectiveIcc = meta.hasIccMarker ? meta.iccProfile : meta.exifFallbackIcc;
    return finishRgba8Output(std::move(raw), meta.orientation, effectiveIcc,
                             isPreview, previewEdge, sourceOrientedW, sourceOrientedH, out);
}

RenderStatus decodePngPortable(const char* path, bool isPreview, uint32_t previewEdge,
                               PortableDecodeResult& out) {
    PngMetadata meta;
    auto st = scanPngChunks(path, meta);
    if (st != RenderStatus::Ok) return st;

    std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(path, "rb"), std::fclose);
    if (!file) return RenderStatus::IoError;
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(0), spng_ctx_free);
    if (!ctx) return RenderStatus::OutOfMemory;

    spng_set_chunk_limits(ctx.get(), kMetadataChunkLimit, 64u * 1024u * 1024u);
    spng_set_image_limits(ctx.get(), meta.width, meta.height);
    if (spng_set_png_file(ctx.get(), file.get()) != 0) return RenderStatus::ProcessingError;

    spng_ihdr ihdr{};
    if (spng_get_ihdr(ctx.get(), &ihdr) != 0) return RenderStatus::ProcessingError;
    if (ihdr.width != meta.width || ihdr.height != meta.height) return RenderStatus::ProcessingError;

    std::vector<uint8_t> iccProfile;
    if (meta.hasIccp) {
        spng_iccp iccp{};
        const int iccpErr = spng_get_iccp(ctx.get(), &iccp);
        if (iccpErr == SPNG_EMEM) return RenderStatus::OutOfMemory;
        if (iccpErr != 0 || !iccp.profile || iccp.profile_len == 0) return RenderStatus::Unsupported;
        iccProfile.assign(reinterpret_cast<const uint8_t*>(iccp.profile),
                          reinterpret_cast<const uint8_t*>(iccp.profile) + iccp.profile_len);
        st = validateIccProfileStatus(iccProfile.data(), iccProfile.size());
        if (st != RenderStatus::Ok) return st;
    } else if (meta.cicp == CicpColorSpace::DisplayP3 || meta.cicp == CicpColorSpace::Rec709) {
        iccProfile = buildCicpIccProfile(meta.cicp);
        if (iccProfile.empty()) return RenderStatus::ProcessingError;
    }

    const bool preserve16Bit = (ihdr.bit_depth == 16) && !isPreview;
    const PixelBufferFormat fmt = preserve16Bit ? PixelBufferFormat::RGBA16 : PixelBufferFormat::RGBA8;
    const int spngFmt = preserve16Bit ? SPNG_FMT_RGBA16 : SPNG_FMT_RGBA8;
    OwnedPixelBuffer raw;
    st = allocatePixelBuffer(meta.width, meta.height, fmt, raw);
    if (st != RenderStatus::Ok) return st;

    incrementDisplayImageDecodeCount();
    const int decErr = spng_decode_image(ctx.get(), raw.data, raw.sizeBytes, spngFmt, SPNG_DECODE_TRNS);
    if (decErr == SPNG_EMEM) return RenderStatus::OutOfMemory;
    if (decErr != 0) return RenderStatus::ProcessingError;

    if (!checkBufferOpaque(raw)) return RenderStatus::Unsupported;

    const bool swapAxes = meta.orientation >= 5;
    const uint32_t sourceOrientedW = swapAxes ? meta.height : meta.width;
    const uint32_t sourceOrientedH = swapAxes ? meta.width : meta.height;
    if (!preserve16Bit) {
        return finishRgba8Output(std::move(raw), meta.orientation, iccProfile,
                                 isPreview, previewEdge, sourceOrientedW, sourceOrientedH, out);
    }

    if (!iccProfile.empty()) {
        const size_t pixelCount = static_cast<size_t>(raw.width) * raw.height;
        st = convertRgba16ToSrgbStatus(static_cast<uint16_t*>(raw.data), pixelCount,
                                       iccProfile.data(), iccProfile.size());
        if (st != RenderStatus::Ok) return st;
    }
    if (meta.orientation != 1) {
        OwnedPixelBuffer oriented;
        st = orientRgba16(static_cast<const uint16_t*>(raw.data), raw.width, raw.height, meta.orientation, oriented);
        if (st != RenderStatus::Ok) return st;
        out.buffer = std::move(oriented);
    } else {
        out.buffer = std::move(raw);
    }
    out.orientedSourceWidth = sourceOrientedW;
    out.orientedSourceHeight = sourceOrientedH;
    return RenderStatus::Ok;
}

}

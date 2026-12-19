#include "test_harness.h"
#include "codecs/raw/file_path.h"
#include "codecs/raw/preview_exposure.h"
#include "domain/geometry/raw_focus_point.h"
#include "codecs/raster/tiff_metadata.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include "sony2fuji/raw_processor.h"

#include <libraw/libraw.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using rawlab::test::require;
using namespace sony2fuji;

template <class T>
T initAbi() {
    T value{};
    value.version = 1;
    value.struct_size = sizeof(T);
    return value;
}

struct TempDir {
    fs::path path;
    explicit TempDir(const char* prefix) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / (std::string(prefix) + "-" + std::to_string(stamp));
        require(fs::create_directories(path), "failed to create temp dir");
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct PairOwner {
    sony2fuji_hdr_image_pair_v1 value = initAbi<sony2fuji_hdr_image_pair_v1>();
    ~PairOwner() { sony2fuji_hdr_release_pair(&value); }
};

void writeU16LE(std::vector<uint8_t>& dst, size_t offset, uint16_t v) {
    dst[offset + 0] = static_cast<uint8_t>(v & 0xffu);
    dst[offset + 1] = static_cast<uint8_t>((v >> 8) & 0xffu);
}

void writeU32LE(std::vector<uint8_t>& dst, size_t offset, uint32_t v) {
    dst[offset + 0] = static_cast<uint8_t>(v & 0xffu);
    dst[offset + 1] = static_cast<uint8_t>((v >> 8) & 0xffu);
    dst[offset + 2] = static_cast<uint8_t>((v >> 16) & 0xffu);
    dst[offset + 3] = static_cast<uint8_t>((v >> 24) & 0xffu);
}

struct TiffEntry {
    uint16_t tag;
    uint16_t type;
    uint32_t count;
    std::vector<uint8_t> payload;
};

TiffEntry entryU16(uint16_t tag, std::initializer_list<uint16_t> values) {
    TiffEntry e{tag, 3, static_cast<uint32_t>(values.size()), std::vector<uint8_t>(values.size() * 2)};
    size_t i = 0;
    for (uint16_t v : values) {
        writeU16LE(e.payload, i, v);
        i += 2;
    }
    return e;
}

TiffEntry entryU32(uint16_t tag, std::initializer_list<uint32_t> values) {
    TiffEntry e{tag, 4, static_cast<uint32_t>(values.size()), std::vector<uint8_t>(values.size() * 4)};
    size_t i = 0;
    for (uint32_t v : values) {
        writeU32LE(e.payload, i, v);
        i += 4;
    }
    return e;
}

TiffEntry entryBytes(uint16_t tag, uint16_t type, std::vector<uint8_t> values) {
    const uint32_t count = static_cast<uint32_t>(values.size());
    return TiffEntry{tag, type, count, std::move(values)};
}

TiffEntry entryAscii(uint16_t tag, const std::string& text) {
    std::vector<uint8_t> bytes(text.begin(), text.end());
    bytes.push_back(0);
    return TiffEntry{tag, 2, static_cast<uint32_t>(bytes.size()), std::move(bytes)};
}

TiffEntry entryRationals(uint16_t tag, uint16_t type, const std::vector<std::pair<int32_t, int32_t>>& pairs) {
    TiffEntry e{tag, type, static_cast<uint32_t>(pairs.size()), std::vector<uint8_t>(pairs.size() * 8)};
    for (size_t i = 0; i < pairs.size(); ++i) {
        writeU32LE(e.payload, i * 8, static_cast<uint32_t>(pairs[i].first));
        writeU32LE(e.payload, i * 8 + 4, static_cast<uint32_t>(pairs[i].second));
    }
    return e;
}

std::vector<uint8_t> zlibCompress(const std::vector<uint8_t>& raw) {
    uLongf bound = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> out(bound);
    const int zrc = compress2(out.data(), &bound, raw.data(), static_cast<uLong>(raw.size()), Z_DEFAULT_COMPRESSION);
    require(zrc == Z_OK, "zlib compress2 failed");
    out.resize(bound);
    return out;
}

std::vector<uint8_t> makeSyntheticJpegBytes(const fs::path& dir, int w, int h) {
    ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float r = 0.15f + 0.70f * float(x) / float(std::max(1, w - 1));
            const float g = 0.20f + 0.60f * float(y) / float(std::max(1, h - 1));
            const float b = 0.25f + 0.50f * float((x + y) % std::max(1, w)) / float(std::max(1, w));
            img.pixels[size_t(y) * w + x] = RGB(r, g, b);
        }
    }
    const fs::path tmpJpg = dir / "embedded-thumb.jpg";
    require(ImageEncoder::saveJPEG(img, tmpJpg.u8string(), 88) == ErrorCode::Success, "saveJPEG failed");
    std::ifstream in(tmpJpg, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
    require(bytes.size() > 64 && bytes[0] == 0xff && bytes[1] == 0xd8, "invalid synthetic JPEG");
    return bytes;
}

struct SyntheticDngSpec {
    int width = 128;
    int height = 96;
    uint16_t compression = 8; // 8 = Deflate (fails native LibRaw 16-bit int unpack; succeeds via DNG SDK)
    std::string model = "DeflateBayer";
    bool withThumbnail = true;
    bool withExif = true;
};

void writeSyntheticBayerDng(const fs::path& path, const fs::path& scratchDir, const SyntheticDngSpec& spec) {
    const int rawW = spec.width;
    const int rawH = spec.height;
    std::vector<uint8_t> rawUncompressed(static_cast<size_t>(rawW) * rawH * 2u);
    for (int y = 0; y < rawH; ++y) {
        for (int x = 0; x < rawW; ++x) {
            // Mid-tone textured Bayer gradient plus a localized super-white highlight block for HDR headroom > 1.
            uint16_t val = static_cast<uint16_t>(900 + ((x * 23 + y * 31) % 3600));
            if (x >= rawW / 3 && x < (2 * rawW) / 3 && y >= rawH / 3 && y < (2 * rawH) / 3) {
                val = 15200u;
            }
            writeU16LE(rawUncompressed, (size_t(y) * rawW + x) * 2u, val);
        }
    }
    const std::vector<uint8_t> rawPayload =
        (spec.compression == 8) ? zlibCompress(rawUncompressed) : rawUncompressed;

    std::vector<uint8_t> jpegBytes;
    const int thumbW = 64;
    const int thumbH = 48;
    if (spec.withThumbnail) {
        jpegBytes = makeSyntheticJpegBytes(scratchDir, thumbW, thumbH);
    }

    std::vector<TiffEntry> ifd0 = {
        entryU32(254, {0}),
        entryU32(256, {static_cast<uint32_t>(rawW)}),
        entryU32(257, {static_cast<uint32_t>(rawH)}),
        entryU16(258, {16}),
        entryU16(259, {spec.compression}),
        entryU16(262, {32803}), // CFA
        entryAscii(271, "RawLab"),
        entryAscii(272, spec.model),
        entryU32(273, {0}), // StripOffsets patched below
        entryU16(274, {1}),
        entryU16(277, {1}),
        entryU32(278, {static_cast<uint32_t>(rawH)}),
        entryU32(279, {static_cast<uint32_t>(rawPayload.size())}),
        entryU16(284, {1}),
    };
    if (spec.withThumbnail) {
        ifd0.push_back(entryU32(330, {0})); // SubIFDs patched below
    }
    ifd0.push_back(entryU16(33421, {2, 2}));
    ifd0.push_back(entryBytes(33422, 1, {0, 1, 1, 2}));
    if (spec.withExif) {
        ifd0.push_back(entryU32(0x8769u, {0})); // ExifIFD patched below
    }
    ifd0.push_back(entryBytes(50706, 1, {1, 4, 0, 0}));
    ifd0.push_back(entryBytes(50707, 1, {1, 4, 0, 0}));
    ifd0.push_back(entryAscii(50708, "RawLab " + spec.model));
    ifd0.push_back(entryBytes(50710, 1, {0, 1, 2}));
    ifd0.push_back(entryU16(50711, {1}));
    ifd0.push_back(entryU16(50713, {1, 1}));
    ifd0.push_back(entryRationals(50714, 5, {{512, 1}}));
    ifd0.push_back(entryU32(50717, {16383}));
    ifd0.push_back(entryRationals(50721, 10, {
        {10000, 10000}, {0, 10000}, {0, 10000},
        {0, 10000}, {10000, 10000}, {0, 10000},
        {0, 10000}, {0, 10000}, {10000, 10000}
    }));
    ifd0.push_back(entryRationals(50728, 5, {{950, 1000}, {1000, 1000}, {1089, 1000}}));
    ifd0.push_back(entryRationals(50730, 10, {{1, 2}})); // BaselineExposure = +0.5 EV
    ifd0.push_back(entryU16(50778, {21}));               // CalibrationIlluminant1 = D65
    ifd0.push_back(entryU32(50829, {0u, 0u, static_cast<uint32_t>(rawH), static_cast<uint32_t>(rawW)}));

    auto sortEntries = [](std::vector<TiffEntry>& entries) {
        std::sort(entries.begin(), entries.end(), [](const TiffEntry& a, const TiffEntry& b) {
            return a.tag < b.tag;
        });
    };
    sortEntries(ifd0);

    std::vector<TiffEntry> subIfd;
    if (spec.withThumbnail) {
        subIfd = {
            entryU32(254, {1}),
            entryU32(256, {static_cast<uint32_t>(thumbW)}),
            entryU32(257, {static_cast<uint32_t>(thumbH)}),
            entryU16(258, {8, 8, 8}),
            entryU16(259, {7}),
            entryU16(262, {6}),
            entryU32(273, {0}),
            entryU16(277, {3}),
            entryU32(278, {static_cast<uint32_t>(thumbH)}),
            entryU32(279, {static_cast<uint32_t>(jpegBytes.size())}),
            entryU16(284, {1}),
        };
        sortEntries(subIfd);
    }

    std::vector<TiffEntry> exifIfd;
    if (spec.withExif) {
        exifIfd = {
            entryRationals(0x829Au, 5, {{1, 125}}),          // ExposureTime = 1/125s
            entryRationals(0x829Du, 5, {{28, 10}}),          // FNumber = f/2.8
            entryU16(0x8827u, {400}),                        // ISO = 400
            entryRationals(0x920Au, 5, {{50, 1}}),           // FocalLength = 50mm
            entryU16(0x9214u, {static_cast<uint16_t>(rawW / 2), static_cast<uint16_t>(rawH / 2), 16, 12}), // SubjectArea
            entryU16(0xA405u, {50}),                         // FocalLengthIn35mmFilm = 50
            entryAscii(0xA434u, "RawLab 50mm f/2.8"),        // LensModel
        };
        sortEntries(exifIfd);
    }

    auto measureIfdBlock = [](const std::vector<TiffEntry>& entries) -> size_t {
        size_t size = 2 + entries.size() * 12 + 4;
        for (const auto& e : entries) {
            if (e.payload.size() > 4) size += (e.payload.size() + 1) & ~size_t(1);
        }
        return size;
    };
    auto align4 = [](size_t v) -> uint32_t {
        return static_cast<uint32_t>((v + 3u) & ~size_t(3u));
    };

    const uint32_t ifd0Offset = 8u;
    uint32_t cursor = align4(ifd0Offset + measureIfdBlock(ifd0));
    uint32_t subIfdOffset = 0;
    if (spec.withThumbnail) {
        subIfdOffset = cursor;
        cursor = align4(subIfdOffset + measureIfdBlock(subIfd));
    }
    uint32_t exifIfdOffset = 0;
    if (spec.withExif) {
        exifIfdOffset = cursor;
        cursor = align4(exifIfdOffset + measureIfdBlock(exifIfd));
    }
    uint32_t jpegOffset = 0;
    if (spec.withThumbnail) {
        jpegOffset = cursor;
        cursor = align4(jpegOffset + jpegBytes.size());
    }
    const uint32_t rawOffset = cursor;

    auto patchTag = [](std::vector<TiffEntry>& entries, uint16_t tag, uint32_t value) {
        for (auto& e : entries) {
            if (e.tag == tag) {
                writeU32LE(e.payload, 0, value);
                return;
            }
        }
    };
    patchTag(ifd0, 273, rawOffset);
    if (spec.withThumbnail) {
        patchTag(ifd0, 330, subIfdOffset);
        patchTag(subIfd, 273, jpegOffset);
    }
    if (spec.withExif) {
        patchTag(ifd0, 0x8769u, exifIfdOffset);
    }

    std::vector<uint8_t> file(rawOffset + rawPayload.size(), 0);
    file[0] = 'I';
    file[1] = 'I';
    writeU16LE(file, 2, 42);
    writeU32LE(file, 4, ifd0Offset);

    auto serializeIfd = [&](const std::vector<TiffEntry>& entries, uint32_t baseOffset) {
        writeU16LE(file, baseOffset, static_cast<uint16_t>(entries.size()));
        uint32_t entryOffset = baseOffset + 2;
        uint32_t dataOffset = entryOffset + static_cast<uint32_t>(entries.size()) * 12 + 4;
        for (const auto& e : entries) {
            writeU16LE(file, entryOffset, e.tag);
            writeU16LE(file, entryOffset + 2, e.type);
            writeU32LE(file, entryOffset + 4, e.count);
            if (e.payload.size() <= 4) {
                std::memcpy(file.data() + entryOffset + 8, e.payload.data(), e.payload.size());
            } else {
                writeU32LE(file, entryOffset + 8, dataOffset);
                std::memcpy(file.data() + dataOffset, e.payload.data(), e.payload.size());
                dataOffset += static_cast<uint32_t>((e.payload.size() + 1) & ~size_t(1));
            }
            entryOffset += 12;
        }
        writeU32LE(file, entryOffset, 0);
    };

    serializeIfd(ifd0, ifd0Offset);
    if (spec.withThumbnail) {
        serializeIfd(subIfd, subIfdOffset);
        std::memcpy(file.data() + jpegOffset, jpegBytes.data(), jpegBytes.size());
    }
    if (spec.withExif) {
        serializeIfd(exifIfd, exifIfdOffset);
    }
    std::memcpy(file.data() + rawOffset, rawPayload.data(), rawPayload.size());

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    require(out.good(), "failed to write synthetic DNG: " + path.u8string());
}

// LibRaw subclass whose open_datastream rejects DNGs with LIBRAW_FILE_UNSUPPORTED unless
// LIBRAW_DNG_ALL, kDngSdkRawOptions, and a non-null dnghost are attached.
class SdkOnlyDngLibRaw final : public LibRaw {
public:
    bool recycleOnReject = false;
    int openDatastreamCalls = 0;
    int rejectedWithoutSdk = 0;
    int acceptedWithSdk = 0;

    int open_datastream(LibRaw_abstract_datastream* stream) override {
        ++openDatastreamCalls;
        const int realStatus = LibRaw::open_datastream(stream);
        const bool hasFullSdk =
            dnghost != nullptr &&
            imgdata.rawparams.use_dngsdk == LIBRAW_DNG_ALL &&
            (imgdata.rawparams.options & kDngSdkRawOptions) == kDngSdkRawOptions;
        if (realStatus == LIBRAW_SUCCESS && imgdata.idata.dng_version != 0 && !hasFullSdk) {
            ++rejectedWithoutSdk;
            if (recycleOnReject) {
                recycle();
            }
            return LIBRAW_FILE_UNSUPPORTED;
        }
        if (realStatus == LIBRAW_SUCCESS && hasFullSdk) {
            ++acceptedWithSdk;
        }
        return realStatus;
    }
};

void testOpenHelperRetryMemoAndNonDng(const fs::path& dir) {
    clearDngSdkMemoForTesting();

    const fs::path dngPath = dir / "sdk-only-open.dng";
    SyntheticDngSpec spec;
    spec.compression = 1;
    spec.withThumbnail = false;
    writeSyntheticBayerDng(dngPath, dir, spec);
    const std::string pathStr = dngPath.u8string();

    if (isDngSdkEnabled()) {
        // 1. Cold open: native attempt returns LIBRAW_FILE_UNSUPPORTED on DNG -> retries with LIBRAW_DNG_ALL + host.
        RawDngHostPtr host;
        auto raw = std::make_unique<SdkOnlyDngLibRaw>();
        int beforeRetryCalls = 0;
        RawOpenOptions opts;
        opts.beforeRetry = [&](LibRaw&) { ++beforeRetryCalls; };
        const auto diagBefore = rawOpenDiagnostics();
        RawOpenResult res{};
        const int rc = openRawFile(*raw, pathStr, host, opts, &res);
        const auto diagAfter = rawOpenDiagnostics();
        require(rc == LIBRAW_SUCCESS, "cold openRawFile must succeed via DNG SDK retry");
        require(res.usedDngSdk && !res.usedMemoizedSdk, "cold open must retry with SDK without memo hit");
        require(beforeRetryCalls == 1, "beforeRetry hook must fire once before retry");
        require(raw->rejectedWithoutSdk == 1 && raw->acceptedWithSdk == 1 && raw->openDatastreamCalls == 2,
                "cold open must attempt native once then retry with LIBRAW_DNG_ALL + dnghost");
        require(diagAfter.dngSdkOpenRetries == diagBefore.dngSdkOpenRetries + 1,
                "dngSdkOpenRetries counter did not increment");
        require(diagAfter.librawOpenCalls == diagBefore.librawOpenCalls + 2,
                "cold retry must invoke LibRaw open twice");
        require(fileRememberedNeedsDngSdk(pathStr), "successful SDK retry must memoize file identity");
        raw->recycle();
        raw->set_dng_host(nullptr);
        raw.reset();

        // 2. Warm open on the same file: goes straight to SDK via memo (single open, zero failed attempt).
        auto rawWarm = std::make_unique<SdkOnlyDngLibRaw>();
        int warmBeforeRetry = 0;
        RawOpenOptions warmOpts;
        warmOpts.beforeRetry = [&](LibRaw&) { ++warmBeforeRetry; };
        const auto warmBefore = rawOpenDiagnostics();
        RawOpenResult warmRes{};
        const int warmRc = openRawFile(*rawWarm, pathStr, host, warmOpts, &warmRes);
        const auto warmAfter = rawOpenDiagnostics();
        require(warmRc == LIBRAW_SUCCESS, "warm openRawFile must succeed");
        require(warmRes.usedDngSdk && warmRes.usedMemoizedSdk, "warm open must hit per-file SDK memo");
        require(warmBeforeRetry == 0, "warm open must not trigger beforeRetry");
        require(rawWarm->rejectedWithoutSdk == 0 && rawWarm->acceptedWithSdk == 1 && rawWarm->openDatastreamCalls == 1,
                "warm open must skip native attempt and open once with SDK");
        require(warmAfter.dngSdkMemoHits == warmBefore.dngSdkMemoHits + 1, "dngSdkMemoHits did not increment");
        require(warmAfter.librawOpenCalls == warmBefore.librawOpenCalls + 1, "warm open must invoke LibRaw open once");
        rawWarm->recycle();
        rawWarm->set_dng_host(nullptr);
        rawWarm.reset();

        // 3. Replacing the file at the same path invalidates the file-identity memo key.
        // Also simulate LibRaw calling recycle() on LIBRAW_FILE_UNSUPPORTED (wiping dng_version to 0):
        // openRawFile must still sniff the TIFF DNGVersion tag (50706) and retry with DNG SDK.
        SyntheticDngSpec bigger = spec;
        bigger.width = 160;
        bigger.height = 120;
        writeSyntheticBayerDng(dngPath, dir, bigger);
        require(!fileRememberedNeedsDngSdk(pathStr), "replaced file must not match stale memo entry");
        {
            auto rawRecycled = std::make_unique<SdkOnlyDngLibRaw>();
            rawRecycled->recycleOnReject = true;
            RawOpenResult recycledRes{};
            const int recycledRc = openRawFile(*rawRecycled, pathStr, host, {}, &recycledRes);
            require(recycledRc == LIBRAW_SUCCESS && recycledRes.usedDngSdk && !recycledRes.usedMemoizedSdk &&
                        rawRecycled->rejectedWithoutSdk == 1 && rawRecycled->acceptedWithSdk == 1,
                    "openRawFile must still retry DNGs even when LibRaw recycle() wipes dng_version");
            rawRecycled->recycle();
            rawRecycled->set_dng_host(nullptr);
        }

        // 4. Non-DNG unsupported input (valid JPEG) must NOT retry with DNG SDK or pollute the memo.
        const fs::path junkPath = dir / "not-a-raw.jpg";
        const auto junkJpeg = makeSyntheticJpegBytes(dir, 32, 24);
        {
            std::ofstream out(junkPath, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(junkJpeg.data()), static_cast<std::streamsize>(junkJpeg.size()));
        }
        ScopedRaw scopedJunk;
        const auto junkBefore = rawOpenDiagnostics();
        RawOpenResult junkRes{};
        const int junkRc = openRawFile(*scopedJunk.raw, junkPath.u8string(), scopedJunk.dngHost, {}, &junkRes);
        const auto junkAfter = rawOpenDiagnostics();
        require(junkRc == LIBRAW_FILE_UNSUPPORTED,
                "non-RAW input must return LIBRAW_FILE_UNSUPPORTED (got " + std::to_string(junkRc) + ")");
        require(!junkRes.usedDngSdk && !junkRes.usedMemoizedSdk, "non-DNG must not retry with DNG SDK");
        require(junkAfter.dngSdkOpenRetries == junkBefore.dngSdkOpenRetries,
                "non-DNG failure must not increment dngSdkOpenRetries");
        require(!fileRememberedNeedsDngSdk(junkPath.u8string()), "non-DNG must not be memoized");
    }

    std::cout << "PASS openRawFile DNG SDK retry, per-file memoization, invalidation, and non-DNG guard\n";
}

void testAllMetadataAndThumbnailCallSites(const fs::path& dir, const fs::path& deflateDngPath) {
    const std::string pathStr = deflateDngPath.u8string();
    clearDngSdkMemoForTesting();

    // 1. Identification metadata (CLI/MCP --info core entry point)
    {
        const auto before = rawOpenDiagnostics();
        RawIdentificationMetadata meta;
        require(RAWProcessor::inspectIdentificationMetadata(pathStr, meta) == ErrorCode::Success,
                "inspectIdentificationMetadata failed on deflate Bayer DNG");
        require(rawOpenDiagnostics().totalOpens == before.totalOpens + 1,
                "inspectIdentificationMetadata must route through openRawFile");
        require(meta.cameraMake == "RawLab" && meta.cameraModel == "DeflateBayer",
                "inspectIdentificationMetadata lost camera make/model");
        require(meta.lensModel == "RawLab 50mm f/2.8" && std::abs(meta.focalLengthMm - 50.0f) < 1e-3f,
                "inspectIdentificationMetadata lost lens metadata");
        require(meta.identifiedWidth == 128 && meta.identifiedHeight == 96,
                "inspectIdentificationMetadata wrong dimensions");
        require(std::abs(meta.iso - 400.0f) < 1e-3f && std::abs(meta.aperture - 2.8f) < 1e-2f,
                "inspectIdentificationMetadata lost ISO/aperture");
        require(meta.hasBaselineExposure && std::abs(meta.baselineExposureEv - 0.5f) < 1e-3f,
                "inspectIdentificationMetadata lost BaselineExposure");
    }

    // 2. Focus point inspection (core + C ABI)
    {
        const auto before = rawOpenDiagnostics();
        RawFocusPointInfo fp{};
        require(inspectRawFocusPoint(pathStr, fp) == RenderStatus::Ok, "inspectRawFocusPoint failed");
        require(rawOpenDiagnostics().totalOpens == before.totalOpens + 1,
                "inspectRawFocusPoint must route through openRawFile");
        require(fp.available && fp.source == FocusPointSource::ExifSubjectArea,
                "inspectRawFocusPoint did not parse EXIF SubjectArea");
        require(fp.orientedSourceWidth == 128 && fp.orientedSourceHeight == 96,
                "inspectRawFocusPoint wrong oriented source dimensions");
        require(std::abs(fp.normX - (64.5 / 128.0)) < 1e-4 && std::abs(fp.normY - (48.5 / 96.0)) < 1e-4,
                "inspectRawFocusPoint coordinates mismatch");

        sony2fuji_focus_point_info cFp{};
        cFp.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
        cFp.struct_size = sizeof(cFp);
        require(sony2fuji_inspect_raw_focus_point(pathStr.c_str(), &cFp) == SONY2FUJI_STATUS_OK && cFp.available == 1,
                "C ABI focus point inspection failed");
    }

    // 3. Embedded preview luminance (preview_exposure.cpp thumbnail open)
    {
        const auto before = rawOpenDiagnostics();
        const auto lum = loadPreviewLuminance(pathStr);
        require(rawOpenDiagnostics().totalOpens == before.totalOpens + 1,
                "loadPreviewLuminance must route through openRawFile");
        require(lum.size() == 128u * 128u, "loadPreviewLuminance failed to decode embedded thumbnail");
        const auto [lo, hi] = std::minmax_element(lum.begin(), lum.end());
        require(std::isfinite(*lo) && std::isfinite(*hi) && (*hi - *lo) > 0.05f,
                "loadPreviewLuminance produced flat/non-finite samples");
    }

    // 4. ScopedRaw + openRawFile + unpack_thumb (Windows thumbnail.cpp / Android jni_sdr.cpp pattern)
    {
        const auto before = rawOpenDiagnostics();
        ScopedRaw scoped;
        require(openRawFile(*scoped.raw, pathStr, scoped.dngHost) == LIBRAW_SUCCESS, "ScopedRaw open failed");
        require(rawOpenDiagnostics().totalOpens == before.totalOpens + 1, "ScopedRaw open count mismatch");
        require(scoped.raw->unpack_thumb() == LIBRAW_SUCCESS, "unpack_thumb failed");
        std::unique_ptr<libraw_processed_image_t, decltype(&LibRaw::dcraw_clear_mem)> thumb(
            scoped.raw->dcraw_make_mem_thumb(), LibRaw::dcraw_clear_mem);
        require(thumb && thumb->type == LIBRAW_IMAGE_JPEG && thumb->data_size > 64 &&
                    thumb->data[0] == 0xff && thumb->data[1] == 0xd8,
                "extracted embedded thumbnail is invalid");
    }

    // 5. Lens metadata (raw_processor.cpp::readLensMetadata)
    {
        const auto before = rawOpenDiagnostics();
        LensMetadata lens;
        require(RAWProcessor::readLensMetadata(pathStr, lens) == ErrorCode::Success, "readLensMetadata failed");
        require(rawOpenDiagnostics().totalOpens == before.totalOpens + 1,
                "readLensMetadata must route through openRawFile");
        require(lens.lensModel == "RawLab 50mm f/2.8" && std::abs(lens.focalLength - 50.0f) < 1e-3f &&
                    std::abs(lens.aperture - 2.8f) < 1e-2f,
                "readLensMetadata lost lens/focal/aperture fields");
    }

    // 6. Output size probe (raw_processor.cpp::probeOutputSize)
    {
        const auto before = rawOpenDiagnostics();
        uint32_t w = 0, h = 0;
        require(RAWProcessor::probeOutputSize(pathStr, false, w, h) == ProbeSizeResult::Probed,
                "probeOutputSize failed");
        require(rawOpenDiagnostics().totalOpens == before.totalOpens + 1,
                "probeOutputSize must route through openRawFile");
        require(w == 128 && h == 96, "probeOutputSize returned wrong dimensions");
    }

    // 7. Export EXIF augmentation (tiff_metadata.cpp::extractTiffCaptureMetadata)
    {
        const auto before = rawOpenDiagnostics();
        const TiffCaptureMetadata cap = extractTiffCaptureMetadata(deflateDngPath);
        require(rawOpenDiagnostics().totalOpens == before.totalOpens + 1,
                "extractTiffCaptureMetadata must route through openRawFile");
        require(cap.make == "RawLab" && cap.model == "DeflateBayer" && cap.lensModel == "RawLab 50mm f/2.8" &&
                    cap.hasIsoSpeed && cap.isoSpeed == 400 && cap.hasExposureTime && cap.hasFNumber && cap.hasFocalLength,
                "extractTiffCaptureMetadata lost capture/lens fields");
    }

    // 8. Sony framing probe (raw_processor.cpp::sonyFramingChanged)
    {
        const auto before = rawOpenDiagnostics();
        bool changed = true;
        require(RAWProcessor::sonyFramingChanged(pathStr, changed) == ErrorCode::Success && !changed,
                "sonyFramingChanged failed on DNG");
        require(rawOpenDiagnostics().totalOpens == before.totalOpens + 1,
                "sonyFramingChanged must route through openRawFile");
    }

    (void)dir;
    std::cout << "PASS all metadata, focus point, thumbnail, lens, size-probe, and EXIF call sites route through openRawFile\n";
}

#ifdef SONY2FUJI_ENABLE_DNGSDK
void testHdrUnpackRetryAndCleanUnsupported(const fs::path& dir, const fs::path& deflateDngPath, const std::string& fixtureDir) {
    require(isDngSdkEnabled(), "SONY2FUJI_ENABLE_DNGSDK build must report isDngSdkEnabled() == true");
    const std::string pathStr = deflateDngPath.u8string();

    // 1. HDR OFF (SDR C ABI session preview + native)
    {
        clearDngSdkMemoForTesting();
        sony2fuji_session* session = nullptr;
        require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK, "create SDR session");
        std::unique_ptr<sony2fuji_session, decltype(&sony2fuji_session_destroy)> guard(session, sony2fuji_session_destroy);
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION;
        req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW;
        req.input_path = pathStr.c_str();
        req.wb_mode = SONY2FUJI_WB_CAMERA;
        req.brightness = req.contrast = req.saturation = 1.0f;
        req.intent = SONY2FUJI_INTENT_FINAL;
        req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.output_target = SONY2FUJI_TARGET_BUFFER;
        req.output_format = SONY2FUJI_OUTPUT_RGB8;
        sony2fuji_buffer buf{};
        require(sony2fuji_process(session, &req, &buf) == SONY2FUJI_STATUS_OK && buf.data &&
                    buf.width == 128 && buf.height == 96,
                "HDR-off SDR decode failed on deflate Bayer DNG");
        sony2fuji_release_buffer(&buf);
    }

    // 2. HDR ON (COLD: must succeed via unpackInspectedCameraHDR DNG SDK retry!)
    // On baseline 4296b7dc5, unpackInspectedCameraHDR() lacks DNG SDK retry so this fails.
    {
        clearDngSdkMemoForTesting();
        auto info = initAbi<sony2fuji_hdr_source_info_v1>();
        auto diagnostic = initAbi<sony2fuji_hdr_diagnostic_v1>();
        require(sony2fuji_hdr_probe_camera_raw(pathStr.c_str(), &info, &diagnostic) == SONY2FUJI_STATUS_OK &&
                    info.width == 128 && info.height == 96,
                "HDR probe failed on deflate Bayer DNG");

        auto opts = initAbi<sony2fuji_hdr_decode_options_v1>();
        opts.intent = SONY2FUJI_INTENT_FINAL;
        PairOwner finalPair;
        const auto coldBefore = rawOpenDiagnostics();
        const auto status = sony2fuji_hdr_decode_camera_raw(nullptr, pathStr.c_str(), &opts, &finalPair.value, &diagnostic);
        const auto coldAfter = rawOpenDiagnostics();
        require(status == SONY2FUJI_STATUS_OK,
                "cold HDR FINAL decode failed on deflate Bayer DNG (status=" + std::to_string(status) + ")");
        require(finalPair.value.hdr.width == 128 && finalPair.value.hdr.height == 96 && finalPair.value.hdr.data != nullptr,
                "cold HDR FINAL decode returned invalid dimensions");
        require(finalPair.value.source_headroom > 1.05f,
                "cold HDR FINAL decode lost highlight headroom");
        require(coldAfter.dngSdkUnpackRetries == coldBefore.dngSdkUnpackRetries + 1,
                "cold HDR unpack must record exactly one DNG SDK unpack retry");
        require(fileRememberedNeedsDngSdk(pathStr),
                "successful HDR DNG SDK unpack must memoize file identity");

        // Warm HDR PREVIEW on the same file: must hit memo on inspectCameraHDR and need ZERO unpack retries!
        auto prevOpts = initAbi<sony2fuji_hdr_decode_options_v1>();
        prevOpts.intent = SONY2FUJI_INTENT_PREVIEW;
        prevOpts.long_edge = 64;
        PairOwner previewPair;
        const auto warmBefore = rawOpenDiagnostics();
        require(sony2fuji_hdr_decode_camera_raw(nullptr, pathStr.c_str(), &prevOpts, &previewPair.value, &diagnostic) ==
                    SONY2FUJI_STATUS_OK,
                "warm HDR PREVIEW decode failed on deflate Bayer DNG");
        const auto warmAfter = rawOpenDiagnostics();
        require(warmAfter.dngSdkMemoHits == warmBefore.dngSdkMemoHits + 1,
                "warm HDR decode must hit per-file SDK memo");
        require(warmAfter.dngSdkUnpackRetries == warmBefore.dngSdkUnpackRetries,
                "warm HDR decode must not trigger a redundant unpack retry");

        // HDR gain-map JPEG export must also succeed.
        auto expCfg = initAbi<sony2fuji_hdr_export_config_v1>();
        expCfg.base_color = SONY2FUJI_HDR_COLOR_SRGB;
        expCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        expCfg.jpeg_quality = 90;
        const std::string outJpg = (dir / "deflate-hdr.jpg").u8string();
        require(sony2fuji_hdr_export_jpeg(&finalPair.value, &expCfg, outJpg.c_str(), &diagnostic) == SONY2FUJI_STATUS_OK,
                "HDR gain-map JPEG export failed on deflate Bayer DNG");
        // Warm HDR with custom temperature WB: exercises ensureIdentificationMode() via memo with single open.
        auto dev = initAbi<sony2fuji_hdr_camera_development_v1>();
        dev.white_balance = SONY2FUJI_HDR_CAMERA_WB_TEMPERATURE;
        dev.temperature = 7200.0f;
        dev.tint = 8.0f;
        PairOwner tempWbPair;
        const auto wbBefore = rawOpenDiagnostics();
        require(sony2fuji_hdr_decode_camera_raw_with_development(
                    nullptr, pathStr.c_str(), &prevOpts, &dev, &tempWbPair.value, &diagnostic) == SONY2FUJI_STATUS_OK &&
                    tempWbPair.value.hdr.data != nullptr,
                "HDR temperature WB decode failed on deflate Bayer DNG");
        const auto wbAfter = rawOpenDiagnostics();
        require(wbAfter.dngSdkUnpackRetries == wbBefore.dngSdkUnpackRetries,
                "warm HDR temperature WB decode must not trigger an unpack retry");
    }

    // 3. Unsupported HDR DNG (JXL LinearRaw): probe and decode cleanly report UNSUPPORTED.
    {
        const std::string jxlPath = fixtureDir + "/linear-jxl-stage3-lens.dng";
        require(fs::is_regular_file(fs::u8path(jxlPath)), "missing fixture: " + jxlPath);
        auto info = initAbi<sony2fuji_hdr_source_info_v1>();
        auto diagnostic = initAbi<sony2fuji_hdr_diagnostic_v1>();
        require(sony2fuji_hdr_probe_camera_raw(jxlPath.c_str(), &info, &diagnostic) == SONY2FUJI_STATUS_UNSUPPORTED,
                "JXL LinearRaw DNG must cleanly report HDR unsupported");
        auto opts = initAbi<sony2fuji_hdr_decode_options_v1>();
        opts.intent = SONY2FUJI_INTENT_FINAL;
        PairOwner rejected;
        require(sony2fuji_hdr_decode_camera_raw(nullptr, jxlPath.c_str(), &opts, &rejected.value, &diagnostic) ==
                    SONY2FUJI_STATUS_UNSUPPORTED && !rejected.value.owner_token,
                "JXL LinearRaw DNG HDR decode must cleanly fail without publishing pixels");

        // Even after JXL DNG is memoized as needing DNG SDK, probeOutputSize must still defer post-decode.
        rememberFileNeedsDngSdk(jxlPath);
        uint32_t jxlW = 0, jxlH = 0;
        require(RAWProcessor::probeOutputSize(jxlPath, false, jxlW, jxlH) == ProbeSizeResult::DeferredPostDecode,
                "warm-memo JXL DNG probeOutputSize must remain DeferredPostDecode");
    }

    std::cout << "PASS HDR unpack DNG SDK retry, warm memo reuse, HDR on/off, and clean unsupported probe\n";
}

void testWbSwitchNoDoubleDecode(const fs::path& deflateDngPath, const std::string& fixtureDir) {
    // 1. Deflate Bayer DNG: cold load retries once, then WB-mode switches take 1 open + 0 unpack retries.
    {
        clearDngSdkMemoForTesting();
        const std::string pathStr = deflateDngPath.u8string();
        RAWProcessor raw;
        const auto loadBefore = rawOpenDiagnostics();
        require(raw.loadFile(pathStr) == ErrorCode::Success, "cold loadFile failed on deflate Bayer DNG");
        const auto loadAfter = rawOpenDiagnostics();
        require(loadAfter.dngSdkUnpackRetries == loadBefore.dngSdkUnpackRetries + 1,
                "cold deflate Bayer load must record one SDK unpack retry");

        RAWProcessOptions camOpts;
        camOpts.applyBaselineExposure = false;
        ImageData cam1, customImg, cam2;
        require(raw.process(camOpts, cam1) == ErrorCode::Success, "initial camera WB process failed");

        RAWProcessOptions customOpts = camOpts;
        customOpts.useCameraWhiteBalance = false;
        customOpts.useCustomWhiteBalance = true;
        customOpts.customWhiteBalance[0] = 1.35f;
        customOpts.customWhiteBalance[2] = 0.75f;
        const auto wb1Before = rawOpenDiagnostics();
        require(raw.process(customOpts, customImg) == ErrorCode::Success, "custom WB switch failed");
        const auto wb1After = rawOpenDiagnostics();
        require(wb1After.librawOpenCalls == wb1Before.librawOpenCalls + 1,
                "WB switch on memoized SDK DNG must perform exactly 1 LibRaw open (no double decode)");
        require(wb1After.dngSdkMemoHits == wb1Before.dngSdkMemoHits + 1,
                "WB switch must hit per-file SDK memo");
        require(wb1After.dngSdkUnpackRetries == wb1Before.dngSdkUnpackRetries,
                "WB switch must not trigger unpack retry");

        const auto wb2Before = rawOpenDiagnostics();
        require(raw.process(camOpts, cam2) == ErrorCode::Success, "camera WB restore failed");
        const auto wb2After = rawOpenDiagnostics();
        require(wb2After.librawOpenCalls == wb2Before.librawOpenCalls + 1 &&
                    wb2After.dngSdkMemoHits == wb2Before.dngSdkMemoHits + 1 &&
                    wb2After.dngSdkUnpackRetries == wb2Before.dngSdkUnpackRetries,
                "second WB switch must also decode once via memo");
        require(cam1.width == cam2.width && cam1.height == cam2.height &&
                    cam1.pixels.size() == cam2.pixels.size() &&
                    std::memcmp(cam1.pixels.data(), cam2.pixels.data(), cam1.pixels.size() * sizeof(RGB)) == 0,
                "camera -> custom -> camera WB round trip diverged");
        require(std::memcmp(cam1.pixels.data(), customImg.pixels.data(), cam1.pixels.size() * sizeof(RGB)) != 0,
                "custom WB had no visible effect");
    }

    // 2. JXL DNG fixture: WB-mode switches also decode once via memo and stay pixel-identical.
    {
        const std::string jxlPath = fixtureDir + "/linear-jxl-channel-levels.dng";
        require(fs::is_regular_file(fs::u8path(jxlPath)), "missing fixture: " + jxlPath);
        clearDngSdkMemoForTesting();

        RAWProcessor raw;
        require(raw.loadFile(jxlPath) == ErrorCode::Success, "JXL loadFile failed");
        require(fileRememberedNeedsDngSdk(jxlPath), "JXL DNG must be remembered in SDK memo");

        RAWProcessOptions camOpts;
        camOpts.applyBaselineExposure = false;
        ImageData cam1, customImg, cam2;
        require(raw.process(camOpts, cam1) == ErrorCode::Success, "JXL camera WB failed");

        RAWProcessOptions customOpts = camOpts;
        customOpts.useCameraWhiteBalance = false;
        customOpts.useCustomWhiteBalance = true;
        customOpts.customWhiteBalance[0] = 1.2f;
        customOpts.customWhiteBalance[2] = 0.8f;
        const auto wbBefore = rawOpenDiagnostics();
        require(raw.process(customOpts, customImg) == ErrorCode::Success, "JXL custom WB failed");
        const auto wbAfter = rawOpenDiagnostics();
        require(wbAfter.librawOpenCalls == wbBefore.librawOpenCalls + 1 &&
                    wbAfter.dngSdkMemoHits == wbBefore.dngSdkMemoHits + 1,
                "JXL WB switch must perform single SDK open via memo");
        require(raw.process(camOpts, cam2) == ErrorCode::Success, "JXL camera WB restore failed");
        require(cam1.pixels.size() == cam2.pixels.size() &&
                    std::memcmp(cam1.pixels.data(), cam2.pixels.data(), cam1.pixels.size() * sizeof(RGB)) == 0,
                "JXL camera WB round trip diverged");
    }

    std::cout << "PASS WB-mode switches reuse per-file SDK memo with single decode (no double decode)\n";
}
#endif

void testThreadSafetyAndBoundedMemo(const fs::path& dir, const fs::path& deflateDngPath) {
    clearDngSdkMemoForTesting();

    const fs::path plainPath = dir / "plain-concurrent.dng";
    SyntheticDngSpec plainSpec;
    plainSpec.compression = 1;
    plainSpec.model = "PlainConcurrent";
    writeSyntheticBayerDng(plainPath, dir, plainSpec);

    // Concurrent multi-thread open/memo stress test.
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    const std::string deflateStr = deflateDngPath.u8string();
    const std::string plainStr = plainPath.u8string();
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int iter = 0; iter < 8; ++iter) {
                const bool useDeflate = ((t + iter) & 1) == 0;
                const std::string& p = useDeflate ? deflateStr : plainStr;
                RawIdentificationMetadata meta;
                if (RAWProcessor::inspectIdentificationMetadata(p, meta) != ErrorCode::Success) {
                    ++failures;
                }
                if (useDeflate && isDngSdkEnabled()) {
                    RAWProcessor raw;
                    ImageData out;
                    if (raw.loadFile(p) != ErrorCode::Success || raw.process(RAWProcessOptions{}, out) != ErrorCode::Success) {
                        ++failures;
                    }
                }
            }
        });
    }
    for (auto& th : threads) th.join();
    require(failures.load() == 0, "concurrent open/memo stress failed");

    // Bounded LRU eviction check (>256 distinct files evicts the oldest entry).
    if (isDngSdkEnabled()) {
        clearDngSdkMemoForTesting();
        const fs::path lruDir = dir / "lru";
        require(fs::create_directories(lruDir), "create lru dir");
        std::vector<std::string> files;
        files.reserve(270);
        for (int i = 0; i < 270; ++i) {
            const fs::path f = lruDir / ("f" + std::to_string(i) + ".dng");
            {
                std::ofstream out(f, std::ios::binary);
                out << "x" << i;
            }
            files.push_back(f.u8string());
            rememberFileNeedsDngSdk(files.back());
        }
        require(!fileRememberedNeedsDngSdk(files.front()), "LRU memo must evict oldest entries beyond bound");
        require(fileRememberedNeedsDngSdk(files.back()), "LRU memo must retain newest entries");
    }

    std::cout << "PASS concurrent openRawFile safety and bounded LRU memo eviction\n";
}

void testExternalRawGateSamples(const fs::path& gateDir) {
    struct SampleCase {
        const char* filename;
        bool expectHdrSupported;
        bool expectPreviewMetering;
    };
    const SampleCase samples[] = {
        {"1824-Pentax_-_KP_-_14bit_3_2_.DNG", true, true},
        {"2471-Pentax_-_K-1_-_14bit_3_2_.PEF", true, true},
        {"2584-Panasonic_-_DC-G9_-_4_3.RW2", true, true},
        // 7081 embeds an Adobe RGB (preview_colorspace=3) preview; exposure metering intentionally skips >2,
        // while direct thumbnail extraction (Windows/Android path) still extracts the embedded JPEG.
        {"7081-Pentax_-_K-3_Mark_III_Monochrome_-_14bit_3_2_.DNG", false, false},
        {"974-Leica_-_M_Monochrom_-_16bit_3_2_.DNG", false, true},
    };
    for (const auto& sample : samples) {
        const fs::path rawPath = gateDir / sample.filename;
        require(fs::is_regular_file(rawPath), "missing requested raw-gate sample: " + rawPath.u8string());
        const std::string pathStr = rawPath.u8string();

        // 1. --info identification metadata
        RawIdentificationMetadata meta;
        require(RAWProcessor::inspectIdentificationMetadata(pathStr, meta) == ErrorCode::Success &&
                    !meta.cameraMake.empty() && !meta.cameraModel.empty() &&
                    meta.identifiedWidth > 0 && meta.identifiedHeight > 0,
                std::string("inspectIdentificationMetadata failed on ") + sample.filename);

        // 2. Focus point inspection
        sony2fuji_focus_point_info fp{};
        fp.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
        fp.struct_size = sizeof(fp);
        require(sony2fuji_inspect_raw_focus_point(pathStr.c_str(), &fp) == SONY2FUJI_STATUS_OK &&
                    fp.oriented_source_width > 0 && fp.oriented_source_height > 0,
                std::string("focus point inspection failed on ") + sample.filename);

        // 3. Embedded thumbnail (both preview_exposure and Windows/Android unpack_thumb path)
        const auto lum = loadPreviewLuminance(pathStr);
        if (sample.expectPreviewMetering) {
            require(lum.size() == 128u * 128u, std::string("loadPreviewLuminance failed on ") + sample.filename);
        } else {
            require(lum.empty(), std::string("expected non-sRGB preview to skip metering on ") + sample.filename);
        }
        {
            ScopedRaw scoped;
            require(openRawFile(*scoped.raw, pathStr, scoped.dngHost) == LIBRAW_SUCCESS &&
                        scoped.raw->unpack_thumb() == LIBRAW_SUCCESS,
                    std::string("thumbnail unpack failed on ") + sample.filename);
            std::unique_ptr<libraw_processed_image_t, decltype(&LibRaw::dcraw_clear_mem)> thumb(
                scoped.raw->dcraw_make_mem_thumb(), LibRaw::dcraw_clear_mem);
            require(thumb && thumb->data_size > 0, std::string("empty thumbnail on ") + sample.filename);
        }

        // 4. Lens metadata, size probe, and TIFF export EXIF
        LensMetadata lens;
        require(RAWProcessor::readLensMetadata(pathStr, lens) == ErrorCode::Success &&
                    !lens.cameraMake.empty() && !lens.cameraModel.empty(),
                std::string("readLensMetadata failed on ") + sample.filename);
        uint32_t probeW = 0, probeH = 0;
        require(RAWProcessor::probeOutputSize(pathStr, false, probeW, probeH) == ProbeSizeResult::Probed &&
                    probeW > 0 && probeH > 0,
                std::string("probeOutputSize failed on ") + sample.filename);
        const TiffCaptureMetadata cap = extractTiffCaptureMetadata(rawPath);
        require(!cap.make.empty() && !cap.model.empty(),
                std::string("extractTiffCaptureMetadata failed on ") + sample.filename);

        // 5. HDR OFF (SDR C ABI preview)
        {
            sony2fuji_session* session = nullptr;
            require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK, "create session");
            std::unique_ptr<sony2fuji_session, decltype(&sony2fuji_session_destroy)> guard(session, sony2fuji_session_destroy);
            sony2fuji_request req{};
            req.version = SONY2FUJI_REQUEST_VERSION;
            req.struct_size = sizeof(req);
            req.input_type = SONY2FUJI_INPUT_RAW;
            req.input_path = pathStr.c_str();
            req.wb_mode = SONY2FUJI_WB_CAMERA;
            req.brightness = req.contrast = req.saturation = 1.0f;
            req.intent = SONY2FUJI_INTENT_PREVIEW;
            req.preview_long_edge = 512;
            req.size_mode = SONY2FUJI_SIZE_NATIVE;
            req.output_target = SONY2FUJI_TARGET_BUFFER;
            req.output_format = SONY2FUJI_OUTPUT_RGBA8;
            sony2fuji_buffer buf{};
            require(sony2fuji_process(session, &req, &buf) == SONY2FUJI_STATUS_OK && buf.data &&
                        std::max(buf.width, buf.height) == 512,
                    std::string("HDR-off preview failed on ") + sample.filename);
            sony2fuji_release_buffer(&buf);
        }

        // 6. HDR ON (probe + preview decode on Bayer RAWs; clean UNSUPPORTED on monochrome DNGs)
        {
            auto info = initAbi<sony2fuji_hdr_source_info_v1>();
            auto diagnostic = initAbi<sony2fuji_hdr_diagnostic_v1>();
            const auto probeStatus = sony2fuji_hdr_probe_camera_raw(pathStr.c_str(), &info, &diagnostic);
            if (sample.expectHdrSupported) {
                require(probeStatus == SONY2FUJI_STATUS_OK && info.width > 0 && info.height > 0,
                        std::string("HDR probe failed on ") + sample.filename);
                auto opts = initAbi<sony2fuji_hdr_decode_options_v1>();
                opts.intent = SONY2FUJI_INTENT_PREVIEW;
                opts.long_edge = 512;
                PairOwner preview;
                require(sony2fuji_hdr_decode_camera_raw(nullptr, pathStr.c_str(), &opts, &preview.value, &diagnostic) ==
                            SONY2FUJI_STATUS_OK && preview.value.hdr.data != nullptr &&
                            std::max(preview.value.hdr.width, preview.value.hdr.height) == 512,
                        std::string("HDR preview decode failed on ") + sample.filename);
            } else {
                require(probeStatus == SONY2FUJI_STATUS_UNSUPPORTED,
                        std::string("monochrome DNG must cleanly report HDR unsupported: ") + sample.filename);
            }
        }

        std::cout << "PASS external sample " << sample.filename
                  << " (make=" << meta.cameraMake << ", model=" << meta.cameraModel
                  << ", size=" << probeW << "x" << probeH
                  << ", hdr=" << (sample.expectHdrSupported ? "on+off" : "off+clean-unsupported") << ")\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        std::string fixtureDir = TEST_FIXTURE_DIR;
        std::string rawGateDir;
        for (int i = 1; i < argc; ++i) {
            if (std::strcmp(argv[i], "--fixtures") == 0 && i + 1 < argc) {
                fixtureDir = argv[++i];
            } else if (std::strcmp(argv[i], "--raw-gate-dir") == 0 && i + 1 < argc) {
                rawGateDir = argv[++i];
            } else {
                std::cerr << "usage: raw_open_dng_sdk_tests [--fixtures <dir>] [--raw-gate-dir <dir>]\n";
                return 2;
            }
        }

        TempDir dir("rawlab-open-dng-sdk");
        const fs::path deflateDngPath = dir.path / "deflate-bayer.dng";
        SyntheticDngSpec deflateSpec;
        writeSyntheticBayerDng(deflateDngPath, dir.path, deflateSpec);

        testOpenHelperRetryMemoAndNonDng(dir.path);
        testAllMetadataAndThumbnailCallSites(dir.path, deflateDngPath);
#ifdef SONY2FUJI_ENABLE_DNGSDK
        testHdrUnpackRetryAndCleanUnsupported(dir.path, deflateDngPath, fixtureDir);
        testWbSwitchNoDoubleDecode(deflateDngPath, fixtureDir);
#else
        (void)fixtureDir;
#endif
        testThreadSafetyAndBoundedMemo(dir.path, deflateDngPath);

        if (!rawGateDir.empty()) {
            testExternalRawGateSamples(fs::u8path(rawGateDir));
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL raw_open_dng_sdk_tests: " << error.what() << '\n';
        return 1;
    }
}

#include "codecs/raster/tiff_metadata.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    TempDir() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("rawlab-capture-meta-" + std::to_string(stamp));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void require(bool cond, const std::string& msg, int line) {
    if (!cond) {
        throw std::runtime_error("capture_metadata_tests.cpp:" + std::to_string(line) + ": " + msg);
    }
}

#define CHECK(cond, msg) require((cond), (msg), __LINE__)

void pushLE16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void pushLE32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void pushLE64(std::vector<uint8_t>& buf, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        buf.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

void pushBE16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void pushBE32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
}

struct IfdEntrySpec {
    uint16_t tag = 0;
    uint16_t type = 0;
    uint32_t count = 0;
    std::vector<uint8_t> payload;
};

IfdEntrySpec asciiEntry(uint16_t tag, const std::string& text) {
    IfdEntrySpec e{tag, 2, static_cast<uint32_t>(text.size() + 1u), {}};
    e.payload.assign(text.begin(), text.end());
    e.payload.push_back(0);
    return e;
}

IfdEntrySpec shortEntry(uint16_t tag, uint16_t val) {
    IfdEntrySpec e{tag, 3, 1, {}};
    pushLE16(e.payload, val);
    return e;
}

IfdEntrySpec longEntry(uint16_t tag, uint32_t val) {
    IfdEntrySpec e{tag, 4, 1, {}};
    pushLE32(e.payload, val);
    return e;
}

IfdEntrySpec byteEntry(uint16_t tag, std::vector<uint8_t> bytes) {
    return IfdEntrySpec{tag, 1, static_cast<uint32_t>(bytes.size()), std::move(bytes)};
}

IfdEntrySpec undefinedEntry(uint16_t tag, std::vector<uint8_t> bytes) {
    return IfdEntrySpec{tag, 7, static_cast<uint32_t>(bytes.size()), std::move(bytes)};
}

IfdEntrySpec rationalEntry(uint16_t tag, std::initializer_list<std::pair<uint32_t, uint32_t>> vals) {
    IfdEntrySpec e{tag, 5, static_cast<uint32_t>(vals.size()), {}};
    for (const auto& [n, d] : vals) {
        pushLE32(e.payload, n);
        pushLE32(e.payload, d);
    }
    return e;
}

IfdEntrySpec srationalEntry(uint16_t tag, std::initializer_list<std::pair<int32_t, int32_t>> vals) {
    IfdEntrySpec e{tag, 10, static_cast<uint32_t>(vals.size()), {}};
    for (const auto& [n, d] : vals) {
        pushLE32(e.payload, static_cast<uint32_t>(n));
        pushLE32(e.payload, static_cast<uint32_t>(d));
    }
    return e;
}

// Serializes one classic LE IFD starting at `baseOffset` into `out`, returning bytes written.
std::vector<uint8_t> buildClassicIfdBlock(uint32_t baseOffset, const std::vector<IfdEntrySpec>& entries, uint32_t nextIfd = 0) {
    std::vector<uint8_t> out;
    const uint32_t tableSize = 2u + static_cast<uint32_t>(entries.size()) * 12u + 4u;
    uint32_t dataCursor = baseOffset + tableSize;
    std::vector<uint8_t> outOfLine;

    pushLE16(out, static_cast<uint16_t>(entries.size()));
    for (const auto& e : entries) {
        pushLE16(out, e.tag);
        pushLE16(out, e.type);
        pushLE32(out, e.count);
        if (e.payload.size() <= 4u) {
            uint8_t inlineBytes[4]{};
            if (!e.payload.empty()) std::memcpy(inlineBytes, e.payload.data(), e.payload.size());
            out.insert(out.end(), inlineBytes, inlineBytes + 4);
        } else {
            pushLE32(out, dataCursor);
            outOfLine.insert(outOfLine.end(), e.payload.begin(), e.payload.end());
            dataCursor += static_cast<uint32_t>(e.payload.size());
            if ((outOfLine.size() & 1u) != 0u) {
                outOfLine.push_back(0);
                ++dataCursor;
            }
        }
    }
    pushLE32(out, nextIfd);
    out.insert(out.end(), outOfLine.begin(), outOfLine.end());
    return out;
}

nlohmann::json extractJson(const fs::path& filePath) {
    sony2fuji_blob blob{};
    const std::string utf8 = filePath.u8string();
    const auto st = sony2fuji_extract_capture_metadata_json(utf8.c_str(), &blob);
    CHECK(st == SONY2FUJI_STATUS_OK, "sony2fuji_extract_capture_metadata_json failed with status " + std::to_string(st));
    CHECK(blob.data != nullptr && blob.size_bytes > 0, "empty json blob");
    const std::string text(static_cast<const char*>(blob.data), blob.size_bytes);
    sony2fuji_release_blob(&blob);
    return nlohmann::json::parse(text);
}

void writeSparseClassicTiffBeyond48MiB(const fs::path& path, bool unicodeUserComment) {
    constexpr uint32_t kIfd0Offset = 52u * 1024u * 1024u; // 52 MiB (> 48 MiB)
    constexpr uint64_t kFileSize = 60ULL * 1024ULL * 1024ULL;

    std::vector<uint8_t> userCommentBytes;
    if (unicodeUserComment) {
        userCommentBytes = {'U', 'N', 'I', 'C', 'O', 'D', 'E', 0, 0xFF, 0xFE, 'H', 0, 'i', 0, '!', 0};
    } else {
        const char ascii[] = "ASCII\0\0\0Golden sunset frame";
        userCommentBytes.assign(ascii, ascii + sizeof(ascii) - 1u);
    }

    const char gpsProc[] = "ASCII\0\0\0GPS";
    const char gpsArea[] = "ASCII\0\0\0Tokyo Bay";

    std::vector<IfdEntrySpec> exifEntries = {
        rationalEntry(0x829A, {{1, 500}}),
        rationalEntry(0x829D, {{28, 10}}),
        shortEntry(0x8822, 3),
        shortEntry(0x8827, 400),
        shortEntry(0x8830, 2),
        longEntry(0x8831, 400),
        longEntry(0x8832, 800),
        longEntry(0x8833, 1600),
        asciiEntry(0x9003, "2026:12:18 14:35:22"),
        asciiEntry(0x9004, "2026:12:18 14:35:22"),
        asciiEntry(0x9010, "+09:00"),
        asciiEntry(0x9011, "+09:00"),
        asciiEntry(0x9012, "+09:00"),
        srationalEntry(0x9201, {{896578, 100000}}),
        rationalEntry(0x9202, {{297085, 100000}}),
        srationalEntry(0x9203, {{-125, 100}}),
        srationalEntry(0x9204, {{-2, 3}}),
        rationalEntry(0x9205, {{200, 100}}),
        rationalEntry(0x9206, {{42, 10}}),
        shortEntry(0x9207, 5),
        shortEntry(0x9208, 1),
        shortEntry(0x9209, 16),
        rationalEntry(0x920A, {{500, 10}}),
        undefinedEntry(0x9286, userCommentBytes),
        asciiEntry(0x9290, "12"),
        asciiEntry(0x9291, "345"),
        asciiEntry(0x9292, "678"),
        shortEntry(0xA402, 1),
        shortEntry(0xA403, 0),
        rationalEntry(0xA404, {{15, 10}}),
        shortEntry(0xA405, 50),
        shortEntry(0xA406, 2),
        shortEntry(0xA407, 1),
        shortEntry(0xA408, 2),
        shortEntry(0xA409, 1),
        shortEntry(0xA40A, 2),
        shortEntry(0xA40C, 3),
        asciiEntry(0xA420, "DEAD0000BEEF1234"),
        asciiEntry(0xA430, "Owner Alice"),
        asciiEntry(0xA431, "BODY-9999"),
        rationalEntry(0xA432, {{24, 1}, {70, 1}, {28, 10}, {28, 10}}),
        asciiEntry(0xA433, "TestOptics"),
        asciiEntry(0xA434, "TO 24-70mm f/2.8"),
        asciiEntry(0xA435, "LENS-SN-52M"),
    };

    std::vector<IfdEntrySpec> gpsEntries = {
        byteEntry(0x0000, {2, 3, 0, 0}),
        asciiEntry(0x0001, "N"),
        rationalEntry(0x0002, {{35, 1}, {39, 1}, {1025, 100}}),
        asciiEntry(0x0003, "E"),
        rationalEntry(0x0004, {{139, 1}, {44, 1}, {3050, 100}}),
        byteEntry(0x0005, {0}),
        rationalEntry(0x0006, {{425, 10}}),
        rationalEntry(0x0007, {{5, 1}, {35, 1}, {22, 1}}),
        asciiEntry(0x0008, "12"),
        asciiEntry(0x0009, "A"),
        asciiEntry(0x000A, "3"),
        rationalEntry(0x000B, {{12, 10}}),
        asciiEntry(0x000C, "K"),
        rationalEntry(0x000D, {{150, 10}}),
        asciiEntry(0x000E, "T"),
        rationalEntry(0x000F, {{1805, 10}}),
        asciiEntry(0x0010, "M"),
        rationalEntry(0x0011, {{925, 10}}),
        asciiEntry(0x0012, "WGS-84"),
        undefinedEntry(0x001B, std::vector<uint8_t>(gpsProc, gpsProc + sizeof(gpsProc) - 1u)),
        undefinedEntry(0x001C, std::vector<uint8_t>(gpsArea, gpsArea + sizeof(gpsArea) - 1u)),
        asciiEntry(0x001D, "2026:12:18"),
        shortEntry(0x001E, 1),
        rationalEntry(0x001F, {{35, 10}}),
    };

    // Reserve IFD0 layout first to compute ExifIFD & GPSIFD offsets.
    // Include Latin-1 copyright sign (0xA9) to verify UTF-8 sanitization in JSON output.
    const std::string latin1Copyright = std::string("\xA9") + " 2026 Studio";
    auto makeIfd0 = [&](uint32_t exifOff, uint32_t gpsOff) {
        return std::vector<IfdEntrySpec>{
            asciiEntry(0x010E, "High-res test scene"),
            asciiEntry(0x010F, "SparseCam"),
            asciiEntry(0x0110, "SC-150MP"),
            shortEntry(0x0112, 6),
            asciiEntry(0x0132, "2026:12:18 14:35:22"),
            asciiEntry(0x013B, "Jane Photographer"),
            asciiEntry(0x8298, latin1Copyright),
            longEntry(0x8769, exifOff),
            longEntry(0x8825, gpsOff),
        };
    };

    const auto probeIfd0 = buildClassicIfdBlock(kIfd0Offset, makeIfd0(0, 0));
    const uint32_t exifOffset = kIfd0Offset + static_cast<uint32_t>(probeIfd0.size());
    const auto exifBlock = buildClassicIfdBlock(exifOffset, exifEntries);
    const uint32_t gpsOffset = exifOffset + static_cast<uint32_t>(exifBlock.size());
    const auto gpsBlock = buildClassicIfdBlock(gpsOffset, gpsEntries);
    const auto ifd0Block = buildClassicIfdBlock(kIfd0Offset, makeIfd0(exifOffset, gpsOffset));

    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        CHECK(static_cast<bool>(out), "failed to create sparse TIFF");
        std::vector<uint8_t> hdr;
        hdr.push_back('I');
        hdr.push_back('I');
        pushLE16(hdr, 42);
        pushLE32(hdr, kIfd0Offset);
        out.write(reinterpret_cast<const char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
    }
    fs::resize_file(path, kFileSize);
    {
        std::fstream rw(path, std::ios::binary | std::ios::in | std::ios::out);
        CHECK(static_cast<bool>(rw), "failed to reopen sparse TIFF");
        rw.seekp(static_cast<std::streamoff>(kIfd0Offset));
        rw.write(reinterpret_cast<const char*>(ifd0Block.data()), static_cast<std::streamsize>(ifd0Block.size()));
        rw.write(reinterpret_cast<const char*>(exifBlock.data()), static_cast<std::streamsize>(exifBlock.size()));
        rw.write(reinterpret_cast<const char*>(gpsBlock.data()), static_cast<std::streamsize>(gpsBlock.size()));
        CHECK(static_cast<bool>(rw), "failed to write sparse TIFF IFDs");
    }
}

void testSparseTiffBeyond48MiB(const TempDir& dir) {
    const fs::path sparsePath = dir.path / "tail_beyond_48m.tif";
    writeSparseClassicTiffBeyond48MiB(sparsePath, /*unicodeUserComment=*/false);

    const auto meta = sony2fuji::extractTiffCaptureMetadata(sparsePath, /*includeXmp=*/false);
    CHECK(meta.make == "SparseCam", "Make mismatch");
    CHECK(meta.model == "SC-150MP", "Model mismatch");
    CHECK(meta.hasOrientation && meta.orientation == 6, "Orientation mismatch");
    CHECK(meta.hasSensitivityType && meta.sensitivityType == 2, "SensitivityType mismatch");
    CHECK(meta.hasStandardOutputSensitivity && meta.standardOutputSensitivity == 400, "SOS mismatch");
    CHECK(meta.hasRecommendedExposureIndex && meta.recommendedExposureIndex == 800, "REI mismatch");
    CHECK(meta.hasIsoSpeedExif && meta.isoSpeedExif == 1600, "ISOSpeed mismatch");
    CHECK(meta.subSecTime == "12" && meta.subSecTimeOriginal == "345" && meta.subSecTimeDigitized == "678", "SubSecTime mismatch");
    CHECK(meta.hasSubjectDistance && meta.subjectDistance.num == 42 && meta.subjectDistance.den == 10, "SubjectDistance mismatch");
    CHECK(meta.hasDigitalZoomRatio && meta.digitalZoomRatio.num == 15 && meta.digitalZoomRatio.den == 10, "DigitalZoomRatio mismatch");
    CHECK(meta.hasSceneCaptureType && meta.sceneCaptureType == 2, "SceneCaptureType mismatch");
    CHECK(meta.hasGainControl && meta.gainControl == 1, "GainControl mismatch");
    CHECK(meta.hasContrast && meta.contrast == 2, "Contrast mismatch");
    CHECK(meta.hasSaturation && meta.saturation == 1, "Saturation mismatch");
    CHECK(meta.hasSharpness && meta.sharpness == 2, "Sharpness mismatch");
    CHECK(meta.hasSubjectDistanceRange && meta.subjectDistanceRange == 3, "SubjectDistanceRange mismatch");
    CHECK(meta.userComment == "Golden sunset frame", "UserComment mismatch: " + meta.userComment);
    CHECK(meta.imageUniqueId == "DEAD0000BEEF1234", "ImageUniqueID mismatch");
    CHECK(meta.lensSerialNumber == "LENS-SN-52M", "LensSerialNumber mismatch");
    CHECK(meta.gps.hasVersionId && meta.gps.versionId == (std::array<uint8_t, 4>{2, 3, 0, 0}), "GPSVersionID mismatch");
    CHECK(meta.gps.processingMethod == "GPS", "GPSProcessingMethod mismatch");
    CHECK(meta.gps.areaInformation == "Tokyo Bay", "GPSAreaInformation mismatch");
    CHECK(meta.gps.hasDifferential && meta.gps.differential == 1, "GPSDifferential mismatch");
    CHECK(meta.gps.hasHPositioningError && meta.gps.hPositioningError.num == 35 && meta.gps.hPositioningError.den == 10, "GPSHPositioningError mismatch");

    const auto j = extractJson(sparsePath);
    CHECK(j.at("Make") == "SparseCam", "JSON Make mismatch");
    CHECK(j.at("Model") == "SC-150MP", "JSON Model mismatch");
    CHECK(j.at("Artist") == "Jane Photographer", "JSON Artist mismatch");
    CHECK(j.at("Copyright") == "\xC2\xA9 2026 Studio", "JSON UTF-8 sanitized Copyright mismatch");
    CHECK(j.at("ImageDescription") == "High-res test scene", "JSON ImageDescription mismatch");
    CHECK(j.at("DateTime") == "2026:12:18 14:35:22", "JSON DateTime mismatch");
    CHECK(j.at("Orientation") == "6", "JSON Orientation mismatch");
    CHECK(j.at("ExposureTime") == "1/500", "JSON ExposureTime mismatch");
    CHECK(j.at("FNumber") == "28/10", "JSON FNumber mismatch");
    CHECK(j.at("ExposureProgram") == "3", "JSON ExposureProgram mismatch");
    CHECK(j.at("PhotographicSensitivity") == "400", "JSON ISO mismatch");
    CHECK(j.at("SensitivityType") == "2", "JSON SensitivityType mismatch");
    CHECK(j.at("StandardOutputSensitivity") == "400", "JSON SOS mismatch");
    CHECK(j.at("RecommendedExposureIndex") == "800", "JSON REI mismatch");
    CHECK(j.at("ISOSpeed") == "1600", "JSON ISOSpeed mismatch");
    CHECK(j.at("DateTimeOriginal") == "2026:12:18 14:35:22", "JSON DTO mismatch");
    CHECK(j.at("DateTimeDigitized") == "2026:12:18 14:35:22", "JSON DTD mismatch");
    CHECK(j.at("SubSecTime") == "12", "JSON SubSecTime mismatch");
    CHECK(j.at("SubSecTimeOriginal") == "345", "JSON SubSecTimeOriginal mismatch");
    CHECK(j.at("SubSecTimeDigitized") == "678", "JSON SubSecTimeDigitized mismatch");
    CHECK(j.at("OffsetTime") == "+09:00", "JSON OffsetTime mismatch");
    CHECK(j.at("OffsetTimeOriginal") == "+09:00", "JSON OffsetTimeOriginal mismatch");
    CHECK(j.at("OffsetTimeDigitized") == "+09:00", "JSON OffsetTimeDigitized mismatch");
    CHECK(j.at("ShutterSpeedValue") == "896578/100000", "JSON ShutterSpeedValue mismatch");
    CHECK(j.at("ApertureValue") == "297085/100000", "JSON ApertureValue mismatch");
    CHECK(j.at("BrightnessValue") == "-125/100", "JSON BrightnessValue mismatch");
    CHECK(j.at("ExposureBiasValue") == "-2/3", "JSON ExposureBiasValue mismatch");
    CHECK(j.at("MaxApertureValue") == "200/100", "JSON MaxApertureValue mismatch");
    CHECK(j.at("SubjectDistance") == "42/10", "JSON SubjectDistance mismatch");
    CHECK(j.at("MeteringMode") == "5", "JSON MeteringMode mismatch");
    CHECK(j.at("LightSource") == "1", "JSON LightSource mismatch");
    CHECK(j.at("Flash") == "16", "JSON Flash mismatch");
    CHECK(j.at("FocalLength") == "500/10", "JSON FocalLength mismatch");
    CHECK(j.at("FocalLengthIn35mmFilm") == "50", "JSON FocalLengthIn35mmFilm mismatch");
    CHECK(j.at("ExposureMode") == "1", "JSON ExposureMode mismatch");
    CHECK(j.at("WhiteBalance") == "0", "JSON WhiteBalance mismatch");
    CHECK(j.at("DigitalZoomRatio") == "15/10", "JSON DigitalZoomRatio mismatch");
    CHECK(j.at("SceneCaptureType") == "2", "JSON SceneCaptureType mismatch");
    CHECK(j.at("GainControl") == "1", "JSON GainControl mismatch");
    CHECK(j.at("Contrast") == "2", "JSON Contrast mismatch");
    CHECK(j.at("Saturation") == "1", "JSON Saturation mismatch");
    CHECK(j.at("Sharpness") == "2", "JSON Sharpness mismatch");
    CHECK(j.at("SubjectDistanceRange") == "3", "JSON SubjectDistanceRange mismatch");
    CHECK(j.at("UserComment") == "Golden sunset frame", "JSON UserComment mismatch");
    CHECK(j.at("ImageUniqueID") == "DEAD0000BEEF1234", "JSON ImageUniqueID mismatch");
    CHECK(j.at("CameraOwnerName") == "Owner Alice", "JSON CameraOwnerName mismatch");
    CHECK(j.at("BodySerialNumber") == "BODY-9999", "JSON BodySerialNumber mismatch");
    CHECK(j.at("LensSpecification") == "24/1,70/1,28/10,28/10", "JSON LensSpecification mismatch");
    CHECK(j.at("LensMake") == "TestOptics", "JSON LensMake mismatch");
    CHECK(j.at("LensModel") == "TO 24-70mm f/2.8", "JSON LensModel mismatch");
    CHECK(j.at("LensSerialNumber") == "LENS-SN-52M", "JSON LensSerialNumber mismatch");
    CHECK(j.at("GPSVersionID").get<std::string>() == std::string("\x02\x03\x00\x00", 4), "JSON GPSVersionID mismatch");
    CHECK(j.at("GPSLatitudeRef") == "N", "JSON GPSLatitudeRef mismatch");
    CHECK(j.at("GPSLatitude") == "35/1,39/1,1025/100", "JSON GPSLatitude mismatch");
    CHECK(j.at("GPSLongitudeRef") == "E", "JSON GPSLongitudeRef mismatch");
    CHECK(j.at("GPSLongitude") == "139/1,44/1,3050/100", "JSON GPSLongitude mismatch");
    CHECK(j.at("GPSAltitudeRef") == "0", "JSON GPSAltitudeRef mismatch");
    CHECK(j.at("GPSAltitude") == "425/10", "JSON GPSAltitude mismatch");
    CHECK(j.at("GPSTimeStamp") == "05:35:22", "JSON GPSTimeStamp mismatch");
    CHECK(j.at("GPSDateStamp") == "2026:12:18", "JSON GPSDateStamp mismatch");
    CHECK(j.at("GPSSatellites") == "12", "JSON GPSSatellites mismatch");
    CHECK(j.at("GPSStatus") == "A", "JSON GPSStatus mismatch");
    CHECK(j.at("GPSMeasureMode") == "3", "JSON GPSMeasureMode mismatch");
    CHECK(j.at("GPSDOP") == "12/10", "JSON GPSDOP mismatch");
    CHECK(j.at("GPSSpeedRef") == "K", "JSON GPSSpeedRef mismatch");
    CHECK(j.at("GPSSpeed") == "150/10", "JSON GPSSpeed mismatch");
    CHECK(j.at("GPSTrackRef") == "T", "JSON GPSTrackRef mismatch");
    CHECK(j.at("GPSTrack") == "1805/10", "JSON GPSTrack mismatch");
    CHECK(j.at("GPSImgDirectionRef") == "M", "JSON GPSImgDirectionRef mismatch");
    CHECK(j.at("GPSImgDirection") == "925/10", "JSON GPSImgDirection mismatch");
    CHECK(j.at("GPSMapDatum") == "WGS-84", "JSON GPSMapDatum mismatch");
    CHECK(j.at("GPSProcessingMethod") == "GPS", "JSON GPSProcessingMethod mismatch");
    CHECK(j.at("GPSAreaInformation") == "Tokyo Bay", "JSON GPSAreaInformation mismatch");
    CHECK(j.at("GPSDifferential") == "1", "JSON GPSDifferential mismatch");
    CHECK(j.at("GPSHPositioningError") == "35/10", "JSON GPSHPositioningError mismatch");

    // Also verify UNICODE UTF-16 UserComment decoding.
    const fs::path unicodePath = dir.path / "unicode_comment.tif";
    writeSparseClassicTiffBeyond48MiB(unicodePath, /*unicodeUserComment=*/true);
    CHECK(extractJson(unicodePath).at("UserComment") == "Hi!", "UNICODE UserComment mismatch");

    // Verify out-of-range (> INT_MAX) finite GPSTimeStamp rationals clamp in double without float-to-int UB.
    const fs::path hugeGpsTsPath = dir.path / "huge_gps_ts.tif";
    {
        const auto probe0 = buildClassicIfdBlock(8, {longEntry(0x8825, 0)});
        const uint32_t gpsOff = 8u + static_cast<uint32_t>(probe0.size());
        const auto ifd0 = buildClassicIfdBlock(8, {longEntry(0x8825, gpsOff)});
        const auto gps = buildClassicIfdBlock(gpsOff, {
            rationalEntry(0x0007, {{4000000000u, 1u}, {3000000000u, 1u}, {2500000000u, 1u}}),
        });
        std::vector<uint8_t> t{'I', 'I'};
        pushLE16(t, 42);
        pushLE32(t, 8);
        t.insert(t.end(), ifd0.begin(), ifd0.end());
        t.insert(t.end(), gps.begin(), gps.end());
        std::ofstream out(hugeGpsTsPath, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(t.data()), static_cast<std::streamsize>(t.size()));
    }
    CHECK(extractJson(hugeGpsTsPath).at("GPSTimeStamp") == "99:99:99", "huge GPSTimeStamp clamp mismatch");
}

void testBigTiffBeyond48MiBAndContainers(const TempDir& dir) {
    // 1. BigTIFF (magic 43) with IFD0 & ExifIFD placed at 52 MiB.
    const fs::path bigTiffPath = dir.path / "big_beyond_48m.btf";
    constexpr uint64_t kIfd0 = 52ULL * 1024ULL * 1024ULL;
    constexpr uint64_t kFileSize = 54ULL * 1024ULL * 1024ULL;
    const std::string makeStr = "BigCam";
    const std::string serialStr = "BIG-LENS-42";

    std::vector<uint8_t> block;
    const uint64_t exifOff = kIfd0 + 8 + 2 * 20 + 8;
    const uint64_t serialOff = exifOff + 8 + 1 * 20 + 8;
    // IFD0: 2 entries (Make inline <=8, ExifIFD pointer)
    pushLE64(block, 2);
    pushLE16(block, 0x010F); pushLE16(block, 2); pushLE64(block, makeStr.size() + 1u);
    {
        uint8_t inl[8]{};
        std::memcpy(inl, makeStr.data(), makeStr.size());
        block.insert(block.end(), inl, inl + 8);
    }
    pushLE16(block, 0x8769); pushLE16(block, 16); pushLE64(block, 1); pushLE64(block, exifOff);
    pushLE64(block, 0);
    // ExifIFD: 1 entry (LensSerialNumber out-of-line >8)
    pushLE64(block, 1);
    pushLE16(block, 0xA435); pushLE16(block, 2); pushLE64(block, serialStr.size() + 1u); pushLE64(block, serialOff);
    pushLE64(block, 0);
    block.insert(block.end(), serialStr.begin(), serialStr.end());
    block.push_back(0);

    {
        std::ofstream out(bigTiffPath, std::ios::binary | std::ios::trunc);
        std::vector<uint8_t> hdr{'I', 'I'};
        pushLE16(hdr, 43);
        pushLE16(hdr, 8);
        pushLE16(hdr, 0);
        pushLE64(hdr, kIfd0);
        out.write(reinterpret_cast<const char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
    }
    fs::resize_file(bigTiffPath, kFileSize);
    {
        std::fstream rw(bigTiffPath, std::ios::binary | std::ios::in | std::ios::out);
        rw.seekp(static_cast<std::streamoff>(kIfd0));
        rw.write(reinterpret_cast<const char*>(block.data()), static_cast<std::streamsize>(block.size()));
    }
    const auto bigJson = extractJson(bigTiffPath);
    CHECK(bigJson.at("Make") == "BigCam", "BigTIFF Make mismatch");
    CHECK(bigJson.at("LensSerialNumber") == "BIG-LENS-42", "BigTIFF LensSerialNumber mismatch");

    // 2. CR3 container with CMT1 (IFD0) + CMT2 (direct ExifIFD) + CMT4 (direct GPS IFD).
    auto box = [](const char type[4], const std::vector<uint8_t>& payload) {
        std::vector<uint8_t> b;
        pushBE32(b, static_cast<uint32_t>(8u + payload.size()));
        b.insert(b.end(), type, type + 4);
        b.insert(b.end(), payload.begin(), payload.end());
        return b;
    };
    auto tiffWrap = [](const std::vector<IfdEntrySpec>& entries) {
        std::vector<uint8_t> t{'I', 'I'};
        pushLE16(t, 42);
        pushLE32(t, 8);
        const auto ifd = buildClassicIfdBlock(8, entries);
        t.insert(t.end(), ifd.begin(), ifd.end());
        return t;
    };
    const auto cmt1 = box("CMT1", tiffWrap({asciiEntry(0x010F, "Canon"), asciiEntry(0x0110, "EOS R5")}));
    const auto cmt2 = box("CMT2", tiffWrap({shortEntry(0x8827, 800), asciiEntry(0xA435, "CR3-LENS-77")}));
    const auto cmt4 = box("CMT4", tiffWrap({asciiEntry(0x0001, "S"), asciiEntry(0x001D, "2026:01:02")}));
    static constexpr uint8_t kCanonUuid[16] = {
        0x85, 0xC0, 0xB6, 0x87, 0x82, 0x0F, 0x11, 0xE0,
        0x81, 0x11, 0xF4, 0xCE, 0x46, 0x2B, 0x6A, 0x48,
    };
    std::vector<uint8_t> uuidPayload(kCanonUuid, kCanonUuid + 16);
    uuidPayload.insert(uuidPayload.end(), cmt1.begin(), cmt1.end());
    uuidPayload.insert(uuidPayload.end(), cmt2.begin(), cmt2.end());
    uuidPayload.insert(uuidPayload.end(), cmt4.begin(), cmt4.end());
    const auto moov = box("moov", box("uuid", uuidPayload));
    const std::string ftypStr("crx \0\0\0\0crx ", 12);
    const auto ftyp = box("ftyp", std::vector<uint8_t>(ftypStr.begin(), ftypStr.end()));
    const fs::path cr3Path = dir.path / "synthetic.cr3";
    {
        std::ofstream out(cr3Path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(ftyp.data()), static_cast<std::streamsize>(ftyp.size()));
        out.write(reinterpret_cast<const char*>(moov.data()), static_cast<std::streamsize>(moov.size()));
    }
    const auto cr3Json = extractJson(cr3Path);
    CHECK(cr3Json.at("Make") == "Canon", "CR3 Make mismatch");
    CHECK(cr3Json.at("Model") == "EOS R5", "CR3 Model mismatch");
    CHECK(cr3Json.at("PhotographicSensitivity") == "800", "CR3 ISO mismatch");
    CHECK(cr3Json.at("LensSerialNumber") == "CR3-LENS-77", "CR3 LensSerialNumber mismatch");
    CHECK(cr3Json.at("GPSLatitudeRef") == "S" && cr3Json.at("GPSDateStamp") == "2026:01:02", "CR3 GPS mismatch");

    // 3. RAF container wrapping a JPEG with APP1 EXIF.
    const auto exifTiff = [&]() {
        const auto probe0 = buildClassicIfdBlock(8, {asciiEntry(0x010F, "FUJIFILM"), longEntry(0x8769, 0)});
        const uint32_t exifOff = 8u + static_cast<uint32_t>(probe0.size());
        const auto ifd0 = buildClassicIfdBlock(8, {asciiEntry(0x010F, "FUJIFILM"), longEntry(0x8769, exifOff)});
        const auto exif = buildClassicIfdBlock(exifOff, {shortEntry(0x8827, 640), asciiEntry(0xA435, "RAF-LENS-88")});
        std::vector<uint8_t> t{'I', 'I'};
        pushLE16(t, 42);
        pushLE32(t, 8);
        t.insert(t.end(), ifd0.begin(), ifd0.end());
        t.insert(t.end(), exif.begin(), exif.end());
        return t;
    }();
    std::vector<uint8_t> jpeg{0xFF, 0xD8, 0xFF, 0xE1};
    pushBE16(jpeg, static_cast<uint16_t>(2 + 6 + exifTiff.size()));
    const char exifHdr[6] = {'E', 'x', 'i', 'f', 0, 0};
    jpeg.insert(jpeg.end(), exifHdr, exifHdr + 6);
    jpeg.insert(jpeg.end(), exifTiff.begin(), exifTiff.end());
    jpeg.push_back(0xFF); jpeg.push_back(0xD9);

    std::vector<uint8_t> raf(96, 0);
    std::memcpy(raf.data(), "FUJIFILMCCD-RAW ", 16);
    const uint32_t jpegOff = 96;
    const uint32_t jpegLen = static_cast<uint32_t>(jpeg.size());
    raf[84] = (jpegOff >> 24) & 0xFFu; raf[85] = (jpegOff >> 16) & 0xFFu; raf[86] = (jpegOff >> 8) & 0xFFu; raf[87] = jpegOff & 0xFFu;
    raf[88] = (jpegLen >> 24) & 0xFFu; raf[89] = (jpegLen >> 16) & 0xFFu; raf[90] = (jpegLen >> 8) & 0xFFu; raf[91] = jpegLen & 0xFFu;
    raf.insert(raf.end(), jpeg.begin(), jpeg.end());
    const fs::path rafPath = dir.path / "synthetic.raf";
    {
        std::ofstream out(rafPath, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(raf.data()), static_cast<std::streamsize>(raf.size()));
    }
    const auto rafJson = extractJson(rafPath);
    CHECK(rafJson.at("Make") == "FUJIFILM", "RAF Make mismatch");
    CHECK(rafJson.at("PhotographicSensitivity") == "640", "RAF ISO mismatch");
    CHECK(rafJson.at("LensSerialNumber") == "RAF-LENS-88", "RAF LensSerialNumber mismatch");
}

void testErrorContracts(const TempDir& dir) {
    sony2fuji_blob blob{};
    CHECK(sony2fuji_extract_capture_metadata_json(nullptr, &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "null path");
    CHECK(sony2fuji_extract_capture_metadata_json("", &blob) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "empty path");
    CHECK(sony2fuji_extract_capture_metadata_json("/tmp/x", nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "null out");
    const fs::path missing = dir.path / "does_not_exist.pef";
    CHECK(sony2fuji_extract_capture_metadata_json(missing.u8string().c_str(), &blob) == SONY2FUJI_STATUS_IO_ERROR, "missing file");
    CHECK(sony2fuji_extract_capture_metadata_json(dir.path.u8string().c_str(), &blob) == SONY2FUJI_STATUS_UNSUPPORTED, "directory");
}

fs::path findRealRawGateDir() {
    if (const char* envDir = std::getenv("RAWLAB_TEST_RAW_GATE_DIRECTORY"); envDir && envDir[0] != '\0') {
        fs::path p(envDir);
        if (fs::is_directory(p)) return p;
    }
    // Check shared cache relative to source tree or parent worktree root.
    const std::vector<fs::path> candidates = {
        fs::path(TEST_REPO_ROOT) / ".cache/shared/raw-gate-2026-12",
        fs::path(TEST_REPO_ROOT).parent_path().parent_path() / "rawtools/.cache/shared/raw-gate-2026-12",
    };
    for (const auto& c : candidates) {
        std::error_code ec;
        if (fs::is_directory(c, ec) && !ec) return c;
    }
    return {};
}

void testRealLargeRawGateSamples() {
    const bool required = []() {
        const char* v = std::getenv("RAWLAB_REQUIRE_REAL_RAW_GATE");
        return v && std::string(v) == "1";
    }();
    const fs::path gateDir = findRealRawGateDir();
    const fs::path pefPath = gateDir.empty() ? fs::path{} : (gateDir / "2471-Pentax_-_K-1_-_14bit_3_2_.PEF");
    const fs::path iiqPath = gateDir.empty() ? fs::path{} : (gateDir / "3900-Phase_One_-_IQ4_150MP_-_IIQ_L_4_3_.iiq");
    if (!fs::is_regular_file(pefPath) || !fs::is_regular_file(iiqPath)) {
        if (required) {
            CHECK(false, "RAWLAB_REQUIRE_REAL_RAW_GATE=1 but 2471/3900 samples were not found");
        }
        std::cout << "capture_metadata_tests: optional real 2471/3900 samples not present locally (synthetic checks passed)\n";
        return;
    }

    // 1. 2471 Pentax K-1 pixel-shift PEF (175.8 MB; SubIFD at ~46.5 MB before ExifIFD)
    const auto pef = extractJson(pefPath);
    CHECK(pef.at("Make") == "RICOH IMAGING COMPANY, LTD.", "2471 Make mismatch");
    CHECK(pef.at("Model") == "PENTAX K-1", "2471 Model mismatch");
    CHECK(pef.at("DateTime") == "2018:03:23 13:22:08", "2471 DateTime mismatch");
    CHECK(pef.at("DateTimeOriginal") == "2018:03:23 13:22:08", "2471 DateTimeOriginal mismatch");
    CHECK(pef.at("DateTimeDigitized") == "2018:03:23 13:22:08", "2471 DateTimeDigitized mismatch");
    CHECK(pef.at("ExposureTime") == "1/125", "2471 ExposureTime mismatch");
    CHECK(pef.at("FNumber") == "140/10", "2471 FNumber mismatch");
    CHECK(pef.at("ExposureProgram") == "3", "2471 ExposureProgram mismatch");
    CHECK(pef.at("PhotographicSensitivity") == "160", "2471 PhotographicSensitivity mismatch");
    CHECK(pef.at("SensitivityType") == "1", "2471 SensitivityType mismatch");
    CHECK(pef.at("StandardOutputSensitivity") == "160", "2471 StandardOutputSensitivity mismatch");
    CHECK(pef.at("ExposureBiasValue") == "0/10", "2471 ExposureBiasValue mismatch");
    CHECK(pef.at("MeteringMode") == "2", "2471 MeteringMode mismatch");
    CHECK(pef.at("Flash") == "16", "2471 Flash mismatch");
    CHECK(pef.at("FocalLength") == "3500/100", "2471 FocalLength mismatch");
    CHECK(pef.at("FocalLengthIn35mmFilm") == "35", "2471 FocalLengthIn35mmFilm mismatch");
    CHECK(pef.at("ExposureMode") == "0", "2471 ExposureMode mismatch");
    CHECK(pef.at("WhiteBalance") == "0", "2471 WhiteBalance mismatch");
    CHECK(pef.at("SceneCaptureType") == "0", "2471 SceneCaptureType mismatch");
    CHECK(pef.at("Contrast") == "0", "2471 Contrast mismatch");
    CHECK(pef.at("Saturation") == "0", "2471 Saturation mismatch");
    CHECK(pef.at("Sharpness") == "0", "2471 Sharpness mismatch");
    CHECK(pef.at("SubjectDistanceRange") == "3", "2471 SubjectDistanceRange mismatch");
    CHECK(pef.at("Orientation") == "1", "2471 Orientation mismatch");
    CHECK(pef.at("GPSVersionID").get<std::string>() == std::string("\x02\x03\x00\x00", 4), "2471 GPSVersionID mismatch");
    std::cout << "2471 extracted tags (" << pef.size() << "): " << pef.dump() << "\n";

    // 2. 3900 Phase One IQ4 150MP IIQ (168.4 MB; IFD0 at 168.38 MB, ExifIFD at 168.40 MB)
    const auto iiq = extractJson(iiqPath);
    CHECK(iiq.at("Make") == "Phase One", "3900 Make mismatch");
    CHECK(iiq.at("Model") == "IQ4 150MP", "3900 Model mismatch");
    CHECK(iiq.at("DateTime") == "2020:03:31 17:26:12", "3900 DateTime mismatch (must match DateTimeOriginal, no TZ shift)");
    CHECK(iiq.at("DateTimeOriginal") == "2020:03:31 17:26:12", "3900 DateTimeOriginal mismatch");
    CHECK(iiq.at("DateTimeDigitized") == "2020:03:31 17:26:12", "3900 DateTimeDigitized mismatch");
    CHECK(iiq.at("ExposureTime") == "8000/1000000", "3900 ExposureTime mismatch");
    CHECK(iiq.at("FNumber") == "560/100", "3900 FNumber mismatch");
    CHECK(iiq.at("ExposureProgram") == "2", "3900 ExposureProgram mismatch");
    CHECK(iiq.at("PhotographicSensitivity") == "100", "3900 PhotographicSensitivity mismatch");
    CHECK(iiq.at("ShutterSpeedValue") == "696578/100000", "3900 ShutterSpeedValue mismatch");
    CHECK(iiq.at("ApertureValue") == "49709/10000", "3900 ApertureValue mismatch");
    CHECK(iiq.at("ExposureBiasValue") == "0/1000", "3900 ExposureBiasValue mismatch");
    CHECK(iiq.at("LightSource") == "1", "3900 LightSource mismatch");
    CHECK(iiq.at("FocalLength") == "450/10", "3900 FocalLength mismatch");
    CHECK(iiq.at("WhiteBalance") == "1", "3900 WhiteBalance mismatch");
    CHECK(iiq.at("ImageUniqueID") == "000000004A4430313031383800009C81", "3900 ImageUniqueID mismatch");
    std::cout << "3900 extracted tags (" << iiq.size() << "): " << iiq.dump() << "\n";
}

} // namespace

int main() {
    try {
        TempDir dir;
        testSparseTiffBeyond48MiB(dir);
        testBigTiffBeyond48MiBAndContainers(dir);
        testErrorContracts(dir);
        testRealLargeRawGateSamples();
        std::cout << "capture_metadata_tests: ALL PASSED\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}

#include "sony2fuji/ffi/sony2fuji_c.h"
#include "codecs/raster/tiff_metadata.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

namespace {

// Ensures arbitrary camera-written bytes (sometimes Latin-1) produce valid UTF-8 for JSON serialization.
std::string ensureValidUtf8(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    size_t i = 0;
    const size_t n = input.size();
    auto isCont = [&](size_t idx) -> bool {
        return idx < n && (static_cast<unsigned char>(input[idx]) & 0xC0u) == 0x80u;
    };
    while (i < n) {
        const unsigned char b0 = static_cast<unsigned char>(input[i]);
        if (b0 < 0x80u) {
            out.push_back(static_cast<char>(b0));
            ++i;
            continue;
        }
        if ((b0 & 0xE0u) == 0xC0u && b0 >= 0xC2u && isCont(i + 1)) {
            out.append(input.data() + i, 2);
            i += 2;
            continue;
        }
        if ((b0 & 0xF0u) == 0xE0u && isCont(i + 1) && isCont(i + 2)) {
            const unsigned char b1 = static_cast<unsigned char>(input[i + 1]);
            const bool overlong = (b0 == 0xE0u && b1 < 0xA0u);
            const bool surrogate = (b0 == 0xEDu && b1 >= 0xA0u);
            if (!overlong && !surrogate) {
                out.append(input.data() + i, 3);
                i += 3;
                continue;
            }
        }
        if ((b0 & 0xF8u) == 0xF0u && b0 <= 0xF4u && isCont(i + 1) && isCont(i + 2) && isCont(i + 3)) {
            const unsigned char b1 = static_cast<unsigned char>(input[i + 1]);
            const bool overlong = (b0 == 0xF0u && b1 < 0x90u);
            const bool tooHigh = (b0 == 0xF4u && b1 >= 0x90u);
            if (!overlong && !tooHigh) {
                out.append(input.data() + i, 4);
                i += 4;
                continue;
            }
        }
        // Fallback: interpret stray high byte as ISO-8859-1 code point.
        out.push_back(static_cast<char>(0xC0u | (b0 >> 6)));
        out.push_back(static_cast<char>(0x80u | (b0 & 0x3Fu)));
        ++i;
    }
    return out;
}

void setString(nlohmann::json& obj, const char* key, const std::string& value) {
    if (!value.empty()) {
        obj[key] = ensureValidUtf8(value);
    }
}

void setUint(nlohmann::json& obj, const char* key, bool present, uint64_t value) {
    if (present) {
        obj[key] = std::to_string(value);
    }
}

std::string formatRational(const sony2fuji::TiffExifRational& r) {
    return std::to_string(r.num) + "/" + std::to_string(r.den);
}

void setRational(nlohmann::json& obj, const char* key, bool present, const sony2fuji::TiffExifRational& r) {
    if (present && r.valid()) {
        obj[key] = formatRational(r);
    }
}

void setSRational(nlohmann::json& obj, const char* key, bool present, const sony2fuji::TiffExifSRational& r) {
    if (!present || !r.valid()) return;
    int64_t num = r.num;
    int64_t den = r.den;
    if (den < 0) {
        num = -num;
        den = -den;
    }
    obj[key] = std::to_string(num) + "/" + std::to_string(den);
}

template <size_t N>
void setRationalArray(
    nlohmann::json& obj,
    const char* key,
    bool present,
    const std::array<sony2fuji::TiffExifRational, N>& values
) {
    if (!present) return;
    for (const auto& r : values) {
        if (!r.valid()) return;
    }
    std::string formatted;
    for (size_t i = 0; i < N; ++i) {
        if (i > 0) formatted.push_back(',');
        formatted += formatRational(values[i]);
    }
    obj[key] = std::move(formatted);
}

void setGpsTimeStamp(
    nlohmann::json& obj,
    bool present,
    const std::array<sony2fuji::TiffExifRational, 3>& ts
) {
    if (!present || !ts[0].valid() || !ts[1].valid() || !ts[2].valid()) return;
    const double h = ts[0].toDouble();
    const double m = ts[1].toDouble();
    const double s = ts[2].toDouble();
    if (!std::isfinite(h) || !std::isfinite(m) || !std::isfinite(s) || h < 0.0 || m < 0.0 || s < 0.0) {
        return;
    }
    const int hi = static_cast<int>(std::clamp(h, 0.0, 99.0));
    const int mi = static_cast<int>(std::clamp(m, 0.0, 99.0));
    const int si = static_cast<int>(std::clamp(s, 0.0, 99.0));
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hi, mi, si);
    obj["GPSTimeStamp"] = buf;
}

sony2fuji_status assignUtf8Blob(const std::string& text, sony2fuji_blob* outBlob) {
    sony2fuji_release_blob(outBlob);
    if (!outBlob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    void* mem = std::malloc(text.size());
    if (!mem && !text.empty()) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    if (!text.empty()) std::memcpy(mem, text.data(), text.size());
    outBlob->data = mem;
    outBlob->size_bytes = text.size();
    return SONY2FUJI_STATUS_OK;
}

} // namespace

extern "C" sony2fuji_status sony2fuji_extract_capture_metadata_json(
    const char* input_path,
    sony2fuji_blob* out_json_blob
) {
    if (!out_json_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    sony2fuji_release_blob(out_json_blob);
    if (!input_path || input_path[0] == '\0') return SONY2FUJI_STATUS_INVALID_ARGUMENT;

    try {
        std::error_code ec;
        const auto fsPath = std::filesystem::u8path(input_path);
        if (!std::filesystem::exists(fsPath, ec) || ec) {
            return SONY2FUJI_STATUS_IO_ERROR;
        }
        if (!std::filesystem::is_regular_file(fsPath, ec) || ec) {
            return SONY2FUJI_STATUS_UNSUPPORTED;
        }

        const auto meta = sony2fuji::extractTiffCaptureMetadata(fsPath, /*includeXmp=*/false);
        nlohmann::json obj = nlohmann::json::object();

        // IFD0 attribution & orientation tags.
        setString(obj, "Make", meta.make);
        setString(obj, "Model", meta.model);
        setString(obj, "Artist", meta.artist);
        setString(obj, "Copyright", meta.copyright);
        setString(obj, "ImageDescription", meta.imageDescription);
        if (!meta.dateTime.empty()) {
            setString(obj, "DateTime", meta.dateTime);
        } else if (!meta.dateTimeOriginal.empty()) {
            // Mirrors ExifInterface.addDefaultValuesForCompatibility().
            setString(obj, "DateTime", meta.dateTimeOriginal);
        }
        setUint(obj, "Orientation", meta.hasOrientation, meta.orientation);

        // ExifIFD capture tags.
        setString(obj, "DateTimeOriginal", meta.dateTimeOriginal);
        setString(obj, "DateTimeDigitized", meta.dateTimeDigitized);
        setString(obj, "SubSecTime", meta.subSecTime);
        setString(obj, "SubSecTimeOriginal", meta.subSecTimeOriginal);
        setString(obj, "SubSecTimeDigitized", meta.subSecTimeDigitized);
        setString(obj, "OffsetTime", meta.offsetTime);
        setString(obj, "OffsetTimeOriginal", meta.offsetTimeOriginal);
        setString(obj, "OffsetTimeDigitized", meta.offsetTimeDigitized);
        setString(obj, "LensMake", meta.lensMake);
        setString(obj, "LensModel", meta.lensModel);
        setRationalArray(obj, "LensSpecification", meta.hasLensSpecification, meta.lensSpecification);
        setRational(obj, "ExposureTime", meta.hasExposureTime, meta.exposureTime);
        setRational(obj, "FNumber", meta.hasFNumber, meta.fNumber);
        setUint(obj, "ExposureProgram", meta.hasExposureProgram, meta.exposureProgram);
        setUint(obj, "PhotographicSensitivity", meta.hasIsoSpeed, meta.isoSpeed);
        setUint(obj, "SensitivityType", meta.hasSensitivityType, meta.sensitivityType);
        setUint(obj, "StandardOutputSensitivity", meta.hasStandardOutputSensitivity, meta.standardOutputSensitivity);
        setUint(obj, "RecommendedExposureIndex", meta.hasRecommendedExposureIndex, meta.recommendedExposureIndex);
        setUint(obj, "ISOSpeed", meta.hasIsoSpeedExif, meta.isoSpeedExif);
        setSRational(obj, "ShutterSpeedValue", meta.hasShutterSpeedValue, meta.shutterSpeedValue);
        setRational(obj, "ApertureValue", meta.hasApertureValue, meta.apertureValue);
        setSRational(obj, "BrightnessValue", meta.hasBrightnessValue, meta.brightnessValue);
        setSRational(obj, "ExposureBiasValue", meta.hasExposureBiasValue, meta.exposureBiasValue);
        setRational(obj, "MaxApertureValue", meta.hasMaxApertureValue, meta.maxApertureValue);
        setRational(obj, "SubjectDistance", meta.hasSubjectDistance, meta.subjectDistance);
        setUint(obj, "MeteringMode", meta.hasMeteringMode, meta.meteringMode);
        setUint(obj, "LightSource", meta.hasLightSource, meta.lightSource);
        setUint(obj, "Flash", meta.hasFlash, meta.flash);
        setRational(obj, "FocalLength", meta.hasFocalLength, meta.focalLength);
        setUint(obj, "FocalLengthIn35mmFilm", meta.hasFocalLengthIn35mm, meta.focalLengthIn35mm);
        setUint(obj, "ExposureMode", meta.hasExposureMode, meta.exposureMode);
        setUint(obj, "WhiteBalance", meta.hasWhiteBalance, meta.whiteBalance);
        setRational(obj, "DigitalZoomRatio", meta.hasDigitalZoomRatio, meta.digitalZoomRatio);
        setUint(obj, "SceneCaptureType", meta.hasSceneCaptureType, meta.sceneCaptureType);
        setUint(obj, "GainControl", meta.hasGainControl, meta.gainControl);
        setUint(obj, "Contrast", meta.hasContrast, meta.contrast);
        setUint(obj, "Saturation", meta.hasSaturation, meta.saturation);
        setUint(obj, "Sharpness", meta.hasSharpness, meta.sharpness);
        setUint(obj, "SubjectDistanceRange", meta.hasSubjectDistanceRange, meta.subjectDistanceRange);
        setString(obj, "UserComment", meta.userComment);
        setString(obj, "ImageUniqueID", meta.imageUniqueId);

        // Serial & owner tags (filtered by caller according to export privacy flags).
        setString(obj, "CameraOwnerName", meta.cameraOwnerName);
        setString(obj, "BodySerialNumber", meta.bodySerialNumber);
        setString(obj, "LensSerialNumber", meta.lensSerialNumber);

        // GPS tags (filtered by caller according to export privacy flags).
        const auto& gps = meta.gps;
        if (gps.hasVersionId &&
            gps.versionId[0] < 0x80u && gps.versionId[1] < 0x80u &&
            gps.versionId[2] < 0x80u && gps.versionId[3] < 0x80u) {
            obj["GPSVersionID"] = std::string(
                reinterpret_cast<const char*>(gps.versionId.data()),
                gps.versionId.size());
        }
        setString(obj, "GPSLatitudeRef", gps.latitudeRef);
        setRationalArray(obj, "GPSLatitude", gps.hasLatitude, gps.latitude);
        setString(obj, "GPSLongitudeRef", gps.longitudeRef);
        setRationalArray(obj, "GPSLongitude", gps.hasLongitude, gps.longitude);
        if (gps.hasAltitudeRef && gps.altitudeRef <= 1u) {
            obj["GPSAltitudeRef"] = gps.altitudeRef == 0u ? "0" : "1";
        }
        setRational(obj, "GPSAltitude", gps.hasAltitude, gps.altitude);
        setGpsTimeStamp(obj, gps.hasTimeStamp, gps.timeStamp);
        setString(obj, "GPSDateStamp", gps.dateStamp);
        setString(obj, "GPSSatellites", gps.satellites);
        setString(obj, "GPSStatus", gps.status);
        setString(obj, "GPSMeasureMode", gps.measureMode);
        setRational(obj, "GPSDOP", gps.hasDop, gps.dop);
        setString(obj, "GPSSpeedRef", gps.speedRef);
        setRational(obj, "GPSSpeed", gps.hasSpeed, gps.speed);
        setString(obj, "GPSTrackRef", gps.trackRef);
        setRational(obj, "GPSTrack", gps.hasTrack, gps.track);
        setString(obj, "GPSImgDirectionRef", gps.imgDirectionRef);
        setRational(obj, "GPSImgDirection", gps.hasImgDirection, gps.imgDirection);
        setString(obj, "GPSMapDatum", gps.mapDatum);
        setString(obj, "GPSProcessingMethod", gps.processingMethod);
        setString(obj, "GPSAreaInformation", gps.areaInformation);
        setUint(obj, "GPSDifferential", gps.hasDifferential, gps.differential);
        setRational(obj, "GPSHPositioningError", gps.hasHPositioningError, gps.hPositioningError);

        return assignUtf8Blob(obj.dump(), out_json_blob);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

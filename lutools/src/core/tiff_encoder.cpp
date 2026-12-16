#include "core/tiff_encoder.h"

#include "core/processing_cancellation.h"
#include "sony2fuji/raw_processor.h"

#include <tiffio.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace sony2fuji {
namespace {

constexpr uint64_t kTiffHeaderReserveBytes = 64ULL * 1024ULL;
constexpr uint64_t kMinAndroidWorkingSetBytes = 16ULL * 1024ULL * 1024ULL;
constexpr uint64_t kAndroidSafetyMarginBytes = 64ULL * 1024ULL * 1024ULL;
constexpr uint64_t kEncoderScratchBytes = 4ULL * 1024ULL * 1024ULL;

bool addOverflow(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a > std::numeric_limits<uint64_t>::max() - b) return true;
    out = a + b;
    return false;
}

bool mulOverflow(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a == 0 || b == 0) {
        out = 0;
        return false;
    }
    if (a > std::numeric_limits<uint64_t>::max() / b) return true;
    out = a * b;
    return false;
}

bool hasNulByte(const std::filesystem::path& path) {
    const std::string utf8 = path.u8string();
    return utf8.find('\0') != std::string::npos;
}

bool isCancelled(const TiffWriteOptions& options) {
    if (options.cancelRequested && options.cancelRequested()) return true;
    return processingCancellation.cancelled();
}

std::optional<uint64_t> parseProcKbField(const std::string& line, const char* prefix) {
    const size_t prefixLen = std::strlen(prefix);
    if (line.compare(0, prefixLen, prefix) != 0) return std::nullopt;
    size_t pos = prefixLen;
    while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos]))) ++pos;
    if (pos >= line.size() || !std::isdigit(static_cast<unsigned char>(line[pos]))) return std::nullopt;
    uint64_t kb = 0;
    while (pos < line.size() && std::isdigit(static_cast<unsigned char>(line[pos]))) {
        const uint64_t digit = static_cast<uint64_t>(line[pos] - '0');
        if (kb > (std::numeric_limits<uint64_t>::max() - digit) / 10ULL) return std::nullopt;
        kb = kb * 10ULL + digit;
        ++pos;
    }
    if (kb > std::numeric_limits<uint64_t>::max() / 1024ULL) return std::nullopt;
    return kb * 1024ULL;
}

bool applySafeCaptureIfd0Tags(TIFF* tif, const TiffCaptureMetadata& meta) {
    bool ok = true;
    if (!meta.make.empty()) ok = ok && TIFFSetField(tif, TIFFTAG_MAKE, meta.make.c_str()) == 1;
    if (!meta.model.empty()) ok = ok && TIFFSetField(tif, TIFFTAG_MODEL, meta.model.c_str()) == 1;
    if (!meta.artist.empty()) ok = ok && TIFFSetField(tif, TIFFTAG_ARTIST, meta.artist.c_str()) == 1;
    if (!meta.copyright.empty()) ok = ok && TIFFSetField(tif, TIFFTAG_COPYRIGHT, meta.copyright.c_str()) == 1;
    if (!meta.imageDescription.empty()) {
        ok = ok && TIFFSetField(tif, TIFFTAG_IMAGEDESCRIPTION, meta.imageDescription.c_str()) == 1;
    }
    if (!meta.dateTime.empty()) ok = ok && TIFFSetField(tif, TIFFTAG_DATETIME, meta.dateTime.c_str()) == 1;
    return ok;
}

bool populateExifSubIfd(
    TIFF* tif,
    uint32_t width,
    uint32_t height,
    ExportColorSpace colorSpace,
    const TiffCaptureMetadata& meta
) {
    if (TIFFCreateEXIFDirectory(tif) != 0) return false;
    bool ok = true;
    const uint16_t exifColorSpace = (colorSpace == ExportColorSpace::sRGB) ? uint16_t{1} : uint16_t{65535};
    ok = ok && TIFFSetField(tif, EXIFTAG_COLORSPACE, exifColorSpace) == 1;
    ok = ok && TIFFSetField(tif, EXIFTAG_PIXELXDIMENSION, width) == 1;
    ok = ok && TIFFSetField(tif, EXIFTAG_PIXELYDIMENSION, height) == 1;

    if (meta.hasExposureTime && meta.exposureTime.valid()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_EXPOSURETIME, meta.exposureTime.toDouble()) == 1;
    }
    if (meta.hasFNumber && meta.fNumber.valid()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_FNUMBER, meta.fNumber.toDouble()) == 1;
    }
    if (meta.hasExposureProgram) {
        ok = ok && TIFFSetField(tif, EXIFTAG_EXPOSUREPROGRAM, meta.exposureProgram) == 1;
    }
    if (meta.hasIsoSpeed) {
        uint16_t iso = meta.isoSpeed;
        ok = ok && TIFFSetField(tif, EXIFTAG_ISOSPEEDRATINGS, uint16_t{1}, &iso) == 1;
    }
    if (!meta.dateTimeOriginal.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_DATETIMEORIGINAL, meta.dateTimeOriginal.c_str()) == 1;
    }
    if (!meta.dateTimeDigitized.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_DATETIMEDIGITIZED, meta.dateTimeDigitized.c_str()) == 1;
    }
    if (!meta.offsetTime.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_OFFSETTIME, meta.offsetTime.c_str()) == 1;
    }
    if (!meta.offsetTimeOriginal.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_OFFSETTIMEORIGINAL, meta.offsetTimeOriginal.c_str()) == 1;
    }
    if (!meta.offsetTimeDigitized.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_OFFSETTIMEDIGITIZED, meta.offsetTimeDigitized.c_str()) == 1;
    }
    if (meta.hasShutterSpeedValue && meta.shutterSpeedValue.valid()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_SHUTTERSPEEDVALUE, meta.shutterSpeedValue.toDouble()) == 1;
    }
    if (meta.hasApertureValue && meta.apertureValue.valid()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_APERTUREVALUE, meta.apertureValue.toDouble()) == 1;
    }
    if (meta.hasBrightnessValue && meta.brightnessValue.valid()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_BRIGHTNESSVALUE, meta.brightnessValue.toDouble()) == 1;
    }
    if (meta.hasExposureBiasValue && meta.exposureBiasValue.valid()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_EXPOSUREBIASVALUE, meta.exposureBiasValue.toDouble()) == 1;
    }
    if (meta.hasMaxApertureValue && meta.maxApertureValue.valid()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_MAXAPERTUREVALUE, meta.maxApertureValue.toDouble()) == 1;
    }
    if (meta.hasMeteringMode) {
        ok = ok && TIFFSetField(tif, EXIFTAG_METERINGMODE, meta.meteringMode) == 1;
    }
    if (meta.hasLightSource) {
        ok = ok && TIFFSetField(tif, EXIFTAG_LIGHTSOURCE, meta.lightSource) == 1;
    }
    if (meta.hasFlash) {
        ok = ok && TIFFSetField(tif, EXIFTAG_FLASH, meta.flash) == 1;
    }
    if (meta.hasFocalLength && meta.focalLength.valid()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_FOCALLENGTH, meta.focalLength.toDouble()) == 1;
    }
    if (!meta.subSecTimeOriginal.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_SUBSECTIMEORIGINAL, meta.subSecTimeOriginal.c_str()) == 1;
    }
    if (!meta.subSecTimeDigitized.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_SUBSECTIMEDIGITIZED, meta.subSecTimeDigitized.c_str()) == 1;
    }
    if (meta.hasExposureMode) {
        ok = ok && TIFFSetField(tif, EXIFTAG_EXPOSUREMODE, meta.exposureMode) == 1;
    }
    if (meta.hasWhiteBalance) {
        ok = ok && TIFFSetField(tif, EXIFTAG_WHITEBALANCE, meta.whiteBalance) == 1;
    }
    if (meta.hasFocalLengthIn35mm) {
        ok = ok && TIFFSetField(tif, EXIFTAG_FOCALLENGTHIN35MMFILM, meta.focalLengthIn35mm) == 1;
    }
#ifdef EXIFTAG_CAMERAOWNERNAME
    if (!meta.cameraOwnerName.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_CAMERAOWNERNAME, meta.cameraOwnerName.c_str()) == 1;
    }
#endif
    if (!meta.bodySerialNumber.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_BODYSERIALNUMBER, meta.bodySerialNumber.c_str()) == 1;
    }
    if (meta.hasLensSpecification &&
        meta.lensSpecification[0].valid() && meta.lensSpecification[1].valid() &&
        meta.lensSpecification[2].valid() && meta.lensSpecification[3].valid()) {
        double spec[4] = {
            meta.lensSpecification[0].toDouble(),
            meta.lensSpecification[1].toDouble(),
            meta.lensSpecification[2].toDouble(),
            meta.lensSpecification[3].toDouble()
        };
        ok = ok && TIFFSetField(tif, EXIFTAG_LENSSPECIFICATION, spec) == 1;
    }
    if (!meta.lensMake.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_LENSMAKE, meta.lensMake.c_str()) == 1;
    }
    if (!meta.lensModel.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_LENSMODEL, meta.lensModel.c_str()) == 1;
    }
    if (!meta.lensSerialNumber.empty()) {
        ok = ok && TIFFSetField(tif, EXIFTAG_LENSSERIALNUMBER, meta.lensSerialNumber.c_str()) == 1;
    }
    return ok;
}

bool populateGpsSubIfd(TIFF* tif, const TiffGpsMetadata& gps) {
    if (TIFFCreateGPSDirectory(tif) != 0) return false;
    bool ok = true;
    static const uint8_t kGpsVersion[4] = {2, 3, 0, 0};
    ok = ok && TIFFSetField(tif, GPSTAG_VERSIONID, kGpsVersion) == 1;
    if (!gps.latitudeRef.empty()) {
        ok = ok && TIFFSetField(tif, GPSTAG_LATITUDEREF, gps.latitudeRef.c_str()) == 1;
    }
    if (gps.hasLatitude && gps.latitude[0].valid() && gps.latitude[1].valid() && gps.latitude[2].valid()) {
        double lat[3] = {gps.latitude[0].toDouble(), gps.latitude[1].toDouble(), gps.latitude[2].toDouble()};
        ok = ok && TIFFSetField(tif, GPSTAG_LATITUDE, lat) == 1;
    }
    if (!gps.longitudeRef.empty()) {
        ok = ok && TIFFSetField(tif, GPSTAG_LONGITUDEREF, gps.longitudeRef.c_str()) == 1;
    }
    if (gps.hasLongitude && gps.longitude[0].valid() && gps.longitude[1].valid() && gps.longitude[2].valid()) {
        double lon[3] = {gps.longitude[0].toDouble(), gps.longitude[1].toDouble(), gps.longitude[2].toDouble()};
        ok = ok && TIFFSetField(tif, GPSTAG_LONGITUDE, lon) == 1;
    }
    if (gps.hasAltitudeRef) {
        ok = ok && TIFFSetField(tif, GPSTAG_ALTITUDEREF, gps.altitudeRef) == 1;
    }
    if (gps.hasAltitude && gps.altitude.valid()) {
        ok = ok && TIFFSetField(tif, GPSTAG_ALTITUDE, gps.altitude.toDouble()) == 1;
    }
    if (gps.hasTimeStamp && gps.timeStamp[0].valid() && gps.timeStamp[1].valid() && gps.timeStamp[2].valid()) {
        double ts[3] = {gps.timeStamp[0].toDouble(), gps.timeStamp[1].toDouble(), gps.timeStamp[2].toDouble()};
        ok = ok && TIFFSetField(tif, GPSTAG_TIMESTAMP, ts) == 1;
    }
    if (!gps.dateStamp.empty()) {
        ok = ok && TIFFSetField(tif, GPSTAG_DATESTAMP, gps.dateStamp.c_str()) == 1;
    }
    return ok;
}

template <typename StripFillFn>
TiffWriteStatus writeTiff16Impl(
    const std::filesystem::path& outputPath,
    uint32_t width,
    uint32_t height,
    const TiffWriteOptions& options,
    StripFillFn&& fillStrip,
    std::string* outError
) {
    auto fail = [&](TiffWriteStatus st, const std::string& msg) {
        if (outError) *outError = msg;
        return st;
    };

    if (outputPath.empty() || hasNulByte(outputPath) || width == 0 || height == 0) {
        return fail(TiffWriteStatus::InvalidArgument, "Invalid TIFF output path or image dimensions");
    }
    if (!validTiffCompression(options.compression)) {
        return fail(TiffWriteStatus::InvalidArgument, "Unsupported TIFF compression codec");
    }
    if (!validExportColorSpace(options.colorSpace)) {
        return fail(TiffWriteStatus::InvalidArgument, "Unsupported TIFF export color space");
    }
    if (isCancelled(options)) {
        return fail(TiffWriteStatus::Cancelled, "TIFF export cancelled");
    }

    const std::vector<uint8_t> icc = iccProfileBytes(options.colorSpace);
    if (icc.empty()) {
        return fail(TiffWriteStatus::IoError, "Failed to generate ICC profile for TIFF export");
    }

    TiffCaptureMetadata meta;
    if (options.metadata.has_value()) {
        meta = *options.metadata;
    } else if (!options.metadataSourcePath.empty()) {
        meta = extractTiffCaptureMetadata(options.metadataSourcePath);
    }
    if (!options.includeLocation) {
        meta.gps = {};
    }
    if (!options.includeSerialNumbers) {
        meta.cameraOwnerName.clear();
        meta.bodySerialNumber.clear();
        meta.lensSerialNumber.clear();
    }
    if (!meta.xmpPacket.empty()) {
        meta.xmpPacket = sanitizeXmpPacket(
            meta.xmpPacket.data(),
            meta.xmpPacket.size(),
            options.includeLocation,
            options.includeSerialNumbers);
    }

    const uint64_t limitBytes = options.classicTiffLimitBytesOverride != 0
        ? options.classicTiffLimitBytesOverride
        : kClassicTiffHardLimitBytes;

    // 1. Pre-write Classic TIFF < 4 GiB preflight.
    if (exceedsClassicTiffLimit(width, height, icc.size(), meta.xmpPacket.size(), options.classicTiffLimitBytesOverride)) {
        return fail(TiffWriteStatus::Unsupported, "Estimated TIFF size exceeds 4 GiB Classic TIFF limit");
    }

    // 2. Android / injectable OOM preflight.
    std::optional<uint64_t> availBytes = options.androidAvailableMemoryBytesOverride;
#if defined(__ANDROID__) || defined(SONY2FUJI_PLATFORM_ANDROID)
    if (!availBytes.has_value()) {
        availBytes = queryProcessAvailableMemoryBytes();
    }
#endif
    if (availBytes.has_value()) {
        const uint64_t requiredBytes = estimateTiffWriteWorkingSetBytes(
            width, height, icc.size(), meta.xmpPacket.size());
        uint64_t requiredWithMargin = 0;
        if (addOverflow(requiredBytes, kAndroidSafetyMarginBytes, requiredWithMargin) ||
            requiredWithMargin > *availBytes) {
            return fail(TiffWriteStatus::OutOfMemory, "Insufficient memory for 16-bit TIFF strip encoding");
        }
    }

    const uint32_t rowsPerStrip = std::min(kTiffMaxRowsPerStrip, height);
    uint64_t maxStripSamples = 0;
    if (mulOverflow(uint64_t(rowsPerStrip), uint64_t(width), maxStripSamples) ||
        mulOverflow(maxStripSamples, 3ULL, maxStripSamples)) {
        return fail(TiffWriteStatus::Unsupported, "TIFF strip size overflow");
    }
    if (maxStripSamples > size_t(std::numeric_limits<tmsize_t>::max()) / sizeof(uint16_t)) {
        return fail(TiffWriteStatus::Unsupported, "TIFF strip byte count exceeds tmsize_t");
    }
    std::vector<uint16_t> stripBuffer(static_cast<size_t>(maxStripSamples));

    AtomicOutputOptions txOpts = options.atomicOptions;
    txOpts.openReadWrite = true;
    AtomicOutputTransaction tx(outputPath, txOpts);
    struct TiffGuard {
        AtomicOutputTransaction& tx;
        TIFF* tif = nullptr;
        void closeNow() {
            if (tif) {
                TIFFClose(tif);
                tif = nullptr;
                tx.markExternalOwnerClosed();
            }
        }
        ~TiffGuard() {
            closeNow();
        }
    } guard{tx};

    const AtomicOutputStatus beginStatus = tx.begin();
    if (beginStatus == AtomicOutputStatus::InvalidArgument) {
        return fail(TiffWriteStatus::InvalidArgument, "Invalid TIFF destination path");
    }
    if (beginStatus == AtomicOutputStatus::Cancelled) {
        return fail(TiffWriteStatus::Cancelled, "TIFF export cancelled before staging open");
    }
    if (beginStatus != AtomicOutputStatus::Ok) {
        return fail(TiffWriteStatus::IoError, "Failed to open atomic TIFF staging file");
    }

#ifdef _WIN32
    HANDLE h = static_cast<HANDLE>(tx.releaseWin32HandleForExternalOwner());
    if (h == INVALID_HANDLE_VALUE) {
        return fail(TiffWriteStatus::IoError, "Failed to release Win32 handle for TIFF staging");
    }
    TIFF* opened = TIFFFdOpen(static_cast<int>(reinterpret_cast<intptr_t>(h)),
                              tx.stagingPath().u8string().c_str(), "w");
    if (!opened) {
        CloseHandle(h);
        tx.markExternalOwnerClosed();
        return fail(TiffWriteStatus::IoError, "TIFFFdOpen failed on Win32 staging handle");
    }
    guard.tif = opened;
#else
    const int fd = tx.releasePosixFdForExternalOwner();
    if (fd < 0) {
        return fail(TiffWriteStatus::IoError, "Failed to release POSIX fd for TIFF staging");
    }
    TIFF* opened = TIFFFdOpen(fd, tx.stagingPath().c_str(), "w");
    if (!opened) {
        ::close(fd);
        tx.markExternalOwnerClosed();
        return fail(TiffWriteStatus::IoError, "TIFFFdOpen failed on POSIX staging fd");
    }
    guard.tif = opened;
#endif

    const uint16_t codec = (options.compression == TiffCompression::Lzw)
        ? uint16_t{COMPRESSION_LZW}
        : uint16_t{COMPRESSION_ADOBE_DEFLATE};

    bool ok = true;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_IMAGEWIDTH, width) == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_IMAGELENGTH, height) == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_BITSPERSAMPLE, uint16_t{16}) == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{3}) == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_COMPRESSION, codec) == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_PREDICTOR, uint16_t{PREDICTOR_HORIZONTAL}) == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_PHOTOMETRIC, uint16_t{PHOTOMETRIC_RGB}) == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_PLANARCONFIG, uint16_t{PLANARCONFIG_CONTIG}) == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_SAMPLEFORMAT, uint16_t{SAMPLEFORMAT_UINT}) == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip) == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_ORIENTATION, uint16_t{ORIENTATION_TOPLEFT}) == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_SOFTWARE, "RawLab") == 1;
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_ICCPROFILE,
                            static_cast<uint32_t>(icc.size()), icc.data()) == 1;
    if (!meta.xmpPacket.empty()) {
        ok = ok && TIFFSetField(guard.tif, TIFFTAG_XMLPACKET,
                                static_cast<uint32_t>(meta.xmpPacket.size()),
                                const_cast<uint8_t*>(meta.xmpPacket.data())) == 1;
    }
    ok = ok && applySafeCaptureIfd0Tags(guard.tif, meta);
    // Reserve IFD0 pointer slots so rewriting ExifIFD / GPSIFD offsets keeps IFD0 layout intact.
    ok = ok && TIFFSetField(guard.tif, TIFFTAG_EXIFIFD, uint64_t{0}) == 1;
    if (meta.gps.present) {
        ok = ok && TIFFSetField(guard.tif, TIFFTAG_GPSIFD, uint64_t{0}) == 1;
    }
    if (!ok) {
        return fail(TiffWriteStatus::IoError, "Failed to configure TIFF IFD0 fields");
    }

    const uint32_t stripCount = (height + rowsPerStrip - 1u) / rowsPerStrip;
    for (uint32_t strip = 0; strip < stripCount; ++strip) {
        if (isCancelled(options)) {
            return fail(TiffWriteStatus::Cancelled, "TIFF export cancelled during strip encoding");
        }
        const uint32_t startRow = strip * rowsPerStrip;
        const uint32_t stripRows = std::min(rowsPerStrip, height - startRow);
        const size_t stripSamples = static_cast<size_t>(stripRows) * size_t(width) * 3u;
        fillStrip(startRow, stripRows, stripBuffer.data());

        const tmsize_t stripBytes = static_cast<tmsize_t>(stripSamples * sizeof(uint16_t));
        if (TIFFWriteEncodedStrip(guard.tif, strip, stripBuffer.data(), stripBytes) != stripBytes) {
            return fail(TiffWriteStatus::IoError, "TIFFWriteEncodedStrip failed");
        }

        // Mid-write Classic TIFF size check (< 4 GiB / limit).
        std::error_code sizeEc;
        const uint64_t currentFileBytes = std::filesystem::file_size(tx.stagingPath(), sizeEc);
        if (!sizeEc && currentFileBytes >= limitBytes) {
            return fail(TiffWriteStatus::Unsupported, "TIFF staging size exceeded Classic TIFF limit during write");
        }
    }

    if (isCancelled(options)) {
        return fail(TiffWriteStatus::Cancelled, "TIFF export cancelled before finalizing directories");
    }

    if (TIFFWriteDirectory(guard.tif) != 1) {
        return fail(TiffWriteStatus::IoError, "Failed to write TIFF IFD0");
    }

    uint64_t exifIfdOffset = 0;
    if (!populateExifSubIfd(guard.tif, width, height, options.colorSpace, meta) ||
        TIFFWriteCustomDirectory(guard.tif, &exifIfdOffset) != 1 || exifIfdOffset == 0) {
        return fail(TiffWriteStatus::IoError, "Failed to write TIFF ExifIFD");
    }

    uint64_t gpsIfdOffset = 0;
    if (meta.gps.present) {
        if (!populateGpsSubIfd(guard.tif, meta.gps) ||
            TIFFWriteCustomDirectory(guard.tif, &gpsIfdOffset) != 1 || gpsIfdOffset == 0) {
            return fail(TiffWriteStatus::IoError, "Failed to write TIFF GPSIFD");
        }
    }

    if (TIFFSetDirectory(guard.tif, 0) != 1 ||
        TIFFSetField(guard.tif, TIFFTAG_EXIFIFD, exifIfdOffset) != 1 ||
        (meta.gps.present && TIFFSetField(guard.tif, TIFFTAG_GPSIFD, gpsIfdOffset) != 1) ||
        TIFFWriteDirectory(guard.tif) != 1 ||
        TIFFFlush(guard.tif) != 1) {
        return fail(TiffWriteStatus::IoError, "Failed to patch IFD0 EXIF/GPS pointers");
    }

#ifndef _WIN32
    const int tiffFd = TIFFFileno(guard.tif);
    if (tiffFd >= 0) {
        while (::fsync(tiffFd) < 0) {
            if (errno == EINTR) continue;
            return fail(TiffWriteStatus::IoError, "fsync failed before closing TIFF");
        }
    }
#else
    const HANDLE tiffHandle = reinterpret_cast<HANDLE>(static_cast<intptr_t>(TIFFFileno(guard.tif)));
    if (tiffHandle != INVALID_HANDLE_VALUE && !::FlushFileBuffers(tiffHandle)) {
        return fail(TiffWriteStatus::IoError, "FlushFileBuffers failed before closing TIFF");
    }
#endif

    guard.closeNow();

    std::string commitError;
    const AtomicOutputStatus commitStatus = tx.commit(
        [&]() {
            if (isCancelled(options)) return false;
            std::error_code sizeEc;
            const uint64_t finalBytes = std::filesystem::file_size(tx.stagingPath(), sizeEc);
            return !sizeEc && finalBytes > 0 && finalBytes < limitBytes;
        },
        &commitError);

    switch (commitStatus) {
        case AtomicOutputStatus::Ok:
            return TiffWriteStatus::Ok;
        case AtomicOutputStatus::Cancelled:
            return fail(TiffWriteStatus::Cancelled, commitError.empty() ? "TIFF commit cancelled" : commitError);
        case AtomicOutputStatus::PreCommitRejected:
            return fail(TiffWriteStatus::PreCommitRejected,
                        "TIFF output rejected in post-close preCommitCheck (Classic TIFF >= limit)");
        case AtomicOutputStatus::InvalidArgument:
            return fail(TiffWriteStatus::InvalidArgument, commitError);
        case AtomicOutputStatus::IoError:
        default:
            return fail(TiffWriteStatus::IoError, commitError.empty() ? "TIFF atomic commit failed" : commitError);
    }
}

} // namespace

uint64_t classicTiffPreflightEstimateBytes(
    uint32_t width,
    uint32_t height,
    size_t iccBytes,
    size_t xmpBytes
) noexcept {
    if (width == 0 || height == 0) return kTiffHeaderReserveBytes;
    uint64_t pixels = 0;
    if (mulOverflow(uint64_t(width), uint64_t(height), pixels)) {
        return std::numeric_limits<uint64_t>::max();
    }
    uint64_t rawBytes = 0;
    if (mulOverflow(pixels, 6ULL, rawBytes)) {
        return std::numeric_limits<uint64_t>::max();
    }
    const uint64_t stripCount = (uint64_t(height) + kTiffMaxRowsPerStrip - 1ULL) / kTiffMaxRowsPerStrip;
    uint64_t total = rawBytes;
    uint64_t overhead = kTiffHeaderReserveBytes;
    if (addOverflow(overhead, uint64_t(iccBytes), overhead) ||
        addOverflow(overhead, uint64_t(xmpBytes), overhead) ||
        addOverflow(overhead, stripCount * 16ULL, overhead) ||
        addOverflow(total, overhead, total)) {
        return std::numeric_limits<uint64_t>::max();
    }
    return total;
}

bool exceedsClassicTiffLimit(
    uint32_t width,
    uint32_t height,
    size_t iccBytes,
    size_t xmpBytes,
    uint64_t limitOverride
) noexcept {
    const uint64_t limit = limitOverride != 0 ? limitOverride : kClassicTiffHardLimitBytes;
    return classicTiffPreflightEstimateBytes(width, height, iccBytes, xmpBytes) >= limit;
}

uint64_t estimateTiffWriteWorkingSetBytes(
    uint32_t width,
    uint32_t height,
    size_t iccBytes,
    size_t xmpBytes
) noexcept {
    const uint32_t rowsPerStrip = height == 0 ? 1u : std::min(kTiffMaxRowsPerStrip, height);
    uint64_t stripBytes = 0;
    if (mulOverflow(uint64_t(rowsPerStrip), uint64_t(width), stripBytes) ||
        mulOverflow(stripBytes, 6ULL, stripBytes)) {
        return std::numeric_limits<uint64_t>::max();
    }
    uint64_t work = 0;
    if (mulOverflow(stripBytes, 4ULL, work)) {
        return std::numeric_limits<uint64_t>::max();
    }
    uint64_t extra = kEncoderScratchBytes;
    if (addOverflow(extra, uint64_t(iccBytes), extra) ||
        addOverflow(extra, uint64_t(xmpBytes), extra) ||
        addOverflow(work, extra, work)) {
        return std::numeric_limits<uint64_t>::max();
    }
    return std::max(work, kMinAndroidWorkingSetBytes);
}

std::optional<uint64_t> queryProcessAvailableMemoryBytes() {
    std::ifstream meminfo("/proc/meminfo");
    if (!meminfo) return std::nullopt;

    std::optional<uint64_t> memAvailable;
    std::optional<uint64_t> memFree;
    std::optional<uint64_t> cached;
    std::string line;
    while (std::getline(meminfo, line)) {
        if (!memAvailable.has_value()) {
            memAvailable = parseProcKbField(line, "MemAvailable:");
        }
        if (!memFree.has_value()) {
            memFree = parseProcKbField(line, "MemFree:");
        }
        if (!cached.has_value()) {
            cached = parseProcKbField(line, "Cached:");
        }
        if (memAvailable.has_value()) break;
    }

    if (memAvailable.has_value()) return memAvailable;
    if (memFree.has_value()) {
        uint64_t sum = *memFree;
        if (cached.has_value()) {
            (void)addOverflow(sum, *cached / 2ULL, sum);
        }
        return sum;
    }
    return std::nullopt;
}

TiffWriteStatus writeTiff16(
    const std::filesystem::path& outputPath,
    uint32_t width,
    uint32_t height,
    const float* rgbFloatInterleaved,
    const TiffWriteOptions& options,
    std::string* outError
) {
    if (!rgbFloatInterleaved) {
        // Still allow preflight failure to report Unsupported/OOM before pixel check when requested,
        // otherwise invalid argument.
        if (exceedsClassicTiffLimit(width, height, 4096u, 0u, options.classicTiffLimitBytesOverride)) {
            if (outError) *outError = "Estimated TIFF size exceeds Classic TIFF limit";
            return TiffWriteStatus::Unsupported;
        }
        if (outError) *outError = "Null pixel buffer for TIFF export";
        return TiffWriteStatus::InvalidArgument;
    }
    const size_t rowFloats = static_cast<size_t>(width) * 3u;
    return writeTiff16Impl(
        outputPath,
        width,
        height,
        options,
        [&](uint32_t startRow, uint32_t stripRows, uint16_t* dst) {
            for (uint32_t r = 0; r < stripRows; ++r) {
                const float* srcRow = rgbFloatInterleaved + static_cast<size_t>(startRow + r) * rowFloats;
                uint16_t* dstRow = dst + static_cast<size_t>(r) * rowFloats;
                for (size_t i = 0; i < rowFloats; ++i) {
                    dstRow[i] = ImageEncoder::floatToUint16(srcRow[i]);
                }
            }
        },
        outError);
}

TiffWriteStatus writeTiff16FromImageData(
    const std::filesystem::path& outputPath,
    const ImageData& image,
    const TiffWriteOptions& options,
    std::string* outError
) {
    if (image.width <= 0 || image.height <= 0) {
        if (outError) *outError = "Invalid ImageData dimensions for TIFF export";
        return TiffWriteStatus::InvalidArgument;
    }
    const uint32_t width = static_cast<uint32_t>(image.width);
    const uint32_t height = static_cast<uint32_t>(image.height);
    const size_t expectedPixels = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (image.pixels.size() != expectedPixels) {
        if (outError) *outError = "ImageData pixel buffer size mismatch";
        return TiffWriteStatus::InvalidArgument;
    }
    return writeTiff16Impl(
        outputPath,
        width,
        height,
        options,
        [&](uint32_t startRow, uint32_t stripRows, uint16_t* dst) {
            for (uint32_t r = 0; r < stripRows; ++r) {
                const auto* srcRow = image.pixels.data() + static_cast<size_t>(startRow + r) * size_t(width);
                uint16_t* dstRow = dst + static_cast<size_t>(r) * size_t(width) * 3u;
                for (uint32_t c = 0; c < width; ++c) {
                    dstRow[c * 3u + 0u] = ImageEncoder::floatToUint16(srcRow[c].r);
                    dstRow[c * 3u + 1u] = ImageEncoder::floatToUint16(srcRow[c].g);
                    dstRow[c * 3u + 2u] = ImageEncoder::floatToUint16(srcRow[c].b);
                }
            }
        },
        outError);
}

TiffWriteStatus writeTiff16Uint16(
    const std::filesystem::path& outputPath,
    uint32_t width,
    uint32_t height,
    const uint16_t* rgb16Interleaved,
    const TiffWriteOptions& options,
    std::string* outError
) {
    if (!rgb16Interleaved) {
        if (exceedsClassicTiffLimit(width, height, 4096u, 0u, options.classicTiffLimitBytesOverride)) {
            if (outError) *outError = "Estimated TIFF size exceeds Classic TIFF limit";
            return TiffWriteStatus::Unsupported;
        }
        if (outError) *outError = "Null uint16 pixel buffer for TIFF export";
        return TiffWriteStatus::InvalidArgument;
    }
    const size_t rowSamples = static_cast<size_t>(width) * 3u;
    return writeTiff16Impl(
        outputPath,
        width,
        height,
        options,
        [&](uint32_t startRow, uint32_t stripRows, uint16_t* dst) {
            const size_t copySamples = static_cast<size_t>(stripRows) * rowSamples;
            std::memcpy(dst,
                        rgb16Interleaved + static_cast<size_t>(startRow) * rowSamples,
                        copySamples * sizeof(uint16_t));
        },
        outError);
}

} // namespace sony2fuji

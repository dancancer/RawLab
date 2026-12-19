#include "domain/geometry/raw_focus_point.h"

#include "codecs/raster/file_detect.h"
#include "codecs/raw/file_path.h"
#include "codecs/raster/tiff_ifd.h"

#include <libraw/libraw.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <vector>

namespace sony2fuji {
namespace {

constexpr size_t kMaxMakerNoteCaptureBytes = 1024;
constexpr size_t kMaxJpgFromRawCaptureBytes = 128u * 1024u;

struct CapturedTag {
    bool present = false;
    int tag = 0;
    int type = 0;
    int len = 0;
    unsigned int order = 0;
    std::vector<uint8_t> bytes;
};

struct RawTagCapture {
    // MakerNote captures (interpreted post-open_file once normalized_make is known)
    CapturedTag mnTag0007;
    CapturedTag mnTag004d;
    CapturedTag mnOly0305;
    CapturedTag mnOly0304;

    // EXIF captures
    bool hasSubjectArea = false;
    uint16_t subjectArea[4]{};
    int subjectAreaLen = 0;

    bool hasPixelXDim = false;
    uint32_t pixelXDim = 0;
    bool hasPixelYDim = false;
    uint32_t pixelYDim = 0;

    bool hasJpgFromRaw = false;
    std::vector<uint8_t> jpgFromRaw;
};

size_t exifUnitSize(int type) noexcept {
    switch (type) {
    case LIBRAW_EXIFTAG_TYPE_BYTE:
    case LIBRAW_EXIFTAG_TYPE_ASCII:
    case LIBRAW_EXIFTAG_TYPE_SBYTE:
    case LIBRAW_EXIFTAG_TYPE_UNDEFINED:
        return 1;
    case LIBRAW_EXIFTAG_TYPE_SHORT:
    case LIBRAW_EXIFTAG_TYPE_SSHORT:
        return 2;
    case LIBRAW_EXIFTAG_TYPE_LONG:
    case LIBRAW_EXIFTAG_TYPE_SLONG:
    case LIBRAW_EXIFTAG_TYPE_FLOAT:
    case LIBRAW_EXIFTAG_TYPE_IFD:
        return 4;
    case LIBRAW_EXIFTAG_TYPE_RATIONAL:
    case LIBRAW_EXIFTAG_TYPE_SRATIONAL:
    case LIBRAW_EXIFTAG_TYPE_DOUBLE:
    case LIBRAW_EXIFTAG_TYPE_LONG8:
    case LIBRAW_EXIFTAG_TYPE_SLONG8:
    case LIBRAW_EXIFTAG_TYPE_IFD8:
        return 8;
    default:
        return 0;
    }
}

bool isLittleEndianOrder(unsigned int order) noexcept {
    return order == 0x4949u;
}

uint16_t readU16(const uint8_t* p, bool le) noexcept {
    return le
        ? static_cast<uint16_t>(p[0] | (uint16_t(p[1]) << 8))
        : static_cast<uint16_t>((uint16_t(p[0]) << 8) | p[1]);
}

int16_t readI16(const uint8_t* p, bool le) noexcept {
    return static_cast<int16_t>(readU16(p, le));
}

uint32_t readU32(const uint8_t* p, bool le) noexcept {
    return le
        ? (uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24))
        : ((uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]));
}

int32_t readI32(const uint8_t* p, bool le) noexcept {
    return static_cast<int32_t>(readU32(p, le));
}

double readF64(const uint8_t* p, bool le) noexcept {
    uint64_t bits = 0;
    if (le) {
        for (int i = 0; i < 8; ++i) bits |= uint64_t(p[i]) << (8 * i);
    } else {
        for (int i = 0; i < 8; ++i) bits |= uint64_t(p[i]) << (8 * (7 - i));
    }
    double val = 0.0;
    std::memcpy(&val, &bits, sizeof(val));
    return val;
}

bool readStreamBounded(void* ifp, size_t maxBytes, std::vector<uint8_t>& out) {
    out.clear();
    if (!ifp || maxBytes == 0) return false;
    auto* stream = static_cast<LibRaw_abstract_datastream*>(ifp);
    const INT64 curPos = stream->tell();
    const INT64 streamSize = stream->size();
    if (curPos < 0 || streamSize <= curPos) return false;
    const size_t available = static_cast<size_t>(std::min<INT64>(streamSize - curPos, static_cast<INT64>(maxBytes)));
    if (available == 0) return false;
    out.resize(available);
    const int nRead = stream->read(out.data(), 1, available);
    if (nRead <= 0) {
        out.clear();
        return false;
    }
    if (static_cast<size_t>(nRead) < available) {
        out.resize(static_cast<size_t>(nRead));
    }
    return true;
}

void captureTagBytes(CapturedTag& dst, int tag, int type, int len, unsigned int ord, void* ifp) {
    if (len <= 0) return;
    size_t unit = exifUnitSize(type);
    if (unit == 0) unit = 1;
    const size_t wanted = std::min<size_t>(static_cast<size_t>(len) * unit, kMaxMakerNoteCaptureBytes);
    std::vector<uint8_t> buf;
    if (!readStreamBounded(ifp, wanted, buf) || buf.empty()) return;
    dst.present = true;
    dst.tag = tag;
    dst.type = type;
    dst.len = len;
    dst.order = ord;
    dst.bytes = std::move(buf);
}

void makernotesCallback(void* context, int tag, int type, int len, unsigned int ord, void* ifp, INT64 /*base*/) {
    auto* cap = static_cast<RawTagCapture*>(context);
    if (!cap || !ifp || len <= 0) return;

    if (tag == 0x0007 && !cap->mnTag0007.present) {
        captureTagBytes(cap->mnTag0007, tag, type, len, ord, ifp);
    } else if (tag == 0x004d && !cap->mnTag004d.present) {
        captureTagBytes(cap->mnTag004d, tag, type, len, ord, ifp);
    } else if (tag == 0x20200305 || (tag == 0x0305 && !cap->mnOly0305.present)) {
        captureTagBytes(cap->mnOly0305, tag, type, len, ord, ifp);
    } else if (tag == 0x20200304 || (tag == 0x0304 && !cap->mnOly0304.present)) {
        captureTagBytes(cap->mnOly0304, tag, type, len, ord, ifp);
    }
}

void exifCallback(void* context, int tag, int type, int len, unsigned int ord, void* ifp, INT64 /*base*/) {
    auto* cap = static_cast<RawTagCapture*>(context);
    if (!cap || !ifp || len <= 0) return;

    const bool le = isLittleEndianOrder(ord);
    if (tag == 0x9214 && type == LIBRAW_EXIFTAG_TYPE_SHORT && len >= 2 && len <= 4 && !cap->hasSubjectArea) {
        std::vector<uint8_t> buf;
        if (readStreamBounded(ifp, static_cast<size_t>(len) * 2u, buf) && buf.size() >= static_cast<size_t>(len) * 2u) {
            cap->hasSubjectArea = true;
            cap->subjectAreaLen = len;
            for (int i = 0; i < len; ++i) {
                cap->subjectArea[i] = readU16(buf.data() + i * 2, le);
            }
        }
    } else if ((tag == 0xa002 || tag == 0xa003) && len == 1 &&
               (type == LIBRAW_EXIFTAG_TYPE_SHORT || type == LIBRAW_EXIFTAG_TYPE_LONG || type == LIBRAW_EXIFTAG_TYPE_IFD)) {
        const size_t sz = (type == LIBRAW_EXIFTAG_TYPE_SHORT) ? 2u : 4u;
        std::vector<uint8_t> buf;
        if (readStreamBounded(ifp, sz, buf) && buf.size() == sz) {
            const uint32_t val = (sz == 2u) ? readU16(buf.data(), le) : readU32(buf.data(), le);
            if (tag == 0xa002 && !cap->hasPixelXDim) {
                cap->hasPixelXDim = true;
                cap->pixelXDim = val;
            } else if (tag == 0xa003 && !cap->hasPixelYDim) {
                cap->hasPixelYDim = true;
                cap->pixelYDim = val;
            }
        }
    } else if (tag == 0x3002e && type == LIBRAW_EXIFTAG_TYPE_UNDEFINED && !cap->hasJpgFromRaw) {
        const size_t want = std::min<size_t>(static_cast<size_t>(len), kMaxJpgFromRawCaptureBytes);
        std::vector<uint8_t> buf;
        if (readStreamBounded(ifp, want, buf) && buf.size() >= 2) {
            cap->hasJpgFromRaw = true;
            cap->jpgFromRaw = std::move(buf);
        }
    }
}

int flipToExifOrientation(int flip) noexcept {
    // Inverse of LibRaw tiff.cpp: t_flip = "50132467"[exifOrientation & 7] - '0'
    switch (flip) {
    case 0: return 1;
    case 1: return 2;
    case 3: return 3;
    case 2: return 4;
    case 4: return 5;
    case 6: return 6;
    case 7: return 7;
    case 5: return 8;
    default: return 0;
    }
}

bool startsWithCaseInsensitive(const std::string& text, const char* prefix) {
    const size_t n = std::strlen(prefix);
    if (text.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

bool sniffReadableRasterSignature(const std::string& path) {
    const auto detected = sony2fuji::detectFileKind(path.c_str());
    if (detected.status == SONY2FUJI_STATUS_OK &&
        detected.container != SONY2FUJI_FILE_CONTAINER_UNKNOWN) {
        if (detected.kind == SONY2FUJI_FILE_KIND_RASTER) return true;
        if (detected.kind == SONY2FUJI_FILE_KIND_RAW) return false;
    }
    std::error_code ec;
    const auto p = std::filesystem::u8path(path);
    if (!std::filesystem::is_regular_file(p, ec) || ec) return false;
    std::ifstream file(p, std::ios::binary);
    if (!file) return false;
    uint8_t sig[12]{};
    file.read(reinterpret_cast<char*>(sig), sizeof(sig));
    const auto len = file.gcount();
    const bool jpeg = len >= 2 && sig[0] == 0xff && sig[1] == 0xd8;
    const bool png = len >= 8 && std::memcmp(sig, "\x89PNG\r\n\x1a\n", 8) == 0;
    const bool heif = len >= 12 && std::memcmp(sig + 4, "ftyp", 4) == 0 &&
        (std::memcmp(sig + 8, "heic", 4) == 0 || std::memcmp(sig + 8, "heix", 4) == 0 ||
         std::memcmp(sig + 8, "hevc", 4) == 0 || std::memcmp(sig + 8, "hevx", 4) == 0 ||
         std::memcmp(sig + 8, "mif1", 4) == 0 || std::memcmp(sig + 8, "msf1", 4) == 0 ||
         std::memcmp(sig + 8, "heif", 4) == 0);
    const bool tiff = len >= 4 &&
        ((sig[0] == 'I' && sig[1] == 'I' && (sig[2] == 42 || sig[2] == 43) && sig[3] == 0) ||
         (sig[0] == 'M' && sig[1] == 'M' && sig[2] == 0 && (sig[3] == 42 || sig[3] == 43)));
    const bool webp = len >= 12 && std::memcmp(sig, "RIFF", 4) == 0 && std::memcmp(sig + 8, "WEBP", 4) == 0;
    const bool gif = len >= 6 && (std::memcmp(sig, "GIF87a", 6) == 0 || std::memcmp(sig, "GIF89a", 6) == 0);
    const bool bmp = len >= 2 && sig[0] == 'B' && sig[1] == 'M';
    return jpeg || png || heif || tiff || webp || gif || bmp;
}

RenderStatus mapLibRawOpenError(int code) noexcept {
    switch (code) {
    case LIBRAW_IO_ERROR:
    case LIBRAW_INPUT_CLOSED:
        return RenderStatus::IoError;
    case LIBRAW_FILE_UNSUPPORTED:
        return RenderStatus::Unsupported;
    case LIBRAW_UNSUFFICIENT_MEMORY:
    case LIBRAW_MEMPOOL_OVERFLOW:
        return RenderStatus::OutOfMemory;
    default:
        return RenderStatus::ProcessingError;
    }
}

struct StageACoord {
    bool parsed = false;
    bool available = false;
    FocusPointStatus status = FocusPointStatus::NoAfMetadata;
    FocusPointSource source = FocusPointSource::None;
    FocusModeKind focusMode = FocusModeKind::Unknown;
    double u = 0.0;
    double v = 0.0;
    double bw = 0.0;
    double bh = 0.0;
    bool hasBox = false;
};

StageACoord makeUnavailable(FocusPointStatus status, FocusModeKind mode) noexcept {
    StageACoord out;
    out.parsed = true;
    out.available = false;
    out.status = status;
    out.source = FocusPointSource::None;
    out.focusMode = mode;
    return out;
}

StageACoord makeAvailable(
    FocusPointSource source,
    FocusModeKind mode,
    double u,
    double v,
    double bw,
    double bh,
    bool hasBox
) noexcept {
    StageACoord out;
    out.parsed = true;
    out.available = true;
    out.status = FocusPointStatus::Available;
    out.source = source;
    out.focusMode = mode;
    out.u = u;
    out.v = v;
    out.bw = hasBox ? bw : 0.0;
    out.bh = hasBox ? bh : 0.0;
    out.hasBox = hasBox;
    return out;
}

StageACoord parseSony(const libraw_data_t& data) {
    const short fm = data.shootinginfo.FocusMode;
    if (fm == LIBRAW_SONY_FOCUSMODE_MF) {
        return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
    }
    const FocusModeKind mode = (fm == LIBRAW_SONY_FOCUSMODE_UNKNOWN)
        ? FocusModeKind::Unknown
        : FocusModeKind::Auto;

    const auto& sony = data.makernotes.sony;
    const uint16_t imgW = sony.FocusLocation[0];
    const uint16_t imgH = sony.FocusLocation[1];
    const uint16_t locX = sony.FocusLocation[2];
    const uint16_t locY = sony.FocusLocation[3];
    if (imgW > 0 && imgH > 0) {
        if (locX < imgW && locY < imgH) {
            return makeAvailable(
                FocusPointSource::SonyFocusLocation,
                mode,
                (double(locX) + 0.5) / double(imgW),
                (double(locY) + 0.5) / double(imgH),
                0.0,
                0.0,
                false
            );
        }
        if (locX != 0xffffu && locY != 0xffffu) {
            return makeUnavailable(FocusPointStatus::OutsideCrop, mode);
        }
    }

    if (sony.FocusLocation[0] == 0) {
        const uint16_t fx = sony.FlexibleSpotPosition[0];
        const uint16_t fy = sony.FlexibleSpotPosition[1];
        if ((sony.AFAreaModeSetting == 3 || fx != 0 || fy != 0) &&
            fx != 0xffffu && fy != 0xffffu && fx < 640u && fy < 480u) {
            return makeAvailable(
                FocusPointSource::SonyFlexibleSpot,
                mode,
                (double(fx) + 0.5) / 640.0,
                (double(fy) + 0.5) / 480.0,
                0.0,
                0.0,
                false
            );
        }
    }

    StageACoord none;
    none.parsed = false;
    none.focusMode = mode;
    return none;
}

StageACoord parseCanon(const libraw_data_t& data) {
    const short fm = data.shootinginfo.FocusMode;
    if (fm == 3 || fm == 6) {
        return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
    }
    const FocusModeKind mode = (fm >= 0) ? FocusModeKind::Auto : FocusModeKind::Unknown;

    const int afCount = std::min(data.makernotes.common.afcount, LIBRAW_AFDATA_MAXCOUNT);
    const libraw_afinfo_item_t* afItem = nullptr;
    for (int i = 0; i < afCount; ++i) {
        const auto& item = data.makernotes.common.afdata[i];
        if ((item.AFInfoData_tag == 0x0012u || item.AFInfoData_tag == 0x0026u || item.AFInfoData_tag == 0x003cu) &&
            item.AFInfoData != nullptr && item.AFInfoData_length > 0) {
            afItem = &item;
            break;
        }
    }
    if (!afItem) {
        StageACoord none;
        none.parsed = false;
        none.focusMode = mode;
        return none;
    }

    const uint8_t* bytes = afItem->AFInfoData;
    const size_t len = afItem->AFInfoData_length;
    const bool le = isLittleEndianOrder(static_cast<unsigned int>(static_cast<uint16_t>(afItem->AFInfoData_order)));
    if (len < 16u) {
        return makeUnavailable(FocusPointStatus::UnsupportedFormat, mode);
    }

    const bool isAfInfo2 = (afItem->AFInfoData_tag == 0x0026u || afItem->AFInfoData_tag == 0x003cu);
    uint16_t numPts = 0, validPts = 0, imgW = 0, imgH = 0, afW = 0, afH = 0, scalarW = 0, scalarH = 0;
    if (isAfInfo2) {
        numPts = readU16(bytes + 4, le);
        validPts = readU16(bytes + 6, le);
        imgW = readU16(bytes + 8, le);
        imgH = readU16(bytes + 10, le);
        afW = readU16(bytes + 12, le);
        afH = readU16(bytes + 14, le);
    } else {
        numPts = readU16(bytes + 0, le);
        validPts = readU16(bytes + 2, le);
        imgW = readU16(bytes + 4, le);
        imgH = readU16(bytes + 6, le);
        afW = readU16(bytes + 8, le);
        afH = readU16(bytes + 10, le);
        scalarW = readU16(bytes + 12, le);
        scalarH = readU16(bytes + 14, le);
    }

    if (numPts == 0 || validPts == 0) {
        return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
    }

    const size_t bitmaskWords = (static_cast<size_t>(numPts) + 15u) / 16u;
    const size_t minWords = isAfInfo2
        ? (8u + 4u * static_cast<size_t>(numPts) + bitmaskWords)
        : (8u + 2u * static_cast<size_t>(numPts) + bitmaskWords);
    if (len < minWords * 2u) {
        return makeUnavailable(FocusPointStatus::UnsupportedFormat, mode);
    }
    if (afW == 0 || afH == 0) {
        return makeUnavailable(FocusPointStatus::UnsupportedFormat, mode);
    }

    const uint16_t refW = (imgW > 0 && imgW < afW) ? imgW : afW;
    const uint16_t refH = (imgH > 0 && imgH < afH) ? imgH : afH;
    const uint16_t checkPts = std::min(numPts, validPts);

    const size_t xWordBase = isAfInfo2 ? (8u + 2u * static_cast<size_t>(numPts)) : 8u;
    const size_t yWordBase = isAfInfo2 ? (8u + 3u * static_cast<size_t>(numPts)) : (8u + static_cast<size_t>(numPts));
    const size_t maskWordBase = isAfInfo2 ? (8u + 4u * static_cast<size_t>(numPts)) : (8u + 2u * static_cast<size_t>(numPts));

    bool anyActive = false;
    double minX = 0.0, maxX = 0.0, minY = 0.0, maxY = 0.0;
    for (uint16_t pt = 0; pt < checkPts; ++pt) {
        const uint16_t maskWord = readU16(bytes + (maskWordBase + (pt / 16u)) * 2u, le);
        if (((maskWord >> (pt % 16u)) & 1u) == 0u) continue;

        const int16_t xPos = readI16(bytes + (xWordBase + pt) * 2u, le);
        const int16_t yPos = readI16(bytes + (yWordBase + pt) * 2u, le);
        const uint16_t ptW = isAfInfo2 ? readU16(bytes + (8u + pt) * 2u, le) : scalarW;
        const uint16_t ptH = isAfInfo2 ? readU16(bytes + (8u + static_cast<size_t>(numPts) + pt) * 2u, le) : scalarH;

        const double uPt = 0.5 + double(xPos) / double(refW);
        const double vPt = 0.5 - double(yPos) / double(refH);
        const double bwPt = double(ptW) / double(refW);
        const double bhPt = double(ptH) / double(refH);
        const double x0 = uPt - 0.5 * bwPt;
        const double x1 = uPt + 0.5 * bwPt;
        const double y0 = vPt - 0.5 * bhPt;
        const double y1 = vPt + 0.5 * bhPt;
        if (!anyActive) {
            minX = x0; maxX = x1;
            minY = y0; maxY = y1;
            anyActive = true;
        } else {
            minX = std::min(minX, x0);
            maxX = std::max(maxX, x1);
            minY = std::min(minY, y0);
            maxY = std::max(maxY, y1);
        }
    }

    if (!anyActive) {
        return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
    }

    const double u = 0.5 * (minX + maxX);
    const double v = 0.5 * (minY + maxY);
    const double bw = maxX - minX;
    const double bh = maxY - minY;
    if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) {
        return makeUnavailable(FocusPointStatus::OutsideCrop, mode);
    }
    return makeAvailable(FocusPointSource::CanonAfInfo, mode, u, v, bw, bh, bw > 0.0 && bh > 0.0);
}

StageACoord parseNikon(const libraw_data_t& data, const RawTagCapture& cap) {
    FocusModeKind mode = FocusModeKind::Unknown;
    if (cap.mnTag0007.present &&
        (cap.mnTag0007.type == LIBRAW_EXIFTAG_TYPE_ASCII ||
         cap.mnTag0007.type == LIBRAW_EXIFTAG_TYPE_BYTE ||
         cap.mnTag0007.type == LIBRAW_EXIFTAG_TYPE_UNDEFINED)) {
        const auto& rawBytes = cap.mnTag0007.bytes;
        const auto nulIt = std::find(rawBytes.begin(), rawBytes.end(), uint8_t(0));
        std::string focusStr(reinterpret_cast<const char*>(rawBytes.data()), static_cast<size_t>(nulIt - rawBytes.begin()));
        const size_t first = focusStr.find_first_not_of(" \t\r\n");
        if (first != std::string::npos) {
            focusStr = focusStr.substr(first);
            if (startsWithCaseInsensitive(focusStr, "MANUAL") || startsWithCaseInsensitive(focusStr, "MF")) {
                return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
            }
            if (startsWithCaseInsensitive(focusStr, "AF")) {
                mode = FocusModeKind::Auto;
            }
        }
    }

    const int afCount = std::min(data.makernotes.common.afcount, LIBRAW_AFDATA_MAXCOUNT);
    const libraw_afinfo_item_t* afItem = nullptr;
    bool hasUnsupportedNikonAf = false;
    for (int i = 0; i < afCount; ++i) {
        const auto& item = data.makernotes.common.afdata[i];
        if (item.AFInfoData_tag == 0x00b7u) {
            if (item.AFInfoData_version >= 300u && item.AFInfoData != nullptr && item.AFInfoData_length > 0) {
                afItem = &item;
                break;
            }
            hasUnsupportedNikonAf = true;
        } else if (item.AFInfoData_tag == 0x0088u) {
            hasUnsupportedNikonAf = true;
        }
    }

    if (!afItem) {
        if (hasUnsupportedNikonAf) {
            return makeUnavailable(FocusPointStatus::UnsupportedFormat, mode);
        }
        StageACoord none;
        none.parsed = false;
        none.focusMode = mode;
        return none;
    }

    const uint8_t* bytes = afItem->AFInfoData;
    const size_t len = afItem->AFInfoData_length;
    const bool le = isLittleEndianOrder(static_cast<unsigned int>(static_cast<uint16_t>(afItem->AFInfoData_order)));

    size_t off = 0;
    if (afItem->AFInfoData_version >= 300u && afItem->AFInfoData_version < 400u) {
        if (len < 50u) return makeUnavailable(FocusPointStatus::UnsupportedFormat, mode);
        off = 38u;
    } else if (afItem->AFInfoData_version >= 400u) {
        if (len < 70u) return makeUnavailable(FocusPointStatus::UnsupportedFormat, mode);
        off = 58u;
    } else {
        return makeUnavailable(FocusPointStatus::UnsupportedFormat, mode);
    }

    const uint16_t afW = readU16(bytes + off + 0, le);
    const uint16_t afH = readU16(bytes + off + 2, le);
    const uint16_t x = readU16(bytes + off + 4, le);
    const uint16_t y = readU16(bytes + off + 6, le);
    const uint16_t w = readU16(bytes + off + 8, le);
    const uint16_t h = readU16(bytes + off + 10, le);

    if (afW == 0 || afH == 0) {
        return makeUnavailable(FocusPointStatus::UnsupportedFormat, mode);
    }
    if (x == 0 && y == 0 && w == 0 && h == 0) {
        return makeUnavailable(FocusPointStatus::NoAfMetadata, mode);
    }
    if (data.sizes.width == 0 || data.sizes.height == 0) {
        return makeUnavailable(FocusPointStatus::UnsupportedFormat, mode);
    }

    double cropOffX = 0.0;
    double cropOffY = 0.0;
    if (data.sizes.width != afW || data.sizes.height != afH) {
        const auto& shsc = data.makernotes.nikon.SensorHighSpeedCrop;
        if ((data.sizes.width < afW || data.sizes.height < afH) &&
            shsc.cleft != 0xffffu && shsc.ctop != 0xffffu) {
            const uint32_t fullRawW = std::max<uint32_t>(shsc.cwidth, data.makernotes.nikon.SensorWidth);
            const uint32_t fullRawH = std::max<uint32_t>(shsc.cheight, data.makernotes.nikon.SensorHeight);
            double activeRawLeft = 0.0;
            double activeRawTop = 0.0;
            if (data.sizes.raw_width < fullRawW) {
                activeRawLeft = double(shsc.cleft) + double(data.sizes.left_margin);
                activeRawTop = double(shsc.ctop) + double(data.sizes.top_margin);
            } else {
                activeRawLeft = (data.sizes.left_margin > 0) ? double(data.sizes.left_margin) : double(shsc.cleft);
                activeRawTop = (data.sizes.top_margin > 0) ? double(data.sizes.top_margin) : double(shsc.ctop);
            }
            cropOffX = (fullRawW >= afW)
                ? (activeRawLeft - 0.5 * double(fullRawW - afW))
                : double(shsc.cleft);
            cropOffY = (fullRawH >= afH)
                ? (activeRawTop - 0.5 * double(fullRawH - afH))
                : double(shsc.ctop);
        }
    }

    const double u = (double(x) + 0.5 - cropOffX) / double(data.sizes.width);
    const double v = (double(y) + 0.5 - cropOffY) / double(data.sizes.height);
    if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) {
        return makeUnavailable(FocusPointStatus::OutsideCrop, mode);
    }
    const bool hasBox = (w > 0 && h > 0);
    const double bw = hasBox ? (double(w) / double(data.sizes.width)) : 0.0;
    const double bh = hasBox ? (double(h) / double(data.sizes.height)) : 0.0;
    return makeAvailable(FocusPointSource::NikonAfInfo, mode, u, v, bw, bh, hasBox);
}

StageACoord parseFuji(const libraw_data_t& data) {
    const auto& fuji = data.makernotes.fuji;
    if (fuji.FocusMode == 1) {
        return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
    }
    const FocusModeKind mode = (fuji.FocusMode == 0) ? FocusModeKind::Auto : FocusModeKind::Unknown;

    const uint16_t px = fuji.FocusPixel[0];
    const uint16_t py = fuji.FocusPixel[1];
    if (fuji.FocusMode == 0 && px != 0xffffu && py != 0xffffu && (px > 0 || py > 0)) {
        const uint16_t tw = data.thumbnail.twidth;
        const uint16_t th = data.thumbnail.theight;
        if (tw == 0 || th == 0) {
            return makeUnavailable(FocusPointStatus::UnsupportedFormat, mode);
        }
        if (px >= tw || py >= th) {
            return makeUnavailable(FocusPointStatus::OutsideCrop, mode);
        }
        return makeAvailable(
            FocusPointSource::FujiFocusPixel,
            mode,
            (double(px) + 0.5) / double(tw),
            (double(py) + 0.5) / double(th),
            0.0,
            0.0,
            false
        );
    }

    StageACoord none;
    none.parsed = false;
    none.focusMode = mode;
    return none;
}

bool decodeExifRealAt(const uint8_t* ptr, size_t avail, int type, bool le, double& outVal) noexcept {
    if (type == LIBRAW_EXIFTAG_TYPE_RATIONAL) {
        if (avail < 8) return false;
        const uint32_t num = readU32(ptr, le);
        const uint32_t den = readU32(ptr + 4, le);
        if (den == 0) return false;
        outVal = double(num) / double(den);
        return std::isfinite(outVal);
    }
    if (type == LIBRAW_EXIFTAG_TYPE_SRATIONAL) {
        if (avail < 8) return false;
        const int32_t num = readI32(ptr, le);
        const int32_t den = readI32(ptr + 4, le);
        if (den == 0) return false;
        outVal = double(num) / double(den);
        return std::isfinite(outVal);
    }
    if (type == LIBRAW_EXIFTAG_TYPE_DOUBLE) {
        if (avail < 8) return false;
        outVal = readF64(ptr, le);
        return std::isfinite(outVal);
    }
    return false;
}

StageACoord parseOlympus(const libraw_data_t& data, const RawTagCapture& cap) {
    const auto& oly = data.makernotes.olympus;
    if (oly.AutoFocus == 0) {
        return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
    }
    FocusModeKind mode = FocusModeKind::Unknown;
    if (oly.AutoFocus == 1) {
        mode = FocusModeKind::Auto;
    } else if (oly.FocusMode[0] == 10) {
        return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
    } else if (oly.FocusMode[0] == 2 || oly.FocusMode[0] == 3 || oly.FocusMode[0] == 4) {
        mode = FocusModeKind::Auto;
    }

    // 1. Primary: 0x0305 AFPointSelected (bounded capture, never read LibRaw's unguarded array)
    if (cap.mnOly0305.present &&
        (cap.mnOly0305.type == LIBRAW_EXIFTAG_TYPE_RATIONAL ||
         cap.mnOly0305.type == LIBRAW_EXIFTAG_TYPE_SRATIONAL ||
         cap.mnOly0305.type == LIBRAW_EXIFTAG_TYPE_DOUBLE)) {
        const bool le = isLittleEndianOrder(cap.mnOly0305.order);
        const size_t elemCount = std::min<size_t>(
            static_cast<size_t>(cap.mnOly0305.len),
            cap.mnOly0305.bytes.size() / 8u
        );
        double x = 0.0, y = 0.0;
        bool ok = false;
        if (elemCount >= 3u) {
            ok = decodeExifRealAt(cap.mnOly0305.bytes.data() + 8u, 8u, cap.mnOly0305.type, le, x) &&
                 decodeExifRealAt(cap.mnOly0305.bytes.data() + 16u, 8u, cap.mnOly0305.type, le, y);
        } else if (elemCount == 2u) {
            ok = decodeExifRealAt(cap.mnOly0305.bytes.data(), 8u, cap.mnOly0305.type, le, x) &&
                 decodeExifRealAt(cap.mnOly0305.bytes.data() + 8u, 8u, cap.mnOly0305.type, le, y);
        }
        if (ok && x >= 0.0 && y >= 0.0) {
            const double m = std::max(x, y);
            if (m > 1.0 && m <= 100.0) {
                x /= 100.0;
                y /= 100.0;
            }
            if ((x > 0.0 || y > 0.0) && x <= 1.0 && y <= 1.0) {
                return makeAvailable(
                    FocusPointSource::OlympusAf,
                    mode == FocusModeKind::Unknown ? FocusModeKind::Auto : mode,
                    x, y, 0.0, 0.0, false
                );
            }
        }
    }

    // 2. Fallback: 0x0304 AFAreas (LONG)
    if (cap.mnOly0304.present &&
        (cap.mnOly0304.type == LIBRAW_EXIFTAG_TYPE_LONG ||
         cap.mnOly0304.type == LIBRAW_EXIFTAG_TYPE_SLONG ||
         cap.mnOly0304.type == LIBRAW_EXIFTAG_TYPE_UNDEFINED)) {
        const bool le = isLittleEndianOrder(cap.mnOly0304.order);
        const size_t wordCount = std::min<size_t>(
            static_cast<size_t>(cap.mnOly0304.len),
            cap.mnOly0304.bytes.size() / 4u
        );
        for (size_t i = 0; i < wordCount; ++i) {
            const uint32_t v = readU32(cap.mnOly0304.bytes.data() + i * 4u, le);
            if (v == 0u) continue;
            const uint32_t x0 = (v >> 24) & 0xffu;
            const uint32_t y0 = (v >> 16) & 0xffu;
            const uint32_t x1 = (v >> 8) & 0xffu;
            const uint32_t y1 = v & 0xffu;
            if (x0 < x1 && y0 < y1) {
                const double u = double(x0 + x1) / (2.0 * 255.0);
                const double pv = double(y0 + y1) / (2.0 * 255.0);
                const double bw = double(x1 - x0) / 255.0;
                const double bh = double(y1 - y0) / 255.0;
                return makeAvailable(
                    FocusPointSource::OlympusAf,
                    mode == FocusModeKind::Unknown ? FocusModeKind::Auto : mode,
                    u, pv, bw, bh, true
                );
            }
        }
    }

    if (oly.FocusMode[0] == 1) {
        return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
    }

    StageACoord none;
    none.parsed = false;
    none.focusMode = mode;
    return none;
}

StageACoord parsePentaxRicoh(const libraw_data_t& data, const std::string& make) {
    if (make == "Ricoh" || data.makernotes.ricoh.SensorWidth > 0) {
        const auto& ricoh = data.makernotes.ricoh;
        if (ricoh.AFStatus == 0xffffu || ricoh.SensorWidth == 0) {
            return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
        }
        const FocusModeKind mode = (data.shootinginfo.FocusMode == 1)
            ? FocusModeKind::Manual
            : FocusModeKind::Auto;
        if (ricoh.AFStatus != 1) {
            StageACoord none;
            none.parsed = false;
            none.focusMode = mode;
            return none;
        }
        const bool hasCrop = (ricoh.CroppedImageWidth > 0 && ricoh.CroppedImageHeight > 0);
        const uint32_t refW = hasCrop ? ricoh.CroppedImageWidth : ricoh.SensorWidth;
        const uint32_t refH = hasCrop ? ricoh.CroppedImageHeight : ricoh.SensorHeight;
        if (refW == 0 || refH == 0) {
            return makeUnavailable(FocusPointStatus::ManualFocus, mode);
        }
        const uint32_t ax = ricoh.AFAreaXPosition[0];
        const uint32_t ay = ricoh.AFAreaYPosition[0];
        if (ax >= refW || ay >= refH) {
            return makeUnavailable(FocusPointStatus::OutsideCrop, mode);
        }
        return makeAvailable(
            FocusPointSource::PentaxRicohAf,
            mode,
            (double(ax) + 0.5) / double(refW),
            (double(ay) + 0.5) / double(refH),
            0.0,
            0.0,
            false
        );
    }

    // Pentax
    const auto& pentax = data.makernotes.pentax;
    if (pentax.FocusMode[0] == 1 || (pentax.FocusMode[0] != 0xffffu && pentax.AFPointsInFocus == 0xffffffffu)) {
        return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
    }
    if (pentax.AFPointsInFocus != 0xffffffffu || pentax.FocusMode[0] != 0xffffu) {
        return makeUnavailable(
            FocusPointStatus::UnsupportedFormat,
            pentax.FocusMode[0] != 0xffffu ? FocusModeKind::Auto : FocusModeKind::Unknown
        );
    }
    return {};
}

void inspectPanasonicMakerNoteEntries(
    const uint8_t* tiffData,
    size_t tiffSize,
    size_t mnIfdOffset,
    bool le,
    bool& hasFocusMode,
    uint16_t& focusModeVal,
    bool& hasAfPoint,
    uint32_t& num0,
    uint32_t& den0,
    uint32_t& num1,
    uint32_t& den1
) {
    if (mnIfdOffset + 2u > tiffSize) return;
    const uint16_t count = readU16(tiffData + mnIfdOffset, le);
    if (count > 512u) return;
    const size_t entriesStart = mnIfdOffset + 2u;
    if (entriesStart + static_cast<size_t>(count) * 12u > tiffSize) return;
    for (uint16_t i = 0; i < count; ++i) {
        const size_t entryOff = entriesStart + static_cast<size_t>(i) * 12u;
        const uint16_t tag = readU16(tiffData + entryOff, le);
        const uint16_t type = readU16(tiffData + entryOff + 2u, le);
        const uint32_t elemCount = readU32(tiffData + entryOff + 4u, le);
        const uint32_t valOrOff = readU32(tiffData + entryOff + 8u, le);
        if (tag == 0x0007u && type == LIBRAW_EXIFTAG_TYPE_SHORT && elemCount >= 1u) {
            if (elemCount <= 2u) {
                focusModeVal = readU16(tiffData + entryOff + 8u, le);
                hasFocusMode = true;
            } else if (elemCount <= 1024u &&
                       static_cast<uint64_t>(valOrOff) + static_cast<uint64_t>(elemCount) * 2u <= tiffSize) {
                focusModeVal = readU16(tiffData + valOrOff, le);
                hasFocusMode = true;
            }
        } else if (tag == 0x004du && type == LIBRAW_EXIFTAG_TYPE_RATIONAL && elemCount >= 2u) {
            if (static_cast<uint64_t>(valOrOff) + 16u <= tiffSize) {
                const uint8_t* p = tiffData + valOrOff;
                num0 = readU32(p + 0, le);
                den0 = readU32(p + 4, le);
                num1 = readU32(p + 8, le);
                den1 = readU32(p + 12, le);
                hasAfPoint = true;
            }
        }
    }
}

void parsePanasonicJpgFromRaw(
    const std::vector<uint8_t>& jpeg,
    bool& hasFocusMode,
    uint16_t& focusModeVal,
    bool& hasAfPoint,
    uint32_t& num0,
    uint32_t& den0,
    uint32_t& num1,
    uint32_t& den1
) {
    if (jpeg.size() < 4 || jpeg[0] != 0xff || jpeg[1] != 0xd8) return;
    size_t pos = 2;
    while (pos < jpeg.size()) {
        if (jpeg[pos] != 0xff) break;
        while (pos < jpeg.size() && jpeg[pos] == 0xff) ++pos;
        if (pos >= jpeg.size()) break;
        const uint8_t marker = jpeg[pos++];
        if (marker == 0xd9 || marker == 0xda || marker == 0x00) break;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (pos + 2 > jpeg.size()) break;
        const uint16_t segLen = readU16(jpeg.data() + pos, false);
        pos += 2;
        if (segLen < 2) break;
        const size_t payloadLen = static_cast<size_t>(segLen - 2);
        if (pos + payloadLen > jpeg.size()) break;
        if (marker == 0xe1 && payloadLen >= 14 && std::memcmp(jpeg.data() + pos, "Exif\0\0", 6) == 0) {
            const uint8_t* tiffData = jpeg.data() + pos + 6;
            const size_t tiffSize = payloadLen - 6;
            tiff::Reader reader(tiffData, tiffSize);
            uint32_t ifd0Off = 0;
            tiff::Directory ifd0{};
            if (!reader.header(ifd0Off) || !reader.directory(ifd0Off, ifd0)) return;
            uint64_t exifOff = 0;
            bool foundExifIfd = false;
            reader.entries(ifd0, [&](const tiff::Entry& entry) {
                if (entry.tag == 0x8769u && (entry.type == LIBRAW_EXIFTAG_TYPE_LONG || entry.type == LIBRAW_EXIFTAG_TYPE_IFD) && entry.count == 1) {
                    tiff::Payload p{};
                    if (reader.payload(entry, p) && reader.integer(p.offset, p.width, exifOff)) {
                        foundExifIfd = true;
                    }
                    return false;
                }
                return true;
            });
            if (!foundExifIfd) return;
            tiff::Directory exifDir{};
            if (!reader.directory(exifOff, exifDir)) return;
            tiff::Payload mnPayload{};
            bool foundMn = false;
            reader.entries(exifDir, [&](const tiff::Entry& entry) {
                if (entry.tag == 0x927cu && entry.count64 >= 14) {
                    if (reader.payload(entry, mnPayload)) {
                        foundMn = true;
                    }
                    return false;
                }
                return true;
            });
            if (!foundMn || mnPayload.size < 14 || mnPayload.offset + mnPayload.size > tiffSize) return;
            if (std::memcmp(tiffData + mnPayload.offset, "Panasonic\0\0\0", 12) != 0) return;
            // Panasonic MakerNote IFD uses little-endian byte order with TIFF-relative offsets.
            inspectPanasonicMakerNoteEntries(
                tiffData, tiffSize, mnPayload.offset + 12u, true,
                hasFocusMode, focusModeVal, hasAfPoint, num0, den0, num1, den1
            );
            return;
        }
        pos += payloadLen;
    }
}

StageACoord parsePanasonic(const RawTagCapture& cap) {
    bool hasFocusMode = false;
    uint16_t focusModeVal = 0;
    bool hasAfPoint = false;
    uint32_t num0 = 0, den0 = 0, num1 = 0, den1 = 0;

    if (cap.mnTag0007.present && cap.mnTag0007.type == LIBRAW_EXIFTAG_TYPE_SHORT &&
        cap.mnTag0007.len >= 1 && cap.mnTag0007.bytes.size() >= 2u) {
        focusModeVal = readU16(cap.mnTag0007.bytes.data(), isLittleEndianOrder(cap.mnTag0007.order));
        hasFocusMode = true;
    }
    if (cap.mnTag004d.present && cap.mnTag004d.type == LIBRAW_EXIFTAG_TYPE_RATIONAL &&
        cap.mnTag004d.len >= 2 && cap.mnTag004d.bytes.size() >= 16u) {
        const bool le = isLittleEndianOrder(cap.mnTag004d.order);
        num0 = readU32(cap.mnTag004d.bytes.data() + 0, le);
        den0 = readU32(cap.mnTag004d.bytes.data() + 4, le);
        num1 = readU32(cap.mnTag004d.bytes.data() + 8, le);
        den1 = readU32(cap.mnTag004d.bytes.data() + 12, le);
        hasAfPoint = true;
    }

    if ((!hasFocusMode || !hasAfPoint) && cap.hasJpgFromRaw) {
        bool jpgHasFm = false;
        uint16_t jpgFm = 0;
        bool jpgHasAf = false;
        uint32_t jn0 = 0, jd0 = 0, jn1 = 0, jd1 = 0;
        parsePanasonicJpgFromRaw(cap.jpgFromRaw, jpgHasFm, jpgFm, jpgHasAf, jn0, jd0, jn1, jd1);
        if (!hasFocusMode && jpgHasFm) {
            hasFocusMode = true;
            focusModeVal = jpgFm;
        }
        if (!hasAfPoint && jpgHasAf) {
            hasAfPoint = true;
            num0 = jn0; den0 = jd0; num1 = jn1; den1 = jd1;
        }
    }

    if (hasFocusMode && focusModeVal == 2) {
        return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
    }
    const FocusModeKind mode = hasFocusMode ? FocusModeKind::Auto : FocusModeKind::Unknown;

    if (hasAfPoint) {
        if (num0 == 0xffffffffu || num1 == 0xffffffffu) {
            return makeUnavailable(FocusPointStatus::ManualFocus, FocusModeKind::Manual);
        }
        if (den0 == 0 || den1 == 0) {
            return makeUnavailable(FocusPointStatus::NoAfMetadata, mode);
        }
        const double u = double(num0) / double(den0);
        const double v = double(num1) / double(den1);
        if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) {
            return makeUnavailable(FocusPointStatus::OutsideCrop, mode);
        }
        return makeAvailable(FocusPointSource::PanasonicAf, mode, u, v, 0.0, 0.0, false);
    }

    if (hasFocusMode) {
        return makeUnavailable(FocusPointStatus::NoAfMetadata, FocusModeKind::Auto);
    }

    StageACoord none;
    none.parsed = false;
    none.focusMode = mode;
    return none;
}

StageACoord parseExifSubjectArea(const libraw_data_t& data, const RawTagCapture& cap, FocusModeKind mode) {
    if (!cap.hasSubjectArea) return {};

    const uint16_t x = cap.subjectArea[0];
    const uint16_t y = cap.subjectArea[1];
    uint16_t w = 0, h = 0;
    bool hasBox = false;
    if (cap.subjectAreaLen == 3) {
        const uint16_t diameter = cap.subjectArea[2];
        if (diameter == 0) return {};
        w = h = diameter;
        hasBox = true;
    } else if (cap.subjectAreaLen == 4) {
        w = cap.subjectArea[2];
        h = cap.subjectArea[3];
        if (w == 0 || h == 0) return {};
        hasBox = true;
    }

    if (x == 0 && y == 0) {
        return makeUnavailable(FocusPointStatus::NoAfMetadata, mode);
    }

    double u = 0.0, v = 0.0, bw = 0.0, bh = 0.0;
    const bool hasPixelDim = cap.hasPixelXDim && cap.hasPixelYDim &&
        cap.pixelXDim > 0 && cap.pixelYDim > 0 &&
        x < cap.pixelXDim && y < cap.pixelYDim;
    if (hasPixelDim) {
        if (cap.pixelXDim == data.sizes.raw_width && cap.pixelYDim == data.sizes.raw_height &&
            data.sizes.width > 0 && data.sizes.height > 0) {
            const double xAdj = double(x) - double(data.sizes.left_margin);
            const double yAdj = double(y) - double(data.sizes.top_margin);
            if (xAdj < 0.0 || xAdj >= double(data.sizes.width) ||
                yAdj < 0.0 || yAdj >= double(data.sizes.height)) {
                return makeUnavailable(FocusPointStatus::OutsideCrop, mode);
            }
            u = (xAdj + 0.5) / double(data.sizes.width);
            v = (yAdj + 0.5) / double(data.sizes.height);
            if (hasBox) {
                bw = double(w) / double(data.sizes.width);
                bh = double(h) / double(data.sizes.height);
            }
        } else {
            u = (double(x) + 0.5) / double(cap.pixelXDim);
            v = (double(y) + 0.5) / double(cap.pixelYDim);
            if (hasBox) {
                bw = double(w) / double(cap.pixelXDim);
                bh = double(h) / double(cap.pixelYDim);
            }
        }
    } else {
        const uint32_t refW = data.sizes.width;
        const uint32_t refH = data.sizes.height;
        if (refW == 0 || refH == 0) {
            return makeUnavailable(FocusPointStatus::UnsupportedFormat, mode);
        }
        if (x >= refW || y >= refH) {
            return makeUnavailable(FocusPointStatus::OutsideCrop, mode);
        }
        u = (double(x) + 0.5) / double(refW);
        v = (double(y) + 0.5) / double(refH);
        if (hasBox) {
            bw = double(w) / double(refW);
            bh = double(h) / double(refH);
        }
    }

    return makeAvailable(FocusPointSource::ExifSubjectArea, mode, u, v, bw, bh, hasBox);
}

bool projectGeometryBoundaryPoint(
    int orientedW,
    int orientedH,
    const GeometryOptions& geometry,
    double inX,
    double inY,
    double edgeX,
    double edgeY,
    double& outX,
    double& outY
) {
    const double cx = std::clamp(edgeX, 0.0, 1.0);
    const double cy = std::clamp(edgeY, 0.0, 1.0);
    if (geometrySourceNormToOutputNorm(orientedW, orientedH, geometry, cx, cy, outX, outY)) {
        return true;
    }
    double lo = 0.0;
    double hi = 1.0;
    bool any = false;
    double bestX = 0.0, bestY = 0.0;
    for (int iter = 0; iter < 12; ++iter) {
        const double mid = 0.5 * (lo + hi);
        const double tx = std::clamp(inX + mid * (cx - inX), 0.0, 1.0);
        const double ty = std::clamp(inY + mid * (cy - inY), 0.0, 1.0);
        double px = 0.0, py = 0.0;
        if (geometrySourceNormToOutputNorm(orientedW, orientedH, geometry, tx, ty, px, py)) {
            lo = mid;
            bestX = px;
            bestY = py;
            any = true;
        } else {
            hi = mid;
        }
    }
    if (any) {
        outX = bestX;
        outY = bestY;
        return true;
    }
    return false;
}

} // namespace

RenderStatus inspectRawFocusPoint(const std::string& inputPath, RawFocusPointInfo& outInfo) {
    outInfo = RawFocusPointInfo{};
    if (inputPath.empty() || inputPath.find('\0') != std::string::npos) {
        return RenderStatus::InvalidArgument;
    }
    try {
        ScopedRaw scoped;
        auto& raw = scoped.raw;
        RawTagCapture cap;
        auto attachHandlers = [&](LibRaw& target) {
            cap = RawTagCapture{};
            target.set_makernotes_handler(&makernotesCallback, &cap);
            target.set_exifparser_handler(&exifCallback, &cap);
        };
        attachHandlers(*raw);

        RawOpenOptions openOpts;
        openOpts.beforeRetry = attachHandlers;
        const int code = openRawFile(*raw, inputPath, scoped.dngHost, openOpts);
        if (code != LIBRAW_SUCCESS) {
            if (code == LIBRAW_FILE_UNSUPPORTED && sniffReadableRasterSignature(inputPath)) {
                outInfo.available = false;
                outInfo.status = FocusPointStatus::NotRaw;
                outInfo.source = FocusPointSource::None;
                outInfo.focusMode = FocusModeKind::Unknown;
                return RenderStatus::Ok;
            }
            return mapLibRawOpenError(code);
        }
        if (raw->error_count() != 0) {
            return RenderStatus::ProcessingError;
        }

        raw->adjust_to_raw_inset_crop(3);
        const auto& data = raw->imgdata;
        const int flip = (data.sizes.flip >= 0 && data.sizes.flip <= 7) ? data.sizes.flip : 0;
        const uint32_t activeW = data.sizes.width;
        const uint32_t activeH = data.sizes.height;
        const uint32_t orientedW = (flip & 4) ? activeH : activeW;
        const uint32_t orientedH = (flip & 4) ? activeW : activeH;

        outInfo.orientedSourceWidth = orientedW;
        outInfo.orientedSourceHeight = orientedH;
        outInfo.rawFlip = flip;
        outInfo.exifOrientation = flipToExifOrientation(flip);

        const std::string make(data.idata.normalized_make);
        StageACoord stageA;
        if (make == "Sony") {
            stageA = parseSony(data);
        } else if (make == "Canon") {
            stageA = parseCanon(data);
        } else if (make == "Nikon") {
            stageA = parseNikon(data, cap);
        } else if (make == "Fujifilm") {
            stageA = parseFuji(data);
        } else if (make == "Olympus" || make == "OM Digital") {
            stageA = parseOlympus(data, cap);
        } else if (make == "Pentax" || make == "Ricoh") {
            stageA = parsePentaxRicoh(data, make);
        } else if (make == "Panasonic") {
            stageA = parsePanasonic(cap);
        }

        if (!stageA.parsed) {
            const FocusModeKind inheritedMode = stageA.focusMode;
            if (inheritedMode != FocusModeKind::Manual) {
                stageA = parseExifSubjectArea(data, cap, inheritedMode);
            }
            if (!stageA.parsed) {
                stageA = makeUnavailable(FocusPointStatus::NoAfMetadata, inheritedMode);
            }
        }

        outInfo.available = stageA.available;
        outInfo.status = stageA.status;
        outInfo.source = stageA.source;
        outInfo.focusMode = stageA.focusMode;
        if (!stageA.available) {
            return RenderStatus::Ok;
        }

        // Stage A -> Stage C orientation transform matching raw_processor.cpp:776-780
        double su = stageA.u;
        double sv = stageA.v;
        double sw = stageA.bw;
        double sh = stageA.bh;
        if (flip & 1) su = 1.0 - su;
        if (flip & 2) sv = 1.0 - sv;
        if (flip & 4) {
            std::swap(su, sv);
            std::swap(sw, sh);
        }
        outInfo.normX = std::clamp(su, 0.0, 1.0);
        outInfo.normY = std::clamp(sv, 0.0, 1.0);
        outInfo.hasBox = stageA.hasBox && sw > 0.0 && sh > 0.0;
        outInfo.normWidth = outInfo.hasBox ? sw : 0.0;
        outInfo.normHeight = outInfo.hasBox ? sh : 0.0;
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::filesystem::filesystem_error&) {
        return RenderStatus::IoError;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus projectFocusPoint(
    const RawFocusPointInfo& info,
    const GeometryOptions& geometry,
    const LensCorrectionTransform* lensTransform,
    RawFocusPointProjection& outProjection
) {
    outProjection = RawFocusPointProjection{};
    if (info.rawFlip < 0 || info.rawFlip > 7 || !geometry.valid()) {
        return RenderStatus::InvalidArgument;
    }

    if (info.orientedSourceWidth > 0 && info.orientedSourceHeight > 0) {
        const auto [outW, outH] = geometryOutputSize(
            static_cast<int>(info.orientedSourceWidth),
            static_cast<int>(info.orientedSourceHeight),
            geometry
        );
        outProjection.outputWidth = outW > 0 ? static_cast<uint32_t>(outW) : 0u;
        outProjection.outputHeight = outH > 0 ? static_cast<uint32_t>(outH) : 0u;
    }

    if (!info.available) {
        return RenderStatus::Ok;
    }
    if (info.orientedSourceWidth == 0 || info.orientedSourceHeight == 0 ||
        !std::isfinite(info.normX) || !std::isfinite(info.normY) ||
        info.normX < -1e-4 || info.normX > 1.0 + 1e-4 ||
        info.normY < -1e-4 || info.normY > 1.0 + 1e-4) {
        return RenderStatus::InvalidArgument;
    }
    if (info.hasBox &&
        (!std::isfinite(info.normWidth) || !std::isfinite(info.normHeight) ||
         info.normWidth < 0.0 || info.normHeight < 0.0)) {
        return RenderStatus::InvalidArgument;
    }
    if (outProjection.outputWidth == 0 || outProjection.outputHeight == 0) {
        return RenderStatus::Ok;
    }

    double su = std::clamp(info.normX, 0.0, 1.0);
    double sv = std::clamp(info.normY, 0.0, 1.0);
    double sw = info.hasBox ? info.normWidth : 0.0;
    double sh = info.hasBox ? info.normHeight : 0.0;
    bool hasBox = info.hasBox && sw > 0.0 && sh > 0.0;

    // Stage B: Optional lens distortion forward projection in Stage A unoriented space
    if (lensTransform && lensTransform->hasGeometry()) {
        double u = su;
        double v = sv;
        double bw = sw;
        double bh = sh;
        uint32_t activeW = info.orientedSourceWidth;
        uint32_t activeH = info.orientedSourceHeight;
        if (info.rawFlip & 4) {
            std::swap(u, v);
            std::swap(bw, bh);
            std::swap(activeW, activeH);
        }
        if (info.rawFlip & 2) v = 1.0 - v;
        if (info.rawFlip & 1) u = 1.0 - u;

        auto forwardProject = [&](double inU, double inV, double& outU, double& outV) -> bool {
            const double srcPx = inU * double(activeW) - 0.5;
            const double srcPy = inV * double(activeH) - 0.5;
            double outPx = srcPx;
            double outPy = srcPy;
            for (int iter = 0; iter < 16; ++iter) {
                float mappedX = 0.0f;
                float mappedY = 0.0f;
                if (!lensTransform->mapSubpixel(
                        static_cast<float>(outPx), static_cast<float>(outPy), mappedX, mappedY)) {
                    return false;
                }
                const double errX = srcPx - double(mappedX);
                const double errY = srcPy - double(mappedY);
                if (std::abs(errX) < 1e-3 && std::abs(errY) < 1e-3) {
                    break;
                }
                outPx += 0.8 * errX;
                outPy += 0.8 * errY;
                if (!std::isfinite(outPx) || !std::isfinite(outPy)) {
                    return false;
                }
            }
            outU = (outPx + 0.5) / double(activeW);
            outV = (outPy + 0.5) / double(activeH);
            return std::isfinite(outU) && std::isfinite(outV);
        };

        double uPrime = 0.0, vPrime = 0.0;
        if (!forwardProject(u, v, uPrime, vPrime) ||
            uPrime < 0.0 || uPrime > 1.0 || vPrime < 0.0 || vPrime > 1.0) {
            return RenderStatus::Ok;
        }

        double bwPrime = 0.0, bhPrime = 0.0;
        if (hasBox) {
            const double edges[4][2] = {
                {u - 0.5 * bw, v},
                {u + 0.5 * bw, v},
                {u, v - 0.5 * bh},
                {u, v + 0.5 * bh}
            };
            double minU = uPrime, maxU = uPrime, minV = vPrime, maxV = vPrime;
            for (const auto& e : edges) {
                double eu = 0.0, ev = 0.0;
                if (forwardProject(e[0], e[1], eu, ev)) {
                    eu = std::clamp(eu, 0.0, 1.0);
                    ev = std::clamp(ev, 0.0, 1.0);
                    minU = std::min(minU, eu);
                    maxU = std::max(maxU, eu);
                    minV = std::min(minV, ev);
                    maxV = std::max(maxV, ev);
                }
            }
            bwPrime = maxU - minU;
            bhPrime = maxV - minV;
            if (bwPrime <= 0.0 || bhPrime <= 0.0) {
                hasBox = false;
                bwPrime = 0.0;
                bhPrime = 0.0;
            }
        }

        su = uPrime;
        sv = vPrime;
        sw = bwPrime;
        sh = bhPrime;
        if (info.rawFlip & 1) su = 1.0 - su;
        if (info.rawFlip & 2) sv = 1.0 - sv;
        if (info.rawFlip & 4) {
            std::swap(su, sv);
            std::swap(sw, sh);
        }
    }

    // Stage D: User GeometryOptions -> Output [0, 1]^2
    const int oW = static_cast<int>(info.orientedSourceWidth);
    const int oH = static_cast<int>(info.orientedSourceHeight);
    double outX = 0.0, outY = 0.0;
    if (!geometrySourceNormToOutputNorm(oW, oH, geometry, su, sv, outX, outY)) {
        return RenderStatus::Ok;
    }

    double outBoxW = 0.0;
    double outBoxH = 0.0;
    if (hasBox) {
        const double edges[4][2] = {
            {su - 0.5 * sw, sv},
            {su + 0.5 * sw, sv},
            {su, sv - 0.5 * sh},
            {su, sv + 0.5 * sh}
        };
        double minX = outX, maxX = outX, minY = outY, maxY = outY;
        for (const auto& e : edges) {
            double px = 0.0, py = 0.0;
            if (projectGeometryBoundaryPoint(oW, oH, geometry, su, sv, e[0], e[1], px, py)) {
                minX = std::min(minX, px);
                maxX = std::max(maxX, px);
                minY = std::min(minY, py);
                maxY = std::max(maxY, py);
            }
        }
        outBoxW = std::clamp(maxX - minX, 0.0, 1.0);
        outBoxH = std::clamp(maxY - minY, 0.0, 1.0);
        if (outBoxW <= 0.0 || outBoxH <= 0.0) {
            hasBox = false;
            outBoxW = 0.0;
            outBoxH = 0.0;
        }
    }

    outProjection.visible = true;
    outProjection.hasBox = hasBox;
    outProjection.normX = outX;
    outProjection.normY = outY;
    outProjection.normWidth = outBoxW;
    outProjection.normHeight = outBoxH;
    return RenderStatus::Ok;
}

} // namespace sony2fuji

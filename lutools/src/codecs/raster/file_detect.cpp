#include "codecs/raster/file_detect.h"

#include "codecs/raster/tiff_ifd.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>

namespace sony2fuji {
namespace {

constexpr size_t kSniffPrefixBytes = 64;
constexpr uint16_t kTagDngVersion = 50706u; // 0xC612

std::string toLowerAscii(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (unsigned char ch : input) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

std::string lowerExtensionFromName(std::string_view name) {
    if (name.empty()) return {};
    const size_t slash = name.find_last_of("/\\");
    const size_t baseStart = slash == std::string_view::npos ? 0 : slash + 1;
    const std::string_view base = name.substr(baseStart);
    const size_t dot = base.find_last_of('.');
    if (dot == std::string_view::npos || dot + 1 >= base.size()) return {};
    return toLowerAscii(base.substr(dot + 1));
}

bool isCanonicalRawExtension(std::string_view ext) noexcept {
    static constexpr std::string_view kRawExtensions[] = {
        "3fr", "arq", "arw", "cr2", "cr3", "crw", "dcr", "dng", "erf", "fff",
        "iiq", "kdc", "mos", "mrw", "nef", "nrw", "orf", "pef", "raf", "raw",
        "rw2", "rwl", "sr2", "srf", "srw", "x3f",
    };
    for (std::string_view candidate : kRawExtensions) {
        if (ext == candidate) return true;
    }
    return false;
}

bool isCanonicalRasterExtension(std::string_view ext) noexcept {
    static constexpr std::string_view kRasterExtensions[] = {
        "jpg", "jpeg", "png", "tif", "tiff", "heic", "heif", "hif",
    };
    for (std::string_view candidate : kRasterExtensions) {
        if (ext == candidate) return true;
    }
    return false;
}

bool isTiffExtension(std::string_view ext) noexcept {
    return ext == "tif" || ext == "tiff";
}

bool isRawMime(std::string_view lowerMime) noexcept {
    static constexpr std::string_view kRawMimes[] = {
        "image/x-adobe-dng", "image/dng",
        "image/x-sony-arw", "image/x-sony-srf", "image/x-sony-sr2",
        "image/x-canon-cr2", "image/x-canon-cr3", "image/x-canon-crw",
        "image/x-nikon-nef", "image/x-nikon-nrw",
        "image/x-fuji-raf", "image/x-fuji-raw",
        "image/x-panasonic-rw2", "image/x-panasonic-raw", "image/x-panasonic-rw",
        "image/x-olympus-orf",
        "image/x-pentax-pef", "image/x-pentax-raw",
        "image/x-samsung-srw", "image/x-hasselblad-3fr", "image/x-sigma-x3f",
        "image/x-kodak-dcr", "image/x-kodak-kdc", "image/x-minolta-mrw",
        "image/x-epson-erf", "image/x-leica-rwl",
        "image/x-dcraw", "image/x-raw", "image/raw",
    };
    for (std::string_view candidate : kRawMimes) {
        if (lowerMime == candidate) return true;
    }
    return false;
}

bool isRasterMime(std::string_view lowerMime) noexcept {
    static constexpr std::string_view kRasterMimes[] = {
        "image/jpeg", "image/png", "image/tiff", "image/x-tiff",
        "image/heic", "image/heif", "image/heif-sequence",
    };
    for (std::string_view candidate : kRasterMimes) {
        if (lowerMime == candidate) return true;
    }
    return false;
}

bool isTiffMime(std::string_view lowerMime) noexcept {
    return lowerMime == "image/tiff" || lowerMime == "image/x-tiff";
}

bool isTiffHeader(const uint8_t* bytes, size_t len) noexcept {
    if (len < 4) return false;
    return (bytes[0] == 'I' && bytes[1] == 'I' && (bytes[2] == 42 || bytes[2] == 43) && bytes[3] == 0) ||
        (bytes[0] == 'M' && bytes[1] == 'M' && bytes[2] == 0 && (bytes[3] == 42 || bytes[3] == 43));
}

bool isCr2Header(const uint8_t* bytes, size_t len) noexcept {
    return len >= 11 &&
        bytes[0] == 'I' && bytes[1] == 'I' && bytes[2] == 42 && bytes[3] == 0 &&
        bytes[8] == 'C' && bytes[9] == 'R' && bytes[10] == 2;
}

bool isCrwHeader(const uint8_t* bytes, size_t len) noexcept {
    if (len < 14) return false;
    const bool little = bytes[0] == 'I' && bytes[1] == 'I' &&
        bytes[2] == 0x1a && bytes[3] == 0 && bytes[4] == 0 && bytes[5] == 0;
    const bool big = bytes[0] == 'M' && bytes[1] == 'M' &&
        bytes[2] == 0 && bytes[3] == 0 && bytes[4] == 0 && bytes[5] == 0;
    if (!little && !big) return false;
    return std::memcmp(bytes + 6, "HEAPCCDR", 8) == 0 ||
        (len >= 16 && std::memcmp(bytes + 8, "HEAPCCDR", 8) == 0);
}

bool isSpecialRawHeader(const uint8_t* bytes, size_t len) noexcept {
    if (len < 4) return false;
    return std::memcmp(bytes, "IIRO", 4) == 0 ||
        std::memcmp(bytes, "IIRS", 4) == 0 ||
        std::memcmp(bytes, "IIU\0", 4) == 0 ||
        std::memcmp(bytes, "\0MRM", 4) == 0;
}

bool isCr3Brand(const uint8_t* brand) noexcept {
    return brand[0] == 'c' && brand[1] == 'r' && brand[2] == 'x' &&
        (brand[3] == ' ' || brand[3] == '\0');
}

bool isHeifBrand(const uint8_t* brand) noexcept {
    return std::memcmp(brand, "heic", 4) == 0 ||
        std::memcmp(brand, "heix", 4) == 0 ||
        std::memcmp(brand, "hevc", 4) == 0 ||
        std::memcmp(brand, "hevx", 4) == 0 ||
        std::memcmp(brand, "mif1", 4) == 0 ||
        std::memcmp(brand, "msf1", 4) == 0 ||
        std::memcmp(brand, "heif", 4) == 0;
}

bool inspectFtypBox(const uint8_t* bytes, size_t len, FileDetection& out) noexcept {
    if (len < 12 || std::memcmp(bytes + 4, "ftyp", 4) != 0) return false;
    if (isCr3Brand(bytes + 8)) {
        out = {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_CR3};
        return true;
    }
    const uint32_t boxSize = (uint32_t(bytes[0]) << 24) | (uint32_t(bytes[1]) << 16) |
        (uint32_t(bytes[2]) << 8) | uint32_t(bytes[3]);
    size_t scanLimit = len;
    if (boxSize >= 12 && boxSize < scanLimit) {
        scanLimit = boxSize;
    }
    if (isHeifBrand(bytes + 8)) {
        out = {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_HEIF};
        return true;
    }
    for (size_t offset = 16; offset + 4 <= scanLimit; offset += 4) {
        if (isCr3Brand(bytes + offset)) {
            out = {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_CR3};
            return true;
        }
        if (isHeifBrand(bytes + offset)) {
            out = {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_HEIF};
            return true;
        }
    }
    return false;
}

bool sniffNonTiffMagic(const uint8_t* bytes, size_t len, FileDetection& out) noexcept {
    if (len == 0) return false;
    if (len >= 4 && std::memcmp(bytes, "FOVb", 4) == 0) {
        out = {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_X3F};
        return true;
    }
    if (len >= 15 && std::memcmp(bytes, "FUJIFILMCCD-RAW", 15) == 0) {
        out = {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_RAF};
        return true;
    }
    if (isCrwHeader(bytes, len)) {
        out = {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_CRW};
        return true;
    }
    if (inspectFtypBox(bytes, len, out)) {
        return true;
    }
    if (isSpecialRawHeader(bytes, len)) {
        out = {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_SPECIAL_RAW};
        return true;
    }
    if (len >= 3 && bytes[0] == 0xff && bytes[1] == 0xd8 && bytes[2] == 0xff) {
        out = {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_JPEG};
        return true;
    }
    if (len >= 8 && std::memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) == 0) {
        out = {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_PNG};
        return true;
    }
    return false;
}

enum class DngTagProbe {
    Found,
    Absent,
    Truncated,
};

DngTagProbe probeDngVersionTag(tiff::Reader& reader, size_t availableSize) noexcept {
    uint64_t ifd0Offset = 0;
    if (!reader.header(ifd0Offset, /*allowBigTiff=*/true)) {
        return availableSize < 16 ? DngTagProbe::Truncated : DngTagProbe::Absent;
    }
    const uint64_t minOffset = reader.bigTiff() ? 16u : 8u;
    const size_t countBytes = reader.bigTiff() ? 8u : 2u;
    if (ifd0Offset < minOffset) {
        return DngTagProbe::Absent;
    }
    if (ifd0Offset >= availableSize || availableSize - ifd0Offset < countBytes) {
        return DngTagProbe::Truncated;
    }
    tiff::Directory ifd0{};
    if (!reader.directory(ifd0Offset, ifd0)) {
        // Check whether IFD0 simply extends past a truncated in-memory prefix.
        const size_t entryBytes = reader.bigTiff() ? 20u : 12u;
        const size_t nextBytes = reader.bigTiff() ? 8u : 4u;
        uint64_t count = 0;
        if (reader.integer(ifd0Offset, countBytes, count) && count > 0 && count <= 4096) {
            const uint64_t needed = countBytes + count * entryBytes + nextBytes;
            if (needed > availableSize - ifd0Offset) {
                return DngTagProbe::Truncated;
            }
        }
        return DngTagProbe::Absent;
    }
    bool found = false;
    reader.entries(ifd0, [&](const tiff::Entry& entry) {
        if (entry.tag == kTagDngVersion && entry.type == 1u && entry.count64 == 4u) {
            found = true;
            return false;
        }
        return true;
    });
    return found ? DngTagProbe::Found : DngTagProbe::Absent;
}

FileDetection classifyByHintFallback(std::string_view ext, std::string_view lowerMime) noexcept {
    const bool raw = isCanonicalRawExtension(ext) || isRawMime(lowerMime);
    const bool raster = isCanonicalRasterExtension(ext) || isRasterMime(lowerMime);
    if (raw && raster) {
        return {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
    }
    if (raw) {
        return {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
    }
    if (raster) {
        return {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
    }
    return {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
}

FileDetection classifyTiff(
    const uint8_t* prefix,
    size_t prefixLen,
    DngTagProbe dngProbe,
    bool isFullFile,
    std::string_view ext,
    std::string_view lowerMime
) noexcept {
    if (dngProbe == DngTagProbe::Found) {
        return {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_DNG};
    }
    if (isCr2Header(prefix, prefixLen)) {
        return {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_RAW_TIFF};
    }
    if (isCanonicalRawExtension(ext) || isRawMime(lowerMime)) {
        return {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_RAW_TIFF};
    }
    if (!isFullFile && dngProbe == DngTagProbe::Truncated) {
        // IFD0 lies beyond the provided prefix buffer; caller must inspect the full file to rule out DNG.
        return {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_TIFF};
    }
    if (isTiffExtension(ext) || isTiffMime(lowerMime)) {
        return {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_TIFF};
    }
    return {SONY2FUJI_STATUS_OK, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_TIFF};
}

} // namespace

bool hasDngVersionTag(const std::string& path) noexcept {
    if (path.empty()) return false;
    try {
        std::error_code ec;
        const auto fsPath = std::filesystem::u8path(path);
        if (!std::filesystem::is_regular_file(fsPath, ec) || ec) return false;
        const auto fileSize = std::filesystem::file_size(fsPath, ec);
        if (ec || fileSize < 8) return false;
        std::ifstream input(fsPath, std::ios::binary);
        if (!input) return false;
        const size_t boundedSize = static_cast<size_t>(std::min<uintmax_t>(
            fileSize, static_cast<uintmax_t>(std::numeric_limits<size_t>::max())));
        tiff::Reader reader(input, boundedSize);
        return probeDngVersionTag(reader, boundedSize) == DngTagProbe::Found;
    } catch (...) {
        return false;
    }
}

FileDetection detectStreamKind(
    std::istream& input,
    size_t totalSize,
    const char* hintName,
    const char* hintMime
) noexcept {
    try {
        input.clear();
        input.seekg(0, std::ios::beg);
        if (!input) {
            return {SONY2FUJI_STATUS_IO_ERROR, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
        }

        std::array<uint8_t, kSniffPrefixBytes> prefix{};
        const size_t toRead = std::min(prefix.size(), totalSize);
        size_t prefixLen = 0;
        if (toRead > 0) {
            input.read(reinterpret_cast<char*>(prefix.data()), static_cast<std::streamsize>(toRead));
            if (input.bad()) {
                return {SONY2FUJI_STATUS_IO_ERROR, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
            }
            prefixLen = static_cast<size_t>(input.gcount());
        }

        const std::string ext = (hintName && *hintName) ? lowerExtensionFromName(hintName) : std::string();
        const std::string lowerMime = (hintMime && *hintMime) ? toLowerAscii(hintMime) : std::string();

        if (prefixLen > 0 && isTiffHeader(prefix.data(), prefixLen)) {
            input.clear();
            tiff::Reader reader(input, totalSize);
            const DngTagProbe dngProbe = probeDngVersionTag(reader, totalSize);
            return classifyTiff(prefix.data(), prefixLen, dngProbe, /*isFullFile=*/true, ext, lowerMime);
        }

        FileDetection detected{};
        if (prefixLen > 0 && sniffNonTiffMagic(prefix.data(), prefixLen, detected)) {
            return detected;
        }
        return classifyByHintFallback(ext, lowerMime);
    } catch (...) {
        return {SONY2FUJI_STATUS_IO_ERROR, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
    }
}

FileDetection detectFileKind(
    const char* path,
    const char* hintName,
    const char* hintMime
) noexcept {
    if (!path || !*path) {
        return {SONY2FUJI_STATUS_INVALID_ARGUMENT, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
    }
    try {
        std::error_code ec;
        const auto fsPath = std::filesystem::u8path(path);
        if (!std::filesystem::is_regular_file(fsPath, ec) || ec) {
            return {SONY2FUJI_STATUS_IO_ERROR, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
        }
        const auto fileSize = std::filesystem::file_size(fsPath, ec);
        if (ec) {
            return {SONY2FUJI_STATUS_IO_ERROR, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
        }
        std::ifstream input(fsPath, std::ios::binary);
        if (!input) {
            return {SONY2FUJI_STATUS_IO_ERROR, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
        }
        const size_t boundedSize = static_cast<size_t>(std::min<uintmax_t>(
            fileSize, static_cast<uintmax_t>(std::numeric_limits<size_t>::max())));
        const char* effectiveName = (hintName && *hintName) ? hintName : path;
        return detectStreamKind(input, boundedSize, effectiveName, hintMime);
    } catch (...) {
        return {SONY2FUJI_STATUS_IO_ERROR, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
    }
}

FileDetection detectBytesKind(
    const void* data,
    size_t sizeBytes,
    const char* hintName,
    const char* hintMime
) noexcept {
    if (!data && sizeBytes > 0) {
        return {SONY2FUJI_STATUS_INVALID_ARGUMENT, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
    }
    try {
        const auto* bytes = static_cast<const uint8_t*>(data);
        const std::string ext = (hintName && *hintName) ? lowerExtensionFromName(hintName) : std::string();
        const std::string lowerMime = (hintMime && *hintMime) ? toLowerAscii(hintMime) : std::string();

        if (sizeBytes > 0 && isTiffHeader(bytes, sizeBytes)) {
            tiff::Reader reader(bytes, sizeBytes);
            const DngTagProbe dngProbe = probeDngVersionTag(reader, sizeBytes);
            return classifyTiff(bytes, sizeBytes, dngProbe, /*isFullFile=*/false, ext, lowerMime);
        }

        FileDetection detected{};
        if (sizeBytes > 0 && sniffNonTiffMagic(bytes, sizeBytes, detected)) {
            return detected;
        }
        return classifyByHintFallback(ext, lowerMime);
    } catch (...) {
        return {SONY2FUJI_STATUS_PROCESSING_ERROR, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN};
    }
}

} // namespace sony2fuji

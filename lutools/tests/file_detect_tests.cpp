#include "sony2fuji/ffi/sony2fuji_c.h"
#include "codecs/raster/file_detect.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

int gFailures = 0;

void check(bool condition, const char* label) {
    if (!condition) {
        std::cerr << "FAIL: " << label << "\n";
        ++gFailures;
    }
}

void writeBytes(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    check(static_cast<bool>(out), "open test file for writing");
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    check(static_cast<bool>(out), "write test file bytes");
}

void putU16(std::vector<uint8_t>& dst, size_t off, uint16_t val, bool le) {
    if (le) {
        dst[off] = static_cast<uint8_t>(val & 0xffu);
        dst[off + 1] = static_cast<uint8_t>((val >> 8) & 0xffu);
    } else {
        dst[off] = static_cast<uint8_t>((val >> 8) & 0xffu);
        dst[off + 1] = static_cast<uint8_t>(val & 0xffu);
    }
}

void putU32(std::vector<uint8_t>& dst, size_t off, uint32_t val, bool le) {
    for (size_t i = 0; i < 4; ++i) {
        dst[off + i] = static_cast<uint8_t>((val >> (8 * (le ? i : 3 - i))) & 0xffu);
    }
}

void putU64(std::vector<uint8_t>& dst, size_t off, uint64_t val, bool le) {
    for (size_t i = 0; i < 8; ++i) {
        dst[off + i] = static_cast<uint8_t>((val >> (8 * (le ? i : 7 - i))) & 0xffu);
    }
}

std::vector<uint8_t> makeSparseTiff(size_t ifdOffset, bool bigTiff, bool littleEndian, bool includeDngTag) {
    const size_t dirSize = bigTiff ? (8u + 20u + 8u) : (2u + 12u + 4u);
    std::vector<uint8_t> bytes(ifdOffset + dirSize, 0);
    bytes[0] = bytes[1] = static_cast<uint8_t>(littleEndian ? 'I' : 'M');
    const uint16_t tag = includeDngTag ? 0xC612u : 0x0100u;
    if (bigTiff) {
        putU16(bytes, 2, 43, littleEndian);
        putU16(bytes, 4, 8, littleEndian);
        putU16(bytes, 6, 0, littleEndian);
        putU64(bytes, 8, ifdOffset, littleEndian);
        putU64(bytes, ifdOffset, 1, littleEndian);
        putU16(bytes, ifdOffset + 8, tag, littleEndian);
        putU16(bytes, ifdOffset + 10, 1, littleEndian);
        putU64(bytes, ifdOffset + 12, 4, littleEndian);
        bytes[ifdOffset + 20] = 1;
        bytes[ifdOffset + 21] = 4;
    } else {
        putU16(bytes, 2, 42, littleEndian);
        putU32(bytes, 4, static_cast<uint32_t>(ifdOffset), littleEndian);
        putU16(bytes, ifdOffset, 1, littleEndian);
        putU16(bytes, ifdOffset + 2, tag, littleEndian);
        putU16(bytes, ifdOffset + 4, 1, littleEndian);
        putU32(bytes, ifdOffset + 6, 4, littleEndian);
        bytes[ifdOffset + 10] = 1;
        bytes[ifdOffset + 11] = 4;
    }
    return bytes;
}

void expectFile(
    const fs::path& path,
    const char* hintName,
    const char* hintMime,
    sony2fuji_file_kind expectedKind,
    sony2fuji_file_container expectedContainer,
    const char* label
) {
    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_RAW;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_DNG;
    const auto status = sony2fuji_detect_file_kind(
        path.u8string().c_str(), hintName, hintMime, &kind, &container);
    if (status != SONY2FUJI_STATUS_OK || kind != expectedKind || container != expectedContainer) {
        std::cerr << "FAIL: " << label
                  << " status=" << status
                  << " kind=" << kind << " (expected " << expectedKind << ")"
                  << " container=" << container << " (expected " << expectedContainer << ")\n";
        ++gFailures;
    }
}

void expectBytes(
    const std::vector<uint8_t>& bytes,
    const char* hintName,
    const char* hintMime,
    sony2fuji_file_kind expectedKind,
    sony2fuji_file_container expectedContainer,
    const char* label
) {
    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_RAW;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_DNG;
    const auto status = sony2fuji_detect_bytes_kind(
        bytes.data(), bytes.size(), hintName, hintMime, &kind, &container);
    if (status != SONY2FUJI_STATUS_OK || kind != expectedKind || container != expectedContainer) {
        std::cerr << "FAIL: " << label
                  << " status=" << status
                  << " kind=" << kind << " (expected " << expectedKind << ")"
                  << " container=" << container << " (expected " << expectedContainer << ")\n";
        ++gFailures;
    }
}

} // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "rawlab_file_detect_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    check(!ec, "create temp test directory");

    // 1. Invalid argument and missing/directory I/O errors.
    {
        sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_RAW;
        sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_DNG;
        check(sony2fuji_detect_file_kind(nullptr, nullptr, nullptr, &kind, &container) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
              kind == SONY2FUJI_FILE_KIND_UNKNOWN && container == SONY2FUJI_FILE_CONTAINER_UNKNOWN,
              "null path returns INVALID_ARGUMENT and clears outputs");
        check(sony2fuji_detect_file_kind("", nullptr, nullptr, &kind, &container) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
              "empty path returns INVALID_ARGUMENT");
        check(sony2fuji_detect_file_kind((root / "missing.dng").u8string().c_str(), nullptr, nullptr, nullptr, nullptr) ==
              SONY2FUJI_STATUS_INVALID_ARGUMENT,
              "null out_kind returns INVALID_ARGUMENT");
        check(sony2fuji_detect_file_kind((root / "missing.dng").u8string().c_str(), nullptr, nullptr, &kind, &container) ==
              SONY2FUJI_STATUS_IO_ERROR &&
              kind == SONY2FUJI_FILE_KIND_UNKNOWN && container == SONY2FUJI_FILE_CONTAINER_UNKNOWN,
              "missing file returns IO_ERROR");
        check(sony2fuji_detect_file_kind(root.u8string().c_str(), nullptr, nullptr, &kind, &container) ==
              SONY2FUJI_STATUS_IO_ERROR,
              "directory path returns IO_ERROR");
        check(sony2fuji_detect_bytes_kind(nullptr, 4, nullptr, nullptr, &kind, &container) ==
              SONY2FUJI_STATUS_INVALID_ARGUMENT,
              "null data with non-zero size returns INVALID_ARGUMENT");
    }

    // 2. Extensionless DNG & DNG disguised as .tif (classic + BigTIFF, LE + BE, IFD0 near EOF > 64 KiB).
    for (bool bigTiff : {false, true}) {
        for (bool littleEndian : {true, false}) {
            const std::string tag = std::string(bigTiff ? "big" : "classic") + "_" + (littleEndian ? "le" : "be");
            const auto dngBytes = makeSparseTiff(140000u, bigTiff, littleEndian, /*includeDngTag=*/true);
            const fs::path noExtDng = root / ("10009876_" + tag);
            writeBytes(noExtDng, dngBytes);
            expectFile(noExtDng, nullptr, nullptr, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_DNG,
                       "extensionless DNG with EOF IFD0");
            expectFile(noExtDng, "disguised.tif", "image/tiff", SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_DNG,
                       "DNG disguised as .tif with EOF IFD0");
            check(sony2fuji::hasDngVersionTag(noExtDng.u8string()), "hasDngVersionTag true for EOF IFD0 DNG");

            // Streaming 64-byte prefix must NOT misclassify EOF-IFD0 DNG disguised as .tif as RASTER.
            std::vector<uint8_t> prefix(dngBytes.begin(), dngBytes.begin() + 64);
            expectBytes(prefix, "disguised.tif", "image/tiff", SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_TIFF,
                        "truncated 64-byte TIFF prefix defers raster decision");

            // Plain raster TIFF with IFD0 near EOF.
            const auto tiffBytes = makeSparseTiff(140000u, bigTiff, littleEndian, /*includeDngTag=*/false);
            const fs::path rasterTiff = root / ("scan_" + tag + ".tif");
            writeBytes(rasterTiff, tiffBytes);
            expectFile(rasterTiff, nullptr, nullptr, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_TIFF,
                       "raster TIFF with EOF IFD0");
            expectFile(rasterTiff, "10009876", "image/x-tiff", SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_TIFF,
                       "extensionless raster TIFF with image/x-tiff MIME");
            expectFile(rasterTiff, "10009876", "application/octet-stream", SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_TIFF,
                       "ambiguous extensionless TIFF without DNGVersion or TIFF hint stays UNKNOWN");
            expectFile(rasterTiff, "DSC00001.ARW", "image/tiff", SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_RAW_TIFF,
                       "TIFF-container ARW with image/tiff MIME classifies as RAW");
            expectFile(rasterTiff, "not-a-dng.dng", nullptr, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_RAW_TIFF,
                       "TIFF bytes with .dng extension classify as RAW");
            check(!sony2fuji::hasDngVersionTag(rasterTiff.u8string()), "hasDngVersionTag false for plain TIFF");
        }
    }

    // 3. JPEG named .DNG and extensionless JPEG.
    {
        const std::vector<uint8_t> jpegBytes = {0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 0x01};
        const fs::path misnamedJpeg = root / "IMGP0236.DNG";
        writeBytes(misnamedJpeg, jpegBytes);
        expectFile(misnamedJpeg, nullptr, nullptr, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_JPEG,
                   "JPEG named .DNG classifies as RASTER/JPEG");
        expectFile(misnamedJpeg, "IMGP0236.DNG", "image/x-adobe-dng", SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_JPEG,
                   "JPEG bytes override .DNG extension and RAW MIME");
        const fs::path noExtJpeg = root / "jpeg_no_ext";
        writeBytes(noExtJpeg, jpegBytes);
        expectFile(noExtJpeg, nullptr, nullptr, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_JPEG,
                   "extensionless JPEG classifies as RASTER/JPEG");
    }

    // 4. PNG, HEIF/HIF (heic, heix, hevc, hevx, mif1, msf1, compatible brands).
    {
        const std::vector<uint8_t> pngBytes = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 13};
        const fs::path pngAsArw = root / "png_as_arw.ARW";
        writeBytes(pngAsArw, pngBytes);
        expectFile(pngAsArw, nullptr, nullptr, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_PNG,
                   "PNG named .ARW classifies as RASTER/PNG");

        for (const char* brand : {"heic", "heix", "hevc", "hevx", "mif1", "msf1"}) {
            std::vector<uint8_t> heifBytes(24, 0);
            heifBytes[3] = 24;
            std::memcpy(heifBytes.data() + 4, "ftyp", 4);
            std::memcpy(heifBytes.data() + 8, brand, 4);
            const fs::path noExtHeif = root / (std::string("heif_") + brand);
            writeBytes(noExtHeif, heifBytes);
            expectFile(noExtHeif, nullptr, nullptr, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_HEIF,
                       "extensionless HEIF brand");
        }
        // Compatible brand at offset 16 (major brand iso8, compatible brand heic).
        std::vector<uint8_t> compatHeif(24, 0);
        compatHeif[3] = 24;
        std::memcpy(compatHeif.data() + 4, "ftyp", 4);
        std::memcpy(compatHeif.data() + 8, "iso8", 4);
        std::memcpy(compatHeif.data() + 16, "heic", 4);
        expectBytes(compatHeif, "10009999", "application/octet-stream",
                    SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_HEIF,
                    "HEIF compatible brand at offset 16");
    }

    // 5. Camera RAW non-TIFF formats: X3F, RAF, CR3, CRW, CR2, ORF (IIRO/IIRS), RW2 (IIU\0), MRW (\0MRM).
    {
        const fs::path noExtX3f = root / "sigma_no_ext";
        writeBytes(noExtX3f, {'F', 'O', 'V', 'b', 0, 0, 4, 0});
        expectFile(noExtX3f, nullptr, nullptr, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_X3F,
                   "extensionless X3F");
        expectFile(noExtX3f, "disguised.jpg", "image/jpeg", SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_X3F,
                   "X3F disguised as .jpg");

        const fs::path noExtRaf = root / "fuji_no_ext";
        const char* rafHeader = "FUJIFILMCCD-RAW 0201";
        writeBytes(noExtRaf, std::vector<uint8_t>(rafHeader, rafHeader + std::strlen(rafHeader)));
        expectFile(noExtRaf, nullptr, nullptr, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_RAF,
                   "extensionless RAF");

        std::vector<uint8_t> cr3Bytes(24, 0);
        cr3Bytes[3] = 24;
        std::memcpy(cr3Bytes.data() + 4, "ftyp", 4);
        std::memcpy(cr3Bytes.data() + 8, "crx ", 4);
        const fs::path noExtCr3 = root / "canon_cr3";
        writeBytes(noExtCr3, cr3Bytes);
        expectFile(noExtCr3, nullptr, nullptr, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_CR3,
                   "extensionless CR3");

        std::vector<uint8_t> crwBytes = {'I', 'I', 0x1a, 0, 0, 0, 'H', 'E', 'A', 'P', 'C', 'C', 'D', 'R', 0, 0};
        expectBytes(crwBytes, "no_ext", nullptr, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_CRW,
                    "extensionless CRW");

        std::vector<uint8_t> cr2Bytes = {'I', 'I', 42, 0, 16, 0, 0, 0, 'C', 'R', 2, 0, 0, 0, 0, 0};
        const fs::path noExtCr2 = root / "canon_cr2";
        writeBytes(noExtCr2, cr2Bytes);
        expectFile(noExtCr2, nullptr, nullptr, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_RAW_TIFF,
                   "extensionless CR2");

        for (const std::vector<uint8_t>& magic : {
                 std::vector<uint8_t>{'I', 'I', 'R', 'O', 8, 0, 0, 0},
                 std::vector<uint8_t>{'I', 'I', 'R', 'S', 8, 0, 0, 0},
                 std::vector<uint8_t>{'I', 'I', 'U', 0, 8, 0, 0, 0},
                 std::vector<uint8_t>{0, 'M', 'R', 'M', 0, 0, 0, 0},
             }) {
            expectBytes(magic, "no_ext", "image/jpeg", SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_SPECIAL_RAW,
                        "special RAW header overrides JPEG MIME");
        }
    }

    // 6. Unknown / corrupt files and hint fallback behavior.
    {
        const fs::path plainText = root / "notes.txt";
        writeBytes(plainText, {'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd'});
        expectFile(plainText, nullptr, nullptr, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN,
                   "plain text file is UNKNOWN");

        const fs::path corruptJpg = root / "corrupt.jpg";
        writeBytes(corruptJpg, {'n', 'o', 't', ' ', 'a', ' ', 'j', 'p', 'e', 'g'});
        expectFile(corruptJpg, nullptr, nullptr, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_UNKNOWN,
                   "corrupt .jpg falls back to RASTER with UNKNOWN container");

        // Broken 2-byte SOI without 0xFF marker named .NEF must stay RAW (not misread as JPEG).
        const fs::path brokenNef = root / "broken.NEF";
        writeBytes(brokenNef, {0xff, 0xd8, 'h', 't', 't', 'p', ':', '/'});
        expectFile(brokenNef, nullptr, nullptr, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_UNKNOWN,
                   "non-JPEG bytes in .NEF stay RAW");

        // Conflicting extension + MIME with non-image bytes returns UNKNOWN.
        expectFile(plainText, "photo.dng", "image/jpeg", SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN,
                   "conflicting RAW extension + JPEG MIME on non-image bytes returns UNKNOWN");

        // 0-byte empty files (extensionless and extension-hinted) + empty byte buffer.
        const fs::path emptyNoExt = root / "empty_file";
        writeBytes(emptyNoExt, {});
        expectFile(emptyNoExt, nullptr, nullptr, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN,
                   "0-byte extensionless file returns UNKNOWN");
        const fs::path emptyJpg = root / "empty.jpg";
        writeBytes(emptyJpg, {});
        expectFile(emptyJpg, nullptr, nullptr, SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_UNKNOWN,
                   "0-byte .jpg falls back to RASTER/UNKNOWN");
        expectBytes({}, nullptr, nullptr, SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_UNKNOWN,
                    "0-byte buffer without hints returns UNKNOWN");

        // Non-ASCII UTF-8 path (validates std::filesystem::u8path on Windows MSVC & POSIX).
        const fs::path utf8Dir = root / fs::u8path("\xe6\xa0\xb7\xe7\x89\x87_caf\xc3\xa9");
        fs::create_directories(utf8Dir, ec);
        check(!ec, "create non-ASCII UTF-8 directory");
        const fs::path utf8Dng = utf8Dir / fs::u8path("\xe7\x85\xa7\xe7\x89\x87_10009876");
        writeBytes(utf8Dng, makeSparseTiff(8192u, /*bigTiff=*/false, /*littleEndian=*/true, /*includeDngTag=*/true));
        expectFile(utf8Dng, nullptr, nullptr, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_DNG,
                   "non-ASCII UTF-8 path extensionless DNG detects as RAW/DNG");

        // out_container == nullptr allowed for both C API entry points.
        {
            sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
            check(sony2fuji_detect_file_kind(utf8Dng.u8string().c_str(), nullptr, nullptr, &kind, nullptr) ==
                      SONY2FUJI_STATUS_OK && kind == SONY2FUJI_FILE_KIND_RAW,
                  "detect_file_kind succeeds with out_container == nullptr");
            kind = SONY2FUJI_FILE_KIND_UNKNOWN;
            const std::vector<uint8_t> jpg = {0xff, 0xd8, 0xff, 0xe0, 0, 16};
            check(sony2fuji_detect_bytes_kind(jpg.data(), jpg.size(), nullptr, nullptr, &kind, nullptr) ==
                      SONY2FUJI_STATUS_OK && kind == SONY2FUJI_FILE_KIND_RASTER,
                  "detect_bytes_kind succeeds with out_container == nullptr");
        }

        // Truncated-prefix IFD0 count boundary: availableSize - countBytes < ifd0Offset < availableSize.
        {
            std::vector<uint8_t> classicBoundary(64, 0);
            classicBoundary[0] = 'I'; classicBoundary[1] = 'I';
            putU16(classicBoundary, 2, 42, true);
            putU32(classicBoundary, 4, 63, true); // 1 byte left < 2-byte count
            expectBytes(classicBoundary, "disguised.tif", "image/tiff",
                        SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_TIFF,
                        "classic TIFF prefix with ifd0Offset at availableSize-1 defers as Truncated");

            std::vector<uint8_t> bigBoundary(64, 0);
            bigBoundary[0] = 'I'; bigBoundary[1] = 'I';
            putU16(bigBoundary, 2, 43, true);
            putU16(bigBoundary, 4, 8, true);
            putU16(bigBoundary, 6, 0, true);
            putU64(bigBoundary, 8, 60, true); // 4 bytes left < 8-byte BigTIFF count
            expectBytes(bigBoundary, "disguised.tif", "image/tiff",
                        SONY2FUJI_FILE_KIND_UNKNOWN, SONY2FUJI_FILE_CONTAINER_TIFF,
                        "BigTIFF prefix with ifd0Offset at availableSize-4 defers as Truncated");

            // Malformed ifd0Offset overlapping TIFF header (< minOffset) is Absent, not Truncated.
            std::vector<uint8_t> badOffset(64, 0);
            badOffset[0] = 'I'; badOffset[1] = 'I';
            putU16(badOffset, 2, 42, true);
            putU32(badOffset, 4, 4, true);
            expectBytes(badOffset, "scan.tif", "image/tiff",
                        SONY2FUJI_FILE_KIND_RASTER, SONY2FUJI_FILE_CONTAINER_TIFF,
                        "malformed ifd0Offset < minOffset resolves via TIFF hint instead of deferring");
        }

        // detectStreamKind directly (mirrors Android fd-backed stream detection).
        {
            const auto dngBytes = makeSparseTiff(100000u, /*bigTiff=*/false, /*littleEndian=*/true, /*includeDngTag=*/true);
            std::string buf(reinterpret_cast<const char*>(dngBytes.data()), dngBytes.size());
            std::istringstream stream(buf, std::ios::binary);
            const auto res = sony2fuji::detectStreamKind(stream, dngBytes.size(), "disguised.tif", "image/tiff");
            check(res.status == SONY2FUJI_STATUS_OK &&
                      res.kind == SONY2FUJI_FILE_KIND_RAW &&
                      res.container == SONY2FUJI_FILE_CONTAINER_DNG,
                  "detectStreamKind classifies EOF-IFD0 DNG as RAW/DNG");
        }

#if !defined(_WIN32)
        // Unreadable file returns IO_ERROR (skip only when running as root).
        if (::geteuid() != 0) {
            const fs::path unreadable = root / "unreadable.dng";
            writeBytes(unreadable, {0xff, 0xd8, 0xff, 0xe0});
            if (::chmod(unreadable.c_str(), 0000) == 0) {
                sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_RAW;
                sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_DNG;
                check(sony2fuji_detect_file_kind(unreadable.u8string().c_str(), nullptr, nullptr, &kind, &container) ==
                          SONY2FUJI_STATUS_IO_ERROR &&
                          kind == SONY2FUJI_FILE_KIND_UNKNOWN &&
                          container == SONY2FUJI_FILE_CONTAINER_UNKNOWN,
                      "unreadable file returns IO_ERROR and clears outputs");
                ::chmod(unreadable.c_str(), 0600);
            }
        }
#endif
    }

    // 7. Real repository DNG fixture (extensionless copy) if available.
#ifdef TEST_FIXTURE_DIR
    {
        const fs::path realDng = fs::path(TEST_FIXTURE_DIR) / "linear-uncompressed.dng";
        if (fs::is_regular_file(realDng, ec) && !ec) {
            const fs::path noExtCopy = root / "real_fixture_no_ext";
            fs::copy_file(realDng, noExtCopy, fs::copy_options::overwrite_existing, ec);
            check(!ec, "copy real DNG fixture without extension");
            expectFile(noExtCopy, nullptr, nullptr, SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_DNG,
                       "real DNG fixture copied without extension detects as RAW/DNG");
            expectFile(noExtCopy, "real_fixture.tif", "image/tiff", SONY2FUJI_FILE_KIND_RAW, SONY2FUJI_FILE_CONTAINER_DNG,
                       "real DNG fixture with .tif hint detects as RAW/DNG");
        }
    }
#endif

    fs::remove_all(root, ec);
    if (gFailures != 0) {
        std::cerr << gFailures << " file_detect_tests check(s) failed\n";
        return 1;
    }
    std::cout << "file_detect_tests passed\n";
    return 0;
}

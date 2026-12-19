#include "test_harness.h"

#include "domain/store/batch_journal.h"
#include "domain/recipe/edit_recipe_params.h"
#include "codecs/raster/icc_profiles.h"
#include "domain/recipe/params_binary_tlv.h"
#include "pipeline/sdr/pipeline.h"
#include "domain/recipe/render_params.h"
#include "codecs/raster/tiff_encoder.h"
#include "codecs/raster/tiff_ifd.h"
#include "codecs/raster/tiff_metadata.h"
#include "base/gpu_memory_budget.h"
#include "ffi/session_internal.h"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/raw_processor.h"

#include <nlohmann/json.hpp>
#include <tiffio.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifndef TEST_EXAMPLES_DIR
#define TEST_EXAMPLES_DIR ""
#endif

namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using rawlab::test::require;
using namespace sony2fuji;

struct TempDir {
    fs::path path;
    TempDir() {
        const fs::path base = fs::temp_directory_path();
        for (int i = 0; i < 64; ++i) {
            const fs::path cand = base / ("rawlab_tiff_encoder_test_" + std::to_string(i));
            std::error_code ec;
            if (fs::create_directory(cand, ec)) {
                path = cand;
                return;
            }
        }
        require(false, "failed to create temp dir", __FILE__, __LINE__);
    }
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
};

void writeBe16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void writeBe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void writeLe16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>(v >> 8));
}

void writeLe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void writeFileBytes(const fs::path& p, const std::vector<uint8_t>& bytes) {
    std::ofstream out(p, std::ios::binary);
    require(out.good(), "failed to open file for write", __FILE__, __LINE__);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(out.good(), "failed to write file bytes", __FILE__, __LINE__);
}

std::vector<uint8_t> readFileBytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    require(in.good(), "failed to open file for read", __FILE__, __LINE__);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
}

// Builds a minimal valid little-endian TIFF EXIF blob with IFD0 (Make, Model, Orientation=6, ExifIFD, GPSIFD)
// plus CameraOwnerName (0xA430), BodySerialNumber (0xA431), and LensSerialNumber (0xA435).
std::vector<uint8_t> buildSyntheticExifTiffBlob() {
    std::vector<uint8_t> buf(768, 0);
    auto put16 = [&](size_t off, uint16_t v) {
        buf[off] = static_cast<uint8_t>(v & 0xFFu);
        buf[off + 1] = static_cast<uint8_t>(v >> 8);
    };
    auto put32 = [&](size_t off, uint32_t v) {
        buf[off] = static_cast<uint8_t>(v & 0xFFu);
        buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        buf[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        buf[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    };
    auto putEntry = [&](size_t off, uint16_t tag, uint16_t type, uint32_t count, uint32_t val) {
        put16(off, tag);
        put16(off + 2, type);
        put32(off + 4, count);
        put32(off + 8, val);
    };

    buf[0] = 'I'; buf[1] = 'I'; put16(2, 42); put32(4, 8);
    const std::string make = "Sony";
    const std::string model = "ILCE-7RV";
    const std::string dt = "2026:01:02 03:04:05";
    std::memcpy(&buf[96], make.data(), make.size() + 1);
    std::memcpy(&buf[106], model.data(), model.size() + 1);
    std::memcpy(&buf[118], dt.data(), dt.size() + 1);

    // IFD0: 6 entries at offset 8 (ends at 86)
    put16(8, 6);
    putEntry(10 + 0 * 12, 0x010F, 2, 5, 96);    // Make
    putEntry(10 + 1 * 12, 0x0110, 2, 9, 106);   // Model
    putEntry(10 + 2 * 12, 0x0112, 3, 1, 6);     // Orientation = 6 (must be forced to 1)
    putEntry(10 + 3 * 12, 0x0132, 2, 20, 118);  // DateTime
    putEntry(10 + 4 * 12, 0x8769, 4, 1, 144);   // ExifIFD
    putEntry(10 + 5 * 12, 0x8825, 4, 1, 420);   // GPSIFD
    put32(10 + 6 * 12, 0);

    // ExifIFD at 144: 8 entries (ends at 144 + 2 + 8*12 + 4 = 246)
    put16(144, 8);
    put32(256, 1); put32(260, 100); // ExposureTime 1/100
    put32(264, 28); put32(268, 10); // FNumber 2.8
    put32(272, 50); put32(276, 1);  // FocalLength 50mm
    const std::string lens = "FE 50mm F1.4 GM";
    const std::string owner = "Fixture Owner";
    const std::string bodySn = "BODY-SN-123";
    const std::string lensSn = "LENS-SN-456";
    std::memcpy(&buf[280], lens.data(), lens.size() + 1);
    std::memcpy(&buf[304], owner.data(), owner.size() + 1);
    std::memcpy(&buf[320], bodySn.data(), bodySn.size() + 1);
    std::memcpy(&buf[336], lensSn.data(), lensSn.size() + 1);
    putEntry(146 + 0 * 12, 0x829A, 5, 1, 256);
    putEntry(146 + 1 * 12, 0x829D, 5, 1, 264);
    putEntry(146 + 2 * 12, 0x8827, 3, 1, 400);  // ISO 400
    putEntry(146 + 3 * 12, 0x920A, 5, 1, 272);
    putEntry(146 + 4 * 12, 0xA430, 2, static_cast<uint32_t>(owner.size() + 1), 304);
    putEntry(146 + 5 * 12, 0xA431, 2, static_cast<uint32_t>(bodySn.size() + 1), 320);
    putEntry(146 + 6 * 12, 0xA434, 2, static_cast<uint32_t>(lens.size() + 1), 280);
    putEntry(146 + 7 * 12, 0xA435, 2, static_cast<uint32_t>(lensSn.size() + 1), 336);
    put32(146 + 8 * 12, 0);

    // GPSIFD at 420: 4 entries
    put16(420, 4);
    put32(480, 37); put32(484, 1);
    put32(488, 46); put32(492, 1);
    put32(496, 30); put32(500, 1);
    put32(504, 122); put32(508, 1);
    put32(512, 25); put32(516, 1);
    put32(520, 10); put32(524, 1);
    uint32_t latRefVal = 'N';
    uint32_t lonRefVal = 'W';
    putEntry(422 + 0 * 12, 0x0001, 2, 2, latRefVal);
    putEntry(422 + 1 * 12, 0x0002, 5, 3, 480);
    putEntry(422 + 2 * 12, 0x0003, 2, 2, lonRefVal);
    putEntry(422 + 3 * 12, 0x0004, 5, 3, 504);
    put32(422 + 4 * 12, 0);

    return buf;
}

std::vector<uint8_t> buildSyntheticXmpBytes() {
    const std::string xmp =
        R"(<?xpacket begin="" id="W5M0MpCehiHzreSzNTczkc9d"?>)"
        R"(<x:xmpmeta xmlns:x="adobe:ns:meta/">)"
        R"(<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">)"
        R"(<rdf:Description xmlns:tiff="http://ns.adobe.com/tiff/1.0/" )"
        R"(xmlns:exif="http://ns.adobe.com/exif/1.0/" )"
        R"(xmlns:aux="http://ns.adobe.com/exif/1.0/aux/" )"
        R"(xmlns:exifEX="http://cipa.jp/exif/1.0/" )"
        R"(tiff:Orientation="6" exif:GPSLatitude="37,46.5N" aux:SerialNumber="AUX-SN-123" exifEX:LensSerialNumber="EXIFEX-LENS-456">)"
        R"(<tiff:Orientation>6</tiff:Orientation>)"
        R"(<exif:GPSLongitude>122,25.1W</exif:GPSLongitude>)"
        R"(<aux:LensSerialNumber>AUX-LENS-456</aux:LensSerialNumber>)"
        R"(<exifEX:BodySerialNumber>EXIFEX-BODY-123</exifEX:BodySerialNumber>)"
        R"(</rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end="w"?>)";
    return std::vector<uint8_t>(xmp.begin(), xmp.end());
}

void writeSyntheticJpeg(const fs::path& path) {
    std::vector<uint8_t> jpg = {0xFF, 0xD8};
    const auto exif = buildSyntheticExifTiffBlob();
    std::vector<uint8_t> app1Exif = {'E', 'x', 'i', 'f', '\0', '\0'};
    app1Exif.insert(app1Exif.end(), exif.begin(), exif.end());
    jpg.push_back(0xFF); jpg.push_back(0xE1);
    writeBe16(jpg, static_cast<uint16_t>(app1Exif.size() + 2));
    jpg.insert(jpg.end(), app1Exif.begin(), app1Exif.end());

    const auto xmp = buildSyntheticXmpBytes();
    const std::string xmpPrefix = std::string("http://ns.adobe.com/xap/1.0/") + '\0';
    jpg.push_back(0xFF); jpg.push_back(0xE1);
    writeBe16(jpg, static_cast<uint16_t>(xmpPrefix.size() + xmp.size() + 2));
    jpg.insert(jpg.end(), xmpPrefix.begin(), xmpPrefix.end());
    jpg.insert(jpg.end(), xmp.begin(), xmp.end());

    jpg.push_back(0xFF); jpg.push_back(0xDA);
    writeBe16(jpg, 2);
    jpg.push_back(0xFF); jpg.push_back(0xD9);
    writeFileBytes(path, jpg);
}

void writeSyntheticPng(const fs::path& path) {
    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    auto addChunk = [&](const char type[4], const std::vector<uint8_t>& payload) {
        writeBe32(png, static_cast<uint32_t>(payload.size()));
        png.insert(png.end(), type, type + 4);
        png.insert(png.end(), payload.begin(), payload.end());
        writeBe32(png, 0); // dummy CRC (not needed for metadata scanner)
    };
    addChunk("IHDR", std::vector<uint8_t>(13, 0));
    addChunk("eXIf", buildSyntheticExifTiffBlob());

    // Compressed iTXt XMP chunk.
    const auto xmp = buildSyntheticXmpBytes();
    uLongf compBound = compressBound(static_cast<uLong>(xmp.size()));
    std::vector<uint8_t> comp(compBound);
    require(compress(comp.data(), &compBound, xmp.data(), static_cast<uLong>(xmp.size())) == Z_OK,
            "zlib compress failed", __FILE__, __LINE__);
    comp.resize(compBound);
    std::vector<uint8_t> itxt;
    const std::string kw = "XML:com.adobe.xmp";
    itxt.insert(itxt.end(), kw.begin(), kw.end());
    itxt.push_back(0); // NUL
    itxt.push_back(1); // compressed
    itxt.push_back(0); // zlib deflate
    itxt.push_back(0); // empty lang
    itxt.push_back(0); // empty translated kw
    itxt.insert(itxt.end(), comp.begin(), comp.end());
    addChunk("iTXt", itxt);
    addChunk("IEND", {});
    writeFileBytes(path, png);
}

void writeSyntheticBmff(const fs::path& path) {
    const auto exifTiff = buildSyntheticExifTiffBlob();
    std::vector<uint8_t> exifPayload;
    writeBe32(exifPayload, 0);
    exifPayload.insert(exifPayload.end(), exifTiff.begin(), exifTiff.end());
    const auto xmpPayload = buildSyntheticXmpBytes();

    std::vector<uint8_t> ftyp = {'h', 'e', 'i', 'c', 0, 0, 0, 0, 'h', 'e', 'i', 'c'};
    auto makeBox = [](const char type[4], const std::vector<uint8_t>& body) {
        std::vector<uint8_t> box;
        writeBe32(box, static_cast<uint32_t>(8 + body.size()));
        box.insert(box.end(), type, type + 4);
        box.insert(box.end(), body.begin(), body.end());
        return box;
    };

    // Build iinf (v0, 2 infe v2 items)
    auto makeInfe = [](uint16_t id, const char itemType[4], const std::string& contentType) {
        std::vector<uint8_t> body = {2, 0, 0, 0}; // version=2, flags=0
        writeBe16(body, id);
        writeBe16(body, 0); // protection index
        body.insert(body.end(), itemType, itemType + 4);
        body.push_back(0); // item_name
        if (!contentType.empty()) {
            body.insert(body.end(), contentType.begin(), contentType.end());
            body.push_back(0);
        }
        std::vector<uint8_t> box;
        writeBe32(box, static_cast<uint32_t>(8 + body.size()));
        box.insert(box.end(), {'i', 'n', 'f', 'e'});
        box.insert(box.end(), body.begin(), body.end());
        return box;
    };

    std::vector<uint8_t> iinfBody = {0, 0, 0, 0};
    writeBe16(iinfBody, 2);
    auto infe1 = makeInfe(1, "Exif", "");
    auto infe2 = makeInfe(2, "mime", "application/rdf+xml");
    iinfBody.insert(iinfBody.end(), infe1.begin(), infe1.end());
    iinfBody.insert(iinfBody.end(), infe2.begin(), infe2.end());
    auto iinfBox = makeBox("iinf", iinfBody);

    // iloc v0, offSize=4, lenSize=4, baseOffSize=0
    auto buildMetaAndFile = [&](uint32_t exifOff, uint32_t xmpOff) {
        std::vector<uint8_t> ilocBody = {0, 0, 0, 0, 0x44, 0x00};
        writeBe16(ilocBody, 2);
        writeBe16(ilocBody, 1); writeBe16(ilocBody, 0); writeBe16(ilocBody, 1);
        writeBe32(ilocBody, exifOff); writeBe32(ilocBody, static_cast<uint32_t>(exifPayload.size()));
        writeBe16(ilocBody, 2); writeBe16(ilocBody, 0); writeBe16(ilocBody, 1);
        writeBe32(ilocBody, xmpOff); writeBe32(ilocBody, static_cast<uint32_t>(xmpPayload.size()));
        auto ilocBox = makeBox("iloc", ilocBody);

        std::vector<uint8_t> metaBody = {0, 0, 0, 0};
        metaBody.insert(metaBody.end(), iinfBox.begin(), iinfBox.end());
        metaBody.insert(metaBody.end(), ilocBox.begin(), ilocBox.end());
        auto metaBox = makeBox("meta", metaBody);
        auto ftypBox = makeBox("ftyp", ftyp);
        std::vector<uint8_t> full;
        full.insert(full.end(), ftypBox.begin(), ftypBox.end());
        full.insert(full.end(), metaBox.begin(), metaBox.end());
        return full;
    };

    const uint32_t baseSize = static_cast<uint32_t>(buildMetaAndFile(0, 0).size()) + 8u;
    const uint32_t exifOff = baseSize;
    const uint32_t xmpOff = baseSize + static_cast<uint32_t>(exifPayload.size());
    std::vector<uint8_t> fileBytes = buildMetaAndFile(exifOff, xmpOff);
    std::vector<uint8_t> mdatBody;
    mdatBody.insert(mdatBody.end(), exifPayload.begin(), exifPayload.end());
    mdatBody.insert(mdatBody.end(), xmpPayload.begin(), xmpPayload.end());
    auto mdatBox = makeBox("mdat", mdatBody);
    fileBytes.insert(fileBytes.end(), mdatBox.begin(), mdatBox.end());
    writeFileBytes(path, fileBytes);
}

void writeSyntheticSensorDirtyTiff(const fs::path& path) {
    TIFF* tif = TIFFOpen(path.u8string().c_str(), "w");
    require(tif != nullptr, "TIFFOpen failed for synthetic source TIFF", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4u) == 1, "w", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 4u) == 1, "h", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{16}) == 1, "bps", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{3}) == 1, "spp", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, uint16_t{PHOTOMETRIC_RGB}) == 1, "photo", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t{PLANARCONFIG_CONTIG}) == 1, "planar", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_ORIENTATION, uint16_t{ORIENTATION_LEFTBOT}) == 1, "orient", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_MAKE, "Nikon") == 1, "make", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_MODEL, "Z8") == 1, "model", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_ARTIST, "Photographer") == 1, "artist", __FILE__, __LINE__);
    require(TIFFSetField(tif, TIFFTAG_COPYRIGHT, "CC-BY") == 1, "copyright", __FILE__, __LINE__);
    static const uint8_t dngVer[4] = {1, 6, 0, 0};
    TIFFSetField(tif, TIFFTAG_DNGVERSION, dngVer);
    uint16_t px[4 * 4 * 3]{};
    require(TIFFWriteEncodedStrip(tif, 0, px, sizeof(px)) == sizeof(px), "strip", __FILE__, __LINE__);
    require(TIFFWriteDirectory(tif) == 1, "dir", __FILE__, __LINE__);
    TIFFClose(tif);
}

void testLosslessDeflateAndLzwRoundtripAndTags(const TempDir& dir) {
    constexpr uint32_t W = 73;
    constexpr uint32_t H = 99; // > 32 -> multiple strips with tail strip of 3 rows
    std::vector<uint16_t> expected(W * H * 3u);
    std::vector<float> floats(W * H * 3u);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            const size_t idx = (size_t(y) * W + x) * 3u;
            const uint16_t r = static_cast<uint16_t>((x * 899u + y * 131u) & 0xFFFFu);
            const uint16_t g = static_cast<uint16_t>(((x ^ y) * 997u) & 0xFFFFu);
            const uint16_t b = static_cast<uint16_t>(65535u - ((x * 503u + y * 313u) & 0xFFFFu));
            expected[idx + 0] = r;
            expected[idx + 1] = g;
            expected[idx + 2] = b;
            floats[idx + 0] = float(r) / 65535.0f;
            floats[idx + 1] = float(g) / 65535.0f;
            floats[idx + 2] = float(b) / 65535.0f;
        }
    }

    const fs::path jpegMeta = dir.path / "source_meta.jpg";
    writeSyntheticJpeg(jpegMeta);

    for (TiffCompression comp : {TiffCompression::Deflate, TiffCompression::Lzw}) {
        for (ExportColorSpace cs : {ExportColorSpace::sRGB, ExportColorSpace::DisplayP3,
                                    ExportColorSpace::AdobeRGB, ExportColorSpace::ProPhotoRGB}) {
            const fs::path outPath = dir.path /
                (std::string("out_") + tiffCompressionName(comp) + "_" + exportColorSpaceName(cs) + ".tif");
            TiffWriteOptions opts;
            opts.compression = comp;
            opts.colorSpace = cs;
            opts.metadataSourcePath = jpegMeta;
            opts.includeLocation = true;
            opts.includeSerialNumbers = true;
            std::string err;
            require(writeTiff16(outPath, W, H, floats.data(), opts, &err) == TiffWriteStatus::Ok,
                    "writeTiff16 failed: " + err, __FILE__, __LINE__);

            // 1. Inspect raw TIFF IFD structure via sony2fuji::tiff::Reader (tiff_ifd.h).
            const auto rawBytes = readFileBytes(outPath);
            require(rawBytes.size() < kClassicTiffHardLimitBytes, "TIFF must be Classic TIFF", __FILE__, __LINE__);
            sony2fuji::tiff::Reader reader(rawBytes.data(), rawBytes.size());
            uint64_t ifd0Off = 0;
            require(reader.header(ifd0Off, false, 42), "Output must be Classic TIFF magic 42", __FILE__, __LINE__);
            sony2fuji::tiff::Directory ifd0;
            require(reader.directory(ifd0Off, ifd0), "IFD0 readable", __FILE__, __LINE__);
            bool sawIcc = false, sawExifIfd = false, sawGpsIfd = false, sawXmp = false, sawDngTag = false;
            reader.entries(ifd0, [&](const sony2fuji::tiff::Entry& e) -> bool {
                if (e.tag == TIFFTAG_ICCPROFILE) sawIcc = true;
                if (e.tag == TIFFTAG_EXIFIFD) sawExifIfd = true;
                if (e.tag == TIFFTAG_GPSIFD) sawGpsIfd = true;
                if (e.tag == TIFFTAG_XMLPACKET) sawXmp = true;
                if (e.tag == TIFFTAG_DNGVERSION) sawDngTag = true;
                return true;
            });
            require(sawIcc && sawExifIfd && sawGpsIfd && sawXmp && !sawDngTag,
                    "IFD0 must contain ICC, ExifIFD, GPSIFD, XMP and no sensor/DNG tags", __FILE__, __LINE__);

            // 2. Decode pixel strips & verify exact tags via libtiff.
            TIFF* tif = TIFFOpen(outPath.u8string().c_str(), "r");
            require(tif != nullptr, "TIFFOpen read failed", __FILE__, __LINE__);
            uint32_t w = 0, h = 0, rps = 0;
            uint16_t bps = 0, spp = 0, compTag = 0, predTag = 0, photo = 0, planar = 0, fmt = 0, orient = 0;
            char* software = nullptr;
            char* make = nullptr;
            char* model = nullptr;
            require(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w) == 1 && w == W, "width mismatch", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h) == 1 && h == H, "height mismatch", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &bps) == 1 && bps == 16, "bps != 16", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_SAMPLESPERPIXEL, &spp) == 1 && spp == 3, "spp != 3", __FILE__, __LINE__);
            const uint16_t expectedCodec = comp == TiffCompression::Lzw ? COMPRESSION_LZW : COMPRESSION_ADOBE_DEFLATE;
            require(TIFFGetField(tif, TIFFTAG_COMPRESSION, &compTag) == 1 && compTag == expectedCodec,
                    "compression codec mismatch", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_PREDICTOR, &predTag) == 1 && predTag == PREDICTOR_HORIZONTAL,
                    "predictor != HORIZONTAL", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photo) == 1 && photo == PHOTOMETRIC_RGB,
                    "photometric != RGB", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_PLANARCONFIG, &planar) == 1 && planar == PLANARCONFIG_CONTIG,
                    "planar != CONTIG", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_SAMPLEFORMAT, &fmt) == 1 && fmt == SAMPLEFORMAT_UINT,
                    "sampleformat != UINT", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_ROWSPERSTRIP, &rps) == 1 && rps > 0 && rps <= kTiffMaxRowsPerStrip,
                    "rowsPerStrip must be 1..32", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_ORIENTATION, &orient) == 1 && orient == ORIENTATION_TOPLEFT,
                    "orientation must be forced to 1", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_SOFTWARE, &software) == 1 && software && std::string(software) == "RawLab",
                    "software must be RawLab", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_MAKE, &make) == 1 && make && std::string(make) == "Sony",
                    "Make not preserved", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_MODEL, &model) == 1 && model && std::string(model) == "ILCE-7RV",
                    "Model not preserved", __FILE__, __LINE__);

            uint32_t iccSize = 0; void* iccData = nullptr;
            require(TIFFGetField(tif, TIFFTAG_ICCPROFILE, &iccSize, &iccData) == 1, "missing ICC", __FILE__, __LINE__);
            const auto expectedIcc = iccProfileBytes(cs);
            require(iccSize == expectedIcc.size() && std::memcmp(iccData, expectedIcc.data(), iccSize) == 0,
                    "embedded ICC mismatch", __FILE__, __LINE__);

            uint32_t xmpSize = 0; void* xmpData = nullptr;
            require(TIFFGetField(tif, TIFFTAG_XMLPACKET, &xmpSize, &xmpData) == 1 && xmpSize > 0,
                    "missing XMP", __FILE__, __LINE__);
            const std::string xmpStr(static_cast<const char*>(xmpData), xmpSize);
            require(xmpStr.find("<tiff:Orientation>1</tiff:Orientation>") != std::string::npos &&
                    xmpStr.find("tiff:Orientation=\"1\"") != std::string::npos,
                    "XMP Orientation must be sanitized to 1", __FILE__, __LINE__);

            // Decode every strip and check bit-for-bit equality against uint16 expectation.
            const tstrip_t nStrips = TIFFNumberOfStrips(tif);
            std::vector<uint16_t> decoded(W * H * 3u);
            uint8_t* dstBytes = reinterpret_cast<uint8_t*>(decoded.data());
            size_t copiedBytes = 0;
            for (tstrip_t s = 0; s < nStrips; ++s) {
                const tmsize_t n = TIFFReadEncodedStrip(
                    tif, s, dstBytes + copiedBytes, static_cast<tmsize_t>(decoded.size() * sizeof(uint16_t) - copiedBytes));
                require(n > 0, "TIFFReadEncodedStrip failed", __FILE__, __LINE__);
                copiedBytes += static_cast<size_t>(n);
            }
            require(copiedBytes == decoded.size() * sizeof(uint16_t), "decoded byte count mismatch", __FILE__, __LINE__);
            require(decoded == expected, "16-bit lossless TIFF pixel mismatch", __FILE__, __LINE__);

            // Verify ExifIFD fields.
            uint64_t exifOff = 0, gpsOff = 0;
            require(TIFFGetField(tif, TIFFTAG_EXIFIFD, &exifOff) == 1 && exifOff != 0, "missing EXIFIFD", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_GPSIFD, &gpsOff) == 1 && gpsOff != 0, "missing GPSIFD", __FILE__, __LINE__);
            require(TIFFReadEXIFDirectory(tif, exifOff) == 1, "TIFFReadEXIFDirectory failed", __FILE__, __LINE__);
            uint16_t exifCs = 0; uint32_t exW = 0, exH = 0;
            float expTime = 0.0f, fNum = 0.0f;
            require(TIFFGetField(tif, EXIFTAG_COLORSPACE, &exifCs) == 1, "missing EXIF ColorSpace", __FILE__, __LINE__);
            require(exifCs == (cs == ExportColorSpace::sRGB ? uint16_t{1} : uint16_t{65535}),
                    "EXIFTAG_COLORSPACE must be 1 for sRGB else 65535", __FILE__, __LINE__);
            require(TIFFGetField(tif, EXIFTAG_PIXELXDIMENSION, &exW) == 1 && exW == W, "EXIF width mismatch", __FILE__, __LINE__);
            require(TIFFGetField(tif, EXIFTAG_PIXELYDIMENSION, &exH) == 1 && exH == H, "EXIF height mismatch", __FILE__, __LINE__);
            require(TIFFGetField(tif, EXIFTAG_EXPOSURETIME, &expTime) == 1 && std::abs(expTime - 0.01f) < 1e-4f,
                    "ExposureTime not preserved", __FILE__, __LINE__);
            require(TIFFGetField(tif, EXIFTAG_FNUMBER, &fNum) == 1 && std::abs(fNum - 2.8f) < 1e-2f,
                    "FNumber not preserved", __FILE__, __LINE__);

            require(TIFFReadGPSDirectory(tif, gpsOff) == 1, "TIFFReadGPSDirectory failed", __FILE__, __LINE__);
            char* latRef = nullptr;
            require(TIFFGetField(tif, GPSTAG_LATITUDEREF, &latRef) == 1 && latRef && std::string(latRef) == "N",
                    "GPSLatitudeRef not preserved", __FILE__, __LINE__);

            TIFFClose(tif);
        }
    }
}

void testMetadataExtractionContainers(const TempDir& dir) {
    const fs::path pngPath = dir.path / "meta.png";
    writeSyntheticPng(pngPath);
    const auto pngMeta = extractTiffCaptureMetadata(pngPath);
    require(pngMeta.make == "Sony" && pngMeta.model == "ILCE-7RV" &&
            pngMeta.isoSpeed == 400 && pngMeta.gps.present && !pngMeta.xmpPacket.empty(),
            "PNG eXIf + compressed iTXt XMP extraction failed", __FILE__, __LINE__);

    const fs::path heifPath = dir.path / "meta.heic";
    writeSyntheticBmff(heifPath);
    const auto heifMeta = extractTiffCaptureMetadata(heifPath);
    require(heifMeta.make == "Sony" && heifMeta.model == "ILCE-7RV" && !heifMeta.xmpPacket.empty(),
            "ISO BMFF Exif + XMP extraction failed", __FILE__, __LINE__);

    const fs::path dirtyTiff = dir.path / "dirty_src.tif";
    writeSyntheticSensorDirtyTiff(dirtyTiff);
    const fs::path cleanOut = dir.path / "clean_out.tif";
    const std::vector<float> px(4 * 4 * 3u, 0.25f);
    TiffWriteOptions opts;
    opts.metadataSourcePath = dirtyTiff;
    require(writeTiff16(cleanOut, 4, 4, px.data(), opts) == TiffWriteStatus::Ok,
            "writeTiff16 from dirty TIFF failed", __FILE__, __LINE__);

    const auto outBytes = readFileBytes(cleanOut);
    sony2fuji::tiff::Reader r(outBytes.data(), outBytes.size());
    uint64_t off = 0;
    require(r.header(off, false, 42), "header", __FILE__, __LINE__);
    sony2fuji::tiff::Directory dir0;
    require(r.directory(off, dir0), "dir0", __FILE__, __LINE__);
    bool hasDng = false;
    uint16_t orientVal = 0;
    r.entries(dir0, [&](const sony2fuji::tiff::Entry& e) -> bool {
        if (e.tag == TIFFTAG_DNGVERSION) hasDng = true;
        if (e.tag == TIFFTAG_ORIENTATION) orientVal = static_cast<uint16_t>(e.value);
        return true;
    });
    require(!hasDng && orientVal == 1, "Sensor tags must be stripped and Orientation forced to 1", __FILE__, __LINE__);

    // Also test real DNG metadata extraction if example exists.
    const fs::path examplesDir(TEST_EXAMPLES_DIR);
    const fs::path sampleDng = examplesDir / "DJI_20250602164503_0444_D.DNG";
    if (!examplesDir.empty() && fs::exists(sampleDng)) {
        const auto dngMeta = extractTiffCaptureMetadata(sampleDng);
        require(!dngMeta.make.empty() || !dngMeta.model.empty(),
                "Real DNG metadata extraction failed", __FILE__, __LINE__);
    }
}

void testClassicTiff4GbGuardsAndOomAndCancel(const TempDir& dir) {
    // 1. Pre-write 4 GiB Classic TIFF preflight.
    require(exceedsClassicTiffLimit(50000u, 50000u), "50k x 50k 16-bit RGB must exceed 4 GiB", __FILE__, __LINE__);
    require(!exceedsClassicTiffLimit(1000u, 1000u), "1k x 1k must fit Classic TIFF", __FILE__, __LINE__);
    const fs::path preflightOut = dir.path / "preflight_over4g.tif";
    require(writeTiff16(preflightOut, 50000u, 50000u, nullptr) == TiffWriteStatus::Unsupported,
            "Oversized Classic TIFF must fail preflight with Unsupported", __FILE__, __LINE__);
    require(!fs::exists(preflightOut), "Preflight failure must leave no destination file", __FILE__, __LINE__);

    // 2. Android OOM preflight via androidAvailableMemoryBytesOverride (including 64 MiB safety margin).
    const fs::path oomOut = dir.path / "oom.tif";
    const std::vector<float> px(64 * 64 * 3u, 0.5f);
    TiffWriteOptions oomOpts;
    oomOpts.androidAvailableMemoryBytesOverride = 79ULL * 1024ULL * 1024ULL; // < 16 MiB min working set + 64 MiB safety margin
    require(writeTiff16(oomOut, 64u, 64u, px.data(), oomOpts) == TiffWriteStatus::OutOfMemory,
            "Android OOM override below 64 MiB safety margin must return OutOfMemory", __FILE__, __LINE__);
    require(!fs::exists(oomOut), "OOM failure must leave no file", __FILE__, __LINE__);

    const fs::path oomOkOut = dir.path / "oom_ok.tif";
    oomOpts.androidAvailableMemoryBytesOverride = 81ULL * 1024ULL * 1024ULL; // > 16 MiB min working set + 64 MiB margin
    require(writeTiff16(oomOkOut, 64u, 64u, px.data(), oomOpts) == TiffWriteStatus::Ok,
            "Android OOM override above working set + 64 MiB margin must succeed", __FILE__, __LINE__);
    require(fs::exists(oomOkOut), "Successful write must leave output file", __FILE__, __LINE__);

    // 3. Mid-strip cancellation preserves existing destination file and cleans staging.
    const fs::path cancelOut = dir.path / "cancel_preserve.tif";
    const std::vector<uint8_t> sentinel = {'K', 'E', 'E', 'P'};
    writeFileBytes(cancelOut, sentinel);
    const std::vector<float> multiStripPx(32 * 96 * 3u, 0.3f); // 3 strips
    int polls = 0;
    TiffWriteOptions cancelOpts;
    cancelOpts.cancelRequested = [&]() {
        ++polls;
        return polls >= 3; // fire during strip 2
    };
    require(writeTiff16(cancelOut, 32u, 96u, multiStripPx.data(), cancelOpts) == TiffWriteStatus::Cancelled,
            "Mid-strip cancel must return Cancelled", __FILE__, __LINE__);
    require(readFileBytes(cancelOut) == sentinel,
            "Mid-strip cancel must preserve original destination file", __FILE__, __LINE__);

    // 4. Mid-write strip limit check aborts cleanly when LZW expansion pushes past limitOverride.
    const fs::path midOut = dir.path / "midwrite_over.tif";
    writeFileBytes(midOut, sentinel);
    const auto iccSz = iccProfileBytes(ExportColorSpace::sRGB).size();
    const uint64_t est = classicTiffPreflightEstimateBytes(256u, 256u, iccSz, 0u);
    std::vector<float> lzwNoise(256u * 256u * 3u);
    uint32_t rng = 0x12345678u;
    for (size_t i = 0; i < lzwNoise.size(); ++i) {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        lzwNoise[i] = float(rng & 0xFFFFu) / 65535.0f;
    }
    TiffWriteOptions midOpts;
    midOpts.compression = TiffCompression::Lzw;
    midOpts.classicTiffLimitBytesOverride = est + 1024ULL;
    const auto midStatus = writeTiff16(midOut, 256u, 256u, lzwNoise.data(), midOpts);
    require(midStatus == TiffWriteStatus::Unsupported || midStatus == TiffWriteStatus::PreCommitRejected,
            "LZW expanded payload exceeding limit must be rejected mid-write or pre-commit",
            __FILE__, __LINE__);
    require(readFileBytes(midOut) == sentinel,
            "Mid-write/pre-commit rejection must preserve original destination", __FILE__, __LINE__);

    // 5. Direct post-close preCommitCheck failure rejects commit cleanly and preserves destination.
    const fs::path preCommitOut = dir.path / "precommit_reject.tif";
    writeFileBytes(preCommitOut, sentinel);
    {
        AtomicOutputTransaction tx(preCommitOut);
        require(tx.begin() == AtomicOutputStatus::Ok, "precommit tx begin", __FILE__, __LINE__);
        require(tx.commit([]() { return false; }) == AtomicOutputStatus::PreCommitRejected,
                "preCommitCheck=false must return PreCommitRejected", __FILE__, __LINE__);
        require(readFileBytes(preCommitOut) == sentinel,
                "PreCommitRejected must preserve original destination", __FILE__, __LINE__);
    }

    // Ensure zero leftover staging files in dir.
    for (const auto& entry : fs::directory_iterator(dir.path)) {
        const std::string name = entry.path().filename().u8string();
        require(name.find(".rawlab-tmp") == std::string::npos,
                "Leaked atomic staging temp file: " + name, __FILE__, __LINE__);
    }
}

void testCorePipelineFfiTlvRecipeAnd4AAdmission(const TempDir& dir) {
    // 1. RenderParams output target validation & capacity cap.
    RenderParams p;
    p.outputTarget = RenderOutputTarget::File;
    p.outputFormat = RenderOutputFormat::TIFF;
    p.intent = RenderIntent::Final;
    p.outputPath = (dir.path / "a.tif").u8string();
    require(validateRenderOutputFormat(p) == RenderStatus::Ok, "TIFF File Final should validate", __FILE__, __LINE__);
    require(exceedsOutputTargetCap(p, 50000u, 50000u), "RenderParams must enforce 4 GiB TIFF cap", __FILE__, __LINE__);

    p.intent = RenderIntent::Preview;
    require(validateRenderOutputFormat(p) == RenderStatus::Unsupported, "TIFF Preview must fail", __FILE__, __LINE__);
    p.intent = RenderIntent::Final;
    p.outputTarget = RenderOutputTarget::Buffer;
    require(validateRenderOutputFormat(p) == RenderStatus::Unsupported, "TIFF Buffer must fail", __FILE__, __LINE__);
    p.outputTarget = RenderOutputTarget::File;

    // 4B Admission Rule: Pipeline / RenderParams / FFI / Recipe accept wide-gamut on non-DNG Final exports.
    for (ExportColorSpace wide : {ExportColorSpace::DisplayP3, ExportColorSpace::AdobeRGB, ExportColorSpace::ProPhotoRGB}) {
        p.exportColorSpace = wide;
        require(validateRenderOutputFormat(p) == RenderStatus::Ok,
                "4B must accept non-sRGB in validateRenderOutputFormat", __FILE__, __LINE__);
    }
    p.outputFormat = RenderOutputFormat::DNG;
    p.exportColorSpace = ExportColorSpace::DisplayP3;
    require(validateRenderOutputFormat(p) == RenderStatus::Unsupported,
            "DNG export must still reject non-sRGB in validateRenderOutputFormat", __FILE__, __LINE__);

    // 2. Pipeline end-to-end raster->TIFF write with LZW & sharpening enabled.
    Pipeline pipe;
    pipe.setGpuConfig(GpuMode::Off);
    CanonicalEditState st;
    st.schemaVersion = 24;
    st.rasterInput = true;
    st.exposureMode = RawExposureMode::Sensor;
    st.outputFormat = RenderOutputFormat::TIFF;
    st.tiffCompression = TiffCompression::Lzw;
    st.exportColorSpace = ExportColorSpace::sRGB;
    require(pipe.applyEditState(st) == RenderStatus::Ok, "applyEditState sRGB TIFF failed", __FILE__, __LINE__);

    st.exportColorSpace = ExportColorSpace::DisplayP3;
    require(pipe.applyEditState(st) == RenderStatus::Ok,
            "4B Pipeline::applyEditState must accept DisplayP3", __FILE__, __LINE__);
    st.exportColorSpace = ExportColorSpace::sRGB;

    std::vector<uint8_t> rasterIn(16 * 16 * 4u, 180u);
    const fs::path pipeOut = dir.path / "pipeline_lzw.tif";
    RenderParams rp = st.toRenderParams();
    rp.inputType = RenderInputType::Buffer;
    rp.inputPixelFormat = PixelBufferFormat::RGBA8;
    rp.inputPixels = rasterIn.data();
    rp.inputWidth = 16;
    rp.inputHeight = 16;
    rp.inputColorSpace = ColorSpace::sRGB;
    rp.outputTarget = RenderOutputTarget::File;
    rp.outputFormat = RenderOutputFormat::TIFF;
    rp.outputPath = pipeOut.u8string();
    require(pipe.process(rp, nullptr) == RenderStatus::Ok, "Pipeline::process TIFF LZW failed", __FILE__, __LINE__);
    TIFF* ptif = TIFFOpen(pipeOut.u8string().c_str(), "r");
    require(ptif != nullptr, "open pipeline TIFF failed", __FILE__, __LINE__);
    uint16_t pComp = 0;
    require(TIFFGetField(ptif, TIFFTAG_COMPRESSION, &pComp) == 1 && pComp == COMPRESSION_LZW,
            "Pipeline TIFF must honor LZW compression", __FILE__, __LINE__);
    TIFFClose(ptif);

    // 3. FFI C ABI session render_surface rejects TIFF; TLV 0x000D non-sRGB returns SONY2FUJI_STATUS_UNSUPPORTED.
    sony2fuji_session* sess = nullptr;
    require(sony2fuji_session_create(&sess) == SONY2FUJI_STATUS_OK && sess != nullptr, "session create", __FILE__, __LINE__);
    sony2fuji_gpu_config gcfg{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gcfg), SONY2FUJI_GPU_OFF};
    require(sony2fuji_session_set_gpu_config(sess, &gcfg) == SONY2FUJI_STATUS_OK, "gpu off", __FILE__, __LINE__);

    sony2fuji_render_options_v1 ro{};
    ro.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    ro.struct_size = sizeof(ro);
    ro.input_type = SONY2FUJI_INPUT_BUFFER;
    ro.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
    ro.input_pixels = rasterIn.data();
    ro.input_width = 16;
    ro.input_height = 16;
    ro.intent = SONY2FUJI_INTENT_FINAL;
    ro.output_format = SONY2FUJI_OUTPUT_TIFF;
    sony2fuji_gpu_surface_desc_v1 surf{};
    surf.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
    surf.struct_size = sizeof(surf);
    surf.surface_kind = SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE;
    surf.width = 16;
    surf.height = 16;
    surf.native_handle = &ro;
    require(sony2fuji_session_render_surface(sess, &ro, nullptr, &surf, nullptr, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED,
            "render_surface must reject SONY2FUJI_OUTPUT_TIFF with UNSUPPORTED", __FILE__, __LINE__);

    // RFB1 binary TLV roundtrip + HDR isolation + 4A rejection via C ABI.
    CanonicalEditState snap;
    snap.schemaVersion = 24;
    snap.outputFormat = RenderOutputFormat::TIFF;
    snap.tiffCompression = TiffCompression::Lzw;
    snap.exportColorSpace = ExportColorSpace::sRGB;
    std::vector<uint8_t> tlvBytes = tlv::encodeFullSnapshot(snap);
    CanonicalEditState decodedSnap;
    tlv::FrameOp op{};
    std::string tlvErr;
    require(tlv::decodeEditStateBinaryFrame(tlvBytes.data(), tlvBytes.size(), false, {}, decodedSnap, op, &tlvErr),
            "decode TLV v24 failed: " + tlvErr, __FILE__, __LINE__);
    require(decodedSnap.schemaVersion == 24 &&
            decodedSnap.outputFormat == RenderOutputFormat::TIFF &&
            decodedSnap.tiffCompression == TiffCompression::Lzw &&
            decodedSnap.exportColorSpace == ExportColorSpace::sRGB,
            "TLV v24 TIFF fields roundtrip mismatch", __FILE__, __LINE__);

    // Wire-level TLV supports 0x000D values 0..3; 4B C ABI accepts non-sRGB wide gamuts.
    CanonicalEditState wideSnap = snap;
    wideSnap.exportColorSpace = ExportColorSpace::DisplayP3;
    std::vector<uint8_t> wideBytes = tlv::encodeFullSnapshot(wideSnap);
    require(sony2fuji_apply_params_binary(sess, wideBytes.data(), wideBytes.size()) == SONY2FUJI_STATUS_OK,
            "4B C ABI binary params must accept DisplayP3", __FILE__, __LINE__);

    // HDR TLV rejects TIFF & 0x000C / 0x000D.
    CanonicalEditState hdrSnap;
    hdrSnap.isHdr = true;
    hdrSnap.schemaVersion = 16;
    hdrSnap.hdr.processingVersion = 10;
    hdrSnap.outputFormat = RenderOutputFormat::TIFF;
    std::vector<uint8_t> hdrBytes = tlv::encodeFullSnapshot(hdrSnap);
    CanonicalEditState badHdrOut;
    require(!tlv::decodeEditStateBinaryFrame(hdrBytes.data(), hdrBytes.size(), false, {}, badHdrOut, op, &tlvErr),
            "HDR TLV frame must reject OutputFormat::TIFF", __FILE__, __LINE__);

    // Explicit HDR frame containing Tag::TiffCompression or Tag::ExportColorSpace must be rejected.
    hdrSnap.outputFormat = RenderOutputFormat::JPEG;
    {
        tlv::FrameBuilder fw(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Hdr);
        fw.addU32(tlv::Tag::TiffCompression, 1u);
        const auto badHdr = fw.build();
        require(!tlv::decodeEditStateBinaryFrame(badHdr.data(), badHdr.size(), true, hdrSnap, badHdrOut, op, &tlvErr),
                "HDR TLV frame must reject Tag::TiffCompression", __FILE__, __LINE__);
    }
    {
        tlv::FrameBuilder fw(tlv::FrameOp::IncrementalPatch, tlv::FrameMode::Hdr);
        fw.addU32(tlv::Tag::ExportColorSpace, 0u);
        const auto badHdr = fw.build();
        require(!tlv::decodeEditStateBinaryFrame(badHdr.data(), badHdr.size(), true, hdrSnap, badHdrOut, op, &tlvErr),
                "HDR TLV frame must reject Tag::ExportColorSpace", __FILE__, __LINE__);
    }

    sony2fuji_session_destroy(sess);

    // 3b. Regression test (Fix 4): sony2fuji_apply_params (recipe JSON) + sony2fuji_process
    // preserves both Deflate and LZW compression end-to-end through PipelineState.
    for (const auto& [compStr, expectedTag] : std::vector<std::pair<std::string, uint16_t>>{
             {"deflate", static_cast<uint16_t>(COMPRESSION_ADOBE_DEFLATE)},
             {"lzw", static_cast<uint16_t>(COMPRESSION_LZW)},
         }) {
        sony2fuji_session* cSess = nullptr;
        require(sony2fuji_session_create(&cSess) == SONY2FUJI_STATUS_OK && cSess != nullptr, "cSess create", __FILE__, __LINE__);
        require(sony2fuji_session_set_gpu_config(cSess, &gcfg) == SONY2FUJI_STATUS_OK, "cSess gpu off", __FILE__, __LINE__);
        const fs::path cOut = dir.path / ("cabi_" + compStr + ".tif");
        const std::string cOutStr = cOut.u8string();
        const Json cRecipeJson = {
            {"schema_version", 24},
            {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
            {"input", {{"path", "buffer.png"}, {"type", "raster"}}},
            {"edits", {{"exposure", {{"mode", "sensor"}, {"ev", 0.0}}}}},
            {"output", {
                {"path", cOutStr},
                {"format", "tiff"},
                {"tiff_compression", compStr},
                {"color_space", "srgb"},
                {"size", {{"mode", "native"}}},
            }},
        };
        const std::string cRecipe = cRecipeJson.dump();
        require(sony2fuji_apply_params(cSess, cRecipe.c_str()) == SONY2FUJI_STATUS_OK,
                "sony2fuji_apply_params TIFF " + compStr + " failed", __FILE__, __LINE__);
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION;
        req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_BUFFER;
        req.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
        req.input_pixels = rasterIn.data();
        req.input_width = 16;
        req.input_height = 16;
        req.input_color_space = SONY2FUJI_COLOR_SRGB;
        req.brightness = 1.0f;
        req.contrast = 1.0f;
        req.saturation = 1.0f;
        req.lut_strength = 1.0f;
        req.jpeg_quality = 95;
        req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.output_target = SONY2FUJI_TARGET_FILE;
        req.output_format = SONY2FUJI_OUTPUT_TIFF;
        req.output_path = cOutStr.c_str();
        req.intent = SONY2FUJI_INTENT_FINAL;
        const auto procSt = sony2fuji_process(cSess, &req, nullptr);
        require(procSt == SONY2FUJI_STATUS_OK,
                "sony2fuji_process TIFF " + compStr + " failed status=" + std::to_string(static_cast<int>(procSt)),
                __FILE__, __LINE__);
        TIFF* cTif = TIFFOpen(cOutStr.c_str(), "r");
        require(cTif != nullptr, "open C ABI TIFF failed", __FILE__, __LINE__);
        uint16_t cComp = 0;
        require(TIFFGetField(cTif, TIFFTAG_COMPRESSION, &cComp) == 1 && cComp == expectedTag,
                "sony2fuji_apply_params + sony2fuji_process dropped TIFF compression " + compStr, __FILE__, __LINE__);
        TIFFClose(cTif);
        sony2fuji_session_destroy(cSess);
    }

    // 4. Recipe JSON v24 + v1..v23 rejection & compat + EditRecipe C++ roundtrip.
    const std::string v24Lzw = R"({
        "schema_version": 24,
        "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
        "input": {"path": "in.arw", "type": "raw"},
        "edits": {"exposure": {"mode": "scene", "ev": 0.0}},
        "output": {
            "path": "out.tiff",
            "format": "tif",
            "tiff_compression": "lzw",
            "color_space": "srgb",
            "size": {"mode": "native"}
        }
    })";
    EditRecipe parsedRecipe{};
    std::string rErr;
    require(parseEditRecipe(v24Lzw, parsedRecipe, rErr), "parseEditRecipe v24 failed: " + rErr, __FILE__, __LINE__);
    require(parsedRecipe.outputFormat == SONY2FUJI_OUTPUT_TIFF &&
            parsedRecipe.tiffCompression == SONY2FUJI_TIFF_COMPRESSION_LZW &&
            parsedRecipe.exportColorSpace == SONY2FUJI_COLOR_SRGB,
            "v24 TIFF recipe fields mismatch", __FILE__, __LINE__);
    const std::string serialized = serializeEditRecipe(parsedRecipe);
    const Json roundJson = Json::parse(serialized);
    require(roundJson.at("schema_version") == 24 &&
            roundJson.at("output").at("format") == "tiff" &&
            roundJson.at("output").at("tiff_compression") == "lzw" &&
            roundJson.at("output").at("color_space") == "srgb",
            "serialized v24 recipe mismatch", __FILE__, __LINE__);

    // Non-sRGB recipe accepted & roundtripped in 4B (DNG + non-sRGB rejected).
    for (const auto& [csStr, csEnum] : std::vector<std::pair<std::string, sony2fuji_color_space>>{
             {"display_p3", SONY2FUJI_COLOR_DISPLAY_P3},
             {"adobe_rgb", SONY2FUJI_COLOR_ADOBE_RGB},
             {"prophoto_rgb", SONY2FUJI_COLOR_PROPHOTO_RGB},
         }) {
        const std::string wideRecipe = std::string(R"({
            "schema_version": 24,
            "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
            "input": {"path": "in.arw", "type": "raw"},
            "edits": {"exposure": {"mode": "sensor", "ev": 0.0}},
            "output": {"path": "out.tif", "format": "tiff", "color_space": ")") + csStr + R"("}
        })";
        EditRecipe wideParsed{};
        require(parseEditRecipe(wideRecipe, wideParsed, rErr),
                "4B recipe parser must accept " + csStr + ": " + rErr, __FILE__, __LINE__);
        require(wideParsed.exportColorSpace == csEnum,
                "4B recipe parsed color_space mismatch for " + csStr, __FILE__, __LINE__);
        const Json wideRound = Json::parse(serializeEditRecipe(wideParsed));
        require(wideRound.at("schema_version") == 24 &&
                wideRound.at("output").at("color_space") == csStr,
                "4B serialized recipe color_space mismatch for " + csStr, __FILE__, __LINE__);

        const std::string badDngWide = std::string(R"({
            "schema_version": 24,
            "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
            "input": {"path": "in.arw", "type": "raw"},
            "edits": {"exposure": {"mode": "sensor", "ev": 0.0}},
            "output": {"path": "out.dng", "format": "dng", "color_space": ")") + csStr + R"("}
        })";
        EditRecipe dummyDng{};
        require(!parseEditRecipe(badDngWide, dummyDng, rErr),
                "DNG + non-sRGB recipe must be rejected for " + csStr, __FILE__, __LINE__);
    }

    // v23 rejects format="tiff" and tiff_compression.
    const std::string v23Tiff = R"({
        "schema_version": 23,
        "processing": {"family": "rawlab", "version": 4, "quality": "standard"},
        "input": {"path": "in.arw", "type": "raw"},
        "edits": {"exposure": {"mode": "scene"}},
        "output": {"path": "out.tif", "format": "tiff"}
    })";
    require(!parseEditRecipe(v23Tiff, parsedRecipe, rErr),
            "schema_version 23 must reject output.format=tiff", __FILE__, __LINE__);

    // 5. BatchJournal TIFF roundtrip & v1/v2 compat & sharpening retention.
    batch::BatchJob job;
    job.version = 3;
    job.id = "0123456789abcdef0123456789abcdef";
    job.outputFormat = batch::BatchOutputFormat::Tiff;
    job.tiffCompression = TiffCompression::Lzw;
    job.outputSharpening = batch::BatchOutputSharpening::Standard;
    require(job.effectiveOutputSharpening() == batch::BatchOutputSharpening::Standard,
            "TIFF batch job must retain output sharpening", __FILE__, __LINE__);
    const Json jJson = job.toJson();
    require(jJson.at("output_format") == "tiff" && jJson.at("tiff_compression") == "lzw",
            "BatchJob::toJson TIFF fields mismatch", __FILE__, __LINE__);
    const auto parsedJob = batch::BatchJob::fromJson(jJson);
    require(parsedJob.outputFormat == batch::BatchOutputFormat::Tiff &&
            parsedJob.tiffCompression == TiffCompression::Lzw &&
            parsedJob.exportColorSpace == ExportColorSpace::sRGB,
            "BatchJob::fromJson TIFF roundtrip mismatch", __FILE__, __LINE__);

    Json legacyJobJson = {
        {"version", 2},
        {"id", "0123456789abcdef0123456789abcdef"},
        {"output_format", "tif"},
        {"rows", Json::array()}
    };
    const auto tifAliasJob = batch::BatchJob::fromJson(legacyJobJson);
    require(tifAliasJob.outputFormat == batch::BatchOutputFormat::Tiff &&
            tifAliasJob.tiffCompression == TiffCompression::Deflate,
            "BatchJob tif alias & legacy defaults failed", __FILE__, __LINE__);

    // 6. BatchJournal 4B admission: validate() accepts all valid ExportColorSpace values.
    job.generation = "1";
    job.validate(); // sRGB OK
    for (ExportColorSpace wideCs : {ExportColorSpace::DisplayP3, ExportColorSpace::AdobeRGB, ExportColorSpace::ProPhotoRGB}) {
        auto okJob = job;
        okJob.exportColorSpace = wideCs;
        okJob.validate();
        const auto rtJob = batch::BatchJob::fromJson(okJob.toJson());
        require(rtJob.exportColorSpace == wideCs,
                "BatchJob exportColorSpace roundtrip mismatch", __FILE__, __LINE__);

        batch::BatchFrozenSettings fs;
        fs.outputFormat = batch::BatchOutputFormat::Tiff;
        fs.exportColorSpace = wideCs;
        fs.validate();
    }

    // 7. BatchJournal jpeg_quality persistence, legacy default (95), and effectiveJpegQuality normalization.
    {
        batch::BatchJob jpegJob;
        jpegJob.version = 3;
        jpegJob.settingsMode = batch::BatchSettingsMode::PerTargetFrozen;
        jpegJob.id = "0123456789abcdef0123456789abcdef";
        jpegJob.outputFormat = batch::BatchOutputFormat::Jpeg;
        jpegJob.jpegQuality = 82;
        batch::BatchFrozenSettings rowFs;
        rowFs.ordinal = 0;
        rowFs.inputSha256 = std::string(64, 'a');
        rowFs.outputFormat = batch::BatchOutputFormat::Jpeg;
        rowFs.jpegQuality = 82;
        batch::BatchRow row;
        row.id = "row-0";
        row.inputPath = "/photos/a.arw";
        row.displayName = "a.arw";
        row.frozen = rowFs;
        jpegJob.rows.push_back(row);
        jpegJob.validate();
        const Json jqJson = jpegJob.toJson();
        require(jqJson.at("jpeg_quality") == 82 &&
                jqJson.at("rows")[0].at("frozen").at("jpeg_quality") == 82,
                "BatchJob::toJson jpeg_quality mismatch", __FILE__, __LINE__);
        const auto rtJpeg = batch::BatchJob::fromJson(jqJson);
        require(rtJpeg.jpegQuality == 82 && rtJpeg.rows[0].frozen->jpegQuality == 82,
                "BatchJob::fromJson jpeg_quality roundtrip mismatch", __FILE__, __LINE__);

        // Legacy journal without jpeg_quality defaults to 95.
        require(tifAliasJob.jpegQuality == 95 && tifAliasJob.effectiveJpegQuality() == 95,
                "Legacy batch journal without jpeg_quality must default to 95", __FILE__, __LINE__);

        // Non-JPEG format normalizes effectiveJpegQuality to 95 so per_target_frozen mismatch never fails.
        batch::BatchJob pngJob = jpegJob;
        pngJob.outputFormat = batch::BatchOutputFormat::Png;
        pngJob.jpegQuality = 80;
        pngJob.rows[0].frozen->outputFormat = batch::BatchOutputFormat::Png;
        pngJob.rows[0].frozen->jpegQuality = 95;
        pngJob.validate();
        require(pngJob.effectiveJpegQuality() == 95,
                "PNG effectiveJpegQuality must normalize to 95", __FILE__, __LINE__);

        // Out-of-bounds jpeg_quality must fail validation.
        bool threwBadQ = false;
        try {
            auto badQ = jpegJob;
            badQ.jpegQuality = 101;
            badQ.validate();
        } catch (const batch::BatchJournalError&) {
            threwBadQ = true;
        }
        require(threwBadQ, "Out-of-bounds jpeg_quality must throw BatchJournalError", __FILE__, __LINE__);
    }
}

void testExportPrivacyAllFormatsAndToggles(const TempDir& dir) {
    const fs::path srcJpeg = dir.path / "privacy_src.jpg";
    writeSyntheticJpeg(srcJpeg);

    // 1. Direct XMP packet sanitization across all 4 toggle combinations.
    const auto rawXmp = buildSyntheticXmpBytes();
    for (bool incLoc : {false, true}) {
        for (bool incSer : {false, true}) {
            const auto clean = sony2fuji::sanitizeXmpPacket(rawXmp.data(), rawXmp.size(), incLoc, incSer);
            const std::string s(clean.begin(), clean.end());
            require(s.find("tiff:Orientation=\"1\"") != std::string::npos &&
                    s.find("<tiff:Orientation>1</tiff:Orientation>") != std::string::npos,
                    "sanitizeXmpPacket must keep Orientation=1", __FILE__, __LINE__);
            const bool hasGps = s.find("GPSLatitude") != std::string::npos || s.find("GPSLongitude") != std::string::npos;
            const bool hasSerials = s.find("AUX-SN-123") != std::string::npos ||
                s.find("AUX-LENS-456") != std::string::npos ||
                s.find("EXIFEX-BODY-123") != std::string::npos ||
                s.find("EXIFEX-LENS-456") != std::string::npos;
            require(hasGps == incLoc, "sanitizeXmpPacket GPS visibility mismatch", __FILE__, __LINE__);
            require(hasSerials == incSer, "sanitizeXmpPacket serial visibility mismatch", __FILE__, __LINE__);
        }
    }

    // 2. writeTiff16 across all 4 privacy combinations + session_render TIFF / DNG.
    constexpr uint32_t W = 8, H = 8;
    const std::vector<float> px(W * H * 3u, 0.35f);

    for (bool incLoc : {false, true}) {
        for (bool incSer : {false, true}) {
            const fs::path tifOut = dir.path /
                ("privacy_" + std::to_string(int(incLoc)) + "_" + std::to_string(int(incSer)) + ".tif");
            TiffWriteOptions opts;
            opts.metadataSourcePath = srcJpeg;
            opts.includeLocation = incLoc;
            opts.includeSerialNumbers = incSer;
            require(writeTiff16(tifOut, W, H, px.data(), opts) == TiffWriteStatus::Ok,
                    "writeTiff16 privacy test failed", __FILE__, __LINE__);

            TIFF* tif = TIFFOpen(tifOut.u8string().c_str(), "r");
            require(tif != nullptr, "TIFFOpen privacy test failed", __FILE__, __LINE__);
            uint64_t gpsOff = 0, exifOff = 0;
            const bool hasGpsIfd = TIFFGetField(tif, TIFFTAG_GPSIFD, &gpsOff) == 1 && gpsOff != 0;
            require(hasGpsIfd == incLoc, "TIFF GPSIFD privacy toggle mismatch", __FILE__, __LINE__);
            require(TIFFGetField(tif, TIFFTAG_EXIFIFD, &exifOff) == 1 && exifOff != 0 &&
                    TIFFReadEXIFDirectory(tif, exifOff) == 1, "TIFF ExifIFD readable", __FILE__, __LINE__);
            char* bodySn = nullptr;
            char* lensSn = nullptr;
            char* owner = nullptr;
            const bool hasBodySn = TIFFGetField(tif, EXIFTAG_BODYSERIALNUMBER, &bodySn) == 1 && bodySn != nullptr;
            const bool hasLensSn = TIFFGetField(tif, EXIFTAG_LENSSERIALNUMBER, &lensSn) == 1 && lensSn != nullptr;
            const bool hasOwner =
#ifdef EXIFTAG_CAMERAOWNERNAME
                TIFFGetField(tif, EXIFTAG_CAMERAOWNERNAME, &owner) == 1 && owner != nullptr;
#else
                false;
            (void)owner;
#endif
            require(hasBodySn == incSer && hasLensSn == incSer && hasOwner == incSer,
                    "TIFF ExifIFD serial/owner privacy toggle mismatch", __FILE__, __LINE__);
            TIFFClose(tif);
        }
    }

    // 3. C FFI session_render_committed TIFF (all 4 combos) & Rendered DNG (always clean even when flags = both).
    sony2fuji_session* session = nullptr;
    require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK && session != nullptr,
            "session create failed", __FILE__, __LINE__);
    sony2fuji_gpu_config offGpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(offGpu), SONY2FUJI_GPU_OFF};
    require(sony2fuji_session_set_gpu_config(session, &offGpu) == SONY2FUJI_STATUS_OK,
            "session gpu off failed", __FILE__, __LINE__);
    const std::string srcJpegStr = srcJpeg.string();
    std::vector<uint8_t> rgba(16 * 16 * 4u, 255);
    for (uint32_t flags : {
        uint32_t{SONY2FUJI_METADATA_PRIVACY_NONE},
        uint32_t{SONY2FUJI_METADATA_PRIVACY_INCLUDE_LOCATION},
        uint32_t{SONY2FUJI_METADATA_PRIVACY_INCLUDE_SERIAL_NUMBERS},
        uint32_t{SONY2FUJI_METADATA_PRIVACY_INCLUDE_LOCATION | SONY2FUJI_METADATA_PRIVACY_INCLUDE_SERIAL_NUMBERS}}) {
        const fs::path ffiTif = dir.path / ("ffi_" + std::to_string(flags) + ".tif");
        const std::string ffiTifStr = ffiTif.string();
        const Json tiffRecipeJson = {
            {"schema_version", 24},
            {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
            {"input", {{"path", srcJpegStr}, {"type", "raster"}}},
            {"edits", {{"exposure", {{"mode", "sensor"}, {"ev", 0.0}}}}},
            {"output", {
                {"path", ffiTifStr},
                {"format", "tiff"},
                {"tiff_compression", "deflate"},
                {"color_space", "srgb"},
                {"size", {{"mode", "native"}}},
            }},
        };
        const std::string tiffRecipe = tiffRecipeJson.dump();
        require(sony2fuji_apply_params(session, tiffRecipe.c_str()) == SONY2FUJI_STATUS_OK,
                "FFI TIFF apply_params failed", __FILE__, __LINE__);
        sony2fuji_render_options_v1 ro{};
        ro.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        ro.struct_size = sizeof(ro);
        ro.input_path = srcJpegStr.c_str();
        ro.intent = SONY2FUJI_INTENT_FINAL;
        ro.size_mode = SONY2FUJI_SIZE_NATIVE;
        ro.output_target = SONY2FUJI_TARGET_FILE;
        ro.output_format = SONY2FUJI_OUTPUT_TIFF;
        ro.output_path = ffiTifStr.c_str();
        ro.metadata_privacy_flags = flags;
        ro.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        ro.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
        ro.input_pixels = rgba.data();
        ro.input_width = 16;
        ro.input_height = 16;
        ro.input_color_space = SONY2FUJI_COLOR_SRGB;
        require(sony2fuji_session_render_committed(session, &ro, nullptr, nullptr) == SONY2FUJI_STATUS_OK,
                "FFI TIFF privacy render failed", __FILE__, __LINE__);
        TIFF* tif = TIFFOpen(ffiTif.u8string().c_str(), "r");
        require(tif != nullptr, "FFI TIFF open failed", __FILE__, __LINE__);
        uint64_t gpsOff = 0, exifOff = 0;
        const bool hasGps = TIFFGetField(tif, TIFFTAG_GPSIFD, &gpsOff) == 1 && gpsOff != 0;
        require(hasGps == ((flags & SONY2FUJI_METADATA_PRIVACY_INCLUDE_LOCATION) != 0),
                "FFI TIFF GPS privacy mismatch", __FILE__, __LINE__);
        require(TIFFGetField(tif, TIFFTAG_EXIFIFD, &exifOff) == 1 && exifOff != 0 &&
                TIFFReadEXIFDirectory(tif, exifOff) == 1, "FFI TIFF ExifIFD readable", __FILE__, __LINE__);
        char* bodySn = nullptr;
        const bool hasBodySn = TIFFGetField(tif, EXIFTAG_BODYSERIALNUMBER, &bodySn) == 1 && bodySn != nullptr;
        require(hasBodySn == ((flags & SONY2FUJI_METADATA_PRIVACY_INCLUDE_SERIAL_NUMBERS) != 0),
                "FFI TIFF serial privacy mismatch", __FILE__, __LINE__);
        TIFFClose(tif);
    }

    // Rendered DNG must NEVER carry GPS or serials even if both flags are set!
    const fs::path ffiDng = dir.path / "ffi_rendered.dng";
    const std::string ffiDngStr = ffiDng.string();
    const Json dngRecipeJson = {
        {"schema_version", 24},
        {"processing", {{"family", "rawlab"}, {"version", 4}, {"quality", "standard"}}},
        {"input", {{"path", srcJpegStr}, {"type", "raster"}}},
        {"edits", {{"exposure", {{"mode", "sensor"}, {"ev", 0.0}}}}},
        {"output", {
            {"path", ffiDngStr},
            {"format", "dng"},
            {"size", {{"mode", "native"}}},
        }},
    };
    const std::string dngRecipe = dngRecipeJson.dump();
    require(sony2fuji_apply_params(session, dngRecipe.c_str()) == SONY2FUJI_STATUS_OK,
            "FFI DNG apply_params failed", __FILE__, __LINE__);
    sony2fuji_render_options_v1 dngRo{};
    dngRo.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    dngRo.struct_size = sizeof(dngRo);
    dngRo.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    dngRo.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
    dngRo.input_pixels = rgba.data();
    dngRo.input_width = 16;
    dngRo.input_height = 16;
    dngRo.input_color_space = SONY2FUJI_COLOR_SRGB;
    dngRo.input_path = srcJpegStr.c_str();
    dngRo.intent = SONY2FUJI_INTENT_FINAL;
    dngRo.size_mode = SONY2FUJI_SIZE_NATIVE;
    dngRo.output_target = SONY2FUJI_TARGET_FILE;
    dngRo.output_format = SONY2FUJI_OUTPUT_DNG;
    dngRo.output_path = ffiDngStr.c_str();
    dngRo.metadata_privacy_flags =
        SONY2FUJI_METADATA_PRIVACY_INCLUDE_LOCATION | SONY2FUJI_METADATA_PRIVACY_INCLUDE_SERIAL_NUMBERS;
    require(sony2fuji_session_render_committed(session, &dngRo, nullptr, nullptr) == SONY2FUJI_STATUS_OK,
            "FFI Rendered DNG privacy render failed", __FILE__, __LINE__);
    const auto dngBytes = readFileBytes(ffiDng);
    const std::string dngStr(dngBytes.begin(), dngBytes.end());
    require(dngStr.find("BODY-SN-123") == std::string::npos &&
            dngStr.find("LENS-SN-456") == std::string::npos &&
            dngStr.find("Fixture Owner") == std::string::npos,
            "Rendered DNG must strip serial/owner strings even when opt-in flags are set", __FILE__, __LINE__);
    TIFF* dng = TIFFOpen(ffiDng.u8string().c_str(), "r");
    require(dng != nullptr, "FFI Rendered DNG open failed", __FILE__, __LINE__);
    uint64_t dngGpsOff = 0;
    require(TIFFGetField(dng, TIFFTAG_GPSIFD, &dngGpsOff) == 0 || dngGpsOff == 0,
            "Rendered DNG must never contain GPSIFD", __FILE__, __LINE__);
    TIFFClose(dng);
    sony2fuji_session_destroy(session);

    // 4. BatchJob privacy defaults + JSON roundtrip + rendered_dng clamp.
    batch::BatchJob privacyJob;
    privacyJob.id = "0123456789abcdef0123456789abcde0";
    privacyJob.generation = "1";
    privacyJob.outputFormat = batch::BatchOutputFormat::Jpeg;
    batch::BatchRow row;
    row.id = "row-1";
    row.inputPath = srcJpeg.string();
    row.displayName = "privacy_src.jpg";
    privacyJob.rows.push_back(row);
    require(!privacyJob.includeLocation && !privacyJob.includeSerialNumbers,
            "BatchJob privacy toggles must default to false", __FILE__, __LINE__);
    privacyJob.includeLocation = true;
    privacyJob.includeSerialNumbers = true;
    privacyJob.validate();
    const auto rtPrivacy = batch::BatchJob::fromJson(privacyJob.toJson());
    require(rtPrivacy.includeLocation && rtPrivacy.includeSerialNumbers,
            "BatchJob privacy flags failed JSON round-trip", __FILE__, __LINE__);
    auto dngJob = privacyJob;
    dngJob.outputFormat = batch::BatchOutputFormat::RenderedDng;
    dngJob.validate();
    const auto rtDng = batch::BatchJob::fromJson(dngJob.toJson());
    require(!rtDng.includeLocation && !rtDng.includeSerialNumbers,
            "BatchJob rendered_dng must serialize privacy flags as false", __FILE__, __LINE__);
}

void testTiffAvailableMemoryHintAndPendingTrim() {
    struct Cleanup { ~Cleanup() { clearAndroidMemoryHint(); } } cleanup;
    clearAndroidMemoryHint();

    AndroidMemoryHint hint;
    hint.valid = true;
    hint.availMemBytes = 356ULL << 20;
    hint.thresholdBytes = 256ULL << 20;
    hint.totalMemBytes = 4ULL << 30;
    hint.lowMemory = false;
    hint.trimLevel = 10; // RUNNING_LOW -> 50% of 100 MiB = 50 MiB
    setAndroidMemoryHint(hint);
    const auto fromHint = queryProcessAvailableMemoryBytes();
    require(fromHint.has_value() && *fromHint == (50ULL << 20),
            "TIFF queryProcessAvailableMemoryBytes must honor explicit Android hint + trimLevel", __FILE__, __LINE__);

    clearAndroidMemoryHint();
    setAndroidMemoryTrimLevel(80); // TRIM_MEMORY_COMPLETE before any full hint -> 0
    const auto fromPending = queryProcessAvailableMemoryBytes();
    require(fromPending.has_value() && *fromPending == 0ULL,
            "TIFF queryProcessAvailableMemoryBytes must return 0 on pending TRIM_MEMORY_COMPLETE before any full hint",
            __FILE__, __LINE__);
}

} // namespace

int main() {
    try {
        TempDir dir;
        testLosslessDeflateAndLzwRoundtripAndTags(dir);
        testMetadataExtractionContainers(dir);
        testClassicTiff4GbGuardsAndOomAndCancel(dir);
        testCorePipelineFfiTlvRecipeAnd4AAdmission(dir);
        testExportPrivacyAllFormatsAndToggles(dir);
        testTiffAvailableMemoryHintAndPendingTrim();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "tiff_encoder_tests failed: " << e.what() << "\n";
        return 1;
    } catch (...) {
        std::cerr << "tiff_encoder_tests failed with unknown exception\n";
        return 1;
    }
}

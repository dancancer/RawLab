#include "codecs/hdr/jpeg_mpf.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {
using Bytes = std::vector<uint8_t>;

void put(Bytes& bytes, size_t offset, uint32_t value, size_t width, bool littleEndian = true) {
    for (size_t index = 0; index < width; ++index) {
        bytes[offset + index] = static_cast<uint8_t>(value >> (8 * (littleEndian ? index : width - 1 - index)));
    }
}

Bytes jpeg(uint16_t width = 5184, uint16_t height = 3888) {
    Bytes bytes {0xff, 0xd8, 0xff, 0xc0, 0, 17, 8, 0, 0, 0, 0, 3, 1, 0x21, 0, 2, 0x11, 1, 3, 0x11, 1,
                 0xff, 0xda, 0, 12, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0,
                 1, 2, 0xff, 0, 3, 0xff, 0xd0, 4, 0xff, 0xd9};
    put(bytes, 7, height, 2, false);
    put(bytes, 9, width, 2, false);
    return bytes;
}

struct Fixture {
    Bytes bytes;
    size_t primaryEnd = 0;
    std::vector<size_t> thumbnailStarts;
};

Bytes makeAppSegment(uint8_t marker, const std::string& payload) {
    Bytes seg;
    seg.push_back(0xff);
    seg.push_back(marker);
    const auto len = static_cast<uint16_t>(payload.size() + 2);
    seg.push_back(static_cast<uint8_t>(len >> 8));
    seg.push_back(static_cast<uint8_t>(len & 0xff));
    seg.insert(seg.end(), payload.begin(), payload.end());
    return seg;
}

Fixture makeMpf(uint32_t attributes = 0xa0030000, std::vector<uint32_t> types = {0x010002},
                bool littleEndian = true, bool vendorTail = false, uint16_t thumbnailWidth = 480,
                const Bytes& primaryExtra = {}, const Bytes& auxExtra = {}) {
    Bytes bytes(2 + 4 + 54 + (types.size() + 1) * 16);
    bytes[0] = 0xff; bytes[1] = 0xd8; bytes[2] = 0xff; bytes[3] = 0xe2;
    put(bytes, 4, static_cast<uint32_t>(bytes.size() - 4), 2, false);
    bytes[6] = 'M'; bytes[7] = 'P'; bytes[8] = 'F';
    bytes[10] = bytes[11] = littleEndian ? 'I' : 'M';
    auto word = [&](size_t p, uint16_t value) { put(bytes, p, value, 2, littleEndian); };
    auto number = [&](size_t p, uint32_t value) { put(bytes, p, value, 4, littleEndian); };
    word(12, 42); number(14, 8); word(18, 3);
    word(20, 0xb000); word(22, 7); number(24, 4);
    bytes[28] = '0'; bytes[29] = '1'; bytes[30] = '0'; bytes[31] = '0';
    word(32, 0xb001); word(34, 4); number(36, 1); number(40, static_cast<uint32_t>(types.size() + 1));
    word(44, 0xb002); word(46, 7); number(48, static_cast<uint32_t>((types.size() + 1) * 16)); number(52, 50);

    auto primary = jpeg();
    if (!primaryExtra.empty()) {
        primary.insert(primary.begin() + 2, primaryExtra.begin(), primaryExtra.end());
    }
    auto thumbnail = jpeg(thumbnailWidth, 360);
    if (!auxExtra.empty()) {
        thumbnail.insert(thumbnail.begin() + 2, auxExtra.begin(), auxExtra.end());
    }
    bytes.insert(bytes.end(), primary.begin() + 2, primary.end());
    const size_t primaryEnd = bytes.size();
    number(60, attributes); number(64, static_cast<uint32_t>(primaryEnd)); word(72, 2);
    if (types.size() == 2) word(74, 3);
    std::vector<size_t> starts;
    for (size_t index = 0; index < types.size(); ++index) {
        bytes.insert(bytes.end(), 17, 0x31);
        starts.push_back(bytes.size());
        const size_t entry = 76 + index * 16;
        number(entry, 0x40000000 | types[index]);
        number(entry + 4, static_cast<uint32_t>(thumbnail.size()));
        number(entry + 8, static_cast<uint32_t>(bytes.size() - 10));
        bytes.insert(bytes.end(), thumbnail.begin(), thumbnail.end());
    }
    if (vendorTail) {
        bytes.insert(bytes.end(), {0xdc, 0xff, 0x00, 0x36, 0x73});
        bytes.insert(bytes.end(), 396, 0x2a);
    }
    return {std::move(bytes), primaryEnd, std::move(starts)};
}

class TestFile {
public:
    TestFile() : path_(fs::temp_directory_path() / ("rawlab-mpf-test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".jpg")) {}
    ~TestFile() {
        std::error_code error;
        fs::remove(path_, error);
    }

    void expect(const Bytes& bytes, int expected, const char* description) const {
        write(bytes);
        const int actual = sony2fuji::inspectSdrJpegMpf(path_);
        if (actual != expected) {
            throw std::runtime_error(std::string(description) + " expected " +
                std::to_string(expected) + " got " + std::to_string(actual));
        }
        const int actualMemory = sony2fuji::inspectSdrJpegMpf(bytes.data(), bytes.size());
        if (actualMemory != expected) {
            throw std::runtime_error(std::string(description) + " (memory) expected " +
                std::to_string(expected) + " got " + std::to_string(actualMemory));
        }
    }

    void expectGainMapAllowed(const Bytes& bytes, int expected, bool expectedGainMap, const char* description) const {
        write(bytes);
        bool gainMap = !expectedGainMap;
        const int actual = sony2fuji::inspectSdrJpegMpf(path_, &gainMap);
        if (actual != expected || (expected >= 0 && gainMap != expectedGainMap)) {
            throw std::runtime_error(std::string(description) + " (gain map allowed) expected " +
                std::to_string(expected) + " got " + std::to_string(actual));
        }
    }

private:
    void write(const Bytes& bytes) const {
        std::ofstream file(path_, std::ios::binary);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        file.close();
        if (!file) throw std::runtime_error("could not write JPEG fixture");
    }

    fs::path path_;
};
}

int main(int argc, char** argv) {
    try {
        const TestFile test;
        test.expect(makeMpf(0x80030000, {0x010002}, true, true, 1440).bytes, 2,
                    "Panasonic-style JPEG without representative bit and with a vendor trailer");
        test.expect(makeMpf(0x80030000).bytes, 2, "representative flag is optional independently of trailer");
        test.expect(makeMpf(0xa0030000, {0x010002}, true, true).bytes, 2, "MPF accepts a non-JPEG trailer");
        auto withoutIndex = jpeg();
        test.expect(withoutIndex, 0, "ordinary single JPEG has no MPF index");
        withoutIndex.insert(withoutIndex.begin() + 2, {0xff, 0xe2, 0, 6, 'M', 'P', 'F', 0});
        test.expect(withoutIndex, -1, "MPF declaration without an index");
        for (const bool littleEndian : {false, true}) {
            test.expect(makeMpf(0xa0030000, {0x010001}, littleEndian).bytes, 2, "VGA thumbnail in either byte order");
            test.expect(makeMpf(0xa0030000, {0x010002}, littleEndian).bytes, 2, "HD thumbnail in either byte order");
            test.expect(makeMpf(0xa0030000, {0x010002, 0x010001}, littleEndian).bytes, 3, "both thumbnail classes");
            auto shifted = makeMpf(0xa0030000, {0x010002}, littleEndian);
            constexpr size_t shift = 9;
            shifted.bytes.insert(shifted.bytes.begin() + 2, {0xff, 0xe1, 0, 7, 'E', 'x', 'i', 'f', 0});
            put(shifted.bytes, 64 + shift, static_cast<uint32_t>(shifted.primaryEnd + shift), 4, littleEndian);
            test.expect(shifted.bytes, 2, "MPEntry offsets remain relative to a relocated TIFF header");
            auto badOffset = shifted.bytes;
            put(badOffset, 84 + shift,
                static_cast<uint32_t>(shifted.thumbnailStarts.front() + shift), 4, littleEndian);
            test.expect(badOffset, -1, "absolute auxiliary offset is not a TIFF-relative offset");
            auto badCount = shifted.bytes;
            put(badCount, 18 + shift, 8, 2, littleEndian);
            test.expect(badCount, -1, "IFD entry count extends past APP2");
            auto badTableSize = shifted.bytes;
            put(badTableSize, 48 + shift, 31, 4, littleEndian);
            test.expect(badTableSize, -1, "MPEntry byte count must match the number of images");
        }
        for (uint32_t type : {0x050000u, 0x020001u, 0x020002u}) {
            test.expect(makeMpf(0xa0030000, {type}).bytes, -1, "gain map, panorama, or stereo auxiliary image");
        }
        test.expect(makeMpf(0xa0030000, {0u}).bytes, 2, "OEM/watermark undefined auxiliary type (0x000000)");
        test.expect(makeMpf(0x00000000, {0u}).bytes, 2, "unspecified primary type without parent/representative flags");
        test.expect(makeMpf(0xa0030000, {0x010002, 0x010002}).bytes, 3, "duplicate thumbnail class is allowed");
        test.expect(makeMpf(0xa0030000, {0x010002}, true, false, 2000).bytes, 2, "high-res thumbnail above 1920px is allowed");
        test.expect(makeMpf(0xa0030000, {}).bytes, 1, "single-entry MPF index is allowed");
        test.expect(makeMpf(0xa0030000, {0x010002, 0x010001, 0u}).bytes, 4, "more than 3 MPF images are allowed");

        const auto valid = makeMpf();
        auto expectStatus = [&](size_t offset, uint32_t value, size_t width, int expected, const char* description) {
            auto bytes = valid.bytes;
            put(bytes, offset, value, width);
            test.expect(bytes, expected, description);
        };
        auto malformed = [&](size_t offset, uint32_t value, size_t width, const char* description) {
            expectStatus(offset, value, width, -1, description);
        };
        malformed(40, 1, 4, "MPEntry byte count disagrees with image count 1");
        malformed(40, 4, 4, "MPEntry byte count disagrees with image count 4");
        malformed(84, UINT32_MAX, 4, "thumbnail starts beyond EOF");
        malformed(84, static_cast<uint32_t>(valid.primaryEnd - 11), 4, "overlapping JPEG ranges");
        malformed(64, 0, 4, "zero primary length");
        malformed(64, 3, 4, "primary length shorter than minimum JPEG");
        malformed(52, UINT32_MAX, 4, "MPEntry table outside APP2");
        expectStatus(56, 50, 4, 2, "MP Attribute IFD next-IFD pointer is allowed");
        expectStatus(60, 0x20030000, 4, 2, "primary without dependent-parent flag is allowed");
        expectStatus(60, 0xc0030000, 4, 2, "primary with extra attribute bits is allowed");
        expectStatus(76, 0x00010002, 4, 2, "auxiliary without dependent-child flag is allowed");
        expectStatus(72, 1, 2, 2, "non-standard dependency1 field is ignored");
        expectStatus(72, 2u << 16, 4, 2, "non-standard dependency2 field is ignored");
        malformed(valid.thumbnailStarts.front(), 0, 1, "thumbnail has no SOI");
        malformed(valid.bytes.size() - 1, 0, 1, "thumbnail has no EOI");
        test.expect(Bytes(valid.bytes.begin(), valid.bytes.end() - 3), -1, "truncated thumbnail");
        test.expect(Bytes(valid.bytes.begin(), valid.bytes.begin() + 50), -1, "truncated MPF segment");

        auto paddedAux = valid.bytes;
        paddedAux.insert(paddedAux.end(), 64, 0x00);
        put(paddedAux, 80, static_cast<uint32_t>(paddedAux.size() - valid.thumbnailStarts.front()), 4);
        test.expect(paddedAux, 2, "auxiliary JPEG with 64-byte DMA trailing zero padding is allowed");

        const std::string xmpPrefix = std::string("http://ns.adobe.com/xap/1.0/") + '\0';
        const auto appleAuxXmp = makeAppSegment(0xe1,
            xmpPrefix + "<rdf:Description xmlns:HDRGainMap=\"http://ns.apple.com/HDRGainMap/1.0/\" HDRGainMap:HDRGainMapVersion=\"131072\"/>");
        test.expect(makeMpf(0xa0030000, {0u}, true, false, 480, {}, appleAuxXmp).bytes, -1,
            "type-0 MPF auxiliary carrying Apple HDRGainMap XMP must be rejected");
        const auto hdrgmAuxXmp = makeAppSegment(0xe1,
            xmpPrefix + "<rdf:Description xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" hdrgm:Version=\"1.0\"/>");
        test.expect(makeMpf(0xa0030000, {0u}, true, false, 480, {}, hdrgmAuxXmp).bytes, -1,
            "type-0 MPF auxiliary carrying Adobe/UltraHDR hdrgm XMP must be rejected");
        const auto isoAuxApp2 = makeAppSegment(0xe2, std::string("urn:iso:std:iso:ts:21496:-1") + '\0' + "payload");
        test.expect(makeMpf(0xa0030000, {0u}, true, false, 480, {}, isoAuxApp2).bytes, -1,
            "type-0 MPF auxiliary carrying ISO 21496-1 APP2 must be rejected");
        const auto gcontainerPrimaryXmp = makeAppSegment(0xe1,
            xmpPrefix + "<rdf:Description xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\" Item:Semantic=\"GainMap\"/>");
        test.expect(makeMpf(0xa0030000, {0u}, true, false, 480, gcontainerPrimaryXmp, {}).bytes, -1,
            "MPF primary carrying GContainer Item:Semantic=\"GainMap\" XMP with auxiliary JPEG must be rejected");
        test.expect(makeMpf(0xa0030000, {}, true, false, 480, gcontainerPrimaryXmp, {}).bytes, 1,
            "single-entry MPF with orphan primary GainMap XMP and no auxiliary image is allowed");
        test.expectGainMapAllowed(makeMpf().bytes, 2, false, "ordinary thumbnail");
        test.expectGainMapAllowed(makeMpf(0xa0030000, {0x050000u}).bytes, 2, true, "gain-map type");
        test.expectGainMapAllowed(makeMpf(0xa0030000, {0u}, true, false, 480, {}, isoAuxApp2).bytes, 2, true,
            "gain map declared by the auxiliary image");
        test.expectGainMapAllowed(makeMpf(0xa0030000, {0u}, true, false, 480, gcontainerPrimaryXmp, {}).bytes, 2, true,
            "gain map declared by the primary image");
        for (uint32_t type : {0x020001u, 0x020002u}) {
            test.expectGainMapAllowed(makeMpf(0xa0030000, {type}).bytes, -1, false, "panorama or stereo auxiliary image");
        }
        {
            auto broken = makeMpf(0xa0030000, {0x050000u}, true, false, 480, gcontainerPrimaryXmp, isoAuxApp2);
            test.expectGainMapAllowed(Bytes(broken.bytes.begin(), broken.bytes.end() - 3), -1, false, "truncated gain map");
            put(broken.bytes, 84, UINT32_MAX, 4);
            test.expectGainMapAllowed(broken.bytes, -1, false, "gain map starts beyond EOF");
            put(broken.bytes, 48, 31, 4);
            test.expectGainMapAllowed(broken.bytes, -1, false, "gain-map JPEG with a malformed index");
        }
        {
            const auto gainMapMpf = makeMpf(0xa0030000, {0x050000u});
            test.expect(Bytes(gainMapMpf.bytes.begin(), gainMapMpf.bytes.begin() + static_cast<std::ptrdiff_t>(gainMapMpf.primaryEnd)), 0,
                "MPF primary whose GainMap tail was completely stripped at primary EOI is allowed as single-stream SDR");
        }

        const auto appleFixture = fs::path(__FILE__).parent_path() / "fixtures" / "hdr" / "apple-legacy-macos26.jpg";
        if (!fs::exists(appleFixture)) {
            throw std::runtime_error("missing apple-legacy-macos26.jpg HDR fixture");
        }
        if (sony2fuji::inspectSdrJpegMpf(appleFixture) != -1) {
            throw std::runtime_error("apple-legacy-macos26.jpg HDR gain-map JPEG must be rejected by SDR MPF validator");
        }

        auto appended = valid.bytes;
        const auto unindexed = jpeg(4, 3);
        appended.insert(appended.end(), unindexed.begin(), unindexed.end());
        test.expect(appended, 2, "unindexed trailing JPEG after MPF ranges is allowed");
        auto duplicate = valid.bytes;
        duplicate.insert(duplicate.begin() + 2, valid.bytes.begin() + 2, valid.bytes.begin() + 92);
        test.expect(duplicate, -1, "duplicate MPF index");
        auto declaredPastEoi = valid.bytes;
        put(declaredPastEoi, 64, static_cast<uint32_t>(valid.primaryEnd + 2), 4);
        declaredPastEoi[valid.primaryEnd] = 0x00;
        declaredPastEoi[valid.primaryEnd + 1] = 0x00;
        test.expect(declaredPastEoi, 2, "primary EOI padding within indexed range is allowed");

        // Regression: EXIF scrubbers (e.g. WeChat) shrink or grow APP1 before APP2(MPF) without
        // updating Image 0's declared size, while auxiliary TIFF-relative offsets remain exact.
        {
            auto shrunkApp1 = valid.bytes;
            const auto exifBefore = makeAppSegment(0xe1, std::string("Exif\0\0", 6) + std::string(120, 'A'));
            shrunkApp1.insert(shrunkApp1.begin() + 2, exifBefore.begin(), exifBefore.end());
            const size_t shift = exifBefore.size();
            put(shrunkApp1, 64 + shift, static_cast<uint32_t>(valid.primaryEnd + shift), 4);
            test.expect(shrunkApp1, 2, "baseline MPF with large APP1 before MPF");

            const auto exifAfter = makeAppSegment(0xe1, std::string("Exif\0\0", 6) + std::string(20, 'A'));
            shrunkApp1.erase(shrunkApp1.begin() + 2, shrunkApp1.begin() + 2 + static_cast<std::ptrdiff_t>(shift));
            shrunkApp1.insert(shrunkApp1.begin() + 2, exifAfter.begin(), exifAfter.end());
            test.expect(shrunkApp1, 2, "shrunk APP1 leaving stale Image 0 size overlapping auxiliary is allowed");

            auto stalePastEof = valid.bytes;
            put(stalePastEof, 64, static_cast<uint32_t>(stalePastEof.size() + 4096), 4);
            test.expect(stalePastEof, 2, "stale Image 0 size exceeding fileSize is allowed when real EOI and auxiliaries are valid");

            auto grownApp1 = valid.bytes;
            grownApp1.insert(grownApp1.begin() + 2, exifAfter.begin(), exifAfter.end());
            test.expect(grownApp1, 2, "grown APP1 leaving real primary EOI past stale Image 0 size is allowed");

            auto missingPrimaryEoi = valid.bytes;
            missingPrimaryEoi[valid.primaryEnd - 2] = 0x00;
            missingPrimaryEoi[valid.primaryEnd - 1] = 0x00;
            test.expect(missingPrimaryEoi, -1, "primary missing EOI must still be rejected");

            auto twoAux = makeMpf(0xa0030000, {0x010002, 0x010001});
            put(twoAux.bytes, 76 + 16 + 8, static_cast<uint32_t>(twoAux.thumbnailStarts[0] - 10), 4);
            test.expect(twoAux.bytes, -1, "overlapping auxiliary JPEG ranges must still be rejected");

            auto chunked = makeMpf(0xa0030000, {0x010002});
            const size_t eoiPos = chunked.primaryEnd - 2;
            const size_t targetFirstBoundary = 65535;
            const size_t padBeforeFirstBoundary = targetFirstBoundary - eoiPos;
            Bytes scanPad(padBeforeFirstBoundary, 0x55);
            scanPad.push_back(0xff);
            scanPad.push_back(0x00);
            scanPad.insert(scanPad.end(), 65534, 0x77);
            scanPad.push_back(0xff);
            scanPad.push_back(0xd0);
            scanPad.insert(scanPad.end(), 65534, 0x33);
            chunked.bytes.insert(chunked.bytes.begin() + static_cast<std::ptrdiff_t>(eoiPos), scanPad.begin(), scanPad.end());
            const uint32_t newPrimaryEnd = static_cast<uint32_t>(chunked.primaryEnd + scanPad.size());
            const uint32_t newAuxOffset = static_cast<uint32_t>(chunked.thumbnailStarts[0] + scanPad.size() - 10);
            put(chunked.bytes, 64, newPrimaryEnd, 4);
            put(chunked.bytes, 84, newAuxOffset, 4);
            test.expect(chunked.bytes, 2, "multi-chunk MPF scan with stuffed 0xFF00, RST0, and EOI straddling 64 KiB boundaries");
        }

        if (argc > 1 && sony2fuji::inspectSdrJpegMpf(fs::u8path(argv[1])) != 2) {
            throw std::runtime_error("reported JPEG should contain an accepted MPF thumbnail");
        }
        std::cout << "PASS shared JPEG MPF validation\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}

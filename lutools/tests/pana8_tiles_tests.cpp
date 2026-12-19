#include <libraw/libraw.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void putU16(std::vector<uint8_t>& buf, size_t off, uint16_t v) {
    buf[off] = uint8_t(v & 0xffu);
    buf[off + 1] = uint8_t((v >> 8) & 0xffu);
}

void putU32(std::vector<uint8_t>& buf, size_t off, uint32_t v) {
    buf[off] = uint8_t(v & 0xffu);
    buf[off + 1] = uint8_t((v >> 8) & 0xffu);
    buf[off + 2] = uint8_t((v >> 16) & 0xffu);
    buf[off + 3] = uint8_t((v >> 24) & 0xffu);
}

void appendU16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(uint8_t(v & 0xffu));
    buf.push_back(uint8_t((v >> 8) & 0xffu));
}

void appendU32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(uint8_t(v & 0xffu));
    buf.push_back(uint8_t((v >> 8) & 0xffu));
    buf.push_back(uint8_t((v >> 16) & 0xffu));
    buf.push_back(uint8_t((v >> 24) & 0xffu));
}

uint8_t revByte(uint8_t b) {
    uint8_t r = 0;
    for (int i = 0; i < 8; ++i) {
        r = uint8_t((r << 1) | (b & 1u));
        b >>= 1;
    }
    return r;
}

// Encodes a tile whose decoded 16-bit samples are all equal to `value` (512..1023)
// using code `0` (len 1 -> delta 0) and code `10` (len 2, huff_index 10 -> +10-bit value).
std::vector<uint8_t> encodeConstantTile(uint16_t width, uint16_t height, uint16_t value, uint32_t& outBits) {
    require(value >= 512 && value <= 1023, "synthetic tile value must fit 10-bit positive code");
    std::vector<uint8_t> bits;
    uint8_t cur = 0;
    int fill = 0;
    auto pushBit = [&](uint32_t b) {
        cur = uint8_t((cur << 1) | (b & 1u));
        if (++fill == 8) {
            bits.push_back(cur);
            cur = 0;
            fill = 0;
        }
    };
    auto pushBits = [&](uint32_t v, int n) {
        for (int i = n - 1; i >= 0; --i) pushBit((v >> i) & 1u);
    };

    const uint32_t totalSamples = uint32_t(width) * uint32_t(height);
    require(totalSamples >= 4, "synthetic tile needs at least one 2x2 quad");
    // Seed all 4 Bayer positions of the first 2x2 quad; subsequent quads emit delta 0.
    for (int i = 0; i < 4; ++i) {
        pushBits(0b10u, 2);
        pushBits(value, 10);
    }
    for (uint32_t i = 4; i < totalSamples; ++i) pushBit(0);
    if (fill > 0) bits.push_back(uint8_t(cur << (8 - fill)));
    // DecodeC8 prefetches the next 64-bit word on every sample, so include trailing padding in csize.
    while (bits.size() < 24 || (bits.size() % 8) != 0) bits.push_back(0);
    bits.resize(bits.size() + 16, 0);
    outBits = uint32_t(bits.size() * 8);
    // Match pana8 invertBits(): bit-reverse each byte (it places byte 0 in the MSB of the uint64 word).
    for (uint8_t& b : bits) b = revByte(b);
    return bits;
}

struct TileSpec {
    uint16_t left = 0;
    uint16_t top = 0;
    uint16_t packedTop = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t value = 512;
    uint32_t offsetOverride = 0;
    bool useOffsetOverride = false;
};

struct Rw2Options {
    uint16_t rawWidth = 0;
    uint16_t rawHeight = 0;
    uint16_t cols = 0;
    uint16_t rows = 0;
    std::vector<TileSpec> tiles;
    bool overrideCount47 = false;
    uint16_t count47 = 0;
    bool wideTileTags = false;
};

std::vector<uint8_t> buildSyntheticRw2(const Rw2Options& opt) {
    struct Entry {
        uint16_t tag, type;
        uint32_t count;
        std::vector<uint8_t> payload;
        uint32_t inlineVal = 0;
    };

    auto makeUndefined = [](uint16_t tag, std::vector<uint8_t> data) {
        return Entry{tag, 7, uint32_t(data.size()), std::move(data), 0};
    };
    auto makeAscii = [](uint16_t tag, const char* text) {
        std::vector<uint8_t> data(text, text + std::strlen(text) + 1);
        return Entry{tag, 2, uint32_t(data.size()), std::move(data), 0};
    };
    auto makeShort = [](uint16_t tag, uint16_t v) {
        return Entry{tag, 3, 1, {}, v};
    };
    auto makeLong = [](uint16_t tag, uint32_t v) {
        return Entry{tag, 4, 1, {}, v};
    };

    std::vector<uint8_t> tag39;
    appendU16(tag39, 6);
    for (int i = 0; i < 6; ++i) appendU32(tag39, 65536);

    std::vector<uint8_t> tag3a(26, 0);
    putU16(tag3a, 0, 6);

    std::vector<uint8_t> tag40;
    appendU16(tag40, 17);
    // Index 0: code '0' (len 1), zero shift -> delta 0.
    appendU16(tag40, 1); appendU16(tag40, 0);
    // Indices 1..9: unused 10-bit all-ones prefix so they never match '0' or '10'.
    for (int i = 1; i <= 9; ++i) { appendU16(tag40, 10); appendU16(tag40, 0x3ffu); }
    // Index 10: code '10' (len 2), zero shift -> 10-bit magnitude delta.
    appendU16(tag40, 2); appendU16(tag40, 0b10u);
    for (int i = 11; i < 17; ++i) { appendU16(tag40, 10); appendU16(tag40, 0x3ffu); }

    std::vector<uint8_t> tag41(36, 0);
    putU16(tag41, 0, 17);

    std::vector<std::vector<uint8_t>> streams;
    std::vector<uint32_t> bitCounts;
    for (const auto& t : opt.tiles) {
        uint32_t bits = 0;
        streams.push_back(encodeConstantTile(std::max<uint16_t>(2, t.width), std::max<uint16_t>(2, t.height), t.value, bits));
        bitCounts.push_back(bits);
    }

    const uint16_t n = uint16_t(opt.tiles.size());
    const size_t longTagBytes = opt.wideTileTags ? 66 : 50;
    const size_t shortTagBytes = opt.wideTileTags ? 34 : 26;
    std::vector<uint8_t> tag44(longTagBytes, 0), tag45(longTagBytes, 0), tag46(longTagBytes, 0);
    std::vector<uint8_t> tag47(shortTagBytes, 0), tag48(shortTagBytes, 0);
    putU16(tag44, 0, n);
    putU16(tag45, 0, n);
    putU16(tag46, 0, n);
    putU16(tag47, 0, opt.overrideCount47 ? opt.count47 : n);
    putU16(tag48, 0, n);
    for (size_t i = 0; i < opt.tiles.size() && i < 12; ++i) {
        putU32(tag45, 2 + 4 * i, (uint32_t(opt.tiles[i].packedTop) << 16) | uint32_t(opt.tiles[i].left));
        putU32(tag46, 2 + 4 * i, bitCounts[i]);
        putU16(tag47, 2 + 2 * i, opt.tiles[i].width);
        putU16(tag48, 2 + 2 * i, opt.tiles[i].height);
    }

    std::vector<Entry> entries = {
        makeUndefined(0x0001, {'0', '5', '0', '0'}),
        makeShort(0x0002, opt.rawWidth),
        makeShort(0x0003, opt.rawHeight),
        makeShort(0x0004, 0),
        makeShort(0x0005, 0),
        makeShort(0x0006, opt.rawHeight),
        makeShort(0x0007, opt.rawWidth),
        makeShort(0x0009, 1),
        makeShort(0x000a, 14),
        makeShort(0x000e, 16383),
        makeShort(0x000f, 16383),
        makeShort(0x0010, 16383),
        makeShort(0x002d, 8),
        makeUndefined(0x0039, tag39),
        makeUndefined(0x003a, tag3a),
        makeShort(0x003b, 65535),
        makeShort(0x003c, 0),
        makeShort(0x003d, 0),
        makeShort(0x003e, 0),
        makeShort(0x003f, 0),
        makeUndefined(0x0040, tag40),
        makeUndefined(0x0041, tag41),
        makeShort(0x0042, opt.cols),
        makeShort(0x0043, opt.rows),
        makeUndefined(0x0044, tag44),
        makeUndefined(0x0045, tag45),
        makeUndefined(0x0046, tag46),
        makeUndefined(0x0047, tag47),
        makeUndefined(0x0048, tag48),
        makeAscii(0x010f, "Panasonic"),
        makeAscii(0x0110, "DC-S1RM2"),
        makeLong(0x0118, 0),
    };

    std::vector<uint8_t> out(8, 0);
    out[0] = 'I'; out[1] = 'I';
    putU16(out, 2, 0x0055);
    putU32(out, 4, 8);

    const size_t ifdStart = out.size();
    out.resize(ifdStart + 2 + entries.size() * 12 + 4, 0);
    putU16(out, ifdStart, uint16_t(entries.size()));

    size_t tag44FileOffset = 0;
    size_t tag118EntryPos = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        auto& e = entries[i];
        const size_t pos = ifdStart + 2 + i * 12;
        putU16(out, pos, e.tag);
        putU16(out, pos + 2, e.type);
        putU32(out, pos + 4, e.count);
        if (e.payload.empty()) {
            if (e.type == 3) putU16(out, pos + 8, uint16_t(e.inlineVal));
            else putU32(out, pos + 8, e.inlineVal);
            if (e.tag == 0x0118) tag118EntryPos = pos + 8;
        } else if (e.payload.size() <= 4) {
            std::memcpy(out.data() + pos + 8, e.payload.data(), e.payload.size());
        } else {
            const uint32_t dataOff = uint32_t(out.size());
            if (e.tag == 0x0044) tag44FileOffset = dataOff;
            putU32(out, pos + 8, dataOff);
            out.insert(out.end(), e.payload.begin(), e.payload.end());
        }
    }

    while (out.size() % 8 != 0) out.push_back(0);
    putU32(out, tag118EntryPos, uint32_t(out.size()));
    for (size_t i = 0; i < streams.size(); ++i) {
        while (out.size() % 8 != 0) out.push_back(0);
        const uint32_t off = opt.tiles[i].useOffsetOverride ? opt.tiles[i].offsetOverride : uint32_t(out.size());
        if (i < 12) putU32(out, tag44FileOffset + 2 + 4 * i, off);
        out.insert(out.end(), streams[i].begin(), streams[i].end());
    }
    return out;
}

std::vector<TileSpec> makeGrid(uint16_t cols, uint16_t rows,
                               const std::vector<uint16_t>& colWidths,
                               const std::vector<uint16_t>& rowHeights) {
    std::vector<TileSpec> tiles;
    uint16_t top = 0;
    uint16_t idx = 0;
    for (uint16_t r = 0; r < rows; ++r) {
        uint16_t left = 0;
        for (uint16_t c = 0; c < cols; ++c) {
            tiles.push_back(TileSpec{left, top, top, colWidths[c], rowHeights[r], uint16_t(520 + idx * 17), 0, false});
            left = uint16_t(left + colWidths[c]);
            ++idx;
        }
        top = uint16_t(top + rowHeights[r]);
    }
    return tiles;
}

int openAndUnpack(const std::vector<uint8_t>& rw2, std::unique_ptr<LibRaw>& outRaw) {
    outRaw = std::make_unique<LibRaw>();
    int status = outRaw->open_buffer(rw2.data(), rw2.size());
    require(status == LIBRAW_SUCCESS, "synthetic RW2 must open");
    require(outRaw->unpack_function_name() &&
        std::strcmp(outRaw->unpack_function_name(), "panasonicC8_load_raw()") == 0,
        "synthetic RW2 must dispatch to panasonicC8_load_raw()");
    return outRaw->unpack();
}

void verifyGrid(const char* label, uint16_t cols, uint16_t rows,
                const std::vector<uint16_t>& colWidths,
                const std::vector<uint16_t>& rowHeights) {
    uint16_t rawW = 0, rawH = 0;
    for (uint16_t w : colWidths) rawW = uint16_t(rawW + w);
    for (uint16_t h : rowHeights) rawH = uint16_t(rawH + h);
    auto tiles = makeGrid(cols, rows, colWidths, rowHeights);
    auto rw2 = buildSyntheticRw2(Rw2Options{rawW, rawH, cols, rows, tiles});
    std::unique_ptr<LibRaw> raw;
    const int status = openAndUnpack(rw2, raw);
    require(status == LIBRAW_SUCCESS, label);
    require(raw->imgdata.rawdata.raw_image != nullptr, "raw_image must be allocated");
    for (const auto& t : tiles) {
        for (uint16_t y = t.top; y < t.top + t.height; ++y) {
            for (uint16_t x = t.left; x < t.left + t.width; ++x) {
                const uint16_t got = raw->imgdata.rawdata.raw_image[size_t(y) * rawW + x];
                if (got != t.value) {
                    throw std::runtime_error(std::string(label) + ": pixel mismatch at (" +
                        std::to_string(x) + "," + std::to_string(y) + ") got " +
                        std::to_string(got) + " expected " + std::to_string(t.value));
                }
            }
        }
    }
    std::cout << "PASS " << label << " (" << cols << "x" << rows << ")\n";
}

void verifyNegative(const char* label, const Rw2Options& opt, int expectedStatus) {
    auto rw2 = buildSyntheticRw2(opt);
    std::unique_ptr<LibRaw> raw;
    const int status = openAndUnpack(rw2, raw);
    if (status != expectedStatus) {
        throw std::runtime_error(std::string(label) + ": got status " + std::to_string(status) +
            " expected " + std::to_string(expectedStatus));
    }
    std::cout << "PASS " << label << " (status=" << status << ")\n";
}
} // namespace

int main() {
    try {
        // Single-row fast path plus multi-row layouts up to the 12-tile Format-8 table limit.
        verifyGrid("single-row-3x1", 3, 1, {16, 12, 8}, {24});
        verifyGrid("multi-row-2x2", 2, 2, {16, 12}, {14, 12});
        verifyGrid("s1rm2-shape-4x2", 4, 2, {16, 12, 8, 20}, {16, 12});
        verifyGrid("max-grid-4x3", 4, 3, {8, 12, 8, 10}, {8, 10, 12});

        // Layouts outside the Format-8 parser's supported 5x5 / 12-tile table report unsupported format.
        verifyNegative("unsupported-6x1-cols",
            Rw2Options{48, 24, 6, 1, makeGrid(5, 1, {8, 8, 8, 8, 8}, {24})},
            LIBRAW_FILE_UNSUPPORTED);
        verifyNegative("unsupported-4x4-tiles",
            Rw2Options{32, 32, 4, 4, makeGrid(4, 2, {8, 8, 8, 8}, {16, 16})},
            LIBRAW_FILE_UNSUPPORTED);
        verifyNegative("unsupported-wider-tags-4x4",
            Rw2Options{32, 32, 4, 4, makeGrid(4, 2, {8, 8, 8, 8}, {16, 16}), false, 0, true},
            LIBRAW_FILE_UNSUPPORTED);

        // Corrupt multi-row headers and out-of-bounds offsets fail as corrupt I/O data.
        auto badTop = makeGrid(2, 2, {12, 12}, {12, 12});
        badTop[2].packedTop = 4;
        verifyNegative("corrupt-packed-top-mismatch",
            Rw2Options{24, 24, 2, 2, badTop}, LIBRAW_IO_ERROR);

        auto overlapping = makeGrid(2, 2, {12, 12}, {12, 12});
        overlapping[1].left = 8;
        verifyNegative("corrupt-overlapping-tiles",
            Rw2Options{24, 24, 2, 2, overlapping}, LIBRAW_IO_ERROR);

        auto nonuniformRow = makeGrid(2, 2, {12, 12}, {12, 12});
        nonuniformRow[0].height = 10;
        nonuniformRow[1].height = 14;
        nonuniformRow[2].top = 10; nonuniformRow[2].packedTop = 10; nonuniformRow[2].height = 14;
        nonuniformRow[3].top = 14; nonuniformRow[3].packedTop = 14; nonuniformRow[3].height = 10;
        verifyNegative("corrupt-nonuniform-row-height",
            Rw2Options{24, 24, 2, 2, nonuniformRow}, LIBRAW_IO_ERROR);

        auto oddWidth = makeGrid(2, 2, {12, 12}, {12, 12});
        oddWidth[0].width = 11;
        oddWidth[1].left = 11; oddWidth[1].width = 13;
        verifyNegative("corrupt-odd-tile-width",
            Rw2Options{24, 24, 2, 2, oddWidth}, LIBRAW_IO_ERROR);

        auto badOffset = makeGrid(2, 2, {12, 12}, {12, 12});
        badOffset[3].useOffsetOverride = true;
        badOffset[3].offsetOverride = 0x7fffffffu;
        verifyNegative("corrupt-tile-offset-eof",
            Rw2Options{24, 24, 2, 2, badOffset}, LIBRAW_IO_ERROR);

        auto badRowWidth = makeGrid(2, 2, {12, 12}, {12, 12});
        badRowWidth[1].width = 10;
        verifyNegative("corrupt-row-width-sum",
            Rw2Options{24, 24, 2, 2, badRowWidth}, LIBRAW_IO_ERROR);

        verifyNegative("corrupt-tag47-count-mismatch",
            Rw2Options{24, 24, 2, 2, makeGrid(2, 2, {12, 12}, {12, 12}), true, 3},
            LIBRAW_IO_ERROR);

        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL pana8_tiles: " << error.what() << '\n';
        return 1;
    }
}

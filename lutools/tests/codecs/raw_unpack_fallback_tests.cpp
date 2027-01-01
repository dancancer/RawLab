#include "test_harness.h"
#include "codecs/raw/file_path.h"
#include "domain/geometry/raw_focus_point.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/raw_processor.h"

#include <libraw/libraw.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using rawlab::test::require;
using namespace sony2fuji;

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

// 写入单 IFD 的小端 TIFF，把 stripData 放在末尾并回填 StripOffsets。
std::vector<uint8_t> buildSingleIfdTiff(std::vector<TiffEntry> entries, const std::vector<uint8_t>& stripData) {
    std::sort(entries.begin(), entries.end(), [](const TiffEntry& a, const TiffEntry& b) {
        return a.tag < b.tag;
    });
    const size_t ifdOffset = 8;
    const size_t ifdBytes = 2 + entries.size() * 12 + 4;
    std::vector<uint8_t> out(ifdOffset + ifdBytes, 0);
    out[0] = 'I';
    out[1] = 'I';
    writeU16LE(out, 2, 42);
    writeU32LE(out, 4, static_cast<uint32_t>(ifdOffset));
    writeU16LE(out, ifdOffset, static_cast<uint16_t>(entries.size()));

    size_t stripOffsetField = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        const size_t pos = ifdOffset + 2 + i * 12;
        const auto& e = entries[i];
        writeU16LE(out, pos + 0, e.tag);
        writeU16LE(out, pos + 2, e.type);
        writeU32LE(out, pos + 4, e.count);
        if (e.tag == 273) {
            stripOffsetField = pos + 8;
        } else if (e.payload.size() <= 4) {
            std::memcpy(out.data() + pos + 8, e.payload.data(), e.payload.size());
        } else {
            if (out.size() & 1u) out.push_back(0);
            const uint32_t valOff = static_cast<uint32_t>(out.size());
            writeU32LE(out, pos + 8, valOff);
            out.insert(out.end(), e.payload.begin(), e.payload.end());
        }
    }
    while (out.size() % 4 != 0) out.push_back(0);
    const uint32_t stripOff = static_cast<uint32_t>(out.size());
    require(stripOffsetField != 0, "missing StripOffsets tag");
    writeU32LE(out, stripOffsetField, stripOff);
    out.insert(out.end(), stripData.begin(), stripData.end());
    return out;
}

struct BitWriter {
    std::vector<uint8_t> bytes;
    uint32_t cur = 0;
    int bits = 0;

    void put(uint32_t value, int count) {
        for (int i = count - 1; i >= 0; --i) {
            cur = (cur << 1) | ((value >> i) & 1u);
            if (++bits == 8) {
                bytes.push_back(static_cast<uint8_t>(cur & 0xffu));
                cur = 0;
                bits = 0;
            }
        }
    }

    void flushJpeg() {
        if (bits > 0) {
            cur = (cur << (8 - bits)) | ((1u << (8 - bits)) - 1u);
            const uint8_t b = static_cast<uint8_t>(cur & 0xffu);
            bytes.push_back(b);
            if (b == 0xffu) bytes.push_back(0x00u);
            cur = 0;
            bits = 0;
        }
    }

    void putJpeg(uint32_t value, int count) {
        for (int i = count - 1; i >= 0; --i) {
            cur = (cur << 1) | ((value >> i) & 1u);
            if (++bits == 8) {
                const uint8_t b = static_cast<uint8_t>(cur & 0xffu);
                bytes.push_back(b);
                if (b == 0xffu) bytes.push_back(0x00u);
                cur = 0;
                bits = 0;
            }
        }
    }

    void flushOnes() {
        if (bits > 0) {
            cur = (cur << (8 - bits)) | ((1u << (8 - bits)) - 1u);
            bytes.push_back(static_cast<uint8_t>(cur & 0xffu));
            cur = 0;
            bits = 0;
        }
        for (int i = 0; i < 4; ++i) bytes.push_back(0xffu);
    }
};

// 简单的 12-bit 哈夫曼前缀表（c=0..12），供 Pentax Makernote 0x0220 和编码器共用。
void encodePentaxDiff(BitWriter& bw, int diff) {
    if (diff == 0) {
        bw.put(0u, 1);
        return;
    }
    const int absDiff = diff < 0 ? -diff : diff;
    int len = 0;
    for (int t = absDiff; t > 0; t >>= 1) ++len;
    require(len >= 1 && len <= 12, "Pentax diff out of 12-bit range");
    if (len < 12) {
        const uint32_t code = ((1u << len) - 1u) << 1;
        bw.put(code, len + 1);
    } else {
        bw.put(0xfffu, 12);
    }
    const uint32_t bits = diff > 0
        ? static_cast<uint32_t>(diff)
        : static_cast<uint32_t>((1 << len) - 1 + diff);
    bw.put(bits, len);
}

std::vector<uint8_t> buildPentaxHuffmanTable() {
    std::vector<uint8_t> table(2 + 12 + 13 * 2 + 13, 0);
    // dep = (get2() + 12) & 15 == 13
    writeU16LE(table, 0, 1);
    static constexpr uint16_t kPrefix[13] = {
        0x000, 0x800, 0xC00, 0xE00, 0xF00, 0xF80, 0xFC0,
        0xFE0, 0xFF0, 0xFF8, 0xFFC, 0xFFE, 0xFFF
    };
    static constexpr uint8_t kLen[13] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 12};
    for (int c = 0; c < 13; ++c) writeU16LE(table, 14 + static_cast<size_t>(c) * 2, kPrefix[c]);
    for (int c = 0; c < 13; ++c) table[14 + 26 + static_cast<size_t>(c)] = kLen[c];
    return table;
}

// 构造极小 Pentax K10D 压缩 PEF（带 0x0220 哈夫曼表），精确控制 LibRaw 报告的越界坏点数。
std::vector<uint8_t> buildSyntheticPentaxPef(int width, int height, int errorCount) {
    require(width >= 32 && height >= 16 && (width % 2) == 0 && (height % 2) == 0, "invalid PEF size");
    BitWriter bw;
    int vpred[2][2]{{0, 0}, {0, 0}};
    int remainingErrors = errorCount;
    for (int r = 0; r < height; ++r) {
        int hpred[2]{0, 0};
        const int targetBase = 1024 + (r % 8) * 16;
        for (int c = 0; c < width; ++c) {
            if (c < 2) {
                const int diff = targetBase - vpred[r & 1][c];
                encodePentaxDiff(bw, diff);
                vpred[r & 1][c] += diff;
                hpred[c] = vpred[r & 1][c];
            } else {
                const int ch = c & 1;
                int desired = hpred[ch];
                if (ch == 0 && r >= 2 && remainingErrors > 0) {
                    // 偶列推到 4096 触发一次越界计数，用完后拉回 4095 停止计数。
                    desired = 4096;
                    --remainingErrors;
                } else if (ch == 0 && hpred[0] >= 4096) {
                    desired = 4095;
                }
                const int diff = desired - hpred[ch];
                encodePentaxDiff(bw, diff);
                hpred[ch] += diff;
            }
        }
    }
    require(remainingErrors == 0, "image too small for requested errorCount");
    bw.flushOnes();

    std::vector<TiffEntry> ifd = {
        entryU32(254, {0}),
        entryU32(256, {static_cast<uint32_t>(width)}),
        entryU32(257, {static_cast<uint32_t>(height)}),
        entryU16(258, {12}),
        entryU16(259, {65535}),
        entryU16(262, {32803}),
        entryAscii(271, "PENTAX Corporation"),
        entryAscii(272, "PENTAX K10D"),
        entryU32(273, {0}),
        entryU16(274, {1}),
        entryU16(277, {1}),
        entryU32(278, {static_cast<uint32_t>(height)}),
        entryU32(279, {static_cast<uint32_t>(bw.bytes.size())}),
        entryU16(284, {1}),
        entryU16(33421, {2, 2}),
        entryBytes(33422, 1, {0, 1, 1, 2}),
        entryU32(0x8769u, {0}),
    };
    std::sort(ifd.begin(), ifd.end(), [](const TiffEntry& a, const TiffEntry& b) {
        return a.tag < b.tag;
    });
    const size_t ifdOffset = 8;
    const size_t ifdBytes = 2 + ifd.size() * 12 + 4;
    std::vector<uint8_t> out(ifdOffset + ifdBytes, 0);
    out[0] = 'I';
    out[1] = 'I';
    writeU16LE(out, 2, 42);
    writeU32LE(out, 4, static_cast<uint32_t>(ifdOffset));
    writeU16LE(out, ifdOffset, static_cast<uint16_t>(ifd.size()));

    size_t stripOffsetField = 0;
    size_t exifOffsetField = 0;
    for (size_t i = 0; i < ifd.size(); ++i) {
        const size_t pos = ifdOffset + 2 + i * 12;
        const auto& e = ifd[i];
        writeU16LE(out, pos + 0, e.tag);
        writeU16LE(out, pos + 2, e.type);
        writeU32LE(out, pos + 4, e.count);
        if (e.tag == 273) {
            stripOffsetField = pos + 8;
        } else if (e.tag == 0x8769u) {
            exifOffsetField = pos + 8;
        } else if (e.payload.size() <= 4) {
            std::memcpy(out.data() + pos + 8, e.payload.data(), e.payload.size());
        } else {
            if (out.size() & 1u) out.push_back(0);
            const uint32_t valOff = static_cast<uint32_t>(out.size());
            writeU32LE(out, pos + 8, valOff);
            out.insert(out.end(), e.payload.begin(), e.payload.end());
        }
    }
    while (out.size() % 4 != 0) out.push_back(0);

    // Exif IFD: 只有 1 项 MakerNote (0x927C)，紧随其后是 AOC\0II + 0x0220 哈夫曼表。
    const uint32_t exifIfdOff = static_cast<uint32_t>(out.size());
    writeU32LE(out, exifOffsetField, exifIfdOff);
    const std::vector<uint8_t> huffTable = buildPentaxHuffmanTable();
    const uint32_t makerOff = exifIfdOff + 2 + 12 + 4;
    const uint32_t huffOff = makerOff + 6 + 2 + 12 + 4;
    const uint32_t makerBytes = static_cast<uint32_t>((huffOff - makerOff) + huffTable.size());

    out.resize(exifIfdOff + 18, 0);
    writeU16LE(out, exifIfdOff, 1);
    writeU16LE(out, exifIfdOff + 2, 0x927Cu);
    writeU16LE(out, exifIfdOff + 4, 7);
    writeU32LE(out, exifIfdOff + 6, makerBytes);
    writeU32LE(out, exifIfdOff + 10, makerOff);

    out.resize(huffOff, 0);
    out[makerOff + 0] = 'A';
    out[makerOff + 1] = 'O';
    out[makerOff + 2] = 'C';
    out[makerOff + 3] = 0;
    out[makerOff + 4] = 'I';
    out[makerOff + 5] = 'I';
    writeU16LE(out, makerOff + 6, 1);
    writeU16LE(out, makerOff + 8, 0x0220u);
    writeU16LE(out, makerOff + 10, 7);
    writeU32LE(out, makerOff + 12, static_cast<uint32_t>(huffTable.size()));
    writeU32LE(out, makerOff + 16, huffOff);
    out.insert(out.end(), huffTable.begin(), huffTable.end());

    while (out.size() % 4 != 0) out.push_back(0);
    writeU32LE(out, stripOffsetField, static_cast<uint32_t>(out.size()));
    out.insert(out.end(), bw.bytes.begin(), bw.bytes.end());
    return out;
}

std::vector<uint8_t> buildSyntheticUncompressedDng(int width, int height) {
    std::vector<uint8_t> raw(static_cast<size_t>(width) * height * 2u, 0);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const uint16_t val = static_cast<uint16_t>(1000 + ((x * 19 + y * 29) % 3000));
            writeU16LE(raw, (static_cast<size_t>(y) * width + x) * 2u, val);
        }
    }
    std::vector<TiffEntry> ifd = {
        entryU32(254, {0}),
        entryU32(256, {static_cast<uint32_t>(width)}),
        entryU32(257, {static_cast<uint32_t>(height)}),
        entryU16(258, {16}),
        entryU16(259, {1}),
        entryU16(262, {32803}),
        entryAscii(271, "RawLab"),
        entryAscii(272, "SynthUncomp"),
        entryU32(273, {0}),
        entryU16(274, {1}),
        entryU16(277, {1}),
        entryU32(278, {static_cast<uint32_t>(height)}),
        entryU32(279, {static_cast<uint32_t>(raw.size())}),
        entryU16(284, {1}),
        entryU16(33421, {2, 2}),
        entryBytes(33422, 1, {0, 1, 1, 2}),
        entryBytes(50706, 1, {1, 4, 0, 0}),
        entryBytes(50707, 1, {1, 4, 0, 0}),
        entryAscii(50708, "RawLab SynthUncomp"),
        entryBytes(50710, 1, {0, 1, 2}),
        entryU16(50711, {1}),
        entryU16(50713, {1, 1}),
        entryRationals(50714, 5, {{512, 1}}),
        entryU32(50717, {16383}),
        entryRationals(50721, 10, {
            {10000, 10000}, {0, 10000}, {0, 10000},
            {0, 10000}, {10000, 10000}, {0, 10000},
            {0, 10000}, {0, 10000}, {10000, 10000}
        }),
        entryRationals(50728, 5, {{950, 1000}, {1000, 1000}, {1089, 1000}}),
        entryU16(50778, {21}),
        entryU32(50829, {0u, 0u, static_cast<uint32_t>(height), static_cast<uint32_t>(width)}),
    };
    return buildSingleIfdTiff(std::move(ifd), raw);
}

std::vector<uint8_t> buildSyntheticLosslessJpegDng(int width, int height, int errorCount) {
    require(width >= 16 && height >= 16 && errorCount >= 0 && errorCount < width - 2, "invalid LJPEG DNG spec");
    // 12-bit SOF3 无损 JPEG，2 符号哈夫曼表：0 -> 0（1 bit），12 -> 10（2 bits）。
    // 初始预测值 2048，推到 4096 时 LibRaw ljpeg_row 触发 1 次 derror()，随后拉回 2048。
    BitWriter bw;
    auto encodeLjpegDiff = [&](int diff) {
        if (diff == 0) {
            bw.putJpeg(0u, 1);
            return;
        }
        require(diff == 2048 || diff == -2048, "unexpected synthetic LJPEG diff");
        bw.putJpeg(0b10u, 2);
        bw.putJpeg(diff > 0 ? 2048u : 2047u, 12);
    };
    int remaining = errorCount;
    for (int r = 0; r < height; ++r) {
        int cur = 2048;
        for (int c = 0; c < width; ++c) {
            int desired = cur;
            if (r == 0 && c >= 1 && remaining > 0) {
                desired = 4096;
                --remaining;
            } else if (r == 0 && cur >= 4096) {
                desired = 2048;
            }
            encodeLjpegDiff(desired - cur);
            cur = desired;
        }
    }
    bw.flushJpeg();

    std::vector<uint8_t> jpeg = {
        0xff, 0xd8,                                                 // SOI
        0xff, 0xc3, 0x00, 0x0b, 12,                                 // SOF3, 12-bit
        static_cast<uint8_t>((height >> 8) & 0xff), static_cast<uint8_t>(height & 0xff),
        static_cast<uint8_t>((width >> 8) & 0xff), static_cast<uint8_t>(width & 0xff),
        1, 1, 0x11, 0,                                              // 1 component
        0xff, 0xc4, 0x00, 0x15, 0x00,                               // DHT (DC table 0)
        1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,             // lengths 1..16
        0, 12,                                                      // symbols: 0, 12
        0xff, 0xda, 0x00, 0x08, 1, 1, 0x00, 1, 0, 0,                // SOS (psv=1)
    };
    jpeg.insert(jpeg.end(), bw.bytes.begin(), bw.bytes.end());
    jpeg.push_back(0xff);
    jpeg.push_back(0xd9);

    std::vector<TiffEntry> ifd = {
        entryU32(254, {0}),
        entryU32(256, {static_cast<uint32_t>(width)}),
        entryU32(257, {static_cast<uint32_t>(height)}),
        entryU16(258, {12}),
        entryU16(259, {7}),
        entryU16(262, {32803}),
        entryAscii(271, "RawLab"),
        entryAscii(272, "SynthLjpegDng"),
        entryU32(273, {0}),
        entryU16(274, {1}),
        entryU16(277, {1}),
        entryU32(278, {static_cast<uint32_t>(height)}),
        entryU32(279, {static_cast<uint32_t>(jpeg.size())}),
        entryU16(284, {1}),
        entryU16(33421, {2, 2}),
        entryBytes(33422, 1, {0, 1, 1, 2}),
        entryBytes(50706, 1, {1, 4, 0, 0}),
        entryBytes(50707, 1, {1, 4, 0, 0}),
        entryAscii(50708, "RawLab SynthLjpegDng"),
        entryBytes(50710, 1, {0, 1, 2}),
        entryU16(50711, {1}),
        entryU16(50713, {1, 1}),
        entryRationals(50714, 5, {{512, 1}}),
        entryU32(50717, {4095}),
        entryRationals(50721, 10, {
            {10000, 10000}, {0, 10000}, {0, 10000},
            {0, 10000}, {10000, 10000}, {0, 10000},
            {0, 10000}, {0, 10000}, {10000, 10000}
        }),
        entryRationals(50728, 5, {{950, 1000}, {1000, 1000}, {1089, 1000}}),
        entryU16(50778, {21}),
        entryU32(50829, {0u, 0u, static_cast<uint32_t>(height), static_cast<uint32_t>(width)}),
    };
    return buildSingleIfdTiff(std::move(ifd), jpeg);
}

void writeFile(const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    require(bool(out), "failed to open output file");
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(bool(out), "failed to write output file");
}

int probeLibRawErrorCount(const fs::path& path) {
    ScopedRaw scoped;
    const int openRc = openRawFile(*scoped.raw, path.u8string(), scoped.dngHost);
    require(openRc == LIBRAW_SUCCESS, "LibRaw openRawFile failed on synthetic RAW");
    const int unpackRc = scoped.raw->unpack();
    require(unpackRc == LIBRAW_SUCCESS, "LibRaw unpack failed on synthetic RAW");
    return scoped.raw->error_count();
}

sony2fuji_request makeRawRequest(const std::string& path) {
    sony2fuji_request req{};
    req.version = SONY2FUJI_REQUEST_VERSION;
    req.struct_size = sizeof(req);
    req.input_type = SONY2FUJI_INPUT_RAW;
    req.input_path = path.c_str();
    req.wb_mode = SONY2FUJI_WB_CAMERA;
    req.temperature = 6500.0f;
    req.brightness = 1.0f;
    req.contrast = 1.0f;
    req.saturation = 1.0f;
    req.output_target = SONY2FUJI_TARGET_BUFFER;
    req.output_format = SONY2FUJI_OUTPUT_RGBA8;
    req.size_mode = SONY2FUJI_SIZE_NATIVE;
    req.intent = SONY2FUJI_INTENT_FINAL;
    return req;
}

void testToleratedAndRejectedErrorCounts(const TempDir& dir) {
    const fs::path cleanPath = dir.path / "clean.pef";
    const fs::path oneErrPath = dir.path / "one_err.pef";
    const fs::path boundaryErrPath = dir.path / "boundary_64_err.pef";
    const fs::path overLimitPath = dir.path / "over_65_err.pef";

    constexpr int kExpectedMaxToleratedErrors = 64;
    writeFile(cleanPath, buildSyntheticPentaxPef(160, 64, 0));
    writeFile(oneErrPath, buildSyntheticPentaxPef(160, 64, 1));
    writeFile(boundaryErrPath, buildSyntheticPentaxPef(160, 64, kExpectedMaxToleratedErrors));
    writeFile(overLimitPath, buildSyntheticPentaxPef(160, 64, kExpectedMaxToleratedErrors + 1));

    require(probeLibRawErrorCount(cleanPath) == 0, "clean synthetic PEF must report 0 errors");
    require(probeLibRawErrorCount(oneErrPath) == 1, "1-error synthetic PEF must report exactly 1 error");
    require(probeLibRawErrorCount(boundaryErrPath) == kExpectedMaxToleratedErrors,
            "boundary synthetic PEF must report exactly 64 errors");
    require(probeLibRawErrorCount(overLimitPath) == kExpectedMaxToleratedErrors + 1,
            "over-limit synthetic PEF must report 65 errors");

    // 1 个坏点和边界 64 个坏点都能打开（全尺寸、半尺寸、元数据与对焦点一致），并留下说明。
    for (const auto& [label, path, expectedCount] : std::vector<std::tuple<const char*, fs::path, int>>{
             {"1-error", oneErrPath, 1},
             {"64-error", boundaryErrPath, kExpectedMaxToleratedErrors},
         }) {
        RAWProcessor proc;
        require(proc.loadFile(path.u8string()) == ErrorCode::Success,
                std::string(label) + " PEF should load within tolerance");
        require(proc.getLastError().find(std::to_string(expectedCount)) != std::string::npos,
                std::string(label) + " loadFile should record tolerated error count");

        for (bool half : {false, true}) {
            RAWProcessOptions opts;
            opts.halfSize = half;
            ImageData img;
            require(proc.process(opts, img) == ErrorCode::Success && img.width > 0 && img.height > 0,
                    std::string(label) + (half ? " half-size" : " full-size") + " process should succeed");
            require(proc.getLastError().find(std::to_string(expectedCount)) != std::string::npos,
                    std::string(label) + " process should preserve tolerated error notice");
        }

        RawIdentificationMetadata meta;
        require(RAWProcessor::inspectIdentificationMetadata(path.u8string(), meta) == ErrorCode::Success,
                std::string(label) + " inspectIdentificationMetadata should succeed");
        RawFocusPointInfo focus;
        require(inspectRawFocusPoint(path.u8string(), focus) == RenderStatus::Ok,
                std::string(label) + " inspectRawFocusPoint should succeed");
    }

    // 通过 session 渲染时，说明文字走与 X3F 相同的诊断通道，命中缓存仍在，切换正常照片后清空。
    sony2fuji_session* rawSession = nullptr;
    require(sony2fuji_session_create(&rawSession) == SONY2FUJI_STATUS_OK && rawSession != nullptr,
            "create session");
    std::unique_ptr<sony2fuji_session, decltype(&sony2fuji_session_destroy)> session(
        rawSession, sony2fuji_session_destroy);

    const std::string oneStr = oneErrPath.u8string();
    auto req = makeRawRequest(oneStr);
    for (int pass = 0; pass < 2; ++pass) {
        sony2fuji_buffer out{};
        const auto st = sony2fuji_process(session.get(), &req, &out);
        sony2fuji_release_buffer(&out);
        require(st == SONY2FUJI_STATUS_OK, "1-error PEF session render should succeed");
        const std::string notice = sony2fuji_session_x3f_error(session.get());
        require(notice.find("1 minor data error") != std::string::npos,
                "1-error PEF notice should be published to diagnostics even on cache hit");
        require(std::strcmp(sony2fuji_session_get_processing_error(session.get()), "") == 0,
                "successful render must keep processing_error empty");
    }

    const std::string cleanStr = cleanPath.u8string();
    auto cleanReq = makeRawRequest(cleanStr);
    {
        sony2fuji_buffer out{};
        require(sony2fuji_process(session.get(), &cleanReq, &out) == SONY2FUJI_STATUS_OK,
                "clean PEF session render should succeed");
        sony2fuji_release_buffer(&out);
        require(std::strcmp(sony2fuji_session_x3f_error(session.get()), "") == 0,
                "clean PEF must clear prior tolerated error notice");
    }

    // 超过 64 个坏点照旧拒绝，且错误详情含阶段和坏点数、不泄露完整路径。
    {
        RAWProcessor proc;
        require(proc.loadFile(overLimitPath.u8string()) == ErrorCode::ProcessingError,
                "65-error PEF must be rejected");
        require(proc.getLastError().find("raw_unpack_error_count") != std::string::npos &&
                proc.getLastError().find("err_cnt=65") != std::string::npos,
                "65-error PEF rejection should explain stage and error count");
        require(proc.getLastError().find(dir.path.u8string()) == std::string::npos,
                "error detail must not contain full directory path");
    }
    const std::string overStr = overLimitPath.u8string();
    auto overReq = makeRawRequest(overStr);
    {
        sony2fuji_buffer out{};
        const auto st = sony2fuji_process(session.get(), &overReq, &out);
        sony2fuji_release_buffer(&out);
        require(st == SONY2FUJI_STATUS_PROCESSING_ERROR, "65-error PEF session render must fail");
        require(std::strcmp(sony2fuji_session_x3f_error(session.get()), "") == 0,
                "non-X3F failure must not populate x3f_error");
        const std::string procErr = sony2fuji_session_get_processing_error(session.get());
        require(procErr.find("raw_unpack_error_count") != std::string::npos &&
                procErr.find("err_cnt=65") != std::string::npos,
                "65-error PEF failure must populate processing_error with detail");
        require(procErr.find(dir.path.u8string()) == std::string::npos,
                "processing_error must not contain full directory path");
    }
    std::cout << "PASS tolerated (1..64) and rejected (65+) compressed RAW error counts\n";
}

void testTruncatedCompressedAndUncompressedRejected(const TempDir& dir) {
    // 1. 截断的压缩 RAW（PEF）：截去后半段像素流，LibRaw derror() 遇到 EOF 抛错并拒绝。
    auto pefBytes = buildSyntheticPentaxPef(160, 64, 0);
    require(pefBytes.size() > 512, "synthetic PEF unexpectedly tiny");
    pefBytes.resize(pefBytes.size() / 2);
    const fs::path truncPef = dir.path / "truncated_compressed.pef";
    writeFile(truncPef, pefBytes);
    {
        RAWProcessor proc;
        const ErrorCode rc = proc.loadFile(truncPef.u8string());
        require(rc != ErrorCode::Success, "truncated compressed PEF must be rejected");
        require(!proc.getLastError().empty(), "truncated compressed PEF must report detail");
        require(proc.getLastError().find(dir.path.u8string()) == std::string::npos,
                "truncated compressed PEF error must not leak full path");
    }

    // 2. 截断的不压缩 RAW（16-bit Bayer DNG）：先验证完整版可解，再截去后半段像素验证拒绝。
    auto dngBytes = buildSyntheticUncompressedDng(64, 64);
    const fs::path fullDng = dir.path / "full_uncompressed.dng";
    writeFile(fullDng, dngBytes);
    {
        RAWProcessor proc;
        require(proc.loadFile(fullDng.u8string()) == ErrorCode::Success,
                "complete synthetic uncompressed DNG must load");
    }
    dngBytes.resize(dngBytes.size() / 2);
    const fs::path truncDng = dir.path / "truncated_uncompressed.dng";
    writeFile(truncDng, dngBytes);
    {
        RAWProcessor proc;
        const ErrorCode rc = proc.loadFile(truncDng.u8string());
        require(rc != ErrorCode::Success, "truncated uncompressed DNG must be rejected");
        require(!proc.getLastError().empty(), "truncated uncompressed DNG must report detail");
        require(proc.getLastError().find(dir.path.u8string()) == std::string::npos,
                "truncated uncompressed DNG error must not leak full path");
    }
    std::cout << "PASS truncated compressed and uncompressed RAW files rejected\n";
}

void testDngMinorErrorRetriesSdkBeforeTolerating(const TempDir& dir) {
    const fs::path dngPath = dir.path / "minor_err_ljpeg.dng";
    writeFile(dngPath, buildSyntheticLosslessJpegDng(64, 64, 1));

    // 先确认原生 LibRaw 解这张人造压缩 DNG 恰好报 1 个坏点（落在 1..64 区间内）。
    clearDngSdkMemoForTesting();
    require(probeLibRawErrorCount(dngPath) == 1,
            "synthetic LJPEG DNG must report exactly 1 native LibRaw error");

    // 1. 普通 loadFile 路径：有 DNG SDK 时必须先触发 SDK 重解，不能在原生路径直接放行。
    clearDngSdkMemoForTesting();
    const uint64_t retriesBefore = rawOpenDiagnostics().dngSdkUnpackRetries;
    {
        RAWProcessor proc;
        const ErrorCode rc = proc.loadFile(dngPath.u8string());
        require(rawOpenDiagnostics().dngSdkUnpackRetries == retriesBefore + 1,
                "DNG with 1..64 native LibRaw errors must trigger DNG SDK retry before tolerating");
        require(rc == ErrorCode::Success, "DNG SDK retry should cleanly unpack synthetic LJPEG DNG");
        require(proc.getLastError().empty(),
                "clean DNG SDK decode should not carry a tolerated-error warning");
        RAWProcessOptions opts;
        ImageData img;
        require(proc.process(opts, img) == ErrorCode::Success && img.width == 64 && img.height == 64,
                "DNG decoded via SDK retry should render cleanly");
    }

    // 2. HDR 路径（inspectCameraHDR -> unpackInspectedCameraHDR）同样先触发 SDK 重解。
    clearDngSdkMemoForTesting();
    const uint64_t hdrRetriesBefore = rawOpenDiagnostics().dngSdkUnpackRetries;
    {
        RAWProcessor proc;
        int w = 0, h = 0;
        uint64_t sensorPixels = 0;
        require(proc.inspectCameraHDR(dngPath.u8string(), w, h, sensorPixels) == ErrorCode::Success,
                "inspectCameraHDR should accept synthetic LJPEG DNG");
        const ErrorCode unpackRc = proc.unpackInspectedCameraHDR();
        require(rawOpenDiagnostics().dngSdkUnpackRetries == hdrRetriesBefore + 1,
                "HDR unpack of DNG with 1..64 native errors must trigger DNG SDK retry");
        require(unpackRc == ErrorCode::Success, "HDR DNG SDK retry should succeed");
    }
    std::cout << "PASS DNG with 1..64 native errors retries DNG SDK before tolerating\n";
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc >= 2 && std::strcmp(argv[1], "--dng-sdk-retry") == 0) {
            if (!isDngSdkEnabled()) {
                std::cout << "SKIP raw_unpack_fallback_dng_sdk: DNG SDK disabled in this build\n";
                return 77;
            }
            TempDir dir("rawlab-unpack-dng-sdk");
            testDngMinorErrorRetriesSdkBeforeTolerating(dir);
            return 0;
        }
        TempDir dir("rawlab-unpack-fallback");
        testToleratedAndRejectedErrorCounts(dir);
        testTruncatedCompressedAndUncompressedRejected(dir);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL raw_unpack_fallback: " << e.what() << '\n';
        return 1;
    }
}

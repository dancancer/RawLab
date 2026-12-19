#include "domain/geometry/photo_geometry.h"
#include "domain/geometry/raw_focus_point.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/lens_correction.h"
#include "test_harness.h"

#include <libraw/libraw.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

using rawlab::test::check;
using rawlab::test::require;

constexpr uint16_t kTypeByte = 1;
constexpr uint16_t kTypeAscii = 2;
constexpr uint16_t kTypeShort = 3;
constexpr uint16_t kTypeLong = 4;
constexpr uint16_t kTypeRational = 5;
constexpr uint16_t kTypeUndefined = 7;
constexpr uint16_t kTypeIfd = 13;

struct TempDir {
    fs::path path;
    explicit TempDir(const char* prefix) {
        const auto unique = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        path = fs::temp_directory_path() / (std::string(prefix) + "_" + unique);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void writeBytes(const fs::path& p, const std::vector<uint8_t>& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    out.close();
    RAWLAB_REQUIRE(!out.fail(), "writeBytes failed for " + p.u8string());
}

void pushU16(std::vector<uint8_t>& out, uint16_t v, bool le = true) {
    if (le) {
        out.push_back(static_cast<uint8_t>(v & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
    } else {
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
        out.push_back(static_cast<uint8_t>(v & 0xffu));
    }
}

void pushI16(std::vector<uint8_t>& out, int16_t v, bool le = true) {
    pushU16(out, static_cast<uint16_t>(v), le);
}

void pushU32(std::vector<uint8_t>& out, uint32_t v, bool le = true) {
    if (le) {
        out.push_back(static_cast<uint8_t>(v & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
    } else {
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
        out.push_back(static_cast<uint8_t>(v & 0xffu));
    }
}

void patchU32(std::vector<uint8_t>& out, size_t off, uint32_t v, bool le = true) {
    if (le) {
        out[off + 0] = static_cast<uint8_t>(v & 0xffu);
        out[off + 1] = static_cast<uint8_t>((v >> 8) & 0xffu);
        out[off + 2] = static_cast<uint8_t>((v >> 16) & 0xffu);
        out[off + 3] = static_cast<uint8_t>((v >> 24) & 0xffu);
    } else {
        out[off + 0] = static_cast<uint8_t>((v >> 24) & 0xffu);
        out[off + 1] = static_cast<uint8_t>((v >> 16) & 0xffu);
        out[off + 2] = static_cast<uint8_t>((v >> 8) & 0xffu);
        out[off + 3] = static_cast<uint8_t>(v & 0xffu);
    }
}

struct IfdEntrySpec {
    uint16_t tag = 0;
    uint16_t type = 0;
    uint32_t count = 0;
    std::vector<uint8_t> payload; // if <= 4 bytes, packed inline; else written via appendBytes
    bool isAbsoluteOffset = false;
    uint32_t directValue = 0;
};

class TiffWriter {
public:
    explicit TiffWriter(bool littleEndian = true, uint16_t magic = 42)
        : le_(littleEndian) {
        if (le_) {
            buf_.push_back('I');
            buf_.push_back('I');
        } else {
            buf_.push_back('M');
            buf_.push_back('M');
        }
        pushU16(buf_, magic, le_);
        pushU32(buf_, 0, le_); // IFD0 offset placeholder at byte 4
    }

    bool littleEndian() const { return le_; }

    uint32_t append(const std::vector<uint8_t>& data) {
        if (buf_.size() & 1u) buf_.push_back(0);
        const uint32_t off = static_cast<uint32_t>(buf_.size());
        buf_.insert(buf_.end(), data.begin(), data.end());
        return off;
    }

    uint32_t writeIfd(std::vector<IfdEntrySpec> entries, uint32_t nextIfdOff = 0, uint32_t relativeBase = 0) {
        std::sort(entries.begin(), entries.end(), [](const IfdEntrySpec& a, const IfdEntrySpec& b) {
            return a.tag < b.tag;
        });

        std::vector<uint32_t> resolvedValues(entries.size(), 0);
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            if (e.isAbsoluteOffset) {
                resolvedValues[i] = e.directValue;
            } else if (e.payload.empty()) {
                resolvedValues[i] = e.directValue;
            } else if (e.payload.size() <= 4) {
                uint32_t packed = 0;
                for (size_t b = 0; b < e.payload.size(); ++b) {
                    if (le_) {
                        packed |= uint32_t(e.payload[b]) << (8u * b);
                    } else {
                        packed |= uint32_t(e.payload[b]) << (8u * (3u - b));
                    }
                }
                resolvedValues[i] = packed;
            } else {
                const uint32_t off = append(e.payload);
                resolvedValues[i] = off - relativeBase;
            }
        }

        if (buf_.size() & 1u) buf_.push_back(0);
        const uint32_t ifdOff = static_cast<uint32_t>(buf_.size());
        pushU16(buf_, static_cast<uint16_t>(entries.size()), le_);
        for (size_t i = 0; i < entries.size(); ++i) {
            pushU16(buf_, entries[i].tag, le_);
            pushU16(buf_, entries[i].type, le_);
            pushU32(buf_, entries[i].count, le_);
            pushU32(buf_, resolvedValues[i], le_);
        }
        pushU32(buf_, nextIfdOff, le_);
        return ifdOff;
    }

    uint32_t writeIfdBeforePayloads(std::vector<IfdEntrySpec> entries, uint32_t nextIfdOff = 0, uint32_t relativeBase = 0) {
        std::sort(entries.begin(), entries.end(), [](const IfdEntrySpec& a, const IfdEntrySpec& b) {
            return a.tag < b.tag;
        });
        if (buf_.size() & 1u) buf_.push_back(0);
        const uint32_t ifdOff = static_cast<uint32_t>(buf_.size());
        const size_t ifdBytes = 2u + entries.size() * 12u + 4u;
        buf_.resize(ifdOff + ifdBytes, 0);
        buf_[ifdOff + 0] = le_ ? static_cast<uint8_t>(entries.size() & 0xffu) : static_cast<uint8_t>((entries.size() >> 8) & 0xffu);
        buf_[ifdOff + 1] = le_ ? static_cast<uint8_t>((entries.size() >> 8) & 0xffu) : static_cast<uint8_t>(entries.size() & 0xffu);

        for (size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            uint32_t val = 0;
            if (e.isAbsoluteOffset) {
                val = e.directValue;
            } else if (e.payload.empty()) {
                val = e.directValue;
            } else if (e.payload.size() <= 4) {
                for (size_t b = 0; b < e.payload.size(); ++b) {
                    val |= le_
                        ? (uint32_t(e.payload[b]) << (8u * b))
                        : (uint32_t(e.payload[b]) << (8u * (3u - b)));
                }
            } else {
                const uint32_t off = append(e.payload);
                val = off - relativeBase;
            }
            const size_t entryOff = static_cast<size_t>(ifdOff) + 2u + i * 12u;
            buf_[entryOff + 0] = le_ ? static_cast<uint8_t>(e.tag & 0xffu) : static_cast<uint8_t>((e.tag >> 8) & 0xffu);
            buf_[entryOff + 1] = le_ ? static_cast<uint8_t>((e.tag >> 8) & 0xffu) : static_cast<uint8_t>(e.tag & 0xffu);
            buf_[entryOff + 2] = le_ ? static_cast<uint8_t>(e.type & 0xffu) : static_cast<uint8_t>((e.type >> 8) & 0xffu);
            buf_[entryOff + 3] = le_ ? static_cast<uint8_t>((e.type >> 8) & 0xffu) : static_cast<uint8_t>(e.type & 0xffu);
            patchU32(buf_, entryOff + 4u, e.count, le_);
            patchU32(buf_, entryOff + 8u, val, le_);
        }
        patchU32(buf_, static_cast<size_t>(ifdOff) + 2u + entries.size() * 12u, nextIfdOff, le_);
        return ifdOff;
    }

    void setIfd0(uint32_t off) { patchU32(buf_, 4, off, le_); }

    void patchNextIfd(uint32_t ifdOff, uint16_t entryCount, uint32_t nextOff) {
        const size_t nextFieldOff = static_cast<size_t>(ifdOff) + 2u + static_cast<size_t>(entryCount) * 12u;
        patchU32(buf_, nextFieldOff, nextOff, le_);
    }

    std::vector<uint8_t>& data() { return buf_; }
    const std::vector<uint8_t>& data() const { return buf_; }

private:
    bool le_;
    std::vector<uint8_t> buf_;
};

std::vector<uint8_t> asciiPayload(const std::string& s) {
    std::vector<uint8_t> out(s.begin(), s.end());
    out.push_back('\0');
    return out;
}

std::vector<uint8_t> u16Payload(const std::vector<uint16_t>& vals, bool le = true) {
    std::vector<uint8_t> out;
    out.reserve(vals.size() * 2u);
    for (uint16_t v : vals) pushU16(out, v, le);
    return out;
}

std::vector<uint8_t> u32Payload(const std::vector<uint32_t>& vals, bool le = true) {
    std::vector<uint8_t> out;
    out.reserve(vals.size() * 4u);
    for (uint32_t v : vals) pushU32(out, v, le);
    return out;
}

std::vector<uint8_t> rationalPayload(const std::vector<std::pair<uint32_t, uint32_t>>& vals, bool le = true) {
    std::vector<uint8_t> out;
    out.reserve(vals.size() * 8u);
    for (const auto& [n, d] : vals) {
        pushU32(out, n, le);
        pushU32(out, d, le);
    }
    return out;
}

IfdEntrySpec makeAsciiEntry(uint16_t tag, const std::string& s) {
    auto p = asciiPayload(s);
    return IfdEntrySpec{tag, kTypeAscii, static_cast<uint32_t>(p.size()), std::move(p), false, 0};
}

IfdEntrySpec makeShortEntry(uint16_t tag, const std::vector<uint16_t>& vals, bool le = true) {
    return IfdEntrySpec{tag, kTypeShort, static_cast<uint32_t>(vals.size()), u16Payload(vals, le), false, 0};
}

IfdEntrySpec makeLongEntry(uint16_t tag, const std::vector<uint32_t>& vals, bool le = true) {
    return IfdEntrySpec{tag, kTypeLong, static_cast<uint32_t>(vals.size()), u32Payload(vals, le), false, 0};
}

IfdEntrySpec makeOffsetEntry(uint16_t tag, uint16_t type, uint32_t offset) {
    return IfdEntrySpec{tag, type, 1, {}, true, offset};
}

// Builds a synthetic DNG with optional EXIF tags, IFD1 JPEG thumbnail, and MakerNotes blob.
// The MakerNotes blob may contain internal offsets relative to `makerNoteBaseOffset`.
// For file-relative MakerNotes (base=0), build using `buildDngWithRawIfd` and a two-pass builder.
struct DngBuildOptions {
    std::string make = "RawLab";
    std::string model = "SynthCam";
    uint32_t width = 640;
    uint32_t height = 480;
    uint16_t orientation = 1;
    uint32_t defaultCropOrigin[2] = {0, 0};
    uint32_t defaultCropSize[2] = {0, 0};
    bool hasDefaultCrop = false;
    bool hasThumbnail = false;
    uint32_t thumbW = 0;
    uint32_t thumbH = 0;
    std::vector<IfdEntrySpec> extraIfd0Entries;
    std::vector<IfdEntrySpec> extraExifEntries;
    std::vector<uint8_t> makerNoteBlob; // exact 0x927c payload if non-empty
};

std::vector<uint8_t> buildSyntheticDng(const DngBuildOptions& opt) {
    TiffWriter tw(true);
    // Reserve dummy pixel strip + minimal padding
    const uint32_t stripOff = tw.append(std::vector<uint8_t>(64, 0x11));

    // Reserve at least 16 bytes before MakerNote so LibRaw parse_makernote's fseek(-12) stays in-bounds
    tw.append(std::vector<uint8_t>(32, 0));

    std::vector<IfdEntrySpec> exifEntries = opt.extraExifEntries;
    if (!opt.makerNoteBlob.empty()) {
        const uint32_t mnOff = tw.append(opt.makerNoteBlob);
        // Append trailing zero guard bytes in case LibRaw reads slightly past short MakerNote payloads
        tw.append(std::vector<uint8_t>(64, 0));
        exifEntries.push_back(IfdEntrySpec{
            0x927cu, kTypeUndefined, static_cast<uint32_t>(opt.makerNoteBlob.size()), {}, true, mnOff
        });
    }

    uint32_t exifIfdOff = 0;
    if (!exifEntries.empty()) {
        exifIfdOff = tw.writeIfd(std::move(exifEntries));
    }

    std::vector<IfdEntrySpec> ifd0;
    ifd0.push_back(makeLongEntry(256, {opt.width}));
    ifd0.push_back(makeLongEntry(257, {opt.height}));
    ifd0.push_back(makeShortEntry(258, {12}));
    ifd0.push_back(makeShortEntry(259, {1}));     // Uncompressed
    ifd0.push_back(makeShortEntry(262, {34892})); // LinearRaw
    ifd0.push_back(makeAsciiEntry(271, opt.make));
    ifd0.push_back(makeAsciiEntry(272, opt.model));
    ifd0.push_back(makeOffsetEntry(273, kTypeLong, stripOff));
    ifd0.push_back(makeShortEntry(274, {opt.orientation}));
    ifd0.push_back(makeShortEntry(277, {1}));
    ifd0.push_back(makeLongEntry(278, {opt.height}));
    ifd0.push_back(makeLongEntry(279, {64}));
    ifd0.push_back(makeShortEntry(284, {1}));
    ifd0.push_back(IfdEntrySpec{50706, kTypeByte, 4, {1, 4, 0, 0}, false, 0}); // DNGVersion 1.4.0.0
    if (opt.hasDefaultCrop) {
        ifd0.push_back(makeLongEntry(50719, {opt.defaultCropOrigin[0], opt.defaultCropOrigin[1]}));
        ifd0.push_back(makeLongEntry(50720, {opt.defaultCropSize[0], opt.defaultCropSize[1]}));
    }
    if (exifIfdOff != 0) {
        ifd0.push_back(makeOffsetEntry(0x8769u, kTypeIfd, exifIfdOff));
    }
    for (const auto& extra : opt.extraIfd0Entries) {
        ifd0.push_back(extra);
    }

    const uint16_t ifd0Count = static_cast<uint16_t>(ifd0.size());
    const uint32_t ifd0Off = tw.writeIfd(std::move(ifd0), 0);
    tw.setIfd0(ifd0Off);

    if (opt.hasThumbnail) {
        // Minimal JPEG header SOI+EOI for thumbnail IFD
        const uint32_t jpgOff = tw.append({0xff, 0xd8, 0xff, 0xd9});
        std::vector<IfdEntrySpec> ifd1;
        ifd1.push_back(makeLongEntry(256, {opt.thumbW}));
        ifd1.push_back(makeLongEntry(257, {opt.thumbH}));
        ifd1.push_back(makeShortEntry(258, {8, 8, 8}));
        ifd1.push_back(makeShortEntry(259, {6})); // JPEG
        ifd1.push_back(makeShortEntry(262, {6})); // YCbCr
        ifd1.push_back(makeShortEntry(277, {3}));
        ifd1.push_back(makeOffsetEntry(513, kTypeLong, jpgOff));
        ifd1.push_back(makeLongEntry(514, {4}));
        const uint32_t ifd1Off = tw.writeIfd(std::move(ifd1), 0);
        tw.patchNextIfd(ifd0Off, ifd0Count, ifd1Off);
    }

    return tw.data();
}

// Helper for file-relative MakerNote IFDs (Sony, Canon, Ricoh, Panasonic) where tiff_get(base=0)
// resolves out-of-line payloads relative to file offset 0.
struct MnTagSpec {
    uint16_t tag = 0;
    uint16_t type = 0;
    uint32_t count = 0;
    std::vector<uint8_t> payload;
};

std::vector<uint8_t> buildDngWithFileRelativeMakerNote(
    DngBuildOptions opt,
    const std::vector<uint8_t>& mnHeader,
    std::vector<MnTagSpec> mnTags
) {
    std::sort(mnTags.begin(), mnTags.end(), [](const MnTagSpec& a, const MnTagSpec& b) {
        return a.tag < b.tag;
    });
    // First compute MakerNote size: header + 2 (count) + 12*N + 4 (next) + out-of-line payloads
    size_t mnBodySize = mnHeader.size() + 2u + mnTags.size() * 12u + 4u;
    size_t mnPayloadsSize = 0;
    for (const auto& t : mnTags) {
        if (t.payload.size() > 4u) {
            mnPayloadsSize += t.payload.size() + (t.payload.size() & 1u);
        }
    }
    const size_t totalMnSize = mnBodySize + mnPayloadsSize;

    // Build DNG once with placeholder MakerNote of exact size to learn its file offset!
    opt.makerNoteBlob.assign(totalMnSize, 0);
    std::vector<uint8_t> bytes = buildSyntheticDng(opt);

    // Find mnOff by locating the 0x927c entry? Better: build deterministically with TiffWriter directly,
    // or locate placeholder offset! Let's find the offset cleanly:
    // In buildSyntheticDng: 8-byte header + 64-byte strip + 32-byte padding = offset 104!
    // Let's verify exact offset by checking where the 0x927c entry points, or write a small helper.
    const size_t mnOff = 8u + 64u + 32u;
    std::vector<uint8_t> mn(totalMnSize, 0);
    std::memcpy(mn.data(), mnHeader.data(), mnHeader.size());
    size_t cursor = mnHeader.size();
    mn[cursor + 0] = static_cast<uint8_t>(mnTags.size() & 0xffu);
    mn[cursor + 1] = static_cast<uint8_t>((mnTags.size() >> 8) & 0xffu);
    cursor += 2u;
    size_t payloadCursor = mnBodySize;
    for (const auto& t : mnTags) {
        mn[cursor + 0] = static_cast<uint8_t>(t.tag & 0xffu);
        mn[cursor + 1] = static_cast<uint8_t>((t.tag >> 8) & 0xffu);
        mn[cursor + 2] = static_cast<uint8_t>(t.type & 0xffu);
        mn[cursor + 3] = static_cast<uint8_t>((t.type >> 8) & 0xffu);
        mn[cursor + 4] = static_cast<uint8_t>(t.count & 0xffu);
        mn[cursor + 5] = static_cast<uint8_t>((t.count >> 8) & 0xffu);
        mn[cursor + 6] = static_cast<uint8_t>((t.count >> 16) & 0xffu);
        mn[cursor + 7] = static_cast<uint8_t>((t.count >> 24) & 0xffu);
        if (t.payload.size() <= 4u) {
            for (size_t b = 0; b < t.payload.size(); ++b) {
                mn[cursor + 8 + b] = t.payload[b];
            }
        } else {
            const uint32_t absOff = static_cast<uint32_t>(mnOff + payloadCursor);
            mn[cursor + 8] = static_cast<uint8_t>(absOff & 0xffu);
            mn[cursor + 9] = static_cast<uint8_t>((absOff >> 8) & 0xffu);
            mn[cursor + 10] = static_cast<uint8_t>((absOff >> 16) & 0xffu);
            mn[cursor + 11] = static_cast<uint8_t>((absOff >> 24) & 0xffu);
            std::memcpy(mn.data() + payloadCursor, t.payload.data(), t.payload.size());
            payloadCursor += t.payload.size() + (t.payload.size() & 1u);
        }
        cursor += 12u;
    }
    std::memcpy(bytes.data() + mnOff, mn.data(), mn.size());
    return bytes;
}

// Helper for self-contained TIFF-based MakerNotes where offsets are relative to a header inside MakerNote
// (Nikon, Fujifilm, Olympus, Pentax).
std::vector<uint8_t> buildRelativeMakerNote(
    const std::vector<uint8_t>& prefix,
    uint32_t baseOffsetInPrefix,
    const std::vector<IfdEntrySpec>& entries,
    bool le = true
) {
    TiffWriter inner(le);
    // Replace inner's 8-byte header with prefix, keeping baseOffsetInPrefix as relativeBase
    inner.data() = prefix;
    // Pad to even if needed
    const uint32_t ifdOff = inner.writeIfdBeforePayloads(entries, 0, baseOffsetInPrefix);
    (void)ifdOff;
    return inner.data();
}

sony2fuji_focus_point_info initInfoQuery() {
    sony2fuji_focus_point_info info{};
    info.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
    info.struct_size = sizeof(info);
    return info;
}

sony2fuji_focus_point_projection initProjectionQuery() {
    sony2fuji_focus_point_projection proj{};
    proj.version = SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION;
    proj.struct_size = sizeof(proj);
    return proj;
}

sony2fuji_focus_point_info inspectFile(const fs::path& path) {
    sony2fuji_focus_point_info info = initInfoQuery();
    const sony2fuji_status st = sony2fuji_inspect_raw_focus_point(path.u8string().c_str(), &info);
    RAWLAB_REQUIRE(st == SONY2FUJI_STATUS_OK, "inspect failed for " + path.u8string() + " status=" + std::to_string(st));
    return info;
}

void checkNear(double actual, double expected, double tol, const std::string& label) {
    const double diff = std::abs(actual - expected);
    if (!check(std::isfinite(actual) && diff <= tol,
               label + ": got " + std::to_string(actual) + " expected " + std::to_string(expected))) {
        throw std::runtime_error(label + " mismatch");
    }
}

std::vector<uint8_t> buildCanonAfInfo2(
    uint16_t numPts,
    uint16_t validPts,
    uint16_t imgW,
    uint16_t imgH,
    uint16_t afW,
    uint16_t afH,
    const std::vector<uint16_t>& widths,
    const std::vector<uint16_t>& heights,
    const std::vector<int16_t>& xPos,
    const std::vector<int16_t>& yPos,
    const std::vector<uint16_t>& bitmask,
    bool le = true
) {
    const uint16_t totalBytes = static_cast<uint16_t>((8u + 4u * numPts + bitmask.size()) * 2u);
    std::vector<uint8_t> out;
    pushU16(out, totalBytes, le);
    pushU16(out, 0, le); // afMode
    pushU16(out, numPts, le);
    pushU16(out, validPts, le);
    pushU16(out, imgW, le);
    pushU16(out, imgH, le);
    pushU16(out, afW, le);
    pushU16(out, afH, le);
    for (uint16_t w : widths) pushU16(out, w, le);
    for (uint16_t h : heights) pushU16(out, h, le);
    for (int16_t x : xPos) pushI16(out, x, le);
    for (int16_t y : yPos) pushI16(out, y, le);
    for (uint16_t m : bitmask) pushU16(out, m, le);
    return out;
}

std::vector<uint8_t> buildCanonAfInfo1(
    uint16_t numPts,
    uint16_t validPts,
    uint16_t imgW,
    uint16_t imgH,
    uint16_t afW,
    uint16_t afH,
    uint16_t areaW,
    uint16_t areaH,
    const std::vector<int16_t>& xPos,
    const std::vector<int16_t>& yPos,
    const std::vector<uint16_t>& bitmask,
    bool le = true
) {
    std::vector<uint8_t> out;
    pushU16(out, numPts, le);
    pushU16(out, validPts, le);
    pushU16(out, imgW, le);
    pushU16(out, imgH, le);
    pushU16(out, afW, le);
    pushU16(out, afH, le);
    pushU16(out, areaW, le);
    pushU16(out, areaH, le);
    for (int16_t x : xPos) pushI16(out, x, le);
    for (int16_t y : yPos) pushI16(out, y, le);
    for (uint16_t m : bitmask) pushU16(out, m, le);
    return out;
}

std::vector<uint8_t> buildNikonAfInfo2(
    const char ver4[4],
    size_t bodyLen,
    size_t afWOffset,
    uint16_t afW,
    uint16_t afH,
    uint16_t x,
    uint16_t y,
    uint16_t w,
    uint16_t h,
    bool le = true
) {
    std::vector<uint8_t> out(4u + bodyLen, 0);
    std::memcpy(out.data(), ver4, 4);
    auto write16 = [&](size_t off, uint16_t v) {
        if (le) {
            out[4u + off + 0] = static_cast<uint8_t>(v & 0xffu);
            out[4u + off + 1] = static_cast<uint8_t>((v >> 8) & 0xffu);
        } else {
            out[4u + off + 0] = static_cast<uint8_t>((v >> 8) & 0xffu);
            out[4u + off + 1] = static_cast<uint8_t>(v & 0xffu);
        }
    };
    write16(afWOffset + 0, afW);
    write16(afWOffset + 2, afH);
    write16(afWOffset + 4, x);
    write16(afWOffset + 6, y);
    write16(afWOffset + 8, w);
    write16(afWOffset + 10, h);
    return out;
}

std::vector<uint8_t> buildNikonMakerNote(
    const std::string& focusModeAscii,
    const std::vector<uint8_t>& afInfo2,
    bool includeHighSpeedCrop,
    uint16_t cropW,
    uint16_t cropH,
    uint16_t sensorW,
    uint16_t sensorH,
    uint16_t cropLeft,
    uint16_t cropTop,
    bool includeCollision004d = false
) {
    // Header: "Nikon\0\x02\0\0\0" (10 bytes), then TIFF header at offset 10 ("II*\0" + off=8)
    std::vector<uint8_t> prefix = {'N', 'i', 'k', 'o', 'n', 0, 2, 0, 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0};
    std::vector<IfdEntrySpec> entries;
    entries.push_back(makeAsciiEntry(0x0007u, focusModeAscii));
    if (!afInfo2.empty()) {
        entries.push_back(IfdEntrySpec{0x00b7u, kTypeUndefined, static_cast<uint32_t>(afInfo2.size()), afInfo2, false, 0});
    }
    if (includeHighSpeedCrop) {
        entries.push_back(makeShortEntry(0x001bu, {1, cropW, cropH, sensorW, sensorH, cropLeft, cropTop}));
    }
    if (includeCollision004d) {
        entries.push_back(IfdEntrySpec{0x004du, kTypeRational, 2, rationalPayload({{515, 1024}, {567, 1024}}), false, 0});
    }
    return buildRelativeMakerNote(prefix, 10u, entries, true);
}

std::vector<uint8_t> buildMinimalJpegWithPanasonicExif(
    uint16_t focusMode,
    uint32_t num0,
    uint32_t den0,
    uint32_t num1,
    uint32_t den1,
    bool includeAfPoint = true,
    uint32_t focusModeCount = 1u,
    bool forceOobFocusModeOffset = false
) {
    // Build inner TIFF starting at byte 0 of APP1 Exif payload
    TiffWriter tw(true);
    const uint32_t mnOff = 8u;
    const uint16_t entryCount = includeAfPoint ? 2u : 1u;
    const uint32_t fmOutOfLineBytes = (focusModeCount > 2u && !forceOobFocusModeOffset) ? (focusModeCount * 2u) : 0u;
    const uint32_t afBytes = includeAfPoint ? 16u : 0u;
    const uint32_t mnSize = 12u + 2u + static_cast<uint32_t>(entryCount) * 12u + 4u + fmOutOfLineBytes + afBytes;
    tw.append(std::vector<uint8_t>(mnSize, 0));

    std::vector<uint8_t> mn(mnSize, 0);
    std::memcpy(mn.data(), "Panasonic\0\0\0", 12);
    mn[12] = static_cast<uint8_t>(entryCount);
    mn[13] = 0;
    auto writeEntry = [&](size_t idx, uint16_t tag, uint16_t type, uint32_t count, uint32_t val) {
        const size_t o = 14u + idx * 12u;
        mn[o + 0] = static_cast<uint8_t>(tag & 0xffu);
        mn[o + 1] = static_cast<uint8_t>((tag >> 8) & 0xffu);
        mn[o + 2] = static_cast<uint8_t>(type & 0xffu);
        mn[o + 3] = static_cast<uint8_t>((type >> 8) & 0xffu);
        mn[o + 4] = static_cast<uint8_t>(count & 0xffu);
        mn[o + 5] = static_cast<uint8_t>((count >> 8) & 0xffu);
        mn[o + 6] = static_cast<uint8_t>((count >> 16) & 0xffu);
        mn[o + 7] = static_cast<uint8_t>((count >> 24) & 0xffu);
        mn[o + 8] = static_cast<uint8_t>(val & 0xffu);
        mn[o + 9] = static_cast<uint8_t>((val >> 8) & 0xffu);
        mn[o + 10] = static_cast<uint8_t>((val >> 16) & 0xffu);
        mn[o + 11] = static_cast<uint8_t>((val >> 24) & 0xffu);
    };
    uint32_t payloadCursor = mnOff + 12u + 2u + static_cast<uint32_t>(entryCount) * 12u + 4u;
    if (focusModeCount <= 2u) {
        writeEntry(0, 0x0007u, kTypeShort, focusModeCount, focusMode);
    } else if (forceOobFocusModeOffset) {
        writeEntry(0, 0x0007u, kTypeShort, focusModeCount, 0x7fffffffu);
    } else {
        const uint32_t fmOff = payloadCursor;
        payloadCursor += fmOutOfLineBytes;
        writeEntry(0, 0x0007u, kTypeShort, focusModeCount, fmOff);
        mn[fmOff - mnOff + 0] = static_cast<uint8_t>(focusMode & 0xffu);
        mn[fmOff - mnOff + 1] = static_cast<uint8_t>((focusMode >> 8) & 0xffu);
    }
    if (includeAfPoint) {
        const uint32_t ratOff = payloadCursor;
        writeEntry(1, 0x004du, kTypeRational, 2u, ratOff);
        const auto rat = rationalPayload({{num0, den0}, {num1, den1}}, true);
        std::memcpy(mn.data() + (ratOff - mnOff), rat.data(), rat.size());
    }
    std::memcpy(tw.data().data() + mnOff, mn.data(), mn.size());

    const uint32_t exifIfdOff = tw.writeIfd({
        IfdEntrySpec{0x927cu, kTypeUndefined, mnSize, {}, true, mnOff}
    });
    const uint32_t ifd0Off = tw.writeIfd({
        makeOffsetEntry(0x8769u, kTypeIfd, exifIfdOff)
    });
    tw.setIfd0(ifd0Off);

    std::vector<uint8_t> jpeg = {0xff, 0xd8, 0xff, 0xe1};
    const uint16_t segLen = static_cast<uint16_t>(2u + 6u + tw.data().size());
    pushU16(jpeg, segLen, false); // JPEG APP1 length is big-endian
    const char exifHdr[6] = {'E', 'x', 'i', 'f', 0, 0};
    jpeg.insert(jpeg.end(), exifHdr, exifHdr + 6);
    jpeg.insert(jpeg.end(), tw.data().begin(), tw.data().end());
    jpeg.push_back(0xff);
    jpeg.push_back(0xd9);
    return jpeg;
}

std::vector<uint8_t> minimalPng() {
    // Valid 1x1 RGB PNG
    return {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
        0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xde,
        0x00, 0x00, 0x00, 0x0c, 0x49, 0x44, 0x41, 0x54,
        0x08, 0xd7, 0x63, 0xf8, 0xcf, 0xc0, 0x00, 0x00,
        0x03, 0x01, 0x01, 0x00, 0x18, 0xdd, 0x8d, 0xb0,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44,
        0xae, 0x42, 0x60, 0x82
    };
}

void testSonyExtraction(const fs::path& dir) {
    // 1. FocusLocation (0x2027) + AF (0x201b = 2)
    {
        DngBuildOptions opt;
        opt.make = "SONY";
        opt.model = "ILCE-7M4";
        opt.width = 7008;
        opt.height = 4672;
        const auto bytes = buildDngWithFileRelativeMakerNote(
            opt,
            {'S', 'O', 'N', 'Y', ' ', 'D', 'S', 'C', ' ', 0, 0, 0},
            {
                {0x201bu, kTypeByte, 1, {2}},
                {0x2027u, kTypeShort, 4, u16Payload({7008, 4672, 1752, 2336})}
            }
        );
        const fs::path p = dir / "sony_focus_loc.dng";
        writeBytes(p, bytes);
        const auto info = inspectFile(p);
        require(info.available == 1 && info.status == SONY2FUJI_FOCUS_POINT_AVAILABLE, "Sony FocusLocation available");
        require(info.source == SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION, "Sony FocusLocation source");
        require(info.focus_mode == SONY2FUJI_FOCUS_MODE_AUTO, "Sony AF mode");
        require(info.has_box == 0, "Sony FocusLocation is point-only");
        require(info.oriented_source_width == 7008 && info.oriented_source_height == 4672, "Sony oriented size");
        checkNear(info.norm_x, 1752.5 / 7008.0, 1e-12, "Sony FocusLocation norm_x");
        checkNear(info.norm_y, 2336.5 / 4672.0, 1e-12, "Sony FocusLocation norm_y");
    }

    // 2. FlexibleSpotPosition (0x201d) fallback on 640x480 grid when FocusLocation[0]==0
    {
        DngBuildOptions opt;
        opt.make = "SONY";
        opt.model = "ILCE-7M3";
        opt.width = 6000;
        opt.height = 4000;
        const auto bytes = buildDngWithFileRelativeMakerNote(
            opt,
            {'S', 'O', 'N', 'Y', ' ', 'D', 'S', 'C', ' ', 0, 0, 0},
            {
                {0x201bu, kTypeByte, 1, {3}},
                {0x201cu, kTypeByte, 1, {3}}, // FlexibleSpot
                {0x201du, kTypeShort, 2, u16Payload({160, 360})}
            }
        );
        const fs::path p = dir / "sony_flex_spot.dng";
        writeBytes(p, bytes);
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_SONY_FLEXIBLE_SPOT, "Sony FlexibleSpot source");
        require(info.has_box == 0, "Sony FlexibleSpot is point-only");
        checkNear(info.norm_x, 160.5 / 640.0, 1e-12, "Sony FlexibleSpot norm_x");
        checkNear(info.norm_y, 360.5 / 480.0, 1e-12, "Sony FlexibleSpot norm_y");
    }

    // 3. MF rejection even when FocusLocation carries stale cursor coords
    {
        DngBuildOptions opt;
        opt.make = "SONY";
        opt.model = "ILCE-7M4";
        opt.width = 7008;
        opt.height = 4672;
        const auto bytes = buildDngWithFileRelativeMakerNote(
            opt,
            {'S', 'O', 'N', 'Y', ' ', 'D', 'S', 'C', ' ', 0, 0, 0},
            {
                {0x201bu, kTypeByte, 1, {0}}, // LIBRAW_SONY_FOCUSMODE_MF
                {0x2027u, kTypeShort, 4, u16Payload({7008, 4672, 3500, 2300})}
            }
        );
        const fs::path p = dir / "sony_mf.dng";
        writeBytes(p, bytes);
        const auto info = inspectFile(p);
        require(info.available == 0, "Sony MF must be unavailable");
        require(info.status == SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, "Sony MF status");
        require(info.focus_mode == SONY2FUJI_FOCUS_MODE_MANUAL, "Sony MF focus_mode");
        require(info.source == SONY2FUJI_FOCUS_SOURCE_NONE, "Sony MF source none");
    }
}

void testCanonExtraction(const fs::path& dir) {
    // Canon CameraSettings (tag 0x0001): word[7] is FocusMode (0=OneShot AF, 3=MF, 6=MF)
    auto canonCamSettings = [](uint16_t focusMode) {
        std::vector<uint16_t> words(24, 0);
        words[7] = focusMode;
        return u16Payload(words);
    };

    // 1. Tag 0x0012 (AFInfo) with scalar areaW/areaH, crop scaling (imgW < afW), and +Y up flip
    {
        DngBuildOptions opt;
        opt.make = "Canon";
        opt.model = "EOS R5";
        opt.width = 5000;
        opt.height = 3332;
        const auto af1 = buildCanonAfInfo1(
            2, 2,
            5000, 3332, // cropped image dimensions < afW/afH
            8000, 5332,
            200, 150,   // scalar areaW, areaH
            {500, 500},
            {500, -500}, // first active bit is pt=0 (+500 up -> v < 0.5)
            {0x0001u}    // only pt=0 active
        );
        const auto bytes = buildDngWithFileRelativeMakerNote(
            opt, {},
            {
                {0x0001u, kTypeShort, 24, canonCamSettings(0)},
                {0x0012u, kTypeShort, static_cast<uint32_t>(af1.size() / 2u), af1}
            }
        );
        const fs::path p = dir / "canon_0012_crop.dng";
        writeBytes(p, bytes);
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_CANON_AF_INFO, "Canon 0x0012 available");
        require(info.focus_mode == SONY2FUJI_FOCUS_MODE_AUTO, "Canon AF mode");
        require(info.has_box == 1, "Canon 0x0012 has box");
        checkNear(info.norm_x, 0.5 + 500.0 / 5000.0, 1e-12, "Canon 0x0012 crop-scaled u");
        checkNear(info.norm_y, 0.5 - 500.0 / 3332.0, 1e-12, "Canon 0x0012 +Y-up v");
        checkNear(info.norm_width, 200.0 / 5000.0, 1e-12, "Canon 0x0012 scalar width");
        checkNear(info.norm_height, 150.0 / 3332.0, 1e-12, "Canon 0x0012 scalar height");
    }

    // 2. Tag 0x0026 & 0x003c (AFInfo2) with multi-bit union bounding box
    for (uint16_t tag : {uint16_t(0x0026u), uint16_t(0x003cu)}) {
        DngBuildOptions opt;
        opt.make = "Canon";
        opt.model = "EOS R5 Mark II";
        opt.width = 8192;
        opt.height = 5464;
        const auto af2 = buildCanonAfInfo2(
            3, 3,
            8192, 5464,
            8192, 5464,
            {100, 100, 200},
            {100, 100, 200},
            {-100, 100, 2000},
            {200, -200, 0},
            {0x0003u} // pt 0 and pt 1 active; pt 2 inactive
        );
        const auto bytes = buildDngWithFileRelativeMakerNote(
            opt, {},
            {
                {0x0001u, kTypeShort, 24, canonCamSettings(1)},
                {tag, kTypeShort, static_cast<uint32_t>(af2.size() / 2u), af2}
            }
        );
        const fs::path p = dir / ("canon_" + std::to_string(tag) + ".dng");
        writeBytes(p, bytes);
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_CANON_AF_INFO, "Canon AFInfo2 available");
        require(info.has_box == 1, "Canon AFInfo2 has union box");
        // Union of [-100-50, +100+50] = [-150, +150] -> width=300; [+200+50, -200-50] -> height=500
        checkNear(info.norm_x, 0.5, 1e-12, "Canon AFInfo2 union center x");
        checkNear(info.norm_y, 0.5, 1e-12, "Canon AFInfo2 union center y");
        checkNear(info.norm_width, 300.0 / 8192.0, 1e-12, "Canon AFInfo2 union width");
        checkNear(info.norm_height, 500.0 / 5464.0, 1e-12, "Canon AFInfo2 union height");
    }

    // 3. Canon MF (FocusMode 3 and 6)
    for (uint16_t mfMode : {uint16_t(3), uint16_t(6)}) {
        DngBuildOptions opt;
        opt.make = "Canon";
        opt.model = "EOS R5";
        opt.width = 8192;
        opt.height = 5464;
        const auto af2 = buildCanonAfInfo2(1, 1, 8192, 5464, 8192, 5464, {200}, {200}, {0}, {0}, {1});
        const auto bytes = buildDngWithFileRelativeMakerNote(
            opt, {},
            {
                {0x0001u, kTypeShort, 24, canonCamSettings(mfMode)},
                {0x0026u, kTypeShort, static_cast<uint32_t>(af2.size() / 2u), af2}
            }
        );
        const fs::path p = dir / ("canon_mf_" + std::to_string(mfMode) + ".dng");
        writeBytes(p, bytes);
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, "Canon MF rejected");
        require(info.focus_mode == SONY2FUJI_FOCUS_MODE_MANUAL, "Canon MF mode");
    }
}

void testNikonExtraction(const fs::path& dir) {
    // 1. v300 (len >= 50, afW at body byte 38)
    {
        DngBuildOptions opt;
        opt.make = "NIKON CORPORATION";
        opt.model = "NIKON Z 6";
        opt.width = 6048;
        opt.height = 4024;
        const auto af = buildNikonAfInfo2("0300", 50, 38, 6048, 4024, 1512, 2012, 300, 200);
        opt.makerNoteBlob = buildNikonMakerNote("AF-S  ", af, false, 0, 0, 0, 0, 0, 0);
        const fs::path p = dir / "nikon_v300.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_NIKON_AF_INFO, "Nikon v300 available");
        require(info.focus_mode == SONY2FUJI_FOCUS_MODE_AUTO, "Nikon AF-S mode");
        require(info.has_box == 1, "Nikon v300 has box");
        checkNear(info.norm_x, 1512.5 / 6048.0, 1e-12, "Nikon v300 norm_x");
        checkNear(info.norm_y, 2012.5 / 4024.0, 1e-12, "Nikon v300 norm_y");
        checkNear(info.norm_width, 300.0 / 6048.0, 1e-12, "Nikon v300 norm_width");
        checkNear(info.norm_height, 200.0 / 4024.0, 1e-12, "Nikon v300 norm_height");
    }

    // 2. v400 with SensorHighSpeedCrop (pre-cropped raw_width < fullRawW, e.g. Z50_2 1:1)
    {
        DngBuildOptions opt;
        opt.make = "NIKON CORPORATION";
        opt.model = "NIKON Z50_2";
        opt.width = 3712; // pre-cropped active width
        opt.height = 3712;
        // fullRawW = max(3712, 5600) = 5600; afW = 5568; 0.5*(5600 - 5568) = 16
        // cleft = 944 -> cropOffX = 944 - 16 = 928; ctop = 0 -> cropOffY = 0
        const auto af = buildNikonAfInfo2("0400", 70, 58, 5568, 3712, 2784, 1856, 180, 180);
        opt.makerNoteBlob = buildNikonMakerNote("AF-C  ", af, true, 3712, 3712, 5600, 3712, 944, 0);
        const fs::path p = dir / "nikon_v400_crop.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_NIKON_AF_INFO, "Nikon v400 crop available");
        checkNear(info.norm_x, (2784.5 - 928.0) / 3712.0, 1e-12, "Nikon v400 pre-cropped norm_x");
        checkNear(info.norm_y, 1856.5 / 3712.0, 1e-12, "Nikon v400 pre-cropped norm_y");
    }

    // 3. v400 with full raw buffer (raw_width >= fullRawW) + DefaultCropOrigin margin
    {
        DngBuildOptions opt;
        opt.make = "NIKON CORPORATION";
        opt.model = "NIKON Z 8";
        opt.width = 8280;
        opt.height = 5520;
        opt.hasDefaultCrop = true;
        opt.defaultCropOrigin[0] = 16;
        opt.defaultCropOrigin[1] = 10;
        opt.defaultCropSize[0] = 5400; // DX crop inside full 8280x5520 buffer
        opt.defaultCropSize[1] = 3600;
        // fullRawW = 8280, afW = 8256 -> 0.5*(8280 - 8256) = 12; left_margin=16 -> cropOffX = 16 - 12 = 4
        const auto af = buildNikonAfInfo2("0401", 70, 58, 8256, 5504, 2704, 1810, 0, 0);
        opt.makerNoteBlob = buildNikonMakerNote("AF-A  ", af, true, 5400, 3600, 8280, 5520, 1440, 960);
        const fs::path p = dir / "nikon_v401_fullraw.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 1 && info.has_box == 0, "Nikon zero box dims -> point-only");
        checkNear(info.norm_x, (2704.5 - 4.0) / 5400.0, 1e-12, "Nikon full-raw cropOffX");
        checkNear(info.norm_y, (1810.5 - 2.0) / 3600.0, 1e-12, "Nikon full-raw cropOffY");
    }

    // 4. Nikon MF ("MANUAL" / "mf-c")
    for (const std::string& modeStr : {"MANUAL", "mf-c  "}) {
        DngBuildOptions opt;
        opt.make = "NIKON CORPORATION";
        opt.model = "NIKON Z 8";
        opt.width = 8256;
        opt.height = 5504;
        const auto af = buildNikonAfInfo2("0400", 70, 58, 8256, 5504, 4000, 2700, 200, 200);
        opt.makerNoteBlob = buildNikonMakerNote(modeStr, af, false, 0, 0, 0, 0, 0, 0);
        const fs::path p = dir / ("nikon_mf_" + std::string(1, modeStr[0]) + ".dng");
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, "Nikon MF rejected: " + modeStr);
        require(info.focus_mode == SONY2FUJI_FOCUS_MODE_MANUAL, "Nikon MF mode");
    }
}

void testFujiExtraction(const fs::path& dir) {
    auto buildFujiMn = [](uint16_t focusMode, uint16_t px, uint16_t py) {
        std::vector<uint8_t> prefix = {'F', 'U', 'J', 'I', 'F', 'I', 'L', 'M', 0x0c, 0x00, 0x00, 0x00};
        return buildRelativeMakerNote(prefix, 0u, {
            makeShortEntry(0x1021u, {focusMode}),
            makeShortEntry(0x1023u, {px, py})
        }, true);
    };

    // 1. Valid FocusPixel in thumbnail.twidth x theight + EXIF orientation 8 (flip=5)
    {
        DngBuildOptions opt;
        opt.make = "FUJIFILM";
        opt.model = "X-T5";
        opt.width = 7728;
        opt.height = 5152;
        opt.orientation = 8; // LibRaw flip = 5 (swap + flip x/y per t_flip[8&7] = '5')
        opt.hasThumbnail = true;
        opt.thumbW = 4416;
        opt.thumbH = 2944;
        opt.makerNoteBlob = buildFujiMn(0, 1104, 736);
        const fs::path p = dir / "fuji_flip5.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_FUJI_FOCUS_PIXEL, "Fuji FocusPixel available");
        require(info.raw_flip == 5 && info.exif_orientation == 8, "Fuji orientation=8 -> flip=5");
        require(info.oriented_source_width == 5152 && info.oriented_source_height == 7728, "Fuji oriented swapped dimensions");
        // Stage A: u = 1104.5/4416, v = 736.5/2944
        // flip=5 (1 | 4): su = 1 - u, then swap(su, sv) -> norm_x = v, norm_y = 1 - u
        checkNear(info.norm_x, 736.5 / 2944.0, 1e-12, "Fuji flip=5 norm_x");
        checkNear(info.norm_y, 1.0 - 1104.5 / 4416.0, 1e-12, "Fuji flip=5 norm_y");
    }

    // 2. 0xffff sentinel -> NO_AF_METADATA
    {
        DngBuildOptions opt;
        opt.make = "FUJIFILM";
        opt.model = "X-T5";
        opt.hasThumbnail = true;
        opt.thumbW = 4416;
        opt.thumbH = 2944;
        opt.makerNoteBlob = buildFujiMn(0, 0xffffu, 0xffffu);
        const fs::path p = dir / "fuji_sentinel.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_NO_AF_METADATA, "Fuji 0xffff sentinel rejected");
    }

    // 3. MF (FocusMode == 1) -> MANUAL_FOCUS
    {
        DngBuildOptions opt;
        opt.make = "FUJIFILM";
        opt.model = "X-T5";
        opt.hasThumbnail = true;
        opt.thumbW = 4416;
        opt.thumbH = 2944;
        opt.makerNoteBlob = buildFujiMn(1, 2000, 1400);
        const fs::path p = dir / "fuji_mf.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, "Fuji MF rejected");
    }

    // 4. Missing thumbnail (twidth == 0) must NOT fall back to sizes.width x sizes.height
    {
        DngBuildOptions opt;
        opt.make = "FUJIFILM";
        opt.model = "X-T5";
        opt.hasThumbnail = false;
        opt.makerNoteBlob = buildFujiMn(0, 1000, 800);
        const fs::path p = dir / "fuji_no_thumb.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_UNSUPPORTED_FORMAT, "Fuji without thumbnail -> UNSUPPORTED_FORMAT");
    }
}

void testOlympusExtraction(const fs::path& dir) {
    auto buildOlympusMn = [](const std::vector<IfdEntrySpec>& camSettingsEntries,
                             const std::vector<IfdEntrySpec>& focusInfoEntries = {}) {
        // Header "OLYMPUS\0II\x03\x00" (12 bytes), base = 0
        // Top MakerNote IFD has 0x2020 (CameraSettings) and optionally 0x2050 (FocusInfo)
        TiffWriter mn(true);
        mn.data() = {'O', 'L', 'Y', 'M', 'P', 'U', 'S', 0, 'I', 'I', 3, 0};
        const size_t topEntryCount = focusInfoEntries.empty() ? 1u : 2u;
        const uint32_t topIfdOff = 12u;
        mn.data().resize(topIfdOff + 2u + topEntryCount * 12u + 4u, 0);
        const uint32_t camIfdOff = mn.writeIfd(camSettingsEntries, 0, 0);
        const uint32_t focusIfdOff = focusInfoEntries.empty() ? 0u : mn.writeIfd(focusInfoEntries, 0, 0);
        mn.data().resize(std::max<size_t>(mn.data().size(), (focusIfdOff ? focusIfdOff : camIfdOff) + 64u), 0);

        mn.data()[12] = static_cast<uint8_t>(topEntryCount);
        mn.data()[13] = 0;
        auto writeTopEntry = [&](size_t idx, uint16_t tag, uint32_t off) {
            const size_t o = topIfdOff + 2u + idx * 12u;
            mn.data()[o + 0] = static_cast<uint8_t>(tag & 0xffu);
            mn.data()[o + 1] = static_cast<uint8_t>((tag >> 8) & 0xffu);
            mn.data()[o + 2] = static_cast<uint8_t>(kTypeIfd & 0xffu);
            mn.data()[o + 3] = 0;
            mn.data()[o + 4] = 1; mn.data()[o + 5] = 0; mn.data()[o + 6] = 0; mn.data()[o + 7] = 0;
            patchU32(mn.data(), o + 8u, off, true);
        };
        writeTopEntry(0, 0x2020u, camIfdOff);
        if (!focusInfoEntries.empty()) {
            writeTopEntry(1, 0x2050u, focusIfdOff);
        }
        return mn.data();
    };

    // 1. Truncated 0x0305 len == 2 (overread protection) with percentage values
    {
        DngBuildOptions opt;
        opt.make = "OLYMPUS CORPORATION";
        opt.model = "E-M1MarkII";
        opt.makerNoteBlob = buildOlympusMn(
            {
                makeShortEntry(0x0301u, {2}), // S-AF
                IfdEntrySpec{0x0305u, kTypeRational, 2, rationalPayload({{35, 1}, {72, 1}}), false, 0}
            },
            {makeShortEntry(0x0209u, {1})} // AutoFocus = 1
        );
        const fs::path p = dir / "olympus_0305_len2.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_OLYMPUS_AF, "Olympus truncated 0x0305 available");
        require(info.has_box == 0, "Olympus 0x0305 point-only");
        checkNear(info.norm_x, 0.35, 1e-12, "Olympus 0x0305 len=2 x");
        checkNear(info.norm_y, 0.72, 1e-12, "Olympus 0x0305 len=2 y");
    }

    // 2. Fallback 0x0304 AFAreas LONG byte unpacking
    {
        const uint32_t packed = (51u << 24) | (102u << 16) | (153u << 8) | 204u;
        DngBuildOptions opt;
        opt.make = "OM Digital Solutions";
        opt.model = "OM-1";
        opt.makerNoteBlob = buildOlympusMn(
            {
                makeShortEntry(0x0301u, {2}),
                makeLongEntry(0x0304u, {0u, packed})
            },
            {makeShortEntry(0x0209u, {1})}
        );
        const fs::path p = dir / "olympus_0304.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_OLYMPUS_AF, "Olympus 0x0304 available");
        require(info.has_box == 1, "Olympus 0x0304 has box");
        checkNear(info.norm_x, (51.0 + 153.0) / (2.0 * 255.0), 1e-12, "Olympus 0x0304 x");
        checkNear(info.norm_y, (102.0 + 204.0) / (2.0 * 255.0), 1e-12, "Olympus 0x0304 y");
        checkNear(info.norm_width, (153.0 - 51.0) / 255.0, 1e-12, "Olympus 0x0304 w");
        checkNear(info.norm_height, (204.0 - 102.0) / 255.0, 1e-12, "Olympus 0x0304 h");
    }

    // 3. Olympus MF (AutoFocus == 0 via 0x2050:0x0209, and FocusMode[0] == 1 with zero coords)
    {
        DngBuildOptions opt;
        opt.make = "OLYMPUS CORPORATION";
        opt.model = "OM-1";
        opt.makerNoteBlob = buildOlympusMn(
            {
                makeShortEntry(0x0301u, {1}),
                IfdEntrySpec{0x0305u, kTypeRational, 2, rationalPayload({{50, 1}, {50, 1}}), false, 0}
            },
            {makeShortEntry(0x0209u, {0})} // AutoFocus = 0 (MF)
        );
        const fs::path p = dir / "olympus_mf.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, "Olympus MF rejected");
    }
    {
        DngBuildOptions opt;
        opt.make = "OLYMPUS CORPORATION";
        opt.model = "OM-1";
        opt.makerNoteBlob = buildOlympusMn({makeShortEntry(0x0301u, {1})});
        const fs::path p = dir / "olympus_mf_fm1.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, "Olympus FocusMode[0]==1 MF rejected");
    }
}

void testPentaxRicohExtraction(const fs::path& dir) {
    // 1. Ricoh GR III with CroppedImageWidth/Height
    {
        DngBuildOptions opt;
        opt.make = "RICOH IMAGING COMPANY, LTD.";
        opt.model = "GR III";
        const auto bytes = buildDngWithFileRelativeMakerNote(
            opt,
            {'R', 'i', 'c', 'o', 'h', 0, 0, 0},
            {
                {0x1200u, kTypeShort, 1, u16Payload({1})},     // AFStatus = locked
                {0x1203u, kTypeLong, 1, u32Payload({1200})},   // AFAreaXPosition
                {0x1204u, kTypeLong, 1, u32Payload({900})},    // AFAreaYPosition
                {0x1601u, kTypeLong, 1, u32Payload({6000})},   // SensorWidth
                {0x1602u, kTypeLong, 1, u32Payload({4000})},   // SensorHeight
                {0x1603u, kTypeLong, 1, u32Payload({4800})},   // CroppedImageWidth
                {0x1604u, kTypeLong, 1, u32Payload({3200})}    // CroppedImageHeight
            }
        );
        const fs::path p = dir / "ricoh_gr3.dng";
        writeBytes(p, bytes);
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_PENTAX_RICOH_AF, "Ricoh AF available");
        require(info.has_box == 0, "Ricoh AF point-only");
        checkNear(info.norm_x, 1200.5 / 4800.0, 1e-12, "Ricoh crop-scaled norm_x");
        checkNear(info.norm_y, 900.5 / 3200.0, 1e-12, "Ricoh crop-scaled norm_y");
    }

    // 2. Pentax DSLR -> UNSUPPORTED_FORMAT (and tag 0x004d does not collide with Panasonic)
    {
        DngBuildOptions opt;
        opt.make = "PENTAX";
        opt.model = "PENTAX K-1";
        std::vector<uint8_t> prefix = {'P', 'E', 'N', 'T', 'A', 'X', ' ', 0, 'I', 'I'};
        opt.makerNoteBlob = buildRelativeMakerNote(prefix, 0u, {
            makeShortEntry(0x000du, {0}),     // AF-S
            makeLongEntry(0x000fu, {1}),      // AFPointsInFocus
            IfdEntrySpec{0x004du, kTypeRational, 2, rationalPayload({{515, 1024}, {567, 1024}}), false, 0}
        }, true);
        const fs::path p = dir / "pentax_k1.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_UNSUPPORTED_FORMAT,
                "Pentax DSLR returns UNSUPPORTED_FORMAT without Panasonic 0x004d collision");
    }
}

void testPanasonicExtraction(const fs::path& dir) {
    // 1. MakerNote 0x004d + 0x0007 != 2
    {
        DngBuildOptions opt;
        opt.make = "Panasonic";
        opt.model = "DC-S5";
        const auto bytes = buildDngWithFileRelativeMakerNote(
            opt,
            {'P', 'a', 'n', 'a', 's', 'o', 'n', 'i', 'c', 0, 0, 0},
            {
                {0x0007u, kTypeShort, 1, u16Payload({1})},
                {0x004du, kTypeRational, 2, rationalPayload({{515, 1024}, {567, 1024}})}
            }
        );
        const fs::path p = dir / "panasonic_mn.dng";
        writeBytes(p, bytes);
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_PANASONIC_AF, "Panasonic MakerNote AF available");
        checkNear(info.norm_x, 515.0 / 1024.0, 1e-12, "Panasonic norm_x");
        checkNear(info.norm_y, 567.0 / 1024.0, 1e-12, "Panasonic norm_y");
    }

    // 2. RW2-style JpgFromRaw (0x002e -> 0x3002e via PanasonicRaw tag 0x0001="0100")
    {
        DngBuildOptions opt;
        opt.make = "Panasonic";
        opt.model = "DC-G9M2";
        const auto jpeg = buildMinimalJpegWithPanasonicExif(1, 300, 1000, 700, 1000);
        opt.extraIfd0Entries.push_back(IfdEntrySpec{0x0001u, kTypeUndefined, 4, {'0', '1', '0', '0'}, false, 0});
        opt.extraIfd0Entries.push_back(IfdEntrySpec{0x002eu, kTypeUndefined, static_cast<uint32_t>(jpeg.size()), jpeg, false, 0});
        const fs::path p = dir / "panasonic_jpgfromraw.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_PANASONIC_AF, "Panasonic JpgFromRaw 0x3002e AF available");
        checkNear(info.norm_x, 0.3, 1e-12, "Panasonic JpgFromRaw norm_x");
        checkNear(info.norm_y, 0.7, 1e-12, "Panasonic JpgFromRaw norm_y");
    }

    // 3. Panasonic MF (0x0007 == 2)
    {
        DngBuildOptions opt;
        opt.make = "Panasonic";
        opt.model = "DC-GH7";
        const auto bytes = buildDngWithFileRelativeMakerNote(
            opt,
            {'P', 'a', 'n', 'a', 's', 'o', 'n', 'i', 'c', 0, 0, 0},
            {
                {0x0007u, kTypeShort, 1, u16Payload({2})},
                {0x004du, kTypeRational, 2, rationalPayload({{515, 1024}, {567, 1024}})}
            }
        );
        const fs::path p = dir / "panasonic_mf.dng";
        writeBytes(p, bytes);
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, "Panasonic MF rejected");
    }

    // 4. Panasonic Auto (0x0007 == 1 or 3) with absent 0x004d -> NO_AF_METADATA + AUTO
    for (uint16_t fm : {uint16_t(1), uint16_t(3)}) {
        {
            DngBuildOptions opt;
            opt.make = "Panasonic";
            opt.model = "DC-S5";
            const auto bytes = buildDngWithFileRelativeMakerNote(
                opt,
                {'P', 'a', 'n', 'a', 's', 'o', 'n', 'i', 'c', 0, 0, 0},
                {{0x0007u, kTypeShort, 1, u16Payload({fm})}}
            );
            const fs::path p = dir / ("panasonic_auto_no_af_mn_" + std::to_string(fm) + ".dng");
            writeBytes(p, bytes);
            const auto info = inspectFile(p);
            require(info.available == 0, "Panasonic auto without 0x004d must be unavailable (MN)");
            require(info.status == SONY2FUJI_FOCUS_POINT_NO_AF_METADATA,
                    "Panasonic auto without 0x004d returns NO_AF_METADATA (MN)");
            require(info.focus_mode == SONY2FUJI_FOCUS_MODE_AUTO,
                    "Panasonic auto without 0x004d preserves focus_mode AUTO (MN)");
        }
        {
            DngBuildOptions opt;
            opt.make = "Panasonic";
            opt.model = "DC-G9M2";
            const auto jpeg = buildMinimalJpegWithPanasonicExif(fm, 0, 1, 0, 1, false);
            opt.extraIfd0Entries.push_back(IfdEntrySpec{0x0001u, kTypeUndefined, 4, {'0', '1', '0', '0'}, false, 0});
            opt.extraIfd0Entries.push_back(IfdEntrySpec{0x002eu, kTypeUndefined, static_cast<uint32_t>(jpeg.size()), jpeg, false, 0});
            const fs::path p = dir / ("panasonic_auto_no_af_jpg_" + std::to_string(fm) + ".dng");
            writeBytes(p, buildSyntheticDng(opt));
            const auto info = inspectFile(p);
            require(info.available == 0, "Panasonic auto without 0x004d must be unavailable (JpgFromRaw)");
            require(info.status == SONY2FUJI_FOCUS_POINT_NO_AF_METADATA,
                    "Panasonic auto without 0x004d returns NO_AF_METADATA (JpgFromRaw)");
            require(info.focus_mode == SONY2FUJI_FOCUS_MODE_AUTO,
                    "Panasonic auto without 0x004d preserves focus_mode AUTO (JpgFromRaw)");
        }
    }

    // 5. Panasonic 0x0007 SHORT with elemCount == 4 (in-bounds out-of-line MF=2 & OOB valOrOff ignored cleanly)
    {
        DngBuildOptions opt;
        opt.make = "Panasonic";
        opt.model = "DC-GH7";
        const auto jpeg = buildMinimalJpegWithPanasonicExif(2, 515, 1024, 567, 1024, true, 4u, false);
        opt.extraIfd0Entries.push_back(IfdEntrySpec{0x0001u, kTypeUndefined, 4, {'0', '1', '0', '0'}, false, 0});
        opt.extraIfd0Entries.push_back(IfdEntrySpec{0x002eu, kTypeUndefined, static_cast<uint32_t>(jpeg.size()), jpeg, false, 0});
        const fs::path p = dir / "panasonic_0007_elem4_mf.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS,
                "Panasonic out-of-line SHORT[4] MF=2 detected");
        require(info.focus_mode == SONY2FUJI_FOCUS_MODE_MANUAL, "Panasonic SHORT[4] focus_mode MANUAL");
    }
    {
        DngBuildOptions opt;
        opt.make = "Panasonic";
        opt.model = "DC-GH7";
        const auto jpeg = buildMinimalJpegWithPanasonicExif(2, 515, 1024, 567, 1024, true, 4u, true);
        opt.extraIfd0Entries.push_back(IfdEntrySpec{0x0001u, kTypeUndefined, 4, {'0', '1', '0', '0'}, false, 0});
        opt.extraIfd0Entries.push_back(IfdEntrySpec{0x002eu, kTypeUndefined, static_cast<uint32_t>(jpeg.size()), jpeg, false, 0});
        const fs::path p = dir / "panasonic_0007_elem4_oob.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_PANASONIC_AF,
                "Panasonic OOB SHORT[4] 0x0007 ignored cleanly while 0x004d succeeds");
        require(info.focus_mode == SONY2FUJI_FOCUS_MODE_UNKNOWN,
                "Panasonic OOB SHORT[4] 0x0007 leaves focus_mode UNKNOWN");
        checkNear(info.norm_x, 515.0 / 1024.0, 1e-12, "Panasonic OOB SHORT[4] norm_x");
        checkNear(info.norm_y, 567.0 / 1024.0, 1e-12, "Panasonic OOB SHORT[4] norm_y");
    }
    {
        DngBuildOptions opt;
        opt.make = "Panasonic";
        opt.model = "DC-GH7";
        const auto bytes = buildDngWithFileRelativeMakerNote(
            opt,
            {'P', 'a', 'n', 'a', 's', 'o', 'n', 'i', 'c', 0, 0, 0},
            {
                {0x0007u, kTypeShort, 4, u16Payload({2, 0, 0, 0})},
                {0x004du, kTypeRational, 2, rationalPayload({{515, 1024}, {567, 1024}})}
            }
        );
        const fs::path p = dir / "panasonic_mn_0007_elem4_mf.dng";
        writeBytes(p, bytes);
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS,
                "Panasonic MakerNote SHORT[4] MF=2 detected");
    }

    // 6. Nikon with tag 0x004d must NOT be misparsed as Panasonic
    {
        DngBuildOptions opt;
        opt.make = "NIKON CORPORATION";
        opt.model = "NIKON D850";
        opt.makerNoteBlob = buildNikonMakerNote("AF-S  ", {}, false, 0, 0, 0, 0, 0, 0, true);
        const fs::path p = dir / "nikon_004d_collision.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 0 && info.source == SONY2FUJI_FOCUS_SOURCE_NONE, "Nikon 0x004d must not collide with Panasonic");
    }
}

void testExifSubjectAreaAndEdgeCases(const fs::path& dir) {
    // 1. SubjectArea len == 2 (point)
    {
        DngBuildOptions opt;
        opt.make = "Apple";
        opt.model = "iPhone 16 Pro";
        opt.width = 4032;
        opt.height = 3024;
        opt.extraExifEntries.push_back(makeShortEntry(0x9214u, {1000, 1500}));
        const fs::path p = dir / "subject_len2.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 1 && info.source == SONY2FUJI_FOCUS_SOURCE_EXIF_SUBJECT_AREA, "SubjectArea len=2");
        require(info.has_box == 0, "SubjectArea len=2 is point-only");
        checkNear(info.norm_x, 1000.5 / 4032.0, 1e-12, "SubjectArea len=2 x");
        checkNear(info.norm_y, 1500.5 / 3024.0, 1e-12, "SubjectArea len=2 y");
    }

    // 2. SubjectArea len == 3 (circle -> square box)
    {
        DngBuildOptions opt;
        opt.make = "Apple";
        opt.model = "iPhone 16 Pro";
        opt.width = 4000;
        opt.height = 3000;
        opt.extraExifEntries.push_back(makeShortEntry(0x9214u, {2000, 1500, 400}));
        const fs::path p = dir / "subject_len3.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 1 && info.has_box == 1, "SubjectArea len=3 has box");
        checkNear(info.norm_width, 400.0 / 4000.0, 1e-12, "SubjectArea len=3 width");
        checkNear(info.norm_height, 400.0 / 3000.0, 1e-12, "SubjectArea len=3 height");
    }

    // 3. SubjectArea len == 4 with PixelXDimension == raw_width + DefaultCropOrigin margin subtraction
    {
        DngBuildOptions opt;
        opt.make = "Apple";
        opt.model = "ProRAW Crop";
        opt.width = 4032;
        opt.height = 3024;
        opt.hasDefaultCrop = true;
        opt.defaultCropOrigin[0] = 32;
        opt.defaultCropOrigin[1] = 24;
        opt.defaultCropSize[0] = 3968;
        opt.defaultCropSize[1] = 2976;
        opt.extraExifEntries.push_back(makeLongEntry(0xa002u, {4032}));
        opt.extraExifEntries.push_back(makeLongEntry(0xa003u, {3024}));
        opt.extraExifEntries.push_back(makeShortEntry(0x9214u, {1032, 1024, 200, 160}));
        const fs::path p = dir / "subject_len4_crop.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 1 && info.has_box == 1, "SubjectArea len=4 with raw_width margin");
        checkNear(info.norm_x, (1000.0 + 0.5) / 3968.0, 1e-12, "SubjectArea raw_width crop norm_x");
        checkNear(info.norm_y, (1000.0 + 0.5) / 2976.0, 1e-12, "SubjectArea raw_width crop norm_y");
        checkNear(info.norm_width, 200.0 / 3968.0, 1e-12, "SubjectArea crop width");
        checkNear(info.norm_height, 160.0 / 2976.0, 1e-12, "SubjectArea crop height");
    }

    // 4. Degenerate zero-area SubjectArea len == 4 (DxO ONE style: 160, 62, 0, 0) rejected
    {
        DngBuildOptions opt;
        opt.make = "DxO";
        opt.model = "ONE";
        opt.width = 5400;
        opt.height = 3600;
        opt.extraExifEntries.push_back(makeShortEntry(0x9214u, {160, 62, 0, 0}));
        const fs::path p = dir / "subject_zero_area.dng";
        writeBytes(p, buildSyntheticDng(opt));
        const auto info = inspectFile(p);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_NO_AF_METADATA,
                "Degenerate zero-area SubjectArea rejected");
    }

    // 5. Non-RAW raster PNG -> OK + NOT_RAW
    {
        const fs::path pngPath = dir / "raster.png";
        writeBytes(pngPath, minimalPng());
        const auto info = inspectFile(pngPath);
        require(info.available == 0 && info.status == SONY2FUJI_FOCUS_POINT_NOT_RAW, "PNG returns NOT_RAW");
    }

    // 6. Invalid ABI args & non-existent file
    {
        sony2fuji_focus_point_info bad = initInfoQuery();
        bad.version = 99;
        require(sony2fuji_inspect_raw_focus_point("a.dng", &bad) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "Bad version rejected");
        bad = initInfoQuery();
        bad.struct_size -= 4;
        require(sony2fuji_inspect_raw_focus_point("a.dng", &bad) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "Bad struct_size rejected");
        bad = initInfoQuery();
        bad.reserved0 = 1;
        require(sony2fuji_inspect_raw_focus_point("a.dng", &bad) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "Non-zero reserved0 rejected");
        bad = initInfoQuery();
        require(sony2fuji_inspect_raw_focus_point("", &bad) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "Empty path rejected");
        require(sony2fuji_inspect_raw_focus_point((dir / "missing.dng").u8string().c_str(), &bad) == SONY2FUJI_STATUS_IO_ERROR,
                "Missing file returns IO_ERROR");
    }
}

void testProjectionAndLensSubpixel(const fs::path& dir) {
    // 1. unavailable info -> OK, visible == 0, still computes output_width/height
    {
        sony2fuji_focus_point_info info = initInfoQuery();
        info.available = 0;
        info.oriented_source_width = 400;
        info.oriented_source_height = 300;
        sony2fuji_geometry_config geom{SONY2FUJI_GEOMETRY_CONFIG_VERSION, sizeof(geom), 0.f, 0.f, 1.f, 1.f, 1, 0, 0, 0.f};
        sony2fuji_focus_point_projection proj = initProjectionQuery();
        require(sony2fuji_project_focus_point(&info, &geom, nullptr, &proj) == SONY2FUJI_STATUS_OK,
                "Unavailable projection succeeds");
        require(proj.visible == 0 && proj.has_box == 0, "Unavailable projection is invisible");
        require(proj.output_width == 300 && proj.output_height == 400, "Unavailable projection computes rotated output size");
    }

    // 2. NULL geometry & perspective -> identity; OUTSIDE_CROP -> visible = 0
    {
        sony2fuji_focus_point_info info = initInfoQuery();
        info.available = 1;
        info.status = SONY2FUJI_FOCUS_POINT_AVAILABLE;
        info.oriented_source_width = 800;
        info.oriented_source_height = 600;
        info.norm_x = 0.2;
        info.norm_y = 0.3;
        info.norm_width = 0.1;
        info.norm_height = 0.08;
        info.has_box = 1;

        sony2fuji_focus_point_projection proj = initProjectionQuery();
        require(sony2fuji_project_focus_point(&info, nullptr, nullptr, &proj) == SONY2FUJI_STATUS_OK, "NULL geo/persp identity");
        require(proj.visible == 1 && proj.has_box == 1, "Identity projection visible");
        checkNear(proj.norm_x, 0.2, 1e-6, "Identity norm_x");
        checkNear(proj.norm_y, 0.3, 1e-6, "Identity norm_y");

        sony2fuji_geometry_config cropGeom{SONY2FUJI_GEOMETRY_CONFIG_VERSION, sizeof(cropGeom), 0.5f, 0.5f, 0.4f, 0.4f, 0, 0, 0, 0.f};
        proj = initProjectionQuery();
        require(sony2fuji_project_focus_point(&info, &cropGeom, nullptr, &proj) == SONY2FUJI_STATUS_OK, "Outside crop returns OK");
        require(proj.visible == 0, "Focus point outside crop sets visible=0");
    }

    // 3. Stage D parity vs geometrySourceNormToOutputNorm across crop + rotate + flip + straighten + perspective
    {
        sony2fuji_focus_point_info info = initInfoQuery();
        info.available = 1;
        info.status = SONY2FUJI_FOCUS_POINT_AVAILABLE;
        info.oriented_source_width = 1200;
        info.oriented_source_height = 800;
        info.norm_x = 0.42;
        info.norm_y = 0.58;
        info.norm_width = 0.08;
        info.norm_height = 0.06;
        info.has_box = 1;

        sony2fuji::GeometryOptions opt{0.1f, 0.15f, 0.75f, 0.7f, 1, true, false, 6.5f, 0.25f, -0.3f};
        sony2fuji_geometry_config geom{
            SONY2FUJI_GEOMETRY_CONFIG_VERSION, sizeof(geom),
            opt.crop_x, opt.crop_y, opt.crop_width, opt.crop_height,
            opt.quarter_turns, opt.flip_horizontal ? 1 : 0, opt.flip_vertical ? 1 : 0, opt.straighten_degrees
        };
        sony2fuji_perspective_config persp{
            SONY2FUJI_PERSPECTIVE_CONFIG_VERSION, sizeof(persp),
            opt.perspective_horizontal, opt.perspective_vertical
        };

        sony2fuji_focus_point_projection proj = initProjectionQuery();
        require(sony2fuji_project_focus_point(&info, &geom, &persp, &proj) == SONY2FUJI_STATUS_OK, "Stage D C ABI projection");
        require(proj.visible == 1 && proj.has_box == 1, "Stage D point visible");

        double expectedX = 0.0, expectedY = 0.0;
        require(sony2fuji::geometrySourceNormToOutputNorm(1200, 800, opt, 0.42, 0.58, expectedX, expectedY),
                "geometrySourceNormToOutputNorm succeeds");
        checkNear(proj.norm_x, expectedX, 1e-12, "Stage D norm_x parity");
        checkNear(proj.norm_y, expectedY, 1e-12, "Stage D norm_y parity");
    }

    // 4. Projection ABI validation errors
    {
        sony2fuji_focus_point_info info = initInfoQuery();
        info.available = 1;
        info.oriented_source_width = 100;
        info.oriented_source_height = 100;
        info.norm_x = 0.5;
        info.norm_y = 0.5;
        info.raw_flip = 8;
        sony2fuji_focus_point_projection proj = initProjectionQuery();
        require(sony2fuji_project_focus_point(&info, nullptr, nullptr, &proj) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "raw_flip > 7 rejected");
        info.raw_flip = 0;
        proj.reserved1 = 1;
        require(sony2fuji_project_focus_point(&info, nullptr, nullptr, &proj) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "non-zero reserved1 rejected");
    }

    // 5. Stage C inverse (raw_flip 0..7) -> Stage B LensCorrectionTransform::mapSubpixel (< 1e-3 px) -> Stage C forward -> Stage D
    {
        auto db = sony2fuji::LensCorrectionDatabase::load(TEST_FIXTURE_DIR "/lenses.xml");
        if (db && sony2fuji::LensCorrectionDatabase::available()) {
            sony2fuji::LensMetadata meta;
            meta.cameraMake = "RawLab";
            meta.cameraModel = "Test Camera";
            meta.lensMake = "RawLab";
            meta.lensModel = "Test 24mm f/2.8";
            meta.focalLength = 24.0f;
            meta.aperture = 2.8f;

            sony2fuji::LensCorrectionOptions lopt;
            lopt.distortion = true;
            lopt.autoCrop = true;

            const uint32_t activeW = 800;
            const uint32_t activeH = 600;
            sony2fuji::LensCorrectionTransform xform(db, meta, lopt, static_cast<int>(activeW), static_cast<int>(activeH), 3);
            require(xform.hasGeometry(), "Fixture lens transform has geometry");

            // Ground-truth undistorted pixel in Stage A unoriented space
            const double gtOutPx = 215.25;
            const double gtOutPy = 165.75;
            float distSrcPx = 0.f, distSrcPy = 0.f;
            require(xform.mapSubpixel(static_cast<float>(gtOutPx), static_cast<float>(gtOutPy), distSrcPx, distSrcPy),
                    "mapSubpixel evaluates distorted coordinate");
            const double stageAU = (double(distSrcPx) + 0.5) / double(activeW);
            const double stageAV = (double(distSrcPy) + 0.5) / double(activeH);

            for (int flip = 0; flip <= 7; ++flip) {
                double su = stageAU;
                double sv = stageAV;
                if (flip & 1) su = 1.0 - su;
                if (flip & 2) sv = 1.0 - sv;
                if (flip & 4) std::swap(su, sv);

                sony2fuji::RawFocusPointInfo info;
                info.available = true;
                info.status = sony2fuji::FocusPointStatus::Available;
                info.orientedSourceWidth = (flip & 4) ? activeH : activeW;
                info.orientedSourceHeight = (flip & 4) ? activeW : activeH;
                info.normX = su;
                info.normY = sv;
                info.normWidth = 0.05;
                info.normHeight = 0.05;
                info.hasBox = true;
                info.rawFlip = flip;

                sony2fuji::RawFocusPointProjection proj;
                require(sony2fuji::projectFocusPoint(info, sony2fuji::GeometryOptions{}, &xform, proj) == sony2fuji::RenderStatus::Ok,
                        "Stage B+C projection succeeds");
                require(proj.visible, "Stage B+C projection visible");

                // Invert Stage C forward to inspect recovered Stage A undistorted pixel
                double recU = proj.normX;
                double recV = proj.normY;
                if (flip & 4) std::swap(recU, recV);
                if (flip & 2) recV = 1.0 - recV;
                if (flip & 1) recU = 1.0 - recU;

                const double recPx = recU * double(activeW) - 0.5;
                const double recPy = recV * double(activeH) - 0.5;
                const double errPx = std::hypot(recPx - gtOutPx, recPy - gtOutPy);
                require(errPx < 1e-3,
                        "Fixed-point Stage B convergence < 1e-3 px for flip=" + std::to_string(flip) +
                        " err=" + std::to_string(errPx));
            }
        }
    }

    // 6. Concurrent session render non-contention via sony2fuji_session_project_focus_point
    {
        const fs::path srcDng = dir / "linear-lens-copy.dng";
        std::error_code ec;
        fs::copy_file(fs::path(TEST_FIXTURE_DIR) / "linear-lens.dng", srcDng, fs::copy_options::overwrite_existing, ec);
        if (!ec && sony2fuji::LensCorrectionDatabase::available()) {
            sony2fuji_session* session = nullptr;
            require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK, "session create");
            require(sony2fuji_session_set_lens_database(session, TEST_FIXTURE_DIR "/lenses.xml") == SONY2FUJI_STATUS_OK,
                    "session set lens db");
            sony2fuji_lens_correction_config lcfg{SONY2FUJI_LENS_CORRECTION_CONFIG_VERSION, sizeof(lcfg), 1, 0, 1, nullptr};
            require(sony2fuji_session_set_lens_correction(session, &lcfg) == SONY2FUJI_STATUS_OK,
                    "session set lens correction");

            sony2fuji_focus_point_info fpInfo = initInfoQuery();
            fpInfo.available = 1;
            fpInfo.status = SONY2FUJI_FOCUS_POINT_AVAILABLE;
            fpInfo.oriented_source_width = 24; // linear-lens.dng is 32x24 with orientation 6 (flip=6)
            fpInfo.oriented_source_height = 32;
            fpInfo.norm_x = 0.25;
            fpInfo.norm_y = 0.30;
            fpInfo.raw_flip = 6;

            sony2fuji_focus_point_projection baselineProj = initProjectionQuery();
            require(sony2fuji_session_project_focus_point(
                        session, srcDng.u8string().c_str(), &fpInfo, nullptr, nullptr, &baselineProj) == SONY2FUJI_STATUS_OK,
                    "baseline session focus projection");
            require(baselineProj.visible == 1, "baseline session projection visible");

            const std::string srcDngStr = srcDng.u8string();
            std::atomic<bool> stopRender{false};
            std::atomic<bool> renderOk{true};
            std::thread renderThread([&]() {
                for (int i = 0; i < 8 && !stopRender.load(std::memory_order_relaxed); ++i) {
                    sony2fuji_request req{};
                    req.version = SONY2FUJI_REQUEST_VERSION;
                    req.struct_size = sizeof(req);
                    req.input_type = SONY2FUJI_INPUT_RAW;
                    req.input_path = srcDngStr.c_str();
                    req.wb_mode = SONY2FUJI_WB_CAMERA;
                    req.brightness = req.contrast = req.saturation = 1.0f;
                    req.intent = SONY2FUJI_INTENT_PREVIEW;
                    req.preview_long_edge = 32;
                    req.size_mode = SONY2FUJI_SIZE_NATIVE;
                    req.output_target = SONY2FUJI_TARGET_BUFFER;
                    req.output_format = SONY2FUJI_OUTPUT_RGBA8;
                    sony2fuji_buffer buf{};
                    if (sony2fuji_process(session, &req, &buf) != SONY2FUJI_STATUS_OK) {
                        renderOk.store(false, std::memory_order_relaxed);
                    }
                    sony2fuji_release_buffer(&buf);
                }
            });

            for (int i = 0; i < 120; ++i) {
                sony2fuji_focus_point_projection proj = initProjectionQuery();
                const auto st = sony2fuji_session_project_focus_point(
                    session, srcDng.u8string().c_str(), &fpInfo, nullptr, nullptr, &proj);
                require(st == SONY2FUJI_STATUS_OK, "concurrent session_project_focus_point must never contend");
                checkNear(proj.norm_x, baselineProj.norm_x, 1e-12, "concurrent proj norm_x");
                checkNear(proj.norm_y, baselineProj.norm_y, 1e-12, "concurrent proj norm_y");
            }
            stopRender.store(true, std::memory_order_relaxed);
            renderThread.join();
            require(renderOk.load(std::memory_order_relaxed), "background session renders succeeded");
            sony2fuji_session_destroy(session);
        }
    }
}

void testExternalRawDirIfConfigured() {
    const char* rawDirEnv = std::getenv("RAWLAB_TEST_RAW_DIR");
    if (!rawDirEnv || !*rawDirEnv) {
        std::cout << "INFO: RAWLAB_TEST_RAW_DIR not set; skipping external multi-brand RAW corpus check\n";
        return;
    }
    const fs::path rawDir = fs::u8path(rawDirEnv);
    require(fs::is_directory(rawDir), "RAWLAB_TEST_RAW_DIR does not exist: " + rawDir.u8string());

    struct ExpectedSample {
        const char* prefix;
        bool expectedAvailable;
        sony2fuji_focus_point_status expectedStatus;
        sony2fuji_focus_point_source expectedSource;
    };
    const std::vector<ExpectedSample> expectations = {
        {"73c79f", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION},   // ILCE-7M4
        {"071398", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION},   // ILCE-7CM2
        {"190bfa", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION},   // ILCE-7CM2 flip=5
        {"04d24d", false, SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, SONY2FUJI_FOCUS_SOURCE_NONE},              // ILCE-7M4 MF
        {"e5a40d", false, SONY2FUJI_FOCUS_POINT_NO_AF_METADATA, SONY2FUJI_FOCUS_SOURCE_NONE},            // ILCE-7M2 no AF
        {"21430c", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_CANON_AF_INFO},         // EOS R5
        {"27da44", false, SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, SONY2FUJI_FOCUS_SOURCE_NONE},              // EOS R5 II MF
        {"c07934", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_NIKON_AF_INFO},         // Z 6
        {"9ae734", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_NIKON_AF_INFO},         // Z6_3
        {"9d2d24", false, SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, SONY2FUJI_FOCUS_SOURCE_NONE},              // Z50_2 MF
        {"99b2a5", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_NIKON_AF_INFO},         // Z50_2 1:1 crop
        {"fe88cd", false, SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, SONY2FUJI_FOCUS_SOURCE_NONE},              // Z 8 MF
        {"78ddcc", false, SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, SONY2FUJI_FOCUS_SOURCE_NONE},              // Z5_2 MF
        {"88cd0b", false, SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, SONY2FUJI_FOCUS_SOURCE_NONE},              // D850 MF
        {"b2a067", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_FUJI_FOCUS_PIXEL},      // X-T5
        {"1f8049", false, SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, SONY2FUJI_FOCUS_SOURCE_NONE},              // X-T5 MF
        {"0028b9", false, SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS, SONY2FUJI_FOCUS_SOURCE_NONE},              // DC-GH7 MF
        {"0ecdc8", false, SONY2FUJI_FOCUS_POINT_NO_AF_METADATA, SONY2FUJI_FOCUS_SOURCE_NONE},            // DJI PP-101
        {"17fea9", false, SONY2FUJI_FOCUS_POINT_NO_AF_METADATA, SONY2FUJI_FOCUS_SOURCE_NONE},            // Leica Q3 43
        {"354cf3", false, SONY2FUJI_FOCUS_POINT_NO_AF_METADATA, SONY2FUJI_FOCUS_SOURCE_NONE},            // Zeiss ZX1
        {"3da0fe", false, SONY2FUJI_FOCUS_POINT_NO_AF_METADATA, SONY2FUJI_FOCUS_SOURCE_NONE},            // Samsung NX1
        {"2dc0bb", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_CANON_AF_INFO},         // EOS R10
        {"b3c08a", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_CANON_AF_INFO},         // EOS R5 Mark II
        {"caeadb", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_FUJI_FOCUS_PIXEL},      // X-H2 flip=6
        {"7f19c7", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_FUJI_FOCUS_PIXEL},      // X100VI flip=5
        {"3615c8", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_PANASONIC_AF},          // DC-S5
        {"dd4bc1", true, SONY2FUJI_FOCUS_POINT_AVAILABLE, SONY2FUJI_FOCUS_SOURCE_PANASONIC_AF},          // DC-G9M2
        {"26be5e", false, SONY2FUJI_FOCUS_POINT_NO_AF_METADATA, SONY2FUJI_FOCUS_SOURCE_NONE},            // Leica M10
        {"a71f98", false, SONY2FUJI_FOCUS_POINT_NO_AF_METADATA, SONY2FUJI_FOCUS_SOURCE_NONE},            // Leica Q2
    };

    size_t checkedFiles = 0;
    size_t matchedExpectations = 0;
    for (const auto& entry : fs::directory_iterator(rawDir)) {
        if (!entry.is_regular_file()) continue;
        const std::string fname = entry.path().filename().u8string();
        if (fname == "manifest.json") continue;

        sony2fuji_focus_point_info info = initInfoQuery();
        const auto st = sony2fuji_inspect_raw_focus_point(entry.path().u8string().c_str(), &info);
        require(st == SONY2FUJI_STATUS_OK, "External RAW inspect failed for " + fname);
        ++checkedFiles;

        if (info.available) {
            require(info.oriented_source_width > 0 && info.oriented_source_height > 0, "External oriented size > 0: " + fname);
            require(std::isfinite(info.norm_x) && info.norm_x >= 0.0 && info.norm_x <= 1.0, "External norm_x in [0,1]: " + fname);
            require(std::isfinite(info.norm_y) && info.norm_y >= 0.0 && info.norm_y <= 1.0, "External norm_y in [0,1]: " + fname);
        }

        for (const auto& exp : expectations) {
            if (fname.rfind(exp.prefix, 0) == 0) {
                require(info.available == (exp.expectedAvailable ? 1 : 0),
                        fname + " available mismatch: got " + std::to_string(info.available));
                require(info.status == exp.expectedStatus,
                        fname + " status mismatch: got " + std::to_string(info.status));
                require(info.source == exp.expectedSource,
                        fname + " source mismatch: got " + std::to_string(info.source));
                ++matchedExpectations;
            }
        }
    }
    require(checkedFiles > 0, "RAWLAB_TEST_RAW_DIR contained no readable files");
    std::cout << "PASS external RAW directory check (" << checkedFiles << " files, "
              << matchedExpectations << " verified fixtures)\n";
}

} // namespace

RAWLAB_TEST_MAIN(
    TempDir tmp("raw_focus_point_test");
    testSonyExtraction(tmp.path);
    testCanonExtraction(tmp.path);
    testNikonExtraction(tmp.path);
    testFujiExtraction(tmp.path);
    testOlympusExtraction(tmp.path);
    testPentaxRicohExtraction(tmp.path);
    testPanasonicExtraction(tmp.path);
    testExifSubjectAreaAndEdgeCases(tmp.path);
    testProjectionAndLensSubpixel(tmp.path);
    testExternalRawDirIfConfigured();
    std::cout << "PASS raw_focus_point_tests (" << rawlab::test::checkCount() << " checks)\n";
)

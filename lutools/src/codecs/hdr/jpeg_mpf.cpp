#include "codecs/hdr/jpeg_mpf.h"
#include "codecs/raster/tiff_ifd.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>

namespace sony2fuji {
namespace {

constexpr uint32_t kDataFormatMask = 0x07000000;
constexpr uint32_t kTypeMask = 0x00ffffff;
constexpr uint32_t kUndefinedType = 0x000000;
constexpr uint32_t kBaselinePrimary = 0x030000;
constexpr uint32_t kVgaThumbnail = 0x010001;
constexpr uint32_t kHdThumbnail = 0x010002;
constexpr uint32_t kMultiFrameFirst = 0x020000;
constexpr uint32_t kMultiFrameLast = 0x02ffff;
constexpr uint32_t kGainMapType = 0x050000;
constexpr size_t kMaxMpfImages = 64;

class JpegReader {
public:
    static constexpr size_t kChunkSize = 64u * 1024u;

    explicit JpegReader(const std::filesystem::path& path)
        : file_(path, std::ios::binary | std::ios::ate), buffer_(kChunkSize) {
        const auto size = file_.tellg();
        if (size >= 0) {
            limit_ = static_cast<uint64_t>(size);
            fileLimit_ = limit_;
            seek(0);
        }
    }

    JpegReader(const void* data, size_t size)
        : memory_(static_cast<const uint8_t*>(data)), limit_(data ? size : 0), fileLimit_(limit_) {}

    uint64_t limit() const { return limit_; }
    void setLimit(uint64_t limit) { limit_ = std::min(limit, fileLimit_); }
    uint64_t position() const { return position_; }

    bool seek(uint64_t position) {
        if (position > limit_) return false;
        position_ = position;
        return true;
    }

    bool skip(uint64_t size) {
        return size <= limit_ - position_ && seek(position_ + size);
    }

    int byte() {
        if (position_ >= limit_) return -1;
        if (memory_) return memory_[position_++];
        if (!ensureBuffered()) return -1;
        return buffer_[static_cast<size_t>(position_++ - bufStart_)];
    }

    bool advanceToFF() {
        while (position_ < limit_) {
            if (memory_) {
                const size_t avail = static_cast<size_t>(limit_ - position_);
                const auto* found = static_cast<const uint8_t*>(std::memchr(memory_ + position_, 0xff, avail));
                if (!found) {
                    position_ = limit_;
                    return false;
                }
                position_ = static_cast<uint64_t>(found - memory_) + 1;
                return true;
            }
            if (!ensureBuffered()) return false;
            const size_t offset = static_cast<size_t>(position_ - bufStart_);
            const size_t avail = static_cast<size_t>(std::min(bufEnd_, limit_) - position_);
            const auto* found = static_cast<const uint8_t*>(std::memchr(buffer_.data() + offset, 0xff, avail));
            if (found) {
                position_ = bufStart_ + static_cast<uint64_t>(found - buffer_.data()) + 1;
                return true;
            }
            position_ += avail;
        }
        return false;
    }

    int word() {
        const int high = byte();
        const int low = byte();
        return high < 0 || low < 0 ? -1 : (high << 8) | low;
    }

    bool read(uint8_t* bytes, size_t size) {
        if (size > limit_ - position_) return false;
        if (memory_) {
            if (size > 0) std::memcpy(bytes, memory_ + position_, size);
            position_ += size;
            return true;
        }
        size_t copied = 0;
        while (copied < size) {
            if (!ensureBuffered()) return false;
            const size_t offset = static_cast<size_t>(position_ - bufStart_);
            const size_t avail = static_cast<size_t>(std::min(bufEnd_, limit_) - position_);
            const size_t take = std::min(size - copied, avail);
            std::memcpy(bytes + copied, buffer_.data() + offset, take);
            position_ += take;
            copied += take;
        }
        return true;
    }

private:
    bool ensureBuffered() {
        if (position_ >= limit_) return false;
        if (position_ >= bufStart_ && position_ < bufEnd_) return true;
        file_.clear();
        if (!file_.seekg(static_cast<std::streamoff>(position_))) return false;
        const size_t toRead = static_cast<size_t>(std::min<uint64_t>(buffer_.size(), fileLimit_ - position_));
        if (toRead == 0) return false;
        file_.read(reinterpret_cast<char*>(buffer_.data()), static_cast<std::streamsize>(toRead));
        const auto got = file_.gcount();
        if (got <= 0) return false;
        bufStart_ = position_;
        bufEnd_ = position_ + static_cast<uint64_t>(got);
        return true;
    }

    std::ifstream file_;
    std::vector<uint8_t> buffer_;
    uint64_t bufStart_ = 0;
    uint64_t bufEnd_ = 0;
    const uint8_t* memory_ = nullptr;
    uint64_t position_ = 0;
    uint64_t limit_ = 0;
    uint64_t fileLimit_ = 0;
};

int nextMarker(JpegReader& reader, bool scan = false) {
    for (;;) {
        if (scan) {
            if (!reader.advanceToFF()) return -1;
        } else {
            const int prefix = reader.byte();
            if (prefix != 0xff) return -1;
        }
        int marker = reader.byte();
        while (marker == 0xff) marker = reader.byte();
        if (scan && (marker == 0 || (marker >= 0xd0 && marker <= 0xd7))) continue;
        return marker;
    }
}

struct JpegRange {
    uint64_t start = 0;
    uint64_t end = 0;
    uint32_t type = 0;
    bool supportedType = true;
    bool inBounds = true;
};

struct MpfIndex {
    std::vector<JpegRange> ranges;
};

bool isSupportedAuxiliaryType(uint32_t type) {
    if (type == kGainMapType || (type >= kMultiFrameFirst && type <= kMultiFrameLast)) {
        return false;
    }
    return type == kVgaThumbnail || type == kHdThumbnail || type == kUndefinedType;
}

bool parseIndex(const std::vector<uint8_t>& tiff, uint64_t tiffBase, uint64_t fileSize, MpfIndex& result) {
    tiff::Reader reader(tiff.data(), tiff.size());
    uint32_t first = 0;
    tiff::Directory directory;
    // CIPA DC-007 允许 MP Index IFD 指向可选的 MP Attribute IFD（directory.next != 0）。
    if (!reader.header(first) || first < 8 || !reader.directory(first, directory))
        return false;
    const size_t directoryEnd = directory.entriesOffset + size_t(directory.count) * 12 + 4;

    bool version = false;
    uint32_t images = 0, entriesOffset = 0, entriesSize = 0;
    if (!reader.entries(directory, [&](const tiff::Entry& entry) {
        switch (entry.tag) {
        case 0xb000:
            if (version || entry.type != 7 || entry.count != 4 ||
                std::memcmp(tiff.data() + entry.inlineOffset, "0100", 4) != 0) return false;
            version = true;
            break;
        case 0xb001:
            if (images || entry.type != 4 || entry.count != 1 ||
                entry.value < 1 || entry.value > kMaxMpfImages) return false;
            images = entry.value;
            break;
        case 0xb002:
            if (entriesSize || entry.type != 7 || entry.count == 0) return false;
            entriesSize = entry.count;
            entriesOffset = entry.value;
            break;
        }
        return true;
    })) return false;
    if (!version || !images || entriesSize != images * 16 || entriesOffset < directoryEnd ||
        entriesOffset > tiff.size() || entriesSize > tiff.size() - entriesOffset) return false;

    result.ranges.clear();
    result.ranges.reserve(images);
    for (size_t index = 0; index < images; ++index) {
        const size_t entry = entriesOffset + index * 16;
        uint64_t attributes = 0, length = 0, offset = 0;
        if (!reader.integer(entry, 4, attributes) || !reader.integer(entry + 4, 4, length) ||
            !reader.integer(entry + 8, 4, offset)) return false;
        if ((attributes & kDataFormatMask) != 0) return false;
        const auto type = static_cast<uint32_t>(attributes & kTypeMask);
        if (length < 4) return false;
        if (index == 0) {
            // 外部工具改写 APP1（如微信脱敏裁减 EXIF 或新增 XMP）通常不更新 APP2(MPF) 的主图长度；
            // 主图实际边界在扫描至真实 EOI 后确定，避免过期的 Image 0 长度造成虚假越界或重叠。
            if ((type != kBaselinePrimary && type != kUndefinedType) || offset != 0) return false;
            result.ranges.push_back({0, 0, type, true, true});
            continue;
        }
        const bool supportedType = isSupportedAuxiliaryType(type);
        const bool inBounds = offset <= fileSize - tiffBase && length <= fileSize - (tiffBase + offset);
        const uint64_t start = inBounds ? tiffBase + offset : 0;
        const uint64_t end = inBounds ? start + length : 0;
        result.ranges.push_back({start, end, type, supportedType, inBounds});
    }
    return true;
}

bool startsWithBytes(const uint8_t* data, size_t size, const char* prefix, size_t prefixLen) {
    return size >= prefixLen && std::memcmp(data, prefix, prefixLen) == 0;
}

bool containsInsensitive(const uint8_t* data, size_t size, const char* needle) {
    const size_t needleLen = std::strlen(needle);
    if (needleLen == 0 || size < needleLen) return false;
    for (size_t i = 0; i + needleLen <= size; ++i) {
        bool match = true;
        for (size_t j = 0; j < needleLen; ++j) {
            if (std::tolower(static_cast<unsigned char>(data[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j]))) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

bool declaresGainMapHeader(int marker, const uint8_t* data, size_t size) {
    if (marker == 0xe2) {
        return containsInsensitive(data, size, "urn:iso:std:iso:ts:21496");
    }
    if (marker == 0xe1 && startsWithBytes(data, size, "http://ns.adobe.com/xap/1.0/\0", 29)) {
        static constexpr const char* kMarkers[] = {
            "http://ns.adobe.com/hdr-gain-map/",
            "hdrgm:",
            "urn:com:apple:photo:2020:aux:hdrgainmap",
            "http://ns.apple.com/hdrgainmap/",
            "urn:iso:std:iso:ts:21496",
            "android:gainmap",
            "item:semantic=\"gainmap\"",
            "item:semantic='gainmap'",
            "<item:semantic>gainmap</item:semantic>",
        };
        for (const char* token : kMarkers) {
            if (containsInsensitive(data, size, token)) return true;
        }
    }
    return false;
}

bool validAuxiliaryJpeg(JpegReader& reader, const JpegRange& range, bool* gainMap) {
    if (range.end <= range.start || range.end - range.start < 4) return false;
    reader.setLimit(range.end);
    if (!reader.seek(range.start) || reader.word() != 0xffd8) return false;
    bool inScan = false;
    bool sawScan = false;
    for (;;) {
        const int marker = nextMarker(reader, inScan);
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (marker == 0xd9) return sawScan;
        if (marker < 0xc0 || marker == 0xd8) return false;
        const int length = reader.word();
        if (length < 2) return false;
        const size_t payloadSize = static_cast<size_t>(length - 2);
        if (!sawScan && (marker == 0xe1 || marker == 0xe2)) {
            std::vector<uint8_t> payload(payloadSize);
            if (!reader.read(payload.data(), payload.size())) return false;
            if (declaresGainMapHeader(marker, payload.data(), payload.size())) {
                if (!gainMap) return false;
                *gainMap = true;
            }
        } else {
            if (!reader.skip(payloadSize)) return false;
        }
        inScan = marker == 0xda;
        sawScan |= inScan;
    }
}

enum class PrimaryStreamState {
    Invalid,
    SingleStream,
    HasSecondaryStream,
};

PrimaryStreamState classifyPrimaryStream(JpegReader& reader) {
    if (reader.word() != 0xffd8) return PrimaryStreamState::Invalid;
    const auto fileSize = reader.limit();
    MpfIndex index;
    bool inScan = false;
    bool sawScan = false;
    for (;;) {
        const int marker = nextMarker(reader, inScan);
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (marker == 0xd9) break;
        if (marker < 0xc0 || marker == 0xd8) return PrimaryStreamState::Invalid;
        const int length = reader.word();
        if (length < 2) return PrimaryStreamState::Invalid;
        size_t payloadSize = static_cast<size_t>(length - 2);
        if (marker == 0xe2 && payloadSize >= 4) {
            std::array<uint8_t, 4> signature{};
            if (!reader.read(signature.data(), signature.size())) return PrimaryStreamState::Invalid;
            payloadSize -= signature.size();
            if (std::memcmp(signature.data(), "MPF\0", signature.size()) == 0) {
                if (!index.ranges.empty() || payloadSize < 8) return PrimaryStreamState::Invalid;
                const auto tiffBase = reader.position();
                std::vector<uint8_t> tiff(payloadSize);
                if (!reader.read(tiff.data(), tiff.size()) || !parseIndex(tiff, tiffBase, fileSize, index))
                    return PrimaryStreamState::Invalid;
                continue;
            }
        }
        if (!reader.skip(payloadSize)) return PrimaryStreamState::Invalid;
        inScan = marker == 0xda;
        sawScan |= inScan;
    }
    if (!sawScan) return PrimaryStreamState::Invalid;

    int next = reader.byte();
    while (next == 0x00) next = reader.byte();
    if (next < 0) return PrimaryStreamState::SingleStream;
    if (index.ranges.size() > 1) return PrimaryStreamState::HasSecondaryStream;
    if (next != 0xff) return PrimaryStreamState::SingleStream;
    while (next == 0xff) next = reader.byte();
    return next == 0xd8 ? PrimaryStreamState::HasSecondaryStream : PrimaryStreamState::SingleStream;
}

int inspectSdrJpegMpfImpl(JpegReader& reader, bool* gainMap) {
    if (reader.word() != 0xffd8) return 0;
    const auto fileSize = reader.limit();
    MpfIndex index;
    bool inScan = false;
    bool sawScan = false;
    bool primaryGainMap = false;
    for (;;) {
        const int marker = nextMarker(reader, inScan);
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (marker == 0xd9) break;
        if (marker < 0xc0 || marker == 0xd8) return !index.ranges.empty() ? -1 : 0;
        if (marker == 0xda && index.ranges.empty()) return 0;
        const int length = reader.word();
        if (length < 2) return !index.ranges.empty() ? -1 : 0;
        size_t payloadSize = static_cast<size_t>(length - 2);
        if (!sawScan && marker == 0xe1) {
            std::vector<uint8_t> payload(payloadSize);
            if (!reader.read(payload.data(), payload.size())) return !index.ranges.empty() ? -1 : 0;
            if (declaresGainMapHeader(marker, payload.data(), payload.size())) primaryGainMap = true;
            continue;
        }
        if (marker == 0xe2 && payloadSize >= 4) {
            std::array<uint8_t, 4> signature{};
            if (!reader.read(signature.data(), signature.size())) return !index.ranges.empty() ? -1 : 0;
            payloadSize -= signature.size();
            if (std::memcmp(signature.data(), "MPF\0", signature.size()) == 0) {
                if (!index.ranges.empty() || payloadSize < 8) return -1;
                const auto tiffBase = reader.position();
                std::vector<uint8_t> tiff(payloadSize);
                if (!reader.read(tiff.data(), tiff.size()) || !parseIndex(tiff, tiffBase, fileSize, index))
                    return -1;
                continue;
            }
            if (!sawScan) {
                std::vector<uint8_t> payload(4 + payloadSize);
                std::memcpy(payload.data(), signature.data(), 4);
                if (payloadSize > 0 && !reader.read(payload.data() + 4, payloadSize))
                    return !index.ranges.empty() ? -1 : 0;
                if (declaresGainMapHeader(marker, payload.data(), payload.size())) primaryGainMap = true;
                continue;
            }
        }
        if (!reader.skip(payloadSize)) return !index.ranges.empty() ? -1 : 0;
        inScan = marker == 0xda;
        sawScan |= inScan;
    }

    if (index.ranges.empty()) return 0;
    if (!sawScan) return -1;
    const uint64_t primaryEnd = reader.position();
    if (index.ranges.size() == 1) return 1;

    bool hasNonZeroTail = false;
    while (reader.position() < fileSize) {
        if (reader.byte() != 0) {
            hasNonZeroTail = true;
            break;
        }
    }
    if (!hasNonZeroTail) return 0;
    if (primaryGainMap) {
        if (!gainMap) return -1;
        *gainMap = true;
    }

    index.ranges.front().end = primaryEnd;
    for (size_t image = 1; image < index.ranges.size(); ++image) {
        const auto& range = index.ranges[image];
        const bool isGainMap = gainMap && range.type == kGainMapType;
        if (isGainMap) *gainMap = true;
        if ((!range.supportedType && !isGainMap) || !range.inBounds || range.start < primaryEnd) return -1;
        for (size_t prev = 1; prev < image; ++prev) {
            const auto& earlier = index.ranges[prev];
            if (range.start < earlier.end && earlier.start < range.end) return -1;
        }
        if (!validAuxiliaryJpeg(reader, range, gainMap)) return -1;
    }
    return static_cast<int>(index.ranges.size());
}

}

bool isCompleteSingleStreamJpeg(const void* data, size_t size) {
    JpegReader reader(data, size);
    return classifyPrimaryStream(reader) == PrimaryStreamState::SingleStream;
}

bool jpegHasSecondaryStream(const std::filesystem::path& path) {
    JpegReader reader(path);
    return classifyPrimaryStream(reader) == PrimaryStreamState::HasSecondaryStream;
}

bool jpegHasSecondaryStream(const void* data, size_t size) {
    JpegReader reader(data, size);
    return classifyPrimaryStream(reader) == PrimaryStreamState::HasSecondaryStream;
}

int inspectSdrJpegMpf(const std::filesystem::path& path, bool* gainMap) {
    if (gainMap) *gainMap = false;
    JpegReader reader(path);
    return inspectSdrJpegMpfImpl(reader, gainMap);
}

int inspectSdrJpegMpf(const void* data, size_t size) {
    JpegReader reader(data, size);
    return inspectSdrJpegMpfImpl(reader, nullptr);
}

}

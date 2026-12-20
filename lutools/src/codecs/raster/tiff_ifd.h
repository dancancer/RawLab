#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <istream>
#include <limits>
#include <vector>

namespace sony2fuji::tiff {

struct Directory {
    size_t entriesOffset = 0;
    uint16_t count = 0;
    uint32_t next = 0;
    uint64_t nextOffset = 0;
};

struct Entry {
    uint16_t tag = 0;
    uint16_t type = 0;
    uint32_t count = 0;
    uint32_t value = 0;
    size_t inlineOffset = 0;
    uint64_t count64 = 0;
    uint64_t value64 = 0;
};

struct Payload {
    size_t offset = 0;
    size_t size = 0;
    size_t width = 0;
};

namespace FieldType {
inline constexpr uint16_t kByte = 1;
inline constexpr uint16_t kAscii = 2;
inline constexpr uint16_t kShort = 3;
inline constexpr uint16_t kLong = 4;
inline constexpr uint16_t kRational = 5;
inline constexpr uint16_t kSByte = 6;
inline constexpr uint16_t kUndefined = 7;
inline constexpr uint16_t kSShort = 8;
inline constexpr uint16_t kSLong = 9;
inline constexpr uint16_t kSRational = 10;
inline constexpr uint16_t kFloat = 11;
inline constexpr uint16_t kDouble = 12;
inline constexpr uint16_t kIfd = 13;
inline constexpr uint16_t kLong8 = 16;
inline constexpr uint16_t kSLong8 = 17;
inline constexpr uint16_t kIfd8 = 18;
}

namespace DngTag {
inline constexpr uint16_t kDngTagDngVersion = 50706;
inline constexpr uint16_t kDngTagUniqueCameraModel = 50708;
inline constexpr uint16_t kDngTagColorMatrix1 = 50721;
inline constexpr uint16_t kDngTagColorMatrix2 = 50722;
inline constexpr uint16_t kDngTagCalibrationIlluminant1 = 50778;
inline constexpr uint16_t kDngTagCalibrationIlluminant2 = 50779;
inline constexpr uint16_t kDngTagExtraCameraProfiles = 50933;
inline constexpr uint16_t kDngTagProfileName = 50936;
inline constexpr uint16_t kDngTagProfileHueSatMapDims = 50937;
inline constexpr uint16_t kDngTagProfileHueSatMapData1 = 50938;
inline constexpr uint16_t kDngTagProfileHueSatMapData2 = 50939;
inline constexpr uint16_t kDngTagProfileToneCurve = 50940;
inline constexpr uint16_t kDngTagForwardMatrix1 = 50964;
inline constexpr uint16_t kDngTagForwardMatrix2 = 50965;
inline constexpr uint16_t kDngTagProfileLookTableDims = 50981;
inline constexpr uint16_t kDngTagProfileLookTableData = 50982;
inline constexpr uint16_t kDngTagProfileHueSatMapEncoding = 51107;
inline constexpr uint16_t kDngTagProfileLookTableEncoding = 51108;
inline constexpr uint16_t kDngTagBaselineExposureOffset = 51109;
inline constexpr uint16_t kDngTagDefaultBlackRender = 51110;
inline constexpr uint16_t kDngTagProfileGainTableMap = 52525;
inline constexpr uint16_t kDngTagColorMatrix3 = 52529;
inline constexpr uint16_t kDngTagCalibrationIlluminant3 = 52531;
inline constexpr uint16_t kDngTagCameraCalibration3 = 52532;
inline constexpr uint16_t kDngTagReductionMatrix3 = 52533;
inline constexpr uint16_t kDngTagIlluminantData1 = 52534;
inline constexpr uint16_t kDngTagIlluminantData2 = 52535;
inline constexpr uint16_t kDngTagForwardMatrix3 = 52537;
inline constexpr uint16_t kDngTagProfileHueSatMapData3 = 52539;
inline constexpr uint16_t kDngTagProfileDynamicRange = 52543;
inline constexpr uint16_t kDngTagProfileGroupName = 52544;
inline constexpr uint16_t kDngTagProfileGainTableMap2 = 52551;
}

namespace ExifLightSource {
inline constexpr uint16_t kLightSourceDaylight = 1;
inline constexpr uint16_t kLightSourceFluorescent = 2;
inline constexpr uint16_t kLightSourceTungsten = 3;
inline constexpr uint16_t kLightSourceFlash = 4;
inline constexpr uint16_t kLightSourceFineWeather = 9;
inline constexpr uint16_t kLightSourceCloudyWeather = 10;
inline constexpr uint16_t kLightSourceShade = 11;
inline constexpr uint16_t kLightSourceDaylightFluorescent = 12;
inline constexpr uint16_t kLightSourceDayWhiteFluorescent = 13;
inline constexpr uint16_t kLightSourceCoolWhiteFluorescent = 14;
inline constexpr uint16_t kLightSourceWhiteFluorescent = 15;
inline constexpr uint16_t kLightSourceWarmWhiteFluorescent = 16;
inline constexpr uint16_t kLightSourceStandardLightA = 17;
inline constexpr uint16_t kLightSourceStandardLightB = 18;
inline constexpr uint16_t kLightSourceStandardLightC = 19;
inline constexpr uint16_t kLightSourceD55 = 20;
inline constexpr uint16_t kLightSourceD65 = 21;
inline constexpr uint16_t kLightSourceD75 = 22;
inline constexpr uint16_t kLightSourceD50 = 23;
inline constexpr uint16_t kLightSourceIsoStudioTungsten = 24;
}

inline size_t elementWidth(uint16_t type) {
    static constexpr uint8_t widths[] = {
        0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4, 0, 0, 8, 0, 8
    };
    return type < sizeof(widths) ? widths[type] : 0;
}

class Reader {
public:
    Reader(const void* data, size_t size) : data_(static_cast<const uint8_t*>(data)), size_(size) {}
    Reader(std::istream& input, size_t size) : size_(size), input_(&input) {}

    bool littleEndian() const { return little_; }
    bool bigTiff() const { return bigTiff_; }
    uint16_t magic() const { return magic_; }

    bool read(uint64_t offset, void* target, size_t length) const {
        if (!contains(offset, length) || (!data_ && !input_)) return false;
        if (!length) return true;
        if (data_) std::memcpy(target, data_ + size_t(offset), length);
        else {
            if (offset > uint64_t(std::numeric_limits<std::streamoff>::max()) ||
                length > size_t(std::numeric_limits<std::streamsize>::max())) return false;
            try {
                input_->clear();
                input_->seekg(std::streamoff(offset));
                if (!input_->read(static_cast<char*>(target), std::streamsize(length))) return false;
            } catch (const std::ios_base::failure&) {
                return false;
            }
        }
        return true;
    }

    bool integer(uint64_t offset, size_t width, uint64_t& value) const {
        uint8_t bytes[8];
        if (!width || width > sizeof(bytes) || !read(offset, bytes, width)) return false;
        value = 0;
        for (size_t i = 0; i < width; ++i)
            value |= uint64_t(bytes[i]) << (8 * (little_ ? i : width - 1 - i));
        return true;
    }

    bool header(uint32_t& first, uint16_t alternateMagic = 42) {
        uint64_t offset = 0;
        if (!header(offset, false, alternateMagic) || offset > std::numeric_limits<uint32_t>::max())
            return false;
        first = uint32_t(offset);
        return true;
    }

    bool header(uint64_t& first, bool allowBigTiff = true, uint16_t alternateMagic = 42) {
        bigTiff_ = false;
        magic_ = 0;
        uint8_t bytes[8];
        if (!read(0, bytes, sizeof(bytes))) return false;
        if ((bytes[0] != 'I' && bytes[0] != 'M') || bytes[0] != bytes[1]) return false;
        little_ = bytes[0] == 'I';
        uint64_t magic = 0;
        if (!integer(2, 2, magic)) return false;
        magic_ = uint16_t(magic);
        if (magic == 43) {
            if (!allowBigTiff) return false;
            uint64_t byteSize = 0, reserved = 0, offset = 0;
            if (!integer(4, 2, byteSize) || byteSize != 8 ||
                !integer(6, 2, reserved) || reserved != 0 ||
                !integer(8, 8, offset)) return false;
            bigTiff_ = true;
            first = offset;
            return true;
        }
        if (magic != 42 && magic != alternateMagic) return false;
        uint64_t offset = 0;
        if (!integer(4, 4, offset)) return false;
        first = offset;
        return true;
    }

    bool directory(uint64_t offset, Directory& output) const {
        const uint64_t minOffset = bigTiff_ ? 16ULL : 8ULL;
        if (offset < minOffset) return false;
        const size_t countBytes = bigTiff_ ? 8 : 2;
        const size_t entryBytes = bigTiff_ ? 20 : 12;
        const size_t nextBytes = bigTiff_ ? 8 : 4;
        uint64_t count = 0, next = 0;
        if (!integer(offset, countBytes, count) || count > 4096) return false;
        const uint64_t tableBytes = count * entryBytes;
        const uint64_t totalBytes = countBytes + tableBytes + nextBytes;
        if (totalBytes > std::numeric_limits<size_t>::max() || !contains(offset, size_t(totalBytes)))
            return false;
        const size_t start = size_t(offset) + countBytes;
        if (!integer(start + size_t(tableBytes), nextBytes, next)) return false;
        output = {};
        output.entriesOffset = start;
        output.count = uint16_t(count);
        output.next = uint32_t(next);
        output.nextOffset = next;
        return true;
    }

    template<class Visitor>
    bool entries(const Directory& directory, Visitor&& visitor) const {
        const size_t entryBytes = bigTiff_ ? 20 : 12;
        const size_t fieldBytes = bigTiff_ ? 8 : 4;
        for (size_t i = 0; i < directory.count; ++i) {
            const size_t at = directory.entriesOffset + i * entryBytes;
            uint64_t tag = 0, type = 0, count = 0, value = 0;
            if (!integer(at, 2, tag) || !integer(at + 2, 2, type) ||
                !integer(at + 4, fieldBytes, count) ||
                !integer(at + 4 + fieldBytes, fieldBytes, value)) return false;
            Entry entry{};
            entry.tag = uint16_t(tag);
            entry.type = uint16_t(type);
            entry.count = uint32_t(count);
            entry.value = uint32_t(value);
            entry.inlineOffset = at + 4 + fieldBytes;
            entry.count64 = count;
            entry.value64 = value;
            if (!visitor(entry)) return false;
        }
        return true;
    }

    bool payload(const Entry& entry, Payload& output) const {
        const size_t width = elementWidth(entry.type);
        if (!width) return false;
        const uint64_t count = entry.count64 ? entry.count64 : uint64_t(entry.count);
        if (count > std::numeric_limits<size_t>::max() / width) return false;
        const size_t length = size_t(count) * width;
        const size_t inlineLimit = bigTiff_ ? 8 : 4;
        const uint64_t offset = length <= inlineLimit
            ? uint64_t(entry.inlineOffset)
            : (bigTiff_ ? entry.value64 : uint64_t(entry.value));
        if (!contains(offset, length)) return false;
        output = {size_t(offset), length, width};
        return true;
    }

private:
    bool contains(uint64_t offset, size_t length) const {
        return offset <= size_ && length <= size_ - offset;
    }

    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    std::istream* input_ = nullptr;
    bool little_ = false;
    bool bigTiff_ = false;
    uint16_t magic_ = 0;
};

class Traversal {
public:
    Traversal() = default;
    explicit Traversal(size_t maxDirectories, unsigned maxDepth = 8)
        : maxDirectories_(maxDirectories), maxDepth_(maxDepth) {}

    bool seen(uint64_t offset) const {
        return std::find(visited_.begin(), visited_.end(), offset) != visited_.end();
    }

    bool open(const Reader& reader, uint64_t offset, unsigned depth, Directory& output) {
        const uint64_t minOffset = reader.bigTiff() ? 16ULL : 8ULL;
        if (offset < minOffset || depth > maxDepth_ || visited_.size() >= maxDirectories_) return false;
        if (seen(offset)) return false;
        visited_.push_back(offset);
        return reader.directory(offset, output);
    }

private:
    size_t maxDirectories_ = 32;
    unsigned maxDepth_ = 8;
    std::vector<uint64_t> visited_;
};

}

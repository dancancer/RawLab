#include "domain/effects/raster_mask_codec.h"

#include "domain/effects/raster_mask_feather.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <list>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sony2fuji {
namespace {

constexpr char kBase64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr uint8_t kInvalidSextet = 0xFFu;

std::array<uint8_t, 256> makeBase64DecodeTable() {
    std::array<uint8_t, 256> table{};
    table.fill(kInvalidSextet);
    for (uint8_t i = 0; i < 64u; ++i) table[static_cast<unsigned char>(kBase64Alphabet[i])] = i;
    return table;
}

std::string encodeBase64(const uint8_t* bytes, size_t size) {
    std::string out;
    out.reserve((size + 2u) / 3u * 4u);
    for (size_t i = 0; i < size; i += 3u) {
        const size_t left = size - i;
        const uint32_t group = (static_cast<uint32_t>(bytes[i]) << 16) |
            (left > 1u ? static_cast<uint32_t>(bytes[i + 1u]) << 8 : 0u) |
            (left > 2u ? static_cast<uint32_t>(bytes[i + 2u]) : 0u);
        out.push_back(kBase64Alphabet[(group >> 18) & 63u]);
        out.push_back(kBase64Alphabet[(group >> 12) & 63u]);
        out.push_back(left > 1u ? kBase64Alphabet[(group >> 6) & 63u] : '=');
        out.push_back(left > 2u ? kBase64Alphabet[group & 63u] : '=');
    }
    return out;
}

// 只接受规范写法：标准字母表、带填充、无空白，且填充前多余的位必须为 0。
bool decodeBase64(const std::string& text, std::vector<uint8_t>& out) {
    static const std::array<uint8_t, 256> table = makeBase64DecodeTable();
    if (text.empty() || text.size() % 4u != 0u) return false;
    const size_t padding = text.back() != '=' ? 0u : (text[text.size() - 2u] != '=' ? 1u : 2u);
    out.clear();
    out.reserve(text.size() / 4u * 3u);
    for (size_t i = 0; i < text.size(); i += 4u) {
        const size_t pad = i + 4u == text.size() ? padding : 0u;
        uint32_t group = 0;
        for (size_t k = 0; k < 4u; ++k) {
            const uint8_t sextet = k + pad >= 4u ? 0u : table[static_cast<unsigned char>(text[i + k])];
            if (sextet == kInvalidSextet) return false;
            group = (group << 6) | sextet;
        }
        if ((pad == 1u && (group & 0xFFu) != 0u) || (pad == 2u && (group & 0xFFFFu) != 0u)) return false;
        out.push_back(static_cast<uint8_t>(group >> 16));
        if (pad < 2u) out.push_back(static_cast<uint8_t>(group >> 8));
        if (pad < 1u) out.push_back(static_cast<uint8_t>(group));
    }
    return true;
}

bool inflateExact(std::vector<uint8_t>& compressed, std::vector<uint8_t>& pixels) {
    z_stream stream{};
    if (inflateInit(&stream) != Z_OK) return false;
    stream.next_in = compressed.data();
    stream.avail_in = static_cast<uInt>(compressed.size());
    stream.next_out = pixels.data();
    stream.avail_out = static_cast<uInt>(pixels.size());
    const int result = inflate(&stream, Z_FINISH);
    const bool exact = result == Z_STREAM_END && stream.avail_out == 0u && stream.avail_in == 0u;
    inflateEnd(&stream);
    return exact;
}

bool validRect(const std::array<float, 4>& rect) noexcept {
    return rect[0] >= 0.0f && rect[1] >= 0.0f && rect[2] <= 1.0f && rect[3] <= 1.0f &&
           rect[2] - rect[0] >= kRasterMaskMinRectSide && rect[3] - rect[1] >= kRasterMaskMinRectSide;
}

std::optional<RasterMaskRect> nonZeroRect(const RasterMaskImage& image) {
    const auto nonZero = [](uint8_t value) { return value != 0u; };
    const size_t width = image.gridWidth;
    std::optional<RasterMaskRect> rect;
    for (size_t y = 0; y < image.gridHeight; ++y) {
        const auto row = image.pixels.begin() + static_cast<std::ptrdiff_t>(y * width);
        const auto rowEnd = row + static_cast<std::ptrdiff_t>(width);
        const auto first = std::find_if(row, rowEnd, nonZero);
        if (first == rowEnd) continue;
        const auto last = std::find_if(std::make_reverse_iterator(rowEnd), std::make_reverse_iterator(first), nonZero);
        if (!rect) rect = RasterMaskRect{width, y, 0, y};
        rect->x0 = std::min(rect->x0, static_cast<size_t>(first - row));
        rect->x1 = std::max(rect->x1, static_cast<size_t>(last.base() - row));
        rect->y1 = y + 1u;
    }
    return rect;
}

void computeBounds(RasterMaskImage& image, const RasterMaskRect& rect) {
    image.bounds[0] = image.origin[0] + (static_cast<float>(rect.x0) - 1.0f) / image.scale[0];
    image.bounds[1] = image.origin[1] + (static_cast<float>(rect.y0) - 1.0f) / image.scale[1];
    image.bounds[2] = image.origin[0] + (static_cast<float>(rect.x1) + 1.0f) / image.scale[0];
    image.bounds[3] = image.origin[1] + (static_cast<float>(rect.y1) + 1.0f) / image.scale[1];
}

uint64_t hashContent(const RasterMaskImage& image) noexcept {
    uint64_t h = 14695981039346656037ULL;
    const auto combine = [&](uint32_t value) noexcept {
        h ^= value;
        h *= 1099511628211ULL;
    };
    const auto combineFloat = [&](float value) noexcept {
        uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        combine(bits);
    };
    combine(image.width);
    combine(image.height);
    for (const char c : image.data) combine(static_cast<unsigned char>(c));
    if (image.feather > 0.0f) combineFloat(image.feather);
    if (image.rect != kRasterMaskWholePhoto) std::for_each(image.rect.begin(), image.rect.end(), combineFloat);
    return h;
}

uint64_t hashDecodeKey(
    uint32_t width, uint32_t height, float feather, const std::array<float, 4>& rect, const std::string& data
) noexcept {
    uint64_t h = 14695981039346656037ULL;
    const auto combine = [&](uint32_t value) noexcept {
        h ^= value;
        h *= 1099511628211ULL;
    };
    const auto combineFloat = [&](float value) noexcept {
        const float canonical = (value == 0.0f) ? 0.0f : value;
        uint32_t bits = 0;
        std::memcpy(&bits, &canonical, sizeof(bits));
        combine(bits);
    };
    combine(width);
    combine(height);
    combineFloat(feather);
    for (float edge : rect) combineFloat(edge);
    combine(static_cast<uint32_t>(data.size()));
    for (const char c : data) combine(static_cast<unsigned char>(c));
    return h;
}

class RasterMaskDecodeCache {
public:
    static constexpr size_t kMaxEntries = 32u;
    static constexpr size_t kMaxBytes = 32u * 1024u * 1024u;

    std::shared_ptr<const RasterMaskImage> find(
        uint64_t keyHash, uint32_t width, uint32_t height, float feather,
        const std::array<float, 4>& rect, const std::string& data
    ) {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = index_.find(keyHash);
        if (it == index_.end()) return nullptr;
        const auto& img = it->second->image;
        if (!img || img->width != width || img->height != height ||
            img->feather != feather || img->rect != rect || img->data != data) {
            return nullptr;
        }
        lru_.splice(lru_.begin(), lru_, it->second);
        return img;
    }

    void put(uint64_t keyHash, std::shared_ptr<const RasterMaskImage> image) {
        if (!image) return;
        const size_t bytes = image->pixels.size() + image->data.size();
        if (bytes > kMaxBytes) return;
        std::lock_guard<std::mutex> lock(mu_);
        auto it = index_.find(keyHash);
        if (it != index_.end()) {
            totalBytes_ -= it->second->bytes;
            it->second->image = std::move(image);
            it->second->bytes = bytes;
            totalBytes_ += bytes;
            lru_.splice(lru_.begin(), lru_, it->second);
        } else {
            lru_.push_front(Entry{keyHash, std::move(image), bytes});
            index_[keyHash] = lru_.begin();
            totalBytes_ += bytes;
        }
        while (!lru_.empty() && (totalBytes_ > kMaxBytes || lru_.size() > kMaxEntries)) {
            totalBytes_ -= lru_.back().bytes;
            index_.erase(lru_.back().keyHash);
            lru_.pop_back();
        }
    }

    void clear() noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        lru_.clear();
        index_.clear();
        totalBytes_ = 0;
    }

    RasterMaskDecodeCacheStats stats() noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        return RasterMaskDecodeCacheStats{totalBytes_, lru_.size()};
    }

private:
    struct Entry {
        uint64_t keyHash = 0;
        std::shared_ptr<const RasterMaskImage> image;
        size_t bytes = 0;
    };
    std::mutex mu_;
    std::list<Entry> lru_;
    std::unordered_map<uint64_t, std::list<Entry>::iterator> index_;
    size_t totalBytes_ = 0;
};

RasterMaskDecodeCache& rasterDecodeCache() {
    // 故意不析构，原因同画笔前缀缓存：静态对象持有的会话在退出阶段才销毁并清空本缓存。
    static auto* cache = new RasterMaskDecodeCache();
    return *cache;
}

}

std::shared_ptr<const RasterMaskImage> decodeRasterMask(
    uint32_t width, uint32_t height, std::string data, const char** outError, float feather,
    const std::array<float, 4>& rect
) {
    const auto fail = [&](const char* message) {
        if (outError) *outError = message;
        return nullptr;
    };
    if (width == 0u || height == 0u || width > kRasterMaskMaxDimension || height > kRasterMaskMaxDimension) {
        return fail("width and height must be in [1, 2048]");
    }
    if (data.size() > kRasterMaskMaxDataChars) return fail("data exceeds 262144 characters");
    if (!(feather >= 0.0f && feather <= kRasterMaskMaxFeather)) return fail("feather must be in [0, 100]");
    if (!validRect(rect)) return fail("rect must be [left, top, right, bottom] within 0..1 and not empty");
    const uint64_t cacheKey = hashDecodeKey(width, height, feather, rect, data);
    if (auto cached = rasterDecodeCache().find(cacheKey, width, height, feather, rect, data)) {
        return cached;
    }
    std::vector<uint8_t> compressed;
    if (!decodeBase64(data, compressed)) return fail("data is not canonical base64");
    auto image = std::make_shared<RasterMaskImage>();
    image->width = width;
    image->height = height;
    image->pixels.resize(static_cast<size_t>(width) * height);
    if (!inflateExact(compressed, image->pixels)) return fail("data does not inflate to exactly width*height bytes");
    image->data = std::move(data);
    image->feather = feather;
    image->rect = rect;
    image->contentHash = hashContent(*image);
    image->gridWidth = width;
    image->gridHeight = height;
    std::copy_n(rect.begin(), 2, image->origin);
    std::copy_n(rect.begin(), 4, image->area);
    image->scale[0] = static_cast<float>(width) / (rect[2] - rect[0]);
    image->scale[1] = static_cast<float>(height) / (rect[3] - rect[1]);
    if (auto content = nonZeroRect(*image)) {
        featherRasterMask(*image, *content);
        // 很小的孤立选区可能被柔化到 0。
        if (feather > 0.0f) content = nonZeroRect(*image);
        if (content) computeBounds(*image, *content);
    }
    rasterDecodeCache().put(cacheKey, image);
    return image;
}

void clearRasterMaskDecodeCache() noexcept {
    rasterDecodeCache().clear();
}

void retainRasterMaskInDecodeCache(const std::shared_ptr<const RasterMaskImage>& image) noexcept {
    if (!image) return;
    try {
        const uint64_t key = hashDecodeKey(image->width, image->height, image->feather, image->rect, image->data);
        rasterDecodeCache().put(key, image);
    } catch (...) {
    }
}

RasterMaskDecodeCacheStats getRasterMaskDecodeCacheStats() noexcept {
    return rasterDecodeCache().stats();
}

RasterMaskEncodeStatus encodeRasterMask(
    const uint8_t* pixels, uint32_t width, uint32_t height, size_t rowBytes, std::string& outData
) {
    if (!pixels || width == 0u || height == 0u || width > kRasterMaskMaxDimension ||
        height > kRasterMaskMaxDimension || rowBytes < width) {
        return RasterMaskEncodeStatus::InvalidArgument;
    }
    std::vector<uint8_t> packed(static_cast<size_t>(width) * height);
    for (size_t y = 0; y < height; ++y) {
        std::copy_n(pixels + y * rowBytes, width, packed.data() + y * width);
    }
    uLongf size = compressBound(static_cast<uLong>(packed.size()));
    std::vector<uint8_t> compressed(size);
    if (compress2(compressed.data(), &size, packed.data(), static_cast<uLong>(packed.size()),
                  Z_BEST_COMPRESSION) != Z_OK) {
        return RasterMaskEncodeStatus::Failed;
    }
    if ((static_cast<size_t>(size) + 2u) / 3u * 4u > kRasterMaskMaxDataChars) return RasterMaskEncodeStatus::TooLarge;
    outData = encodeBase64(compressed.data(), size);
    return RasterMaskEncodeStatus::Ok;
}

}

#include "domain/effects/raster_mask_codec.h"

#include "domain/effects/raster_mask_feather.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <optional>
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

std::optional<RasterMaskRect> nonZeroRect(const RasterMaskImage& image) {
    const auto nonZero = [](uint8_t value) { return value != 0u; };
    const size_t width = image.width;
    std::optional<RasterMaskRect> rect;
    for (size_t y = 0; y < image.height; ++y) {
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
    image.bounds[0] = (static_cast<float>(rect.x0) - 1.0f) / static_cast<float>(image.width);
    image.bounds[1] = (static_cast<float>(rect.y0) - 1.0f) / static_cast<float>(image.height);
    image.bounds[2] = (static_cast<float>(rect.x1) + 1.0f) / static_cast<float>(image.width);
    image.bounds[3] = (static_cast<float>(rect.y1) + 1.0f) / static_cast<float>(image.height);
}

uint64_t hashContent(const RasterMaskImage& image) noexcept {
    uint64_t h = 14695981039346656037ULL;
    const auto combine = [&](uint32_t value) noexcept {
        h ^= value;
        h *= 1099511628211ULL;
    };
    combine(image.width);
    combine(image.height);
    for (const char c : image.data) combine(static_cast<unsigned char>(c));
    if (image.feather > 0.0f) {
        uint32_t bits = 0;
        std::memcpy(&bits, &image.feather, sizeof(bits));
        combine(bits);
    }
    return h;
}

}

std::shared_ptr<const RasterMaskImage> decodeRasterMask(
    uint32_t width, uint32_t height, std::string data, const char** outError, float feather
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
    std::vector<uint8_t> compressed;
    if (!decodeBase64(data, compressed)) return fail("data is not canonical base64");
    auto image = std::make_shared<RasterMaskImage>();
    image->width = width;
    image->height = height;
    image->pixels.resize(static_cast<size_t>(width) * height);
    if (!inflateExact(compressed, image->pixels)) return fail("data does not inflate to exactly width*height bytes");
    image->data = std::move(data);
    image->feather = feather;
    image->contentHash = hashContent(*image);
    if (auto content = nonZeroRect(*image)) {
        featherRasterMask(image->pixels, width, height, *content, feather);
        // 很小的孤立选区可能被柔化到 0。
        if (feather > 0.0f) content = nonZeroRect(*image);
        if (content) computeBounds(*image, *content);
    }
    return image;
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

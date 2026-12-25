#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sony2fuji {

constexpr uint32_t kRasterMaskMaxDimension = 2048;
constexpr size_t kRasterMaskMaxDataChars = 262144;
constexpr size_t kRasterMaskMaxStackDataChars = 655360;
constexpr size_t kRasterMaskMaxStackPixels = 8388608;
constexpr size_t kRasterMaskMaxSourceBytes = 64;
constexpr float kRasterMaskMaxFeather = 100.0f;
constexpr const char* kRasterMaskEncoding = "zlib-r8";
constexpr std::array<float, 4> kRasterMaskWholePhoto{0.0f, 0.0f, 1.0f, 1.0f};
constexpr float kRasterMaskMinRectSide = 1.0f / 65536.0f;  // 比最大照片的一个像素还窄就当成空的

// 解码校验通过后才会存在的不可变位图。撤销副本、哈希和逐 band 打包都共享同一份，
// 不会再次解压。只能由 decodeRasterMask 构造。
struct RasterMaskImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::string data;             // 原样保留的 base64，序列化时直接写回
    float feather = 0.0f;         // 0..100，已经作用在 pixels 上；data 仍是羽化前的内容
    std::array<float, 4> rect = kRasterMaskWholePhoto;  // data 盖住照片的哪一块：左、上、右、下
    uint64_t contentHash = 0;     // 由尺寸、data、羽化和 rect 得出，不含来源标签

    uint32_t gridWidth = 0;       // pixels 的尺寸；只存一块的蒙版羽化后会比 width*height 大一圈
    uint32_t gridHeight = 0;
    std::vector<uint8_t> pixels;  // gridWidth*gridHeight，逐行，左上原点
    float origin[2]{0.0f, 0.0f};  // pixels 左上角在照片里的位置
    float scale[2]{1.0f, 1.0f};   // 整张照片合多少个蒙版像素
    float area[4]{0.0f, 0.0f, 1.0f, 1.0f};  // 照片里的这个范围之外权重为 0
    // 归一化包围盒：非零像素外扩 1 个蒙版像素；全零时 x1 < x0。
    float bounds[4]{1.0f, 1.0f, 0.0f, 0.0f};

    // 像素中心双线性，在 area 之内钳到边缘。GPU 侧同式见 lmSampleRasterMask。
    float sample(float u, float v) const noexcept {
        if (!(u >= area[0] && u <= area[2] && v >= area[1] && v <= area[3])) return 0.0f;
        const float x = (u - origin[0]) * scale[0] - 0.5f;
        const float y = (v - origin[1]) * scale[1] - 0.5f;
        const float fx = std::floor(x);
        const float fy = std::floor(y);
        const float tx = x - fx;
        const float ty = y - fy;
        const int maxX = static_cast<int>(gridWidth) - 1;
        const int maxY = static_cast<int>(gridHeight) - 1;
        const auto texel = [&](int px, int py) noexcept {
            return static_cast<float>(
                pixels[static_cast<size_t>(std::clamp(py, 0, maxY)) * gridWidth +
                       static_cast<size_t>(std::clamp(px, 0, maxX))]);
        };
        const int ix = static_cast<int>(fx);
        const int iy = static_cast<int>(fy);
        const float top = texel(ix, iy) * (1.0f - tx) + texel(ix + 1, iy) * tx;
        const float bottom = texel(ix, iy + 1) * (1.0f - tx) + texel(ix + 1, iy + 1) * tx;
        return (top * (1.0f - ty) + bottom * ty) / 255.0f;
    }

    size_t packedWordCount() const noexcept { return (pixels.size() + 3u) / 4u; }

    // 4 像素一个字，低字节在前；显式移位，不依赖主机字节序。
    void appendPackedWords(std::vector<uint32_t>& out) const {
        const size_t whole = pixels.size() / 4u;
        const uint8_t* p = pixels.data();
        out.reserve(out.size() + packedWordCount());
        for (size_t i = 0; i < whole; ++i, p += 4) {
            out.push_back(static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 |
                          static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24);
        }
        if (pixels.size() % 4u != 0u) {
            uint32_t tail = 0u;
            for (size_t i = 0; i < pixels.size() % 4u; ++i) tail |= static_cast<uint32_t>(p[i]) << (i * 8u);
            out.push_back(tail);
        }
    }
};

struct RasterMask {
    std::shared_ptr<const RasterMaskImage> image;
    std::string source;  // 仅记录生成来源，不参与渲染和缓存键

    static bool validSource(const std::string& text) noexcept {
        return text.size() <= kRasterMaskMaxSourceBytes &&
               std::all_of(text.begin(), text.end(), [](char c) { return c >= 0x20 && c <= 0x7E; });
    }
    bool valid() const noexcept { return image != nullptr && validSource(source); }
    bool operator==(const RasterMask& other) const noexcept {
        if (source != other.source) return false;
        if (image == other.image) return true;
        return image && other.image && image->width == other.image->width &&
               image->height == other.image->height && image->feather == other.image->feather && image->rect == other.image->rect &&
               image->data == other.image->data;
    }
};

// 整个图层栈共用的额度。必须在解压之前申请，避免小文档撑出大量像素。
struct RasterMaskBudget {
    size_t dataChars = 0;
    size_t pixels = 0;

    bool admit(uint32_t width, uint32_t height, size_t chars) noexcept {
        const size_t count = static_cast<size_t>(width) * height;
        if (width == 0 || height == 0 || width > kRasterMaskMaxDimension || height > kRasterMaskMaxDimension ||
            chars > kRasterMaskMaxDataChars || chars > kRasterMaskMaxStackDataChars - dataChars ||
            count > kRasterMaskMaxStackPixels - pixels) {
            return false;
        }
        dataChars += chars;
        pixels += count;
        return true;
    }
    bool admit(const RasterMask& mask) noexcept {
        return mask.image && admit(mask.image->width, mask.image->height, mask.image->data.size());
    }
};

}

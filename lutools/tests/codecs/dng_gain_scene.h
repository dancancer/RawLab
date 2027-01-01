#pragma once

#include "test_harness.h"
#include "dng_opcode_fixture.h"
#include "raw_quality_scenes.h"
#include "sony2fuji/raw_processor.h"

#ifdef SONY2FUJI_ENABLE_DNGSDK
#include <zlib.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

// 带 GainMap 的合成 DNG：文件构造、解码与按规范算出的期望值。
namespace rawlab::test::dng {

namespace q = rawlab::quality;

constexpr uint16_t kOpcodeList1 = 51008, kOpcodeList2 = 51009, kOpcodeList3 = 51022;

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const std::string& name)
        : path(std::filesystem::temp_directory_path() / std::filesystem::u8path(name + "-" + std::to_string(uintptr_t(this)))) {
        std::filesystem::create_directories(path);
    }
    ~TempDir() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    std::string file(const std::string& name) const { return (path / name).u8string(); }
};

inline Bytes readFile(const std::string& path) {
    std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(in)), {});
}

inline void writeFile(const std::string& path, const Bytes& bytes) {
    std::ofstream out(std::filesystem::u8path(path), std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    require(out.good(), "write " + path);
}

inline uint32_t little(const Bytes& file, size_t at, int bytes) {
    uint32_t value = 0;
    for (int i = 0; i < bytes; ++i) value |= uint32_t(file.at(at + size_t(i))) << (8 * i);
    return value;
}

inline q::detail::TiffTag tag(uint16_t id, const Bytes& bytes) { return {id, 7, uint32_t(bytes.size()), bytes}; }

struct Frame {
    int rawWidth = 160, rawHeight = 128;
    int left = 0, top = 0, activeWidth = 160, activeHeight = 128;
    int cropLeft = 0, cropTop = 0, width = 160, height = 128;
    uint16_t orientation = 1;
    std::array<uint8_t, 4> cfa{0, 1, 1, 2};
};

// 画面内容：平缓的颜色渐变，远低于过曝，去马赛克不会带来额外差异。
inline double smoothSignal(int channel, double x, double y) {
    const double wave = .5 + .25 * std::sin(x * .021 + channel) + .25 * std::cos(y * .027 - channel);
    return (.08 + .3 * wave) * (channel == 0 ? .8 : channel == 1 ? 1. : .7);
}

using Signal = std::function<double(int channel, int slot, int activeRow, int activeCol)>;

inline void writeBayer(const std::string& path, const Frame& frame, const Signal& signal,
                       std::vector<q::detail::TiffTag> tags = {}) {
    std::vector<uint16_t> samples(size_t(frame.rawWidth) * size_t(frame.rawHeight));
    for (int y = 0; y < frame.rawHeight; ++y)
        for (int x = 0; x < frame.rawWidth; ++x) {
            const int row = y - frame.top, col = x - frame.left;
            const int slot = (row & 1) * 2 + (col & 1), channel = frame.cfa[size_t(slot)];
            samples[size_t(y) * size_t(frame.rawWidth) + size_t(x)] =
                q::detail::encodeSample(signal(channel, slot, row, col) * q::kAsShotNeutral[size_t(channel)]);
        }
    tags.push_back(q::detail::shorts(274, {frame.orientation}));
    tags.push_back({33422, 1, 4, {frame.cfa.begin(), frame.cfa.end()}});
    tags.push_back(q::detail::longs(50829, {uint32_t(frame.top), uint32_t(frame.left),
        uint32_t(frame.top + frame.activeHeight), uint32_t(frame.left + frame.activeWidth)}));
    if (frame.width != frame.activeWidth || frame.height != frame.activeHeight) {
        tags.push_back(q::detail::longs(50719, {uint32_t(frame.cropLeft), uint32_t(frame.cropTop)}));
        tags.push_back(q::detail::longs(50720, {uint32_t(frame.width), uint32_t(frame.height)}));
    }
    q::detail::writeDng(std::filesystem::u8path(path), frame.rawWidth, frame.rawHeight, 1, 32803, samples, tags);
}

inline Signal smooth() {
    return [](int channel, int, int row, int col) { return smoothSignal(channel, col, row); };
}

// 复制一个小端 DNG，在文件末尾重写第一个目录，加入或替换标签。
inline void copyWithTags(const std::string& from, const std::string& to, std::vector<q::detail::TiffTag> added,
                         const std::vector<uint16_t>& removed = {}) {
    Bytes file = readFile(from);
    require(file.size() > 8 && file[0] == 'I' && file[1] == 'I', "the fixture is a little-endian DNG");
    const size_t directory = little(file, 4, 4), count = little(file, directory, 2);
    std::vector<Bytes> entries;
    for (size_t i = 0; i < count; ++i) {
        const size_t at = directory + 2 + i * 12;
        const auto id = uint16_t(little(file, at, 2));
        const bool drop = std::find(removed.begin(), removed.end(), id) != removed.end() ||
            std::any_of(added.begin(), added.end(), [&](const q::detail::TiffTag& t) { return t.id == id; });
        if (!drop) entries.emplace_back(file.begin() + std::ptrdiff_t(at), file.begin() + std::ptrdiff_t(at + 12));
    }
    for (const auto& item : added) {
        Bytes entry;
        q::detail::put16(entry, item.id);
        q::detail::put16(entry, item.type);
        q::detail::put32(entry, item.count);
        if (item.data.size() <= 4) {
            entry.insert(entry.end(), item.data.begin(), item.data.end());
            entry.resize(12, 0);
        } else {
            file.resize((file.size() + 3) & ~size_t(3), 0);
            q::detail::put32(entry, uint32_t(file.size()));
            file.insert(file.end(), item.data.begin(), item.data.end());
        }
        entries.push_back(std::move(entry));
    }
    std::sort(entries.begin(), entries.end(), [](const Bytes& a, const Bytes& b) {
        return (a[0] | a[1] << 8) < (b[0] | b[1] << 8);
    });
    file.resize((file.size() + 3) & ~size_t(3), 0);
    const auto start = uint32_t(file.size());
    q::detail::put16(file, uint16_t(entries.size()));
    for (const auto& entry : entries) file.insert(file.end(), entry.begin(), entry.end());
    q::detail::put32(file, 0);
    for (int i = 0; i < 4; ++i) file[size_t(4 + i)] = uint8_t(start >> (8 * i));
    writeFile(to, file);
}

// 加一张 JPEG 预览（SubIFD），像相机写的 DNG 一样。
inline void addPreview(const std::string& from, const std::string& to, const sony2fuji::ImageData& preview, const TempDir& dir) {
    const auto jpegPath = dir.file("preview.jpg");
    require(sony2fuji::ImageEncoder::saveJPEG(preview, jpegPath, 95) == sony2fuji::ErrorCode::Success, "write the preview");
    const auto jpeg = readFile(jpegPath);
    Bytes file = readFile(from);
    file.resize((file.size() + 3) & ~size_t(3), 0);
    const auto jpegOffset = uint32_t(file.size());
    file.insert(file.end(), jpeg.begin(), jpeg.end());
    file.resize((file.size() + 3) & ~size_t(3), 0);
    const auto directory = uint32_t(file.size());
    // 每项 {标签, 类型, 数量, 值}。
    const std::vector<std::array<uint32_t, 4>> entries{{254, 4, 1, 1}, {256, 4, 1, uint32_t(preview.width)},
        {257, 4, 1, uint32_t(preview.height)}, {259, 3, 1, 7}, {262, 3, 1, 6}, {273, 4, 1, jpegOffset}, {277, 3, 1, 3},
        {278, 4, 1, uint32_t(preview.height)}, {279, 4, 1, uint32_t(jpeg.size())}, {284, 3, 1, 1}};
    q::detail::put16(file, uint16_t(entries.size()));
    for (const auto& entry : entries) {
        q::detail::put16(file, uint16_t(entry[0]));
        q::detail::put16(file, uint16_t(entry[1]));
        q::detail::put32(file, entry[2]);
        q::detail::put32(file, entry[3]);
    }
    q::detail::put32(file, 0);
    writeFile(to, file);
    copyWithTags(to, to, {q::detail::longs(330, {directory})});
}

#ifdef SONY2FUJI_ENABLE_DNGSDK
// 改成 Deflate 压缩：LibRaw 自己解不了 16 位整数的这种文件，会交给 DNG SDK。
inline void deflate(const std::string& from, const std::string& to) {
    Bytes file = readFile(from);
    const size_t directory = little(file, 4, 4), count = little(file, directory, 2);
    const auto value = [&](uint16_t id) {
        for (size_t i = 0; i < count; ++i)
            if (little(file, directory + 2 + i * 12, 2) == id) return directory + 2 + i * 12 + 8;
        throw std::runtime_error("the DNG has no such tag");
    };
    const auto offset = little(file, value(273), 4), size = little(file, value(279), 4);
    uLongf packed = compressBound(size);
    Bytes data(packed);
    require(compress2(data.data(), &packed, file.data() + offset, size, Z_DEFAULT_COMPRESSION) == Z_OK, "compress the samples");
    data.resize(packed);
    const auto end = uint32_t(file.size());
    file.insert(file.end(), data.begin(), data.end());
    for (int i = 0; i < 4; ++i) {
        file[value(273) + size_t(i)] = uint8_t(end >> (8 * i));
        file[value(279) + size_t(i)] = uint8_t(uint32_t(packed) >> (8 * i));
    }
    file[value(259)] = 8;
    writeFile(to, file);
}
#endif

// 三通道线性 DNG，相机与镜头在 fixtures/lenses.xml 里有校准数据。
inline void writeLinear(const std::string& path, int width, int height, const std::function<double(int, double, double)>& signal,
                        std::vector<q::detail::TiffTag> tags = {}) {
    std::vector<uint16_t> samples;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            for (int c = 0; c < 3; ++c) samples.push_back(q::detail::encodeSample(signal(c, x, y) * q::kAsShotNeutral[size_t(c)]));
    const auto rational = [](uint16_t id, uint32_t value, uint32_t divisor) {
        q::detail::TiffTag result{id, 5, 1, {}};
        q::detail::put32(result.data, value);
        q::detail::put32(result.data, divisor);
        return result;
    };
    for (const auto& item : {q::detail::ascii(272, "Test Camera"), rational(33437, 28, 10), rational(37386, 24, 1),
                             q::detail::ascii(42035, "RawLab"), q::detail::ascii(42036, "Test 24mm f/2.8")}) tags.push_back(item);
    q::detail::writeDng(std::filesystem::u8path(path), width, height, 3, 34892, samples, tags);
}

// 左上到右下逐渐变强，四个角都不同，方向或裁切算错就会露出来。
inline GainMap ramp(int activeWidth, int activeHeight, uint32_t mapPlanes, const std::vector<double>& strength) {
    auto map = bowl(activeWidth, activeHeight, mapPlanes, strength, 7, 9);
    size_t value = 0;
    for (uint32_t r = 0; r < map.rows; ++r)
        for (uint32_t c = 0; c < map.cols; ++c)
            for (uint32_t p = 0; p < mapPlanes; ++p) {
                const double y = double(r) / (map.rows - 1), x = double(c) / (map.cols - 1);
                map.gains[value++] = float(1 + strength[p] * (.1 + .3 * x + .6 * y * y));
            }
    return map;
}

inline sony2fuji::RAWProcessOptions versionOptions(int version) {
    sony2fuji::RAWProcessOptions options;
    options.applyBaselineExposure = false;
    options.bayerDemosaic = sony2fuji::BayerDemosaicMethod::DualAAHDVNG;
    options.processingVersion = version;
    return options;
}

inline sony2fuji::ImageData develop(const std::string& path, const sony2fuji::RAWProcessOptions& options) {
    sony2fuji::RAWProcessor processor;
    sony2fuji::ImageData image;
    require(processor.loadFile(path) == sony2fuji::ErrorCode::Success, "load " + path);
    require(processor.process(options, image) == sony2fuji::ErrorCode::Success, "decode " + path);
    return image;
}

inline bool identical(const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
    return a.width == b.width && a.height == b.height && !a.pixels.empty() && a.pixels.size() == b.pixels.size() &&
        std::memcmp(a.pixels.data(), b.pixels.data(), a.pixels.size() * sizeof(sony2fuji::RGB)) == 0;
}

using Matrix = std::array<std::array<double, 3>, 3>;

// 线性 sRGB 换回相机通道，增益才能逐通道核对。
inline Matrix toCamera(const std::string& path) {
    sony2fuji::RAWProcessor processor;
    sony2fuji::ImageData image;
    float m[3][3];
    require(processor.loadFile(path) == sony2fuji::ErrorCode::Success &&
            processor.process(versionOptions(4), image) == sony2fuji::ErrorCode::Success && processor.getLastRgbCam(m),
        "read the camera matrix");
    const auto minor = [&](int r, int c) {
        const int r0 = (r + 1) % 3, r1 = (r + 2) % 3, c0 = (c + 1) % 3, c1 = (c + 2) % 3;
        return double(m[r0][c0]) * m[r1][c1] - double(m[r0][c1]) * m[r1][c0];
    };
    const double determinant = m[0][0] * minor(0, 0) + m[0][1] * minor(0, 1) + m[0][2] * minor(0, 2);
    Matrix inverse{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) inverse[size_t(r)][size_t(c)] = minor(c, r) / determinant;
    return inverse;
}

inline std::array<double, 3> camera(const Matrix& matrix, const sony2fuji::RGB& p) {
    std::array<double, 3> result{};
    for (size_t r = 0; r < 3; ++r) result[r] = matrix[r][0] * p.r + matrix[r][1] * p.g + matrix[r][2] * p.b;
    return result;
}

// 输出像素对应的传感器位置（方向标签按 EXIF 定义，step 为半尺寸时的 2）。
inline std::pair<double, double> sensorPosition(const Frame& frame, int x, int y, int step = 1) {
    const int w = (frame.width + step - 1) / step, h = (frame.height + step - 1) / step;
    int col = x, row = y;
    if (frame.orientation == 3) { col = w - 1 - x; row = h - 1 - y; }
    if (frame.orientation == 6) { col = y; row = h - 1 - x; }
    if (frame.orientation == 8) { col = w - 1 - y; row = x; }
    const double centre = (step - 1) / 2.;
    return {row * step + centre + frame.cropTop, col * step + centre + frame.cropLeft};
}

using Expected = std::function<double(int channel, double activeRow, double activeCol)>;

// 校正后与校正前每个通道之比，和期望增益的最大相对误差。
inline double worstGainError(const sony2fuji::ImageData& before, const sony2fuji::ImageData& after, const Matrix& matrix,
                             const Frame& frame, const Expected& expected, int step = 1) {
    require(before.width == after.width && before.height == after.height && !before.pixels.empty(), "same picture size");
    double worst = 0;
    for (int y = 0; y < before.height; ++y)
        for (int x = 0; x < before.width; ++x) {
            const auto from = camera(matrix, before.at(x, y)), to = camera(matrix, after.at(x, y));
            const auto [row, col] = sensorPosition(frame, x, y, step);
            for (int c = 0; c < 3; ++c)
                worst = std::max(worst, std::abs(to[size_t(c)] / from[size_t(c)] / expected(c, row, col) - 1));
        }
    return worst;
}

}

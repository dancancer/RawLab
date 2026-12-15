#pragma once

// Procedural RAW quality scenes and a minimal DNG writer for the RAW front-end
// quality gate. Everything is generated at run time; nothing here is a photo.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace rawlab::quality {

// WB-balanced linear camera RGB (white = 1.0), row-major.
struct Scene {
    std::string id;
    int width = 256, height = 256;
    std::vector<std::array<double, 3>> balanced;
};

struct HighlightScene {
    Scene ref;
    double pushEv;
};

struct EttrPair {
    Scene bright, dim;
};

inline constexpr std::array<double, 3> kAsShotNeutral{0.5, 1.0, 0.7};
inline constexpr std::array<int32_t, 9> kColorMatrix1{7374, -2389, -551, -5435, 13162, 2519, -1006, 1795, 6552};
// LibRaw highlight=2 blends any pixel whose balanced value exceeds 1.0 (the
// lowest-gain channel's saturation) after demosaicing. Inputs stay at or below
// 0.85, but interpolation overshoot can still cross 1.0, so the self-check also
// decodes every demosaic and noise scene with blending on and off and requires
// identical output.
inline constexpr double kMaxSceneBalanced = 0.85;
inline constexpr double kPi = 3.14159265358979323846;

// <random> distributions are implementation-defined, so only the engine's raw
// bits are used: mt19937_64 output is specified exactly by the standard.
class DetRng {
public:
    explicit DetRng(uint64_t seed) : engine_(seed) {}

    double uniform() { return double(engine_() >> 11) * (1.0 / 9007199254740992.0); }

    double normal() {
        if (hasSpare_) {
            hasSpare_ = false;
            return spare_;
        }
        double u1 = uniform();
        while (u1 <= 0.0) u1 = uniform();
        const double u2 = uniform();
        const double radius = std::sqrt(-2.0 * std::log(u1));
        const double angle = 6.283185307179586 * u2;
        spare_ = radius * std::sin(angle);
        hasSpare_ = true;
        return radius * std::cos(angle);
    }

private:
    std::mt19937_64 engine_;
    double spare_ = 0;
    bool hasSpare_ = false;
};

namespace detail {

inline Scene blankScene(const std::string& id, int width = 256, int height = 256) {
    Scene scene;
    scene.id = id;
    scene.width = width;
    scene.height = height;
    scene.balanced.assign(size_t(width) * size_t(height), {0.0, 0.0, 0.0});
    return scene;
}

inline void requireBelowBlend(const Scene& scene) {
    for (const auto& pixel : scene.balanced)
        for (double value : pixel)
            if (!(value >= 0.0 && value <= kMaxSceneBalanced))
                throw std::runtime_error(scene.id + " balanced value outside [0, 0.85]");
}

inline double smoothstep(double edge0, double edge1, double x) {
    const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Value noise: random lattice values blended with a smoothstep weight.
class ValueNoise {
public:
    ValueNoise(DetRng& rng, int width, int height, int spacing)
        : spacing_(spacing), columns_(width / spacing + 2), rows_(height / spacing + 2),
          values_(size_t(columns_) * size_t(rows_)) {
        for (double& value : values_) value = rng.uniform() * 2.0 - 1.0;
    }

    double at(double x, double y) const {
        const double gx = x / spacing_, gy = y / spacing_;
        const int ix = int(std::floor(gx)), iy = int(std::floor(gy));
        const double sx = smoothstep(0.0, 1.0, gx - ix), sy = smoothstep(0.0, 1.0, gy - iy);
        auto value = [&](int cx, int cy) { return values_[size_t(cy) * size_t(columns_) + size_t(cx)]; };
        const double top = value(ix, iy) + (value(ix + 1, iy) - value(ix, iy)) * sx;
        const double bottom = value(ix, iy + 1) + (value(ix + 1, iy + 1) - value(ix, iy + 1)) * sx;
        return top + (bottom - top) * sy;
    }

private:
    int spacing_, columns_, rows_;
    std::vector<double> values_;
};

// Octaves halve both lattice spacing and amplitude. The sum is normalised to
// [-1, 1] so each scene can map it onto an explicit value range.
inline std::vector<double> fractalNoise(DetRng& rng, int width, int height, int firstSpacing, int octaves) {
    std::vector<double> field(size_t(width) * size_t(height), 0.0);
    double amplitude = 1.0;
    for (int octave = 0, spacing = firstSpacing; octave < octaves; ++octave, spacing /= 2, amplitude *= 0.5) {
        if (spacing < 1) throw std::runtime_error("noise lattice spacing below one pixel");
        const ValueNoise noise(rng, width, height, spacing);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                field[size_t(y) * size_t(width) + size_t(x)] += amplitude * noise.at(x + 0.5, y + 0.5);
    }
    const auto [low, high] = std::minmax_element(field.begin(), field.end());
    const double offset = *low, range = *high - *low;
    if (!(range > 0)) throw std::runtime_error("flat noise field");
    for (double& value : field) value = (value - offset) / range * 2.0 - 1.0;
    return field;
}

inline std::array<double, 3> hsv(double hue, double saturation, double value) {
    const double h = (hue - std::floor(hue)) * 6.0;
    const int sector = std::min(int(h), 5);
    const double f = h - sector;
    const double p = value * (1 - saturation), q = value * (1 - saturation * f),
                 t = value * (1 - saturation * (1 - f));
    switch (sector) {
        case 0: return {value, t, p};
        case 1: return {q, value, p};
        case 2: return {p, value, t};
        case 3: return {p, q, value};
        case 4: return {t, p, value};
        default: return {value, p, q};
    }
}

// Coverage of a pixel by a predicate, sampled on a 4x4 grid for anti-aliasing.
template <typename Inside>
double coverage(int x, int y, Inside inside) {
    int hits = 0;
    for (int sy = 0; sy < 4; ++sy)
        for (int sx = 0; sx < 4; ++sx) hits += inside(x + (sx + 0.5) / 4.0, y + (sy + 0.5) / 4.0) ? 1 : 0;
    return hits / 16.0;
}

struct NaturalFields {
    std::vector<double> luma, chromaR, chromaB;
};

// Photo-like statistics: luma detail down to a 4 px lattice, chroma only down
// to 16 px, because real colour varies far more slowly than brightness.
inline NaturalFields naturalFields(int width, int height) {
    DetRng rng(1201);
    NaturalFields fields;
    fields.luma = fractalNoise(rng, width, height, 64, 5);
    fields.chromaR = fractalNoise(rng, width, height, 64, 3);
    fields.chromaB = fractalNoise(rng, width, height, 64, 3);
    for (double& value : fields.luma) value = 0.05 + 0.55 * (value + 1.0) * 0.5;
    for (double& value : fields.chromaR) value *= 0.15;
    for (double& value : fields.chromaB) value *= 0.15;
    return fields;
}

// Raised-cosine taper of the zone-plate modulation: full inside r = 80, zero
// from r = 110. That keeps local frequency below about 0.43 cycles/px instead
// of 0.7 in the corners, where every demosaic aliases and the score turns to noise.
inline double zoneTaper(double radius) {
    if (radius <= 80.0) return 1.0;
    if (radius >= 110.0) return 0.0;
    return 0.5 + 0.5 * std::cos(kPi * (radius - 80.0) / 30.0);
}

// Cells of a test chart meet in a 12 px band (6 px each side of the border)
// that blends to mid-grey 0.2 through a raised cosine, so the only hard
// transitions are the anti-aliased edges and lines being measured.
inline constexpr double kCellGrey = 0.2;
inline constexpr double kCellBandHalfWidth = 6.0;

inline double cellBandWeight(double distanceToBorder) {
    if (distanceToBorder >= kCellBandHalfWidth) return 1.0;
    return 0.5 - 0.5 * std::cos(kPi * distanceToBorder / kCellBandHalfWidth);
}

inline Scene zonePlate() {
    Scene scene = blankScene("zone_plate");
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const double dx = x + 0.5 - scene.width / 2.0, dy = y + 0.5 - scene.height / 2.0;
            const double r2 = dx * dx + dy * dy;
            // Peak 0.65, not the 0.75 first planned: at 0.75 VNG overshoot near
            // the taper still crossed balanced white and was blended.
            const double v = 0.35 + 0.3 * zoneTaper(std::sqrt(r2)) * std::cos(kPi * r2 / 256.0);
            scene.balanced[size_t(y) * size_t(scene.width) + size_t(x)] = {v, v, v};
        }
    return scene;
}

inline Scene chromaZonePlate() {
    Scene scene = blankScene("chroma_zone_plate");
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const double dx = x + 0.5 - scene.width / 2.0, dy = y + 0.5 - scene.height / 2.0;
            const double r2 = dx * dx + dy * dy;
            const double m = 0.25 * zoneTaper(std::sqrt(r2)) * std::cos(kPi * r2 / 384.0);
            scene.balanced[size_t(y) * size_t(scene.width) + size_t(x)] = {0.35 + m, 0.35, 0.35 - m};
        }
    return scene;
}

inline Scene colorEdges() {
    using Color = std::array<double, 3>;
    // Quadrants in reading order; each splits two colours along an edge 5
    // degrees off vertical through the quadrant centre.
    const std::array<std::pair<Color, Color>, 4> pairs{{
        {{0.8, 0.1, 0.1}, {0.1, 0.7, 0.7}},
        {{0.1, 0.1, 0.8}, {0.75, 0.7, 0.1}},
        {{0.1, 0.75, 0.1}, {0.7, 0.1, 0.7}},
        {{0.03, 0.03, 0.03}, {0.85, 0.85, 0.85}},
    }};
    Scene scene = blankScene("color_edges");
    const int halfW = scene.width / 2, halfH = scene.height / 2;
    const double slope = std::tan(5.0 * kPi / 180.0);
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const int quadrant = (y >= halfH ? 2 : 0) + (x >= halfW ? 1 : 0);
            const double cx = (x >= halfW ? halfW : 0) + halfW / 2.0;
            const double cy = (y >= halfH ? halfH : 0) + halfH / 2.0;
            const double second = coverage(x, y, [&](double px, double py) { return px - cx > (py - cy) * slope; });
            const auto& [a, b] = pairs[size_t(quadrant)];
            const double band = cellBandWeight(std::min(std::abs(x + 0.5 - halfW), std::abs(y + 0.5 - halfH)));
            auto& pixel = scene.balanced[size_t(y) * size_t(scene.width) + size_t(x)];
            for (int c = 0; c < 3; ++c) pixel[c] = kCellGrey + (a[c] + (b[c] - a[c]) * second - kCellGrey) * band;
        }
    return scene;
}

inline Scene fineLines() {
    Scene scene = blankScene("fine_lines");
    // Eight cells (four angles x two widths), each 64 x 128 pixels and filled
    // with parallel lines, so every orientation and width carries real energy.
    const std::array<double, 4> angles{0.0, 30.0, 60.0, 90.0};
    const std::array<double, 2> widths{1.0, 2.0};
    const std::array<double, 2> periods{8.0, 10.0};
    const int cellW = scene.width / 4, cellH = scene.height / 2;
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const int column = x / cellW, row = y / cellH;
            const double theta = angles[size_t(column)] * kPi / 180.0;
            const double lineWidth = widths[size_t(row)], period = periods[size_t(row)];
            const double ox = column * cellW + 0.5, oy = row * cellH + 0.5;
            const double nx = -std::sin(theta), ny = std::cos(theta);
            const double cover = coverage(x, y, [&](double px, double py) {
                const double distance = (px - ox) * nx + (py - oy) * ny;
                const double phase = distance - period * std::floor(distance / period + 0.5);
                return std::abs(phase) < lineWidth / 2.0;
            });
            double border = std::abs(y + 0.5 - cellH);
            for (int edge = cellW; edge < scene.width; edge += cellW) border = std::min(border, std::abs(x + 0.5 - edge));
            const double v = kCellGrey + (0.15 + (0.8 - 0.15) * cover - kCellGrey) * cellBandWeight(border);
            scene.balanced[size_t(y) * size_t(scene.width) + size_t(x)] = {v, v, v};
        }
    return scene;
}

inline Scene naturalTexture() {
    Scene scene = blankScene("natural_texture");
    const auto fields = naturalFields(scene.width, scene.height);
    for (size_t i = 0; i < scene.balanced.size(); ++i) {
        // Chroma scales with luma, so G's fine detail follows Y rather than
        // running against R and B.
        const double luma = fields.luma[i];
        const double r = luma * (1.0 + fields.chromaR[i]), b = luma * (1.0 + fields.chromaB[i]);
        const double g = (luma - 0.2126 * r - 0.0722 * b) / 0.7152;
        scene.balanced[i] = {std::clamp(r, 0.01, 0.85), std::clamp(g, 0.01, 0.85), std::clamp(b, 0.01, 0.85)};
    }
    return scene;
}

inline Scene saturatedTexture() {
    Scene scene = blankScene("saturated_texture");
    const auto fields = naturalFields(scene.width, scene.height);
    DetRng rng(1202);
    const auto hueField = fractalNoise(rng, scene.width, scene.height, 64, 2);
    const double maxLuma = *std::max_element(fields.luma.begin(), fields.luma.end());
    for (size_t i = 0; i < scene.balanced.size(); ++i) {
        const auto tint = hsv((hueField[i] + 1.0) * 0.5, 0.85, 1.0);
        const double level = fields.luma[i] / maxLuma * kMaxSceneBalanced;
        for (int c = 0; c < 3; ++c) scene.balanced[i][c] = std::min(kMaxSceneBalanced, level * tint[c]);
    }
    return scene;
}

// Scales a scene so its brightest balanced value is exactly kMaxSceneBalanced.
inline void normaliseToMax(Scene& scene) {
    double maximum = 0;
    for (const auto& pixel : scene.balanced)
        for (double value : pixel) maximum = std::max(maximum, value);
    for (auto& pixel : scene.balanced)
        for (double& value : pixel) value = std::min(kMaxSceneBalanced, value * kMaxSceneBalanced / maximum);
}

inline Scene warmLamp() {
    Scene scene = blankScene("warm_lamp");
    DetRng rng(2101);
    const auto texture = fractalNoise(rng, scene.width, scene.height, 32, 4);
    const std::array<std::array<double, 4>, 3> blobs{{
        {90, 100, 38, 1.0}, {175, 150, 30, 0.8}, {120, 200, 25, 0.6},
    }};
    const std::array<double, 3> tint{1.0, 0.8, 0.55};
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const size_t i = size_t(y) * size_t(scene.width) + size_t(x);
            double intensity = 0.03;
            for (const auto& [bx, by, sigma, peak] : blobs) {
                const double dx = x + 0.5 - bx, dy = y + 0.5 - by;
                intensity += peak * std::exp(-(dx * dx + dy * dy) / (2 * sigma * sigma));
            }
            intensity *= 1.0 + 0.12 * texture[i];
            for (int c = 0; c < 3; ++c) scene.balanced[i][c] = intensity * tint[c];
        }
    normaliseToMax(scene);
    return scene;
}

inline Scene blueSky() {
    Scene scene = blankScene("blue_sky");
    DetRng rng(2201);
    const auto clouds = fractalNoise(rng, scene.width, scene.height, 64, 5);
    const std::array<double, 3> top{0.35, 0.55, 0.85}, bottom{0.6, 0.75, 0.85};
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const size_t i = size_t(y) * size_t(scene.width) + size_t(x);
            const double t = double(y) / (scene.height - 1);
            const double alpha = 0.9 * smoothstep(0.5, 0.9, (clouds[i] + 1.0) * 0.5);
            for (int c = 0; c < 3; ++c) {
                const double sky = top[c] + (bottom[c] - top[c]) * t;
                scene.balanced[i][c] = std::min(kMaxSceneBalanced, sky + (kMaxSceneBalanced - sky) * alpha);
            }
        }
    return scene;
}

inline Scene redHighlight() {
    Scene scene = blankScene("red_highlight");
    DetRng rng(2301);
    const auto texture = fractalNoise(rng, scene.width, scene.height, 32, 4);
    const std::array<double, 3> red{0.85, 0.25, 0.15};
    const double cx = 128, cy = 138, radius = 105;
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const size_t i = size_t(y) * size_t(scene.width) + size_t(x);
            const double dx = x + 0.5 - cx, dy = y + 0.5 - cy;
            const double dome = std::sqrt(std::max(0.0, 1.0 - (dx * dx + dy * dy) / (radius * radius)));
            const double grain = 1.0 + 0.1 * texture[i];
            for (int c = 0; c < 3; ++c) scene.balanced[i][c] = (0.04 + dome * red[c]) * grain;
        }
    normaliseToMax(scene);
    return scene;
}

inline Scene specularColor() {
    Scene scene = blankScene("specular_color");
    DetRng rng(2401);
    const auto texture = fractalNoise(rng, scene.width, scene.height, 32, 4);
    const std::array<double, 3> surface{0.15, 0.5, 0.12};
    const double lx = 140, ly = 110, sigma = 35;
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const size_t i = size_t(y) * size_t(scene.width) + size_t(x);
            const double shade = (0.6 + 0.4 * (1.0 - double(y) / (scene.height - 1))) * (1.0 + 0.12 * texture[i]);
            const double dx = x + 0.5 - lx, dy = y + 0.5 - ly;
            const double specular = 0.6 * std::exp(-(dx * dx + dy * dy) / (2 * sigma * sigma));
            for (int c = 0; c < 3; ++c) scene.balanced[i][c] = surface[c] * shade + specular;
        }
    normaliseToMax(scene);
    return scene;
}

inline std::vector<uint8_t>& put16(std::vector<uint8_t>& bytes, uint16_t value) {
    bytes.push_back(uint8_t(value & 0xffu));
    bytes.push_back(uint8_t(value >> 8));
    return bytes;
}

inline std::vector<uint8_t>& put32(std::vector<uint8_t>& bytes, uint32_t value) {
    put16(bytes, uint16_t(value & 0xffffu));
    return put16(bytes, uint16_t(value >> 16));
}

struct TiffTag {
    uint16_t id, type;
    uint32_t count;
    std::vector<uint8_t> data;
};

inline TiffTag shorts(uint16_t id, std::initializer_list<uint16_t> values) {
    TiffTag tag{id, 3, uint32_t(values.size()), {}};
    for (uint16_t value : values) put16(tag.data, value);
    return tag;
}

inline TiffTag longs(uint16_t id, std::initializer_list<uint32_t> values) {
    TiffTag tag{id, 4, uint32_t(values.size()), {}};
    for (uint32_t value : values) put32(tag.data, value);
    return tag;
}

inline TiffTag bytesTag(uint16_t id, std::initializer_list<uint8_t> values) {
    return {id, 1, uint32_t(values.size()), std::vector<uint8_t>(values)};
}

inline TiffTag ascii(uint16_t id, const std::string& text) {
    TiffTag tag{id, 2, uint32_t(text.size() + 1), std::vector<uint8_t>(text.begin(), text.end())};
    tag.data.push_back(0);
    return tag;
}

// Repeats a single-sample DNG tag value for every sample plane.
inline TiffTag perSample(uint16_t id, uint16_t value, int samplesPerPixel) {
    TiffTag tag{id, 3, uint32_t(samplesPerPixel), {}};
    for (int s = 0; s < samplesPerPixel; ++s) put16(tag.data, value);
    return tag;
}

// Little-endian TIFF, one IFD, one uncompressed strip; samples are interleaved.
// overrides replace the default tag with the same id or are added (for example ActiveArea or a black-level pattern).
inline void writeDng(const std::filesystem::path& path, int width, int height, int samplesPerPixel,
                     uint16_t photometric, const std::vector<uint16_t>& samples,
                     const std::vector<TiffTag>& overrides = {}) {
    if (width <= 0 || height <= 0 || samples.size() != size_t(width) * size_t(height) * size_t(samplesPerPixel))
        throw std::runtime_error("DNG sample count does not match its geometry: " + path.u8string());
    const std::string model = "RawLab synthetic quality";
    const uint32_t stripBytes = uint32_t(samples.size() * 2);
    std::vector<TiffTag> tags{
        longs(254, {0}),
        longs(256, {uint32_t(width)}),
        longs(257, {uint32_t(height)}),
        perSample(258, 16, samplesPerPixel),
        shorts(259, {1}),
        shorts(262, {photometric}),
        ascii(271, "RawLab"),
        ascii(272, model),
        longs(273, {0}),
        shorts(274, {1}),
        shorts(277, {uint16_t(samplesPerPixel)}),
        longs(278, {uint32_t(height)}),
        longs(279, {stripBytes}),
        shorts(284, {1}),
        bytesTag(50706, {1, 4, 0, 0}),
        bytesTag(50707, {1, 1, 0, 0}),
        ascii(50708, model),
        perSample(50714, 0, samplesPerPixel),
        perSample(50717, 65535, samplesPerPixel),
    };
    if (photometric == 32803) {
        tags.push_back(shorts(33421, {2, 2}));
        tags.push_back(bytesTag(33422, {0, 1, 1, 2}));  // RGGB
    }
    TiffTag matrix{50721, 10, 9, {}};
    for (int32_t value : kColorMatrix1) {
        put32(matrix.data, uint32_t(value));
        put32(matrix.data, 10000u);
    }
    tags.push_back(std::move(matrix));
    TiffTag neutral{50728, 5, 3, {}};
    for (double value : kAsShotNeutral) {
        put32(neutral.data, uint32_t(std::lround(value * 10000)));
        put32(neutral.data, 10000u);
    }
    tags.push_back(std::move(neutral));
    tags.push_back(shorts(50778, {21}));  // D65
    for (const auto& tag : overrides) {
        auto existing = std::find_if(tags.begin(), tags.end(), [&](const TiffTag& t) { return t.id == tag.id; });
        if (existing != tags.end()) *existing = tag;
        else tags.push_back(tag);
    }
    std::sort(tags.begin(), tags.end(), [](const TiffTag& a, const TiffTag& b) { return a.id < b.id; });

    uint32_t cursor = uint32_t(8 + 2 + 12 * tags.size() + 4);
    std::vector<uint32_t> offsets(tags.size(), 0);
    for (size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].data.size() <= 4) continue;
        offsets[i] = cursor;
        cursor += uint32_t(tags[i].data.size());
        cursor += cursor & 1u;
    }
    const uint32_t stripOffset = (cursor + 15u) & ~15u;
    for (auto& tag : tags)
        if (tag.id == 273) {
            tag.data.clear();
            put32(tag.data, stripOffset);
        }

    std::vector<uint8_t> bytes{'I', 'I'};
    put16(bytes, 42);
    put32(bytes, 8);
    put16(bytes, uint16_t(tags.size()));
    for (size_t i = 0; i < tags.size(); ++i) {
        put16(bytes, tags[i].id);
        put16(bytes, tags[i].type);
        put32(bytes, tags[i].count);
        if (tags[i].data.size() <= 4) {
            auto inline_value = tags[i].data;
            inline_value.resize(4, 0);
            bytes.insert(bytes.end(), inline_value.begin(), inline_value.end());
        } else {
            put32(bytes, offsets[i]);
        }
    }
    put32(bytes, 0);
    for (size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].data.size() <= 4) continue;
        bytes.resize(offsets[i], 0);
        bytes.insert(bytes.end(), tags[i].data.begin(), tags[i].data.end());
    }
    bytes.resize(stripOffset, 0);
    bytes.reserve(bytes.size() + stripBytes);
    for (uint16_t sample : samples) put16(bytes, sample);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    if (!out.good()) throw std::runtime_error("cannot write DNG: " + path.u8string());
}

inline uint16_t encodeSample(double raw) {
    return uint16_t(std::clamp<long>(std::lround(raw * 65535.0), 0L, 65535L));
}

inline int reflectIndex(int i, int n) {
    if (i < 0) return -i;
    if (i >= n) return 2 * (n - 1) - i;
    return i;
}

}  // namespace detail

// RGGB: R at (even row, even column), B at (odd, odd), G elsewhere.
inline int cfaChannel(int x, int y) {
    return (y & 1) == 0 ? ((x & 1) == 0 ? 0 : 1) : ((x & 1) == 0 ? 1 : 2);
}

inline std::vector<Scene> demosaicScenes() {
    std::vector<Scene> scenes{detail::zonePlate(), detail::chromaZonePlate(), detail::colorEdges(),
                              detail::fineLines(), detail::naturalTexture(), detail::saturatedTexture()};
    for (const auto& scene : scenes) detail::requireBelowBlend(scene);
    return scenes;
}

// pushEv is pinned per scene (not derived at run time) so the clipped set is
// identical on every platform; the self-check asserts the 15-30% window.
inline std::vector<HighlightScene> highlightScenes() {
    std::vector<HighlightScene> scenes{
        {detail::warmLamp(), 2.0},
        {detail::blueSky(), 0.5},
        {detail::redHighlight(), 2.2},
        {detail::specularColor(), 1.4},
    };
    for (const auto& scene : scenes) detail::requireBelowBlend(scene.ref);
    return scenes;
}

// Bright orange-red sky whose red channel exceeds balanced white while the raw
// data stays unclipped: correct front ends render it like the dim copy.
inline EttrPair ettrScene() {
    EttrPair pair{detail::blankScene("ettr_bright"), detail::blankScene("ettr_dim")};
    const int width = pair.bright.width, height = pair.bright.height;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const size_t i = size_t(y) * size_t(width) + size_t(x);
            const double t = double(y) / (height - 1);
            pair.bright.balanced[i] = {1.05 + 0.8 * t, 0.35 + 0.25 * t, 0.2 - 0.1 * t};
            for (int c = 0; c < 3; ++c) pair.dim.balanced[i][c] = pair.bright.balanced[i][c] / 4;
        }
    return pair;
}

// Capture-sharpening edge (WP2): a 5-degree slanted edge from balanced 0.05 to 0.5, blurred by a Gaussian
// optical PSF of std opticalSigma (pixels), 4x4 supersampled. The edge line passes through kEdgeCentre.
inline constexpr double kEdgeAngleDeg = 5.0;
inline constexpr std::array<double, 2> kEdgeCentre{192.3, 191.7};

inline Scene slantedEdgeScene(const std::string& id, double opticalSigma) {
    Scene scene = detail::blankScene(id, 384, 384);
    const double angle = kEdgeAngleDeg * kPi / 180, nx = std::cos(angle), ny = -std::sin(angle);
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            double v = 0;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx) {
                    const double d = (x + (sx + .5) / 4 - kEdgeCentre[0]) * nx + (y + (sy + .5) / 4 - kEdgeCentre[1]) * ny;
                    v += .5 * std::erfc(-d / (opticalSigma * std::sqrt(2.0)));
                }
            v = .05 + .45 * v / 16;
            scene.balanced[size_t(y) * size_t(scene.width) + size_t(x)] = {v, v, v};
        }
    detail::requireBelowBlend(scene);
    return scene;
}

// Three neutral bands (balanced 0.05 / 0.18 / 0.5), 128 px wide, for flat-area noise checks.
inline Scene flatBandsScene() {
    Scene scene = detail::blankScene("flat_bands", 384, 384);
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const double v = x < 128 ? .05 : x < 256 ? .18 : .5;
            scene.balanced[size_t(y) * size_t(scene.width) + size_t(x)] = {v, v, v};
        }
    return scene;
}

// Adds Poisson-Gaussian sensor noise (about 2% at raw 0.18, 0.4% read noise,
// roughly ISO 6400) to each pixel's CFA channel only; the other two channels
// keep the clean values and are never sampled by mosaicRggb().
inline Scene noisyCfaScene(const Scene& clean, uint64_t seed) {
    constexpr double a = (0.02 * 0.02 - 0.004 * 0.004) / 0.18, b = 0.004 * 0.004;
    DetRng rng(seed);
    Scene noisy = clean;
    noisy.id = clean.id + "_iso6400";
    for (int y = 0; y < clean.height; ++y)
        for (int x = 0; x < clean.width; ++x) {
            const size_t i = size_t(y) * size_t(clean.width) + size_t(x);
            const int c = cfaChannel(x, y);
            const double raw = clean.balanced[i][size_t(c)] * kAsShotNeutral[size_t(c)];
            const double sample = std::clamp(raw + std::sqrt(a * raw + b) * rng.normal(), 0.0, 1.0);
            noisy.balanced[i][size_t(c)] = sample / kAsShotNeutral[size_t(c)];
        }
    detail::requireBelowBlend(noisy);
    return noisy;
}

inline std::vector<uint16_t> mosaicRggb(const Scene& scene, const std::array<double, 3>& neutral) {
    std::vector<uint16_t> cfa(size_t(scene.width) * size_t(scene.height));
    for (int y = 0; y < scene.height; ++y)
        for (int x = 0; x < scene.width; ++x) {
            const size_t i = size_t(y) * size_t(scene.width) + size_t(x);
            const int c = cfaChannel(x, y);
            cfa[i] = detail::encodeSample(scene.balanced[i][size_t(c)] * neutral[size_t(c)]);
        }
    return cfa;
}

// Bilinear baseline (kernels as make_dng.py): masked planes convolved with
// [1 2 1; 2 4 2; 1 2 1]/4 for R/B and [0 1 0; 1 4 1; 0 1 0]/4 for G. Reflect
// borders keep the CFA phase, so each kernel still sums to one at the edges.
inline std::vector<std::array<double, 3>> bilinearDemosaic(const std::vector<uint16_t>& cfa, int w, int h) {
    // One-pixel reflection needs a neighbour on each axis.
    if (w < 2 || h < 2 || cfa.size() != size_t(w) * size_t(h))
        throw std::runtime_error("CFA must be at least 2x2 and match its geometry");
    static constexpr double kRb[3][3] = {{1, 2, 1}, {2, 4, 2}, {1, 2, 1}};
    static constexpr double kG[3][3] = {{0, 1, 0}, {1, 4, 1}, {0, 1, 0}};
    std::vector<std::array<double, 3>> rgb(cfa.size(), {0.0, 0.0, 0.0});
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            auto& out = rgb[size_t(y) * size_t(w) + size_t(x)];
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int sx = detail::reflectIndex(x + dx, w), sy = detail::reflectIndex(y + dy, h);
                    const int c = cfaChannel(sx, sy);
                    const double weight = (c == 1 ? kG : kRb)[dy + 1][dx + 1] / 4.0;
                    out[size_t(c)] += weight * cfa[size_t(sy) * size_t(w) + size_t(sx)] / 65535.0;
                }
        }
    return rgb;
}

inline void writeCfaDng(const std::filesystem::path& path, const std::vector<uint16_t>& cfa, int w, int h) {
    detail::writeDng(path, w, h, 1, 32803, cfa);
}

// rawRgb is raw camera RGB in 0..1 (balanced x neutral), photometric LinearRaw.
inline void writeLinearDng(const std::filesystem::path& path, const std::vector<std::array<double, 3>>& rawRgb,
                           int w, int h) {
    if (rawRgb.size() != size_t(w) * size_t(h)) throw std::runtime_error("LinearRaw size mismatch: " + path.u8string());
    std::vector<uint16_t> samples;
    samples.reserve(rawRgb.size() * 3);
    for (const auto& pixel : rawRgb)
        for (double value : pixel) samples.push_back(detail::encodeSample(value));
    detail::writeDng(path, w, h, 3, 34892, samples);
}

}  // namespace rawlab::quality

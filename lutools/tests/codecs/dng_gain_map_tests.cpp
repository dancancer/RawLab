#include "test_harness.h"
#include "dng_opcode_fixture.h"
#include "codecs/raw/dng_gain_map.h"
#include "sony2fuji/processing_version.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <string>

using namespace sony2fuji;
using namespace rawlab::test::dng;
using rawlab::test::requirePass;

namespace {

constexpr int kActiveWidth = 64, kActiveHeight = 48;

DngGainLayout layout() {
    DngGainLayout result;
    result.activeWidth = result.width = kActiveWidth;
    result.activeHeight = result.height = kActiveHeight;
    return result;
}

DngGainLayout mosaicLayout(std::array<int, 4> bayer = {0, 1, 1, 2}) {
    auto result = layout();
    result.mosaic = true;
    result.bayer = bayer;
    return result;
}

DngOpcodeBytes view(const Bytes& bytes) { return {bytes.data(), bytes.size()}; }

std::shared_ptr<const DngGainMap> parse2(const Bytes& list, const DngGainLayout& where) {
    return DngGainMap::parse(view(list), {}, where);
}

std::shared_ptr<const DngGainMap> parse3(const Bytes& list, const DngGainLayout& where = layout()) {
    return DngGainMap::parse({}, view(list), where);
}

GainMap colorMap() { return bowl(kActiveWidth, kActiveHeight, 3, {2.5, 1.5, 1.2}); }

using Reference = std::function<double(int channel, double row, double col)>;

double worstError(const DngGainMap& map, const DngGainLayout& where, const Reference& reference) {
    double worst = 0;
    for (int y = 0; y < where.height; ++y)
        for (int x = 0; x < where.width; ++x) {
            const auto gain = map.at(float(x), float(y));
            for (int c = 0; c < 3; ++c)
                worst = std::max(worst, std::abs(gain[size_t(c)] / reference(c, y + where.top, x + where.left) - 1));
        }
    return worst;
}

void valuesFollowTheSpecification() {
    const auto source = colorMap();
    const auto map = parse3(opcodeList({source}));
    const auto reference = [&](int c, double row, double col) {
        return referenceGain(source, c, row, col, kActiveWidth, kActiveHeight);
    };
    requirePass(map && worstError(*map, layout(), reference) < 1e-5,
                "a three-plane GainMap gives the specified gain for every pixel and channel");
    requirePass(map->maximum() >= map->at(0, 0)[0] && map->maximum() <= 3.5f + 1e-5f, "the maximum is the largest point");
    const auto corner = map->at(0, 0), outside = map->at(-100, -100);
    requirePass(outside[0] >= corner[0] && outside[0] <= 3.5f + 1e-5f && std::isfinite(map->at(1e9f, 1e9f)[2]),
                "positions outside the picture take the edge value");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    requirePass(std::isfinite(map->at(nan, nan)[0]), "an undefined position never reads outside the map");
    requirePass(!parse2({}, layout()) && !parse3(opcodeList({})), "no list and an empty list mean no correction");

    auto shifted = source;
    shifted.rowSpacing = .07; shifted.colSpacing = .05; shifted.rowOrigin = .2; shifted.colOrigin = .3;
    const auto partial = parse3(opcodeList({shifted}));
    requirePass(partial && worstError(*partial, layout(), [&](int c, double row, double col) {
        return referenceGain(shifted, c, row, col, kActiveWidth, kActiveHeight);
    }) < 1e-5, "a grid that starts inside the picture extends its edge points");

    auto single = source;
    single.rows = 1;
    single.gains.resize(size_t(single.cols) * 3);
    single.rowSpacing = 0; single.rowOrigin = 7;
    const auto line = parse3(opcodeList({single}));
    requirePass(line && line->at(5, 0) == line->at(5, 40) && line->at(0, 0) != line->at(32, 0),
                "a single row of points applies to the whole height whatever its spacing says");
}

void cropAndOffsets() {
    const auto source = colorMap();
    auto cropped = layout();
    cropped.left = 5; cropped.top = 3; cropped.width = 40; cropped.height = 30;
    const auto map = parse3(opcodeList({source}), cropped);
    requirePass(map && map->width() == 40 && map->height() == 30 &&
                    worstError(*map, cropped, [&](int c, double row, double col) {
                        return referenceGain(source, c, row, col, kActiveWidth, kActiveHeight);
                    }) < 1e-5,
                "a cropped picture reads the map at its place inside the active area");
    auto partial = source;
    partial.top = 3; partial.left = 5; partial.bottom = 33; partial.right = 45;
    requirePass(parse3(opcodeList({partial}), cropped) && !parse3(opcodeList({partial})),
                "an area that covers the crop is enough, one that leaves visible pixels out is refused");
    auto everything = source;
    everything.top = everything.left = everything.bottom = everything.right = 0;
    requirePass(parse3(opcodeList({everything})) != nullptr, "an empty area means the whole picture");
}

void bayerPositions() {
    const std::vector<double> strength{2.0, 1.0, 1.4, .6};
    const auto list = opcodeList(bayerBowls(kActiveWidth, kActiveHeight, strength));
    const std::array<std::array<int, 4>, 4> patterns{{{0, 1, 1, 2}, {1, 0, 2, 1}, {1, 2, 0, 1}, {2, 1, 1, 0}}};
    for (const auto& pattern : patterns) {
        const auto map = parse2(list, mosaicLayout(pattern));
        const auto reference = [&](int channel, double row, double col) {
            double sum = 0;
            int count = 0;
            for (size_t slot = 0; slot < 4; ++slot)
                if (pattern[slot] == channel) {
                    sum += referenceGain(bowl(kActiveWidth, kActiveHeight, 1, {strength[slot]}), 0, row, col,
                                         kActiveWidth, kActiveHeight);
                    ++count;
                }
            return sum / count;
        };
        requirePass(map && worstError(*map, mosaicLayout(pattern), reference) < 1e-5,
                    "list 2 gains reach the colour of their Bayer position, both greens averaged");
    }
    requirePass(!parse2(list, layout()) && !parse3(list, mosaicLayout()),
                "every-other-pixel maps are refused where the pixels carry all colours");

    const auto whole = bowl(kActiveWidth, kActiveHeight, 1, {1.5});
    const auto plain = parse2(opcodeList({whole}), mosaicLayout());
    requirePass(plain && plain->at(0, 0)[0] == plain->at(0, 0)[1] && plain->at(0, 0)[1] == plain->at(0, 0)[2],
                "one map for the whole mosaic treats all colours alike");

    const auto third = colorMap();
    const auto both = DngGainMap::parse(view(list), view(opcodeList({third})), mosaicLayout());
    requirePass(both && worstError(*both, mosaicLayout(), [&](int c, double row, double col) {
        const auto two = parse2(list, mosaicLayout())->at(float(col), float(row));
        return two[size_t(c)] * referenceGain(third, c, row, col, kActiveWidth, kActiveHeight);
    }) < 1e-5, "maps from list 2 and list 3 multiply");
}

void planesAndForeignOpcodes() {
    auto shared = bowl(kActiveWidth, kActiveHeight, 1, {1.5});
    shared.planes = 3;
    const auto common = parse3(opcodeList({shared}));
    requirePass(common && common->at(0, 0)[0] == common->at(0, 0)[2], "one map plane serves all covered channels");
    shared.plane = 1; shared.planes = 1;
    const auto green = parse3(opcodeList({shared}));
    requirePass(green && green->at(0, 0)[0] == 1 && green->at(0, 0)[1] > 2 && green->at(0, 0)[2] == 1,
                "a map for one channel leaves the others alone");
    auto mono = layout();
    mono.colors = 1;
    const auto gray = parse3(opcodeList({bowl(kActiveWidth, kActiveHeight, 1, {1.5})}), mono);
    requirePass(gray && gray->at(0, 0)[0] > 2, "a monochrome picture has one channel");

    const auto source = colorMap();
    const auto expected = parse3(opcodeList({source}));
    const auto mixed = parse3(opcodeList({Opcode(3, Bytes(56, 0xff)), source, Opcode(1, Bytes(7, 1)), Opcode(200, {})}));
    requirePass(mixed && mixed->at(3, 4) == expected->at(3, 4) && mixed->maximum() == expected->maximum(),
                "other opcodes are skipped by their length");
}

template <typename Change>
bool refused(Change change) {
    auto map = colorMap();
    change(map);
    return !parse3(opcodeList({map}));
}

void hostileLists() {
    const auto good = opcodeList({colorMap()});
    size_t accepted = 0;
    for (size_t length = 1; length < good.size(); ++length) {
        // 单独分配，越界读取在内存检查工具下能被发现。
        const Bytes prefix(good.begin(), good.begin() + std::ptrdiff_t(length));
        accepted += parse3(prefix) != nullptr;
    }
    requirePass(accepted == 0, "every truncated list is refused as a whole");
    auto trailing = good;
    trailing.push_back(0);
    requirePass(!parse3(trailing), "bytes after the last opcode are refused");

    const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
    bool all = true;
    for (float bad : {nan, inf, -inf, 0.f, -1.f, 65.f, 1e30f})
        all = all && refused([&](GainMap& m) { m.gains[7] = bad; });
    requirePass(all, "undefined, zero, negative and absurd gains are refused");
    const uint32_t huge = std::numeric_limits<uint32_t>::max();
    requirePass(refused([](GainMap& m) { m.rows = 0; }) && refused([](GainMap& m) { m.cols = 0; }) &&
                    refused([](GainMap& m) { m.mapPlanes = 0; }) && refused([](GainMap& m) { m.planes = 0; }) &&
                    refused([&](GainMap& m) { m.rows = m.cols = huge; }) &&
                    refused([&](GainMap& m) { m.rows = m.cols = 0x80000000u; m.mapPlanes = 4; }) &&
                    refused([&](GainMap& m) { m.mapPlanes = huge; }) && refused([](GainMap& m) { ++m.rows; }),
                "point and plane counts that do not match the data are refused without allocating them");
    const double infinite = std::numeric_limits<double>::infinity(), undefined = std::numeric_limits<double>::quiet_NaN();
    all = true;
    for (double bad : {undefined, infinite, 0.0, -.1, 1e-300, 1e300})
        all = all && refused([&](GainMap& m) { m.rowSpacing = bad; }) && refused([&](GainMap& m) { m.colSpacing = bad; });
    for (double bad : {undefined, infinite, 1e300}) all = all && refused([&](GainMap& m) { m.colOrigin = bad; });
    requirePass(all, "undefined, zero, negative and overflowing grid geometry is refused");
    requirePass(refused([](GainMap& m) { m.rowPitch = 0; }) && refused([](GainMap& m) { m.colPitch = 3; }) &&
                    refused([](GainMap& m) { m.bottom = 20; }) &&
                    refused([](GainMap& m) { m.top = std::numeric_limits<int32_t>::max(); m.bottom = std::numeric_limits<int32_t>::min(); m.rowPitch = 2; }),
                "unsupported pitches and areas are refused");

    std::vector<Opcode> many;
    for (uint32_t i = 0; i < 9; ++i) many.emplace_back(bowl(kActiveWidth, kActiveHeight, 1, {.1}, 3 + i, 3));
    requirePass(!parse3(opcodeList(many)), "more grids than a photo can need are refused");
    many.clear();
    for (int i = 0; i < 5; ++i) many.emplace_back(bowl(kActiveWidth, kActiveHeight, 1, {3}));
    requirePass(!parse3(opcodeList(many)), "maps that multiply to an absurd gain are refused");

    const auto two = opcodeList(bayerBowls(kActiveWidth, kActiveHeight, {1, 1, 1, 1}));
    const Bytes broken(good.begin(), good.end() - 1);
    requirePass(DngGainMap::parse(view(two), view(good), mosaicLayout()) &&
                    !DngGainMap::parse(view(two), view(broken), mosaicLayout()) &&
                    !DngGainMap::parse(view(broken), view(good), mosaicLayout()),
                "one broken list switches the whole correction off, never half of it");

    auto flat = colorMap();
    std::fill(flat.gains.begin(), flat.gains.end(), 1.f);
    requirePass(!parse3(opcodeList({flat})), "a map of ones is no correction");
    auto outside = layout();
    outside.left = 1;
    requirePass(!parse3(good, outside) && !parse3(good, DngGainLayout{}), "a picture outside the active area is refused");
}

CameraCorrection correction(const std::shared_ptr<const DngGainMap>& map, std::array<float, 3> wb,
                            int width = kActiveWidth, int height = kActiveHeight) {
    return CameraCorrection(nullptr, {}, {}, width, height, 3, map, wb);
}

void brightCorners() {
    const auto map = parse3(opcodeList({colorMap()}));
    const std::array<float, 3> wb{2.f, 1.f, 1.6f};
    const auto correct = correction(map, wb);
    const auto plain = map->at(0, 0);
    const auto dark = correct.gains(0, 0, nullptr, {.1f, .1f, .1f}, 1);
    requirePass(dark == plain, "below the clipping range every channel keeps its own gain");
    const auto clipped = correct.gains(0, 0, nullptr, {1.f, 1.f, 1.f}, 1);
    requirePass(clipped[0] == clipped[1] && clipped[1] == clipped[2] && clipped[0] == *std::max_element(plain.begin(), plain.end()),
                "a clipped neutral corner stays neutral and is brightened, not cut off");
    // 有一个通道仍低：这是彩色亮部，不是过曝的白，颜色要保留。
    const auto colored = correct.gains(0, 0, nullptr, {2.f, 1.f, .2f}, 1);
    requirePass(colored == plain, "a bright coloured pixel keeps the colour correction");
    bool monotonic = true;
    std::array<float, 3> previous{};
    for (int step = 0; step <= 400; ++step) {
        const float level = float(step) / 200;
        const auto gain = correct.gains(0, 0, nullptr, {level, level, level}, 1);
        for (size_t c = 0; c < 3; ++c) {
            monotonic = monotonic && gain[c] * level >= previous[c] && gain[c] >= plain[c];
            previous[c] = gain[c] * level;
        }
    }
    requirePass(monotonic, "a brighter scene never turns darker on the way into clipping");

    const auto half = correction(map, wb, kActiveWidth / 2, kActiveHeight / 2);
    const auto halfGain = half.gains(3, 5, nullptr, {.1f, .1f, .1f}, 1);
    requirePass(halfGain == map->at(6.5f, 10.5f), "a half-size pixel reads the centre of its 2x2 block");
    const auto none = correction(nullptr, wb).gains(0, 0, nullptr, {1, 1, 1}, 1);
    requirePass(none[0] == 1 && none[1] == 1 && none[2] == 1, "without a map nothing changes");
}

void processingVersions() {
    bool earlier = false;
    for (int64_t version = -1; version <= 4; ++version) earlier = earlier || usesDngGainMap(version);
    requirePass(!earlier && usesDngGainMap(int64_t(5)) && usesDngGainMap(ProcessingVersion::BasicV5) &&
                    !usesDngGainMap(int64_t(6)) && !usesDngGainMap(int64_t{4294967301LL}) && !usesDngGainMap(ProcessingVersion::FrontEndV4),
                "only processing version 5 uses the correction from the file");
}

}

int main() {
    try {
        valuesFollowTheSpecification();
        cropAndOffsets();
        bayerPositions();
        planesAndForeignOpcodes();
        hostileLists();
        brightCorners();
        processingVersions();
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
    return rawlab::test::exitCode();
}

#include "tests/test_harness.h"

#include "domain/effects/object/object_edges.h"
#include "domain/effects/raster_mask.h"
#include "domain/effects/raster_mask_codec.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#define CHECK(condition, message) rawlab::test::check((condition), (message), __FILE__, __LINE__)
#define REQUIRE(condition, message) rawlab::test::require((condition), (message), __FILE__, __LINE__)

namespace {

using namespace sony2fuji;
using namespace sony2fuji::object;
using subject::Box;
using subject::Crop;
using subject::MaskPixels;

// 宽高不等，坐标弄反就会露馅。一格是 4×3 个像素。
constexpr uint32_t kWidth = 1024, kHeight = 768;

bool close(double a, double b, double tolerance = 1e-3) { return std::abs(a - b) <= tolerance; }

// 模型的一张输出：格子坐标里的方块，里面 inside，外面 -10。
struct Logits {
    std::vector<float> values = std::vector<float>(size_t(kLogitSize) * kLogitSize, -10.0f);
    Logits& fill(int x0, int y0, int x1, int y1, float value = 10.0f) {
        for (int y = y0; y < y1; ++y) std::fill_n(values.begin() + y * kLogitSize + x0, x1 - x0, value);
        return *this;
    }
    const float* data() const { return values.data(); }
};

// 照片大小的细蒙版，画好以后按裁切切下来。
struct Drawing {
    std::vector<float> values = std::vector<float>(size_t(kWidth) * kHeight, 0.0f);
    Drawing& fill(int x0, int y0, int x1, int y1, float value = 1.0f) {
        for (int y = y0; y < y1; ++y) std::fill_n(values.begin() + y * int(kWidth) + x0, x1 - x0, value);
        return *this;
    }
    std::vector<float> cut(const Crop& crop) const {
        std::vector<float> out;
        for (uint32_t y = 0; y < crop.height; ++y) {
            const auto row = values.begin() + (size_t(crop.y) + y) * kWidth + crop.x;
            out.insert(out.end(), row, row + crop.width);
        }
        return out;
    }
};

Point at(int x, int y, bool add) { return {(x + 0.5f) / kWidth, (y + 0.5f) / kHeight, add}; }
uint8_t value(const MaskPixels& mask, int x, int y) { return mask.values[size_t(y) * mask.width + x]; }

void testPromptChecks() {
    const float nan = std::numeric_limits<float>::quiet_NaN(), infinite = std::numeric_limits<float>::infinity();
    const Box box{0.2f, 0.2f, 0.6f, 0.6f};
    CHECK(valid({box, {}}) && valid({std::nullopt, {{0.5f, 0.5f, true}}}), "a box alone or one added point is enough");
    CHECK(valid({Box{0.0f, 0.0f, 1.0f, 1.0f}, {{0.0f, 1.0f, false}}}), "the edges of the picture count as inside");
    CHECK(!valid({}), "an empty prompt is refused");
    CHECK(!valid({std::nullopt, {{0.5f, 0.5f, false}, {0.6f, 0.5f, false}}}), "removed points alone select something unrelated");
    CHECK(!valid({Box{0.6f, 0.2f, 0.2f, 0.6f}, {}}) && !valid({Box{0.2f, 0.2f, 0.6f, 1.1f}, {}}), "the box must be ordered and inside");
    CHECK(!valid({Box{nan, 0.2f, 0.6f, 0.6f}, {}}), "the box must be finite");
    for (const float bad : {-0.01f, 1.01f, nan, infinite}) {
        CHECK(!valid({box, {{bad, 0.5f, true}}}) && !valid({box, {{0.5f, bad, false}}}), "points must be finite and inside");
    }
    Prompt full{box, std::vector<Point>(kMaxPoints, Point{0.5f, 0.5f, true})};
    CHECK(valid(full), "30 points are allowed");
    full.points.push_back({0.5f, 0.5f, true});
    CHECK(!valid(full), "31 points do not fit the model");
}

void testAskingOrder() {
    const std::vector<Point> points{{0.1f, 0.1f, false}, {0.2f, 0.2f, false}, {0.3f, 0.3f, true}, {0.4f, 0.4f, true}};
    const Prompt clicks = askingOrder({std::nullopt, points});
    CHECK(clicks.points[0].x == 0.3f && clicks.points[1].x == 0.1f && clicks.points[2].x == 0.2f && clicks.points[3].x == 0.4f,
          "without a box the first question needs an added point; the others keep their order");
    const Prompt boxed = askingOrder({Box{0.0f, 0.0f, 0.5f, 0.5f}, points});
    CHECK(boxed.points[0].x == 0.1f && boxed.points[2].x == 0.3f, "with a box the order stays");
}

bool hasPoint(const Question& question, size_t slot, double x, double y, float label) {
    return close(question.points[slot * 2], x * kNetworkSize, 0.01) && close(question.points[slot * 2 + 1], y * kNetworkSize, 0.01) &&
           question.labels[slot] == label;
}

void testBoxQuestion() {
    const Question question = ask({Box{0.25f, 0.5f, 0.75f, 0.99f}, {}}, 0, nullptr, kWidth, kHeight);
    CHECK(hasPoint(question, 0, 0.235, 0.4853, 2.0f) && hasPoint(question, 1, 0.765, 1.0, 3.0f), "grows by 3 percent and stops at the picture");
    CHECK(std::all_of(question.labels.begin() + 2, question.labels.end(), [](float label) { return label == -1.0f; }), "the other slots are empty");
    CHECK(question.mask.empty() && !question.firstClick, "nothing to carry over yet");
}

void testClickQuestions() {
    const Prompt prompt{std::nullopt, {{0.5f, 0.25f, true}, {0.9f, 0.5f, true}, {0.1f, 0.9f, false}}};
    const Question first = ask(prompt, 1, nullptr, kWidth, kHeight);
    CHECK(hasPoint(first, 0, 0.5, 0.25, 1.0f) && first.labels[1] == -1.0f && first.firstClick, "the first click has no box");

    // 选中了格子 [64,128)×[32,96)；喂回去的值夹在训练时的范围里。
    Logits previous;
    previous.fill(64, 32, 128, 96, 87.0f).fill(200, 200, 201, 201, -60.0f);
    const Question second = ask(prompt, 2, previous.data(), kWidth, kHeight);
    // 双线性放大以后，边在 87 和 -10 之间的零点上；右边和下边被新的点撑开，连同它所在的像素。
    const double left = (std::ceil((64.5 - 87.0 / 97.0) * 4 - 0.5)) / kWidth, right = 0.9 + 1.0 / kWidth;
    const double top = (std::ceil((32.5 - 87.0 / 97.0) * 3 - 0.5)) / kHeight, bottom = 0.5 + 1.0 / kHeight;
    const double dx = 0.03 * (right - left), dy = 0.03 * (bottom - top);
    CHECK(hasPoint(second, 0, left - dx, top - dy, 2.0f) && hasPoint(second, 1, right + dx, bottom + dy, 3.0f),
          "later questions use the box around the last selection and the added points");
    CHECK(hasPoint(second, 2, 0.5, 0.25, 1.0f) && hasPoint(second, 3, 0.9, 0.5, 1.0f) && second.labels[4] == -1.0f && !second.firstClick,
          "only the first two points are asked");
    REQUIRE(second.mask.size() == size_t(kLogitSize) * kLogitSize, "the last result is fed back");
    CHECK(second.mask[50 * kLogitSize + 100] == 32.0f && second.mask[200 * kLogitSize + 200] == -32.0f && second.mask[0] == -10.0f,
          "limited to the range used in training");
    const Question third = ask(prompt, 3, previous.data(), kWidth, kHeight);
    CHECK(third.points[0] == second.points[0] && third.points[3] == second.points[3] && hasPoint(third, 4, 0.1, 0.9, 0.0f),
          "a removed point does not widen the box");
    const Question nothing = ask(prompt, 2, Logits().data(), kWidth, kHeight);
    CHECK(close(nothing.points[0], (0.5 - 0.03 * (0.4 + 1.0 / kWidth)) * kNetworkSize, 0.01), "an empty last selection leaves only the points");
}

void testPointOutsideTheBox() {
    const Prompt prompt{Box{0.4f, 0.4f, 0.6f, 0.6f}, {{0.2f, 0.5f, true}, {0.9f, 0.9f, false}}};
    const Question question = ask(prompt, 2, Logits().data(), kWidth, kHeight);
    CHECK(hasPoint(question, 0, 0.2 - 0.03 * 0.4, 0.4 - 0.03 * 0.2, 2.0f) && hasPoint(question, 1, 0.6 + 0.03 * 0.4, 0.6 + 0.03 * 0.2, 3.0f),
          "the box reaches the added point only");
    CHECK(hasPoint(question, 2, 0.2, 0.5, 1.0f) && hasPoint(question, 3, 0.9, 0.9, 0.0f), "points follow the box");
}

void testCandidateChoice() {
    const auto stack = [](const std::vector<Logits>& candidates) {
        std::vector<float> masks;
        for (const Logits& candidate : candidates) masks.insert(masks.end(), candidate.values.begin(), candidate.values.end());
        return masks;
    };
    const float quality[] = {0.99f, 0.9f, 0.5f, 0.6f};
    Logits small, medium, blurred, wavering, empty;
    small.fill(10, 10, 20, 20);
    medium.fill(10, 10, 60, 60);
    blurred.fill(0, 0, 200, 200, 0.5f).fill(0, 0, 50, 50);  // 最大，但边界不清楚
    wavering.fill(10, 10, 60, 60).fill(100, 100, 108, 108, 0.01f);  // 64 格拿不准，超过 2%
    const auto sharp = stack({medium, small, medium, blurred});
    CHECK(pickCandidate(sharp.data(), quality, true) == 2, "one click takes the largest candidate with a firm edge");
    CHECK(pickCandidate(sharp.data(), quality, false) == 0, "a clear prompt takes the combined answer");
    const auto unsure = stack({wavering, small, medium, blurred});
    CHECK(pickCandidate(unsure.data(), quality, false) == 1, "unless it wavers; then the best rated of the others, never number 0");
    const auto vague = stack({blurred, blurred, blurred, blurred});
    CHECK(pickCandidate(vague.data(), quality, true) == 1, "without a firm candidate the rating decides");
    CHECK(pickCandidate(stack({empty, empty, empty, empty}).data(), quality, false) == 0, "an empty answer stays empty");
}

void testCrop() {
    // 格子 [100,140)×[105,115)：在 1024×768 上是 [400,560)×[315,345)。
    const auto crop = cropAround(Logits().fill(100, 105, 140, 115).data(), kWidth, kHeight);
    REQUIRE(crop.has_value(), "there is something to crop");
    const double margin = 0.12 * 160;
    CHECK(close(crop->x, 400 - margin, 1.5) && close(crop->x + crop->width, 560 + margin, 1.5), "12 percent of the long side on each side");
    CHECK(close(crop->height, (160 + 2 * margin) / 2, 2.0) && close(crop->y + crop->height / 2.0, 330, 1.5), "the short side is at least half of the long one");
    const auto corner = cropAround(Logits().fill(0, 200, 60, 256).data(), kWidth, kHeight);
    CHECK(corner && corner->x == 0 && corner->y + corner->height == kHeight, "stops at the picture");
    // 远处一个 2 格的碎点不到千分之二，不撑大裁切。
    const auto speck = cropAround(Logits().fill(50, 50, 150, 150).fill(240, 100, 241, 102).data(), kWidth, kHeight);
    CHECK(speck && speck->x + speck->width < 700, "a stray speck does not widen the crop");
    CHECK(!cropAround(Logits().fill(100, 100, 101, 103).data(), kWidth, kHeight), "too few pixels to refine");
}

void testQuestionInCrop() {
    Logits logits;
    logits.fill(100, 100, 140, 120, 50.0f);
    const Crop crop{300, 270, 400, 120};
    const Question question = askInCrop(logits.data(), crop, kWidth, kHeight);
    // 50 和 -10 之间的零点离格子中心六分之五格。
    const double x0 = (100.5 - 5.0 / 6) * 4, x1 = (139.5 + 5.0 / 6) * 4, y0 = (100.5 - 5.0 / 6) * 3, y1 = (119.5 + 5.0 / 6) * 3;
    CHECK(close(question.points[0], (x0 - 300) / 400 * 1024, 2.6) && close(question.points[2], (x1 - 300) / 400 * 1024, 2.6), "columns follow the crop");
    CHECK(close(question.points[1], (y0 - 270) / 120 * 1024, 8.6) && close(question.points[3], (y1 - 270) / 120 * 1024, 8.6), "rows follow the crop");
    CHECK(question.labels[0] == 2.0f && question.labels[1] == 3.0f && question.labels[2] == -1.0f && !question.firstClick, "asks with a box");
    const auto prior = [&question](double x, double y) {
        return question.mask[size_t((y - 270) / 120 * kLogitSize) * kLogitSize + size_t((x - 300) / 400 * kLogitSize)];
    };
    CHECK(prior(480, 330) == 32.0f && prior(380, 330) == -10.0f && prior(580, 330) == -10.0f && prior(480, 290) == -10.0f && prior(480, 375) == -10.0f,
          "carries the same place of the coarse result");
    const Question cut = askInCrop(logits.data(), {420, 270, 280, 120}, kWidth, kHeight);
    CHECK(cut.points[0] == 0.0f, "the box ends at the crop");
}

void testTidy() {
    // 一格 12 个像素；6 格以下是噪声。
    Logits logits;
    logits.fill(50, 50, 100, 100).fill(60, 60, 62, 62, -10.0f).fill(80, 80, 84, 84, -10.0f).fill(150, 50, 152, 52).fill(150, 150, 154, 154);
    const Selection plain = tidy(logits.data(), kWidth, kHeight, {});
    const auto inside = [](const Selection& selection, int cellX, int cellY) { return selection.inside[size_t(cellY * 3) * kWidth + cellX * 4] == 1; };
    CHECK(plain.width == kWidth && inside(plain, 70, 70) && !inside(plain, 110, 70) && !inside(plain, 70, 110), "keeps the object where it is");
    CHECK(!inside(plain, 151, 51) && inside(plain, 152, 152), "drops specks below six cells and keeps larger pieces");
    CHECK(inside(plain, 61, 61) && !inside(plain, 82, 82), "fills holes below six cells and keeps larger ones");
    const Selection pointed = tidy(logits.data(), kWidth, kHeight, {at(604, 153, true), at(244, 183, false)});
    CHECK(inside(pointed, 151, 51) && !inside(pointed, 61, 61), "a speck with an added point and a hole with a removed point stay");
    const Selection opposite = tidy(logits.data(), kWidth, kHeight, {at(604, 153, false), at(244, 183, true)});
    CHECK(!inside(opposite, 151, 51) && inside(opposite, 61, 61), "the opposite points do not keep them");

    const MaskPixels soft = plain.pixels();
    int partial = 0;
    for (int x = 190; x < 210; ++x) partial += value(soft, x, 200) > 12 && value(soft, x, 200) < 243;
    CHECK(partial >= 2 && partial <= 5 && value(soft, 190, 200) == 0 && value(soft, 210, 200) == 255, "the edge is soft within one cell");

    Logits haze;
    haze.fill(0, 0, 256, 256, -0.2f).fill(50, 50, 100, 100, 0.3f);
    const MaskPixels firm = tidy(haze.data(), kWidth, kHeight, {}).pixels();
    CHECK(value(firm, 300, 200) == 255 && value(firm, 800, 600) == 0, "unsure values are decided, not left half transparent");
    CHECK(tidy(Logits().data(), kWidth, kHeight, {}).empty() && !plain.empty(), "reports an empty selection");
    CHECK(tidy(Logits().fill(10, 10, 12, 12).data(), kWidth, kHeight, {}).empty(), "a speck alone is an empty selection");
    const Selection preview = tidy(logits.data(), 512, 384, {});
    CHECK(preview.inside[size_t(152 * 1.5) * 512 + 304] == 1 && preview.inside[size_t(51 * 1.5) * 512 + 302] == 0, "the limits follow the output size");
}

// 圆点，圆心和半径都按格算，不必落在格子上；像真模型那样，越靠边数越小。
Logits dot(double x, double y, double radius, double steep, float sign = 1.0f) {
    Logits logits;
    for (int row = 0; row < kLogitSize; ++row)
        for (int column = 0; column < kLogitSize; ++column)
            logits.values[size_t(row) * kLogitSize + column] = sign * float(std::clamp(steep * (radius - std::hypot(column + 0.5 - x, row + 0.5 - y)), -10.0, 10.0));
    return logits;
}

// 预览和修边缘用的大小不同，对同一条提示的说法必须一样：选中了什么，或者没有物体。
void testSmallObjectsAtEverySize() {
    const Box box{96.0f / kLogitSize, 116.0f / kLogitSize, 106.0f / kLogitSize, 126.0f / kLogitSize};
    int kept = 0, dropped = 0, split = 0, hidden = 0, lost = 0, holes = 0, splitHoles = 0;
    const auto shows = [](const Selection& selection) {
        const MaskPixels pixels = selection.pixels();
        return std::any_of(pixels.values.begin(), pixels.values.end(), [](uint8_t value) { return value >= 128; });
    };
    // 六格大的圆，半径是 1.38 格。
    for (const double radius : {0.3, 0.8, 1.2, 1.38, 1.5, 1.8}) {
        for (int step = 0; step < 64; ++step) {
            const double x = 100 + step % 8 / 8.0, y = 120 + step / 8 / 8.0;
            const std::vector<Point> click{{float(x / kLogitSize), float(y / kLogitSize), true}};
            for (const double steep : {0.5, 8.0}) {
                const Logits logits = dot(x, y, radius, steep);
                const bool selected = *std::max_element(logits.values.begin(), logits.values.end()) > 0.0f;
                const Selection small = tidy(logits.data(), 512, 384, {}, box), large = tidy(logits.data(), kWidth, kHeight, {}, box);
                lost += selected && (small.empty() || large.empty());
                hidden += selected && !(shows(small) && shows(large));
                const Selection clicked[]{tidy(logits.data(), 512, 384, click), tidy(logits.data(), kWidth, kHeight, click)};
                split += clicked[0].empty() != clicked[1].empty();
                hidden += !clicked[0].empty() && !(shows(clicked[0]) && shows(clicked[1]));
                const bool alone[]{tidy(logits.data(), 512, 384, {}).empty(), tidy(logits.data(), kWidth, kHeight, {}).empty()};
                split += alone[0] != alone[1];
                (alone[0] ? dropped : kept) += selected;
                const Logits hole = dot(x, y, radius, steep, -1.0f);
                const auto filled = [&](uint32_t width, uint32_t height) {
                    const Selection selection = tidy(hole.data(), width, height, {});
                    return std::find(selection.inside.begin(), selection.inside.end(), 0) == selection.inside.end();
                };
                const bool closed = filled(kWidth, kHeight);
                splitHoles += closed != filled(512, 384);
                holes += closed;
            }
        }
    }
    CHECK(lost == 0, "whatever the model selects in the box of the user is an object, however small");
    CHECK(hidden == 0, "and it can be seen at both sizes, also under a click");
    REQUIRE(kept > 50 && dropped > 50 && holes > 50 && holes < 700, "the positions lie on both sides of the limit");
    CHECK(split == 0, "without a box, clicked or not, a dot is noise at both sizes or at none");
    CHECK(splitHoles == 0, "a hole is closed at both sizes or at none");

    // 没有框也没有点的地方，一条比照片像素粗不了多少的细线。
    const Logits line = Logits().fill(60, 120, 90, 121, 2.3f);
    CHECK(shows(tidy(line.data(), 512, 384, {})) && shows(tidy(line.data(), 2048, 1536, {})), "a thin line can be seen at both sizes");
}

void testLonePieceInTheBox() {
    const Box box{90.0f / kLogitSize, 90.0f / kLogitSize, 120.0f / kLogitSize, 120.0f / kLogitSize};
    const auto selected = [](const Selection& selection, int cellX, int cellY) { return selection.inside[size_t(cellY * 3 + 1) * kWidth + cellX * 4 + 2] == 1; };
    Logits crumbs;
    crumbs.fill(100, 100, 101, 102).fill(110, 110, 112, 111).fill(110, 111, 111, 112).fill(200, 200, 202, 202);
    const Selection largest = tidy(crumbs.data(), kWidth, kHeight, {}, box);
    CHECK(selected(largest, 110, 110) && !selected(largest, 100, 100) && !selected(largest, 201, 201), "only the largest crumb in the box stays");
    CHECK(tidy(Logits().fill(200, 200, 202, 202).data(), kWidth, kHeight, {}, box).empty(), "a crumb outside the box is still noise");
    CHECK(tidy(Logits().fill(100, 100, 101, 101).data(), kWidth, kHeight, {{100.5f / kLogitSize, 100.5f / kLogitSize, false}}, box).empty(),
          "so is one the user removes");
    crumbs.fill(94, 94, 97, 97);
    const auto cell = [](int x, int y, bool add) { return Point{(x + 0.5f) / kLogitSize, (y + 0.5f) / kLogitSize, add}; };
    // 模型没听“去”点时，被点的大块还在，也还是框里最大的。
    for (const std::vector<Point>& points : {std::vector<Point>{}, {cell(200, 200, true)}, {cell(95, 95, false)}}) {
        const Selection larger = tidy(crumbs.data(), kWidth, kHeight, points, box);
        CHECK(selected(larger, 95, 95) && !selected(larger, 110, 110) && !selected(larger, 100, 100), "crumbs beside a larger piece go away");
    }
}

// 先框一个很小的东西，再点第二处：不管第二处多大、离得多近，先框的那个都不能消失，修边缘时也一样。
void testBoxedPieceStaysWhenMoreIsAdded() {
    const Box box{96.0f / kLogitSize, 96.0f / kLogitSize, 106.0f / kLogitSize, 106.0f / kLogitSize};
    const Point away{100.5f / kLogitSize, 100.5f / kLogitSize, false};
    struct First {
        int cells;
        float strength, besides;  // 后一个是第二处的
    };
    struct Second {
        int x0, y0, x1, y1;
    };
    // 第二处：同样小的、大的、伸进框里的面积比框住的东西还大的。
    for (const Second& second : {Second{150, 100, 152, 102}, Second{150, 90, 190, 120}, Second{105, 90, 145, 120}}) {
        const Point more{(second.x1 - 1.0f) / kLogitSize, (second.y0 + 1.0f) / kLogitSize, true};
        const auto strongest = [](const MaskPixels& mask, int from, int to) {  // 这几列格子里最大的值
            int most = 0;
            for (uint32_t y = 0; y < mask.height; ++y) {
                const auto row = mask.values.begin() + y * mask.width, begin = row + from * mask.width / kLogitSize, end = row + to * mask.width / kLogitSize;
                most = std::max<int>(most, *std::max_element(begin, end));
            }
            return most;
        };
        const auto shown = [&](const MaskPixels& mask) { return strongest(mask, 98, 104) >= 128 && strongest(mask, second.x0 + 1, second.x1) >= 128; };
        // 两格宽的，柔化以后看不出来的，从预览的像素之间漏过去的。
        for (const First& first : {First{2, 10.0f, 10.0f}, First{1, 7.0f, 10.0f}, First{1, 3.0f, 2.0f}}) {
            Logits logits;
            logits.fill(100, 100, 100 + first.cells, 100 + first.cells, first.strength).fill(second.x0, second.y0, second.x1, second.y1, first.besides);
            for (const uint32_t scale : {1u, 2u, 4u}) {
                const Selection both = tidy(logits.data(), 512 * scale, 384 * scale, {more}, box);
                CHECK(shown(both.pixels()), "what the user boxed stays and shows when a second place is added");
                const MaskPixels removed = tidy(logits.data(), 512 * scale, 384 * scale, {more, away}, box).pixels();
                CHECK(strongest(removed, 98, 104) < 128 && strongest(removed, second.x0 + 1, second.x1) >= 128, "unless the user removes it");
            }
            if (second.x1 - second.x0 < 40) continue;  // 两处都很小，没有边缘可修
            const Selection coarse = tidy(logits.data(), kWidth, kHeight, {more}, box);
            const Crop whole{0, 0, kWidth, kHeight};
            const auto refined = refineEdges(coarse, Drawing().fill(second.x0 * 4, second.y0 * 3, second.x1 * 4, second.y1 * 3).cut(whole).data(), whole, {more});
            CHECK(refined && shown(*refined), "a fine mask that sees only the second place cannot drop it");
        }
    }
}

// 框、加第二处、再去掉框住的东西：模型听了“去”，框里只剩碎屑，不能当成用户框住的那一块留下来。
void testNoCrumbsAfterTheBoxedPieceIsRemoved() {
    const Box box{90.0f / kLogitSize, 90.0f / kLogitSize, 120.0f / kLogitSize, 120.0f / kLogitSize};
    const auto cell = [](int x, int y, bool add) { return Point{(x + 0.5f) / kLogitSize, (y + 0.5f) / kLogitSize, add}; };
    const Point second = cell(200, 100, true), removed = cell(105, 105, false), elsewhere = cell(150, 200, false);
    const Logits logits = Logits().fill(94, 94, 96, 96).fill(190, 90, 210, 110);
    for (const uint32_t scale : {1u, 2u, 4u}) {
        const auto selected = [&](const std::vector<Point>& points, int x, int y) {
            return tidy(logits.data(), 512 * scale, 384 * scale, points, box).inside[size_t((y * 2 + 1) * 3 * scale / 4) * 512 * scale + (x * 2 + 1) * scale] == 1;
        };
        CHECK(!selected({second, removed}, 94, 94) && selected({second, removed}, 200, 100), "crumbs of a removed object are noise");
        CHECK(selected({second}, 94, 94) && selected({second, elsewhere}, 94, 94), "a small object stays unless something in its box is removed");
    }
}

// 界面拿这张蒙版判断下一次点是加还是去：点留下的碎块和小洞，在点上必须看得出来。
void testKeptPiecesShowTheirSide() {
    // 选中的大块里一个小洞，外面一个小碎块；数值越小，线性放大以后越窄。
    struct Case {
        uint32_t width, height;
        float strength;
    };
    for (const Case& size : {Case{512, 384, 10.0f}, Case{2048, 1536, 2.0f}, Case{2048, 1536, 0.3f}}) {
        Logits logits;
        logits.fill(50, 50, 100, 100).fill(75, 75, 76, 76, -size.strength).fill(150, 50, 151, 51, size.strength);
        const auto center = [](int cell) { return (cell + 0.5f) / kLogitSize; };
        const Point speck{center(150), center(50), true}, hole{center(75), center(75), false};
        const auto shown = [&](const std::vector<Point>& points, const Point& point) {
            return value(tidy(logits.data(), size.width, size.height, points).pixels(), int(point.x * size.width), int(point.y * size.height));
        };
        const std::vector<Point> both{speck, hole};
        CHECK(shown(both, speck) >= 128 && shown(both, hole) < 128, "a kept speck reads as selected and a kept hole as not selected");
        CHECK(shown({}, speck) < 128 && shown({}, hole) >= 128, "without the points they are noise");
        const Selection selection = tidy(logits.data(), size.width, size.height, both);
        CHECK(selection.pixels().values[0] == 0 && shown(both, {center(60), center(60), true}) == 255, "the rest stays as it was");
    }
    // 点落在两格之间：最近的一格没选中，旁边一格选中了，放大后点上仍是选中的。
    Logits between;
    between.fill(90, 90, 110, 110, -1.0f).fill(100, 100, 101, 101);
    const Point beside{101.1f / kLogitSize, 100.5f / kLogitSize, true};
    for (const Case& size : {Case{512, 384, 0.0f}, Case{2048, 1536, 0.0f}}) {
        const MaskPixels mask = tidy(between.data(), size.width, size.height, {beside}).pixels();
        CHECK(value(mask, int(beside.x * size.width), int(beside.y * size.height)) >= 128, "a point beside the selected value keeps it");
    }
    // 大物体上伸出的细条也一样，但只改点附近。
    Logits line;
    line.fill(100, 100, 150, 150).fill(20, 120, 100, 121, 2.5f);
    const MaskPixels plain = tidy(line.data(), kWidth, kHeight, {}).pixels(), pointed = tidy(line.data(), kWidth, kHeight, {at(330, 361, true)}).pixels();
    REQUIRE(value(plain, 330, 361) < 128 && value(plain, 120, 361) < 128, "softening hides the line");
    CHECK(value(pointed, 330, 361) >= 128 && value(pointed, 120, 361) == value(plain, 120, 361), "it shows around the point only");
}

void testPhotoBorderOfTheSecondLook() {
    // 物体一直伸到照片右下角；裁切左边和上边不是照片边。
    // 右上角还有一块，碰着照片上边，但不在裁切的上边。
    const Selection coarse = tidy(Logits().fill(100, 100, 256, 256).fill(200, 0, 250, 20).data(), kWidth, kHeight, {});
    const Crop crop{300, 200, kWidth - 300, kHeight - 200};
    Logits closer;
    closer.fill(30, 40, 255, 255).fill(200, 1, 210, 10);  // 最右一列、最下一行少选了
    closer.values[size_t(100) * kLogitSize + 254] = -3.0f;  // 这一行离边两格就没有了
    mendPhotoBorder(closer.values.data(), coarse, crop);
    const auto selected = [&](int x, int y) { return closer.values[size_t(y) * kLogitSize + x] > 0.0f; };
    CHECK(selected(255, 150) && selected(150, 255), "an object cut off by the picture is selected up to the edge");
    CHECK(!selected(255, 100), "a gap wider than one cell stays");
    CHECK(!selected(255, 20) && !selected(10, 255) && !selected(150, 39) && !selected(29, 150) && !selected(205, 0), "nothing else grows");
    Logits apart;
    apart.fill(30, 40, 255, 255);
    const Selection short_ = tidy(Logits().fill(100, 100, 250, 250).data(), kWidth, kHeight, {});
    mendPhotoBorder(apart.values.data(), short_, crop);
    CHECK(apart.values[size_t(150) * kLogitSize + 255] < 0.0f && apart.values[size_t(255) * kLogitSize + 150] < 0.0f, "nor where the coarse selection ends before the edge");
}

void testInstances() {
    const Selection coarse = tidy(Logits().fill(100, 100, 150, 150).data(), kWidth, kHeight, {});  // [400,600)×[300,450)
    const Crop crop{350, 250, 300, 250};
    CHECK(belongsTo(coarse, Drawing().fill(400, 300, 440, 340).cut(crop).data(), crop), "a part of the object belongs to it");
    CHECK(belongsTo(coarse, Drawing().fill(350, 250, 650, 500).cut(crop).data(), crop), "so does something that covers most of it");
    CHECK(!belongsTo(coarse, Drawing().fill(570, 300, 640, 340).cut(crop).data(), crop), "a neighbour that only touches it does not");
    CHECK(!belongsTo(coarse, Drawing().cut(crop).data(), crop), "nothing belongs to nothing");
}

void testFitToCrop() {
    std::vector<float> network(8 * 8, 0.0f);
    for (int y = 0; y < 8; ++y) network[y * 8 + 3] = 1.0f;  // 第 3 列
    const std::vector<float> shrunk = fitToCrop(network.data(), 8, {0, 0, 4, 16});
    REQUIRE(shrunk.size() == 64, "takes the size of the crop");
    CHECK(close(shrunk[1], 0.5) && close(shrunk[0], 0.0) && close(shrunk[2], 0.0) && close(shrunk[61], 0.5), "averages the area when shrinking");
    std::vector<float> slope(8 * 8);
    for (int y = 0; y < 8; ++y) std::fill_n(slope.begin() + y * 8, 8, float(y));
    const std::vector<float> enlarged = fitToCrop(slope.data(), 8, {0, 0, 8, 16});
    CHECK(close(enlarged[0], 0.0) && close(enlarged[5 * 8], 2.25) && close(enlarged[15 * 8 + 7], 7.0), "linear between rows when enlarging");
}

// 物体是 [400,600)×[300,450)，半径 8.66。
struct Scene {
    Selection coarse = tidy(Logits().fill(100, 100, 150, 150).data(), kWidth, kHeight, {});
    Crop crop{360, 270, 290, 220};
    Drawing fine = Drawing().fill(400, 300, 600, 450);

    MaskPixels refined(const std::vector<Point>& points = {}) const {
        const auto result = refineEdges(coarse, fine.cut(crop).data(), crop, points);
        REQUIRE(result.has_value(), "the fine mask is good enough");
        return *result;
    }
};

void testFineEdgeIsUsed() {
    Scene scene;
    scene.fine.fill(500, 280, 503, 300);            // 从物体上长出来的一根细丝
    scene.fine.fill(420, 446, 430, 450, 0.0f);      // 边上一个小缺口
    scene.fine.fill(596, 350, 600, 420, 0.0f).fill(596, 350, 598, 420, 0.7f);
    const MaskPixels mask = scene.refined();
    CHECK(value(mask, 501, 285) > 240 && value(mask, 497, 285) < 15, "a strand that grows from the object stays");
    CHECK(value(mask, 425, 448) < 15 && value(mask, 500, 448) > 240, "a small notch is followed");
    CHECK(value(mask, 597, 380) > 170 && value(mask, 597, 380) < 187, "the fine transparency is kept");
    CHECK(value(mask, 500, 370) == 255 && value(mask, 100, 100) == 0, "inside and outside stay");
}

void testFineMaskCannotChangeTheObject() {
    Scene scene;
    scene.fine.fill(600, 300, 645, 400);      // 紧挨着的一大块：旁边的物体
    scene.fine.fill(500, 340, 540, 380, 0.0f);  // 里面少了一大块，但不到两成
    scene.fine.fill(370, 480, 376, 486);      // 够不着物体的小点
    scene.fine.fill(360, 280, 380, 290, 0.3f);  // 离得远的淡影
    const MaskPixels mask = scene.refined();
    CHECK(value(mask, 625, 350) < 5 && value(mask, 643, 301) < 5 && value(mask, 606, 398) < 5, "a thick extra piece is dropped with its corners");
    CHECK(value(mask, 520, 360) == 255 && value(mask, 504, 344) > 250, "a thick missing piece is put back with its corners");
    CHECK(value(mask, 373, 483) < 5, "a detail that does not touch the object is dropped");
    CHECK(value(mask, 365, 285) < 5, "faint haze away from the object is dropped");
}

void testBadFineMaskIsRefused() {
    Scene scene;
    CHECK(!refineEdges(scene.coarse, Drawing().cut(scene.crop).data(), scene.crop, {}), "an empty fine mask");
    CHECK(!refineEdges(scene.coarse, Drawing().fill(400, 300, 600, 410).cut(scene.crop).data(), scene.crop, {}), "more than a fifth of the inside is missing");
    CHECK(refineEdges(scene.coarse, Drawing().fill(400, 300, 600, 435).cut(scene.crop).data(), scene.crop, {}).has_value(), "less than a fifth is repaired");
    const Selection nothing = tidy(Logits().data(), kWidth, kHeight, {});
    CHECK(!refineEdges(nothing, scene.fine.cut(scene.crop).data(), scene.crop, {}), "nothing to refine");

    // 又长又细的物体按半径腐蚀后一点不剩，要拿整个物体来比。
    const Selection pole = tidy(Logits().fill(100, 50, 102, 200).data(), kWidth, kHeight, {});
    const Crop crop{300, 100, 250, 550};
    CHECK(refineEdges(pole, Drawing().fill(400, 150, 407, 600).cut(crop).data(), crop, {}).has_value(), "a slender object can be refined");
    CHECK(!refineEdges(pole, Drawing().cut(crop).data(), crop, {}), "and is still protected");
}

void testOutsideTheCropStaysCoarse() {
    Scene scene;
    scene.coarse = tidy(Logits().fill(100, 100, 150, 150).fill(200, 100, 204, 104).data(), kWidth, kHeight, {});
    const MaskPixels mask = scene.refined();
    CHECK(value(mask, 808, 306) == 255 && value(mask, 760, 306) == 0, "a piece the fine model never saw is not lost");
}

void testPointsDecide() {
    Scene scene;
    scene.fine.fill(500, 280, 503, 300).fill(540, 280, 543, 300);  // 两根细丝，都在点管得到的范围里
    const MaskPixels before = scene.refined();
    const MaskPixels kept = scene.refined({at(501, 285, true)});
    CHECK(value(kept, 501, 285) > 240 && value(kept, 501, 295) > 240, "adding on a strand keeps it");
    const MaskPixels removed = scene.refined({at(501, 285, false)});
    CHECK(value(removed, 501, 285) < 128 && value(removed, 501, 292) < 128, "removing a strand removes all of it");
    int changed = 0;
    for (size_t i = 0; i < before.values.size(); ++i) {
        const int x = int(i % kWidth), y = int(i / kWidth);
        if (std::hypot(x - 501, y - 285) > 6 * 8.67 + 14) changed += before.values[i] != removed.values[i];
    }
    CHECK(changed == 0, "nothing moves far away");
    CHECK(value(removed, 541, 285) > 240, "the other strand stays");

    Scene rim;
    rim.fine.fill(400, 296, 600, 300);  // 上边整条多出 4 个像素
    const MaskPixels shorter = rim.refined({at(420, 297, false)});
    CHECK(value(shorter, 420, 297) < 128 && value(shorter, 590, 297) > 240, "a long piece changes only around the point");

    // 细蒙版缺掉的一角：点“加”补回来，点“去”就让它缺着。
    Scene notch;
    notch.fine.fill(400, 300, 407, 340, 0.0f);
    CHECK(value(notch.refined(), 402, 320) < 128, "a thin missing part follows the fine mask");
    CHECK(value(notch.refined({at(402, 320, true)}), 402, 320) >= 128, "adding brings it back");
    CHECK(value(notch.refined({at(402, 320, false)}), 402, 320) < 128, "removing leaves it out");
}

void testPointDoesNotBringTheNeighbour() {
    Scene scene;
    scene.fine.fill(600, 300, 645, 400);  // 旁边的物体，已经被拦下
    const MaskPixels before = scene.refined();
    CHECK(scene.refined({at(596, 350, true)}).values == before.values, "adding where both agree changes nothing");
    // 物体边上缺了一条，外面紧挨着旁边的物体；补回这一条时，旁边的物体不能跟进来。
    scene.fine.fill(596, 310, 600, 390, 0.0f);
    const MaskPixels mended = scene.refined({at(598, 350, true)});
    CHECK(value(mended, 598, 350) >= 128, "the missing strip comes back");
    CHECK(value(mended, 612, 350) < 5 && value(mended, 630, 380) < 5, "without the neighbour behind it");
}

void testEveryPointIsObeyed() {
    Scene scene;
    scene.fine.fill(500, 280, 501, 300);  // 一个像素宽
    CHECK(value(scene.refined({at(500, 290, true)}), 500, 290) >= 128, "even on a hairline");
    CHECK(value(scene.refined({at(500, 290, false)}), 500, 290) < 128, "in both directions");
    // 同一根细丝上一加一减：各管离自己近的一段，不看先后。
    scene.fine.fill(560, 275, 563, 300);
    for (const bool addFirst : {true, false}) {
        std::vector<Point> points{at(561, 296, true), at(561, 278, false)};
        if (!addFirst) std::swap(points[0], points[1]);
        const MaskPixels both = scene.refined(points);
        CHECK(value(both, 561, 296) >= 128 && value(both, 561, 278) < 128, "two points on one strand both count");
    }
    // 粗选区里一个像素宽的细条，柔化以后不到一半；同样宽的缝，柔化以后超过一半。点仍然算数。
    Scene thin;
    thin.coarse = tidy(Logits().fill(100, 100, 150, 150).fill(80, 120, 100, 121, 2.5f).fill(105, 130, 145, 131, -2.5f).data(), kWidth, kHeight, {});
    const MaskPixels soft = thin.coarse.pixels();
    REQUIRE(thin.coarse.inside[size_t(361) * kWidth + 380] == 1 && value(soft, 380, 361) < 128, "a selected line that softening hides");
    REQUIRE(thin.coarse.inside[size_t(391) * kWidth + 500] == 0 && value(soft, 500, 391) >= 128, "a gap that softening closes");
    CHECK(value(thin.refined({at(380, 361, true)}), 380, 361) >= 128, "adding on the line shows it");
    CHECK(value(thin.refined({at(500, 391, false)}), 500, 391) < 128, "removing in the gap opens it");
}

MaskPixels disc(uint32_t width, uint32_t height, double cx, double cy, double radius) {
    MaskPixels mask{width, height, std::vector<uint8_t>(size_t(width) * height)};
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
            mask.values[size_t(y) * width + x] = uint8_t(std::clamp(radius - std::hypot(x + 0.5 - cx, y + 0.5 - cy) + 0.5, 0.0, 1.0) * 255.0 + 0.5);
    return mask;
}

constexpr uint64_t kAllPixels = kRasterMaskMaxStackPixels, kAllChars = kRasterMaskMaxStackDataChars;

void testStoredSize() {
    const MaskPixels mask = disc(2048, 1536, 700, 500, 200);
    StoredMask out;
    REQUIRE(store(mask, {kAllPixels, kAllChars, false}, out) == StoreStatus::Ok, "fits");
    CHECK(out.width == 2048 && out.height == 1536 && out.pixels == mask.values, "the largest size keeps every pixel");
    CHECK(out.rect[0] == 0.0f && out.rect[1] == 0.0f && out.rect[2] == 1.0f && out.rect[3] == 1.0f, "covers the whole picture");
    const auto decoded = decodeRasterMask(out.width, out.height, out.data);
    CHECK(decoded && decoded->pixels == out.pixels, "the data holds the same pixels");

    // 2048×1536 是 3145728 个像素，1536×1152 是 1769472，1024×768 是 786432，512×384 是 196608。
    const auto widthFor = [&](uint64_t pixels, bool rect) {
        StoredMask result;
        return store(mask, {pixels, kAllChars, rect}, result) == StoreStatus::Ok ? result.width : 0u;
    };
    CHECK(widthFor(2 * 3145728, false) == 2048 && widthFor(2 * 3145728 - 1, false) == 1536, "a whole mask takes at most half of what is left");
    CHECK(widthFor(2 * 1769472 - 1, false) == 1024 && widthFor(2 * 786432 - 1, false) == 512, "then steps down");
    CHECK(widthFor(196608, false) == 512 && widthFor(196607, false) == 0, "the smallest size only has to fit");

    REQUIRE(store(mask, {404 * 404, kAllChars, true}, out) == StoreStatus::Ok, "a part needs only its own pixels");
    CHECK(out.width == 404 && out.height == 404, "the object with two empty pixels around it");
    CHECK(close(out.rect[0] * 2048, 498) && close(out.rect[1] * 1536, 298) && close(out.rect[2] * 2048, 902) && close(out.rect[3] * 1536, 702), "and where it is");
    CHECK(out.pixels[1 * 404 + 200] == 0 && out.pixels[2 * 404 + 202] != 0 && out.pixels[202 * 404 + 202] == 255, "row by row");
    REQUIRE(store(mask, {404 * 404 - 1, kAllChars, true}, out) == StoreStatus::Ok, "a smaller size fits");
    CHECK(out.width == 304 && close(out.rect[0] * 1536, 373, 1.01), "the next size is 1536");

    const MaskPixels edge = disc(2048, 1536, 0, 1536, 200);
    REQUIRE(store(edge, {kAllPixels, kAllChars, true}, out) == StoreStatus::Ok, "fits");
    CHECK(out.rect[0] == 0.0f && out.rect[3] == 1.0f && out.width == 202 && out.height == 202, "no empty pixels at the edge of the picture");
}

void testStoredShapes() {
    StoredMask out;
    // 每 4 列有一列，缩到四分之一：按面积平均是四分之一，只看中间两列会是 0。
    MaskPixels stripes{2048, 512, std::vector<uint8_t>(2048 * 512)};
    for (size_t i = 0; i < stripes.values.size(); i += 4) stripes.values[i] = 255;
    REQUIRE(store(stripes, {512 * 128, kAllChars, false}, out) == StoreStatus::Ok, "fits");
    CHECK(out.width == 512 && out.height == 128 && out.pixels[1000] == 64, "averages when shrinking");
    // 比 512 还小的照片不放大。
    const MaskPixels tiny = disc(300, 200, 150, 100, 50);
    CHECK(store(tiny, {60000, kAllChars, false}, out) == StoreStatus::Ok && out.width == 300, "never enlarged");
    CHECK(store(tiny, {59999, kAllChars, false}, out) == StoreStatus::TooLarge, "and refused when it does not fit");
    const MaskPixels odd = disc(1800, 1200, 900, 600, 300);
    CHECK(store(odd, {kAllPixels, kAllChars, false}, out) == StoreStatus::Ok && out.width == 1800, "starts at the size of the picture");
    CHECK(store({300, 200, std::vector<uint8_t>(60000)}, {kAllPixels, kAllChars, true}, out) == StoreStatus::Ok && out.width == 300, "an empty mask is stored whole");

    // 噪点压不小：先看单张上限，再看剩下的字符。
    MaskPixels noise{2048, 1536, std::vector<uint8_t>(2048 * 1536)};
    uint32_t state = 1;
    for (uint8_t& pixel : noise.values) pixel = uint8_t((state = state * 1664525u + 1013904223u) >> 24);
    REQUIRE(store(noise, {kAllPixels, kAllChars, false}, out) == StoreStatus::Ok, "a complex mask gets smaller");
    CHECK(out.width == 512 && out.data.size() <= kRasterMaskMaxDataChars, "until it is within the limit of one mask");
    const size_t needed = out.data.size();
    CHECK(store(noise, {kAllPixels, needed - 1, false}, out) == StoreStatus::TooLarge, "or within what is left");
}

// 一张照片里接连放物体，前面的不能让后面的突然放不下。
void testEightObjectsInARow() {
    for (const bool rect : {false, true}) {
        RasterMaskBudget budget;
        uint32_t smallest = 2048;
        for (int i = 0; i < 8; ++i) {
            const MaskPixels mask = disc(2048, 1365, 300 + i * 200, 600, 280);
            StoredMask out;
            const StorageLimits limits{kRasterMaskMaxStackPixels - budget.pixels, kRasterMaskMaxStackDataChars - budget.dataChars, rect};
            REQUIRE(store(mask, limits, out) == StoreStatus::Ok, "every object fits");
            CHECK(budget.admit(out.width, out.height, out.data.size()), "and the picture accepts it");
            smallest = std::min(smallest, uint32_t(std::lround(out.width / (out.rect[2] - out.rect[0]))));
        }
        CHECK(smallest == (rect ? 2048u : 512u), "storing only the object keeps all of them fine");
    }
}

}

TEST_MAIN(
    testPromptChecks();
    testAskingOrder();
    testBoxQuestion();
    testClickQuestions();
    testPointOutsideTheBox();
    testCandidateChoice();
    testCrop();
    testQuestionInCrop();
    testTidy();
    testSmallObjectsAtEverySize();
    testLonePieceInTheBox();
    testBoxedPieceStaysWhenMoreIsAdded();
    testNoCrumbsAfterTheBoxedPieceIsRemoved();
    testKeptPiecesShowTheirSide();
    testPhotoBorderOfTheSecondLook();
    testInstances();
    testFitToCrop();
    testFineEdgeIsUsed();
    testFineMaskCannotChangeTheObject();
    testBadFineMaskIsRefused();
    testOutsideTheCropStaysCoarse();
    testPointsDecide();
    testPointDoesNotBringTheNeighbour();
    testEveryPointIsObeyed();
    testStoredSize();
    testStoredShapes();
    testEightObjectsInARow();
)

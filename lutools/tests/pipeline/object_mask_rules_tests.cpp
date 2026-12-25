#include "tests/test_harness.h"

#include "domain/effects/object/object_prompt.h"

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
)

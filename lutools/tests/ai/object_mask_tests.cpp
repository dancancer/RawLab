#include "tests/test_harness.h"

#include "base/gpu_memory_budget.h"
#include "domain/effects/raster_mask_codec.h"
#include "ffi/object_mask_handle.h"
#include "pipeline/sdr/masks/mask_gpu_queue.h"
#include "sony2fuji/ffi/sony2fuji_object_mask.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#define CHECK(condition, message) rawlab::test::check((condition), (message), __FILE__, __LINE__)
#define REQUIRE(condition, message) rawlab::test::require((condition), (message), __FILE__, __LINE__)

namespace {

using namespace sony2fuji;
using namespace sony2fuji::object;
using ai::ObjectRun;
using ai::SubjectRunStatus;
using subject::Box;
using subject::kMiB;
using subject::Level;

constexpr size_t kCells = size_t(kLogitSize) * kLogitSize;
const std::function<bool()> kNever;
const RefineOptions kGenerous{{"512", "768", "1024"}, Level::Fine, 100000000, 100000000};

struct TestPicture {
    uint32_t width, height;
    std::vector<uint8_t> rgba;
    TestPicture(uint32_t w, uint32_t h) : width(w), height(h), rgba(size_t(w) * h * 4, 0) {}
    TestPicture& fill(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, int channel) {
        for (uint32_t y = y0; y < y1; ++y)
            for (uint32_t x = x0; x < x1; ++x) rgba[(size_t(y) * width + x) * 4 + channel] = 255;
        return *this;
    }
    subject::Picture view() const { return {rgba.data(), width, height, size_t(width) * 4, 4, false}; }
    Point at(double x, double y, bool add = true) const { return {float((x + 0.5) / width), float((y + 0.5) / height), add}; }
    Box box(double x0, double y0, double x1, double y1) const {
        return {float(x0 / width), float(y0 / height), float(x1 / width), float(y1 / height)};
    }
};
// 宽高不等，坐标弄反就会露馅。红物体带一根 3 像素宽的细丝，比模型的一格（4.7×3.1 像素）窄；旁边另有一个绿物体。
constexpr uint32_t kWidth = 1200, kHeight = 800;
TestPicture scene() {
    TestPicture picture(kWidth, kHeight);
    return picture.fill(300, 200, 700, 600, 0).fill(700, 398, 760, 401, 0).fill(850, 300, 1050, 500, 1);
}
Point red(const TestPicture& picture, bool add = true) { return picture.at(500, 300, add); }
Point green(const TestPicture& picture, bool add = true) { return picture.at(950, 400, add); }
Point hair(const TestPicture& picture, bool add = true) { return picture.at(740, 399, add); }

// SAM 的替身。编码器记下每一格是什么颜色；解码器选中框里的、或“加”点所在颜色的格子，减去“去”点所在颜色的。
// 选中的数值随提问次数变大，边缘会跟着挪一点，所以少问一步、多问一步或带错前一次的结果，蒙版都会不同。
struct FakeModel {
    std::vector<Question> questions;
    std::vector<bool> encodes;  // 每看一遍照片记一次，值是省不省显存
    std::vector<float> input;   // 最后一次看到的照片
    int releases = 0, fines = 0;
    bool decoderLoaded = false;
    bool shortAtBorder = false;  // 看裁切时最外一格少选，像真模型常做的那样
    bool blindInCrop = false;    // 看裁切时什么也不选
    std::function<ObjectRun(const std::function<bool()>&)> beforeEncode, beforeDecode;  // 返回 Ok 才继续
    std::function<ObjectRun(const subject::Crop&, const std::function<bool()>&, const std::function<void(const float*)>&)> instances;

    static ObjectRun ok() { return {SubjectRunStatus::Ok, {}}; }

    ObjectRun encode(bool saveMemory, const std::function<void(float*)>& fillInput, const std::function<bool()>& stop, ai::ObjectFeatures& features) {
        encodes.push_back(saveMemory);
        if (beforeEncode) {
            const ObjectRun early = beforeEncode(stop);
            if (early.status != SubjectRunStatus::Ok) return early;
        }
        constexpr int kStep = kNetworkSize / kLogitSize;
        constexpr size_t kPlane = size_t(kNetworkSize) * kNetworkSize;
        input.resize(3 * kPlane);
        fillInput(input.data());
        features.maps[0].assign(kCells, 0.0f);
        for (size_t cell = 0; cell < kCells; ++cell) {
            int votes[2]{};
            for (int i = 0; i < kStep * kStep; ++i) {
                const size_t pixel = (cell / kLogitSize * kStep + i / kStep) * kNetworkSize + cell % kLogitSize * kStep + i % kStep;
                if (input[pixel] > 0.0f) ++votes[0];
                if (input[kPlane + pixel] > 0.0f) ++votes[1];
            }
            for (int color = 0; color < 2; ++color)
                if (votes[color] * 4 > kStep * kStep * 3) features.maps[0][cell] = float(color + 1);
        }
        return ok();
    }

    ObjectRun decode(const ai::ObjectFeatures& features, const Question& question, const std::function<bool()>& stop, ai::ObjectAnswer& answer) {
        decoderLoaded = true;
        questions.push_back(question);
        if (beforeDecode) {
            const ObjectRun early = beforeDecode(stop);
            if (early.status != SubjectRunStatus::Ok) return early;
        }
        const std::vector<float>& colors = features.maps[0];
        const auto cellOf = [&](size_t slot, int axis) { return std::min(kLogitSize - 1, int(question.points[slot * 2 + axis] * kLogitSize / kNetworkSize)); };
        const bool boxed = question.labels[0] == 2.0f;
        float wanted[3]{}, base = 4.0f;
        for (size_t slot = 0; slot < kPromptSlots; ++slot) {
            const float label = question.labels[slot];
            if (label != 0.0f && label != 1.0f) continue;
            wanted[int(colors[size_t(cellOf(slot, 1)) * kLogitSize + cellOf(slot, 0)])] = label == 1.0f ? 1.0f : -1.0f;
        }
        if (!question.mask.empty()) base = *std::max_element(question.mask.begin(), question.mask.end()) + 1.0f;
        answer.masks.assign(kCells * kCandidates, -4.0f);
        answer.quality = {0.1f, 0.2f, 0.9f, 0.3f};
        for (size_t cell = 0; cell < kCells; ++cell) {
            const int x = int(cell % kLogitSize), y = int(cell / kLogitSize), color = int(colors[cell]);
            const bool inBox = boxed && x >= cellOf(0, 0) && x < cellOf(1, 0) && y >= cellOf(0, 1) && y < cellOf(1, 1);
            if (color == 0 || wanted[color] < 0.0f || (wanted[color] == 0.0f && !inBox)) continue;
            if (blindInCrop && !question.mask.empty()) continue;
            if (shortAtBorder && !question.mask.empty() && (x == 0 || y == 0 || x == kLogitSize - 1 || y == kLogitSize - 1)) continue;
            for (int candidate = 0; candidate < kCandidates; ++candidate) answer.masks[candidate * kCells + cell] = base;
        }
        return ok();
    }
};

struct FakeApp {
    std::shared_ptr<FakeModel> model = std::make_shared<FakeModel>();
    std::optional<uint64_t> available = 16000 * kMiB;
    std::vector<int> levels;  // BiRefNet 依次跑了哪些边长
    std::string problem;
    bool gpu = true, installed = true, apple = false, releaseFirst = false;
    uint64_t savingBytes = 0;
    // 细蒙版的替身：默认红色就是主体，连细丝都看得见。
    std::function<ai::SubjectRun(int, std::vector<float>&, const std::function<bool()>&)> fine = [](int, std::vector<float>& input, const auto&) {
        const size_t count = input.size() / 3;
        ai::SubjectRun run{SubjectRunStatus::Ok, std::vector<float>(count), {}};
        for (size_t i = 0; i < count; ++i) run.mask[i] = std::clamp(input[i] * 0.229f + 0.485f, 0.0f, 1.0f);
        return run;
    };

    Runtime runtime() {
        Runtime out;
        out.hardware.gpuAvailable = [this] { return gpu; };
        out.hardware.deviceProblem = [this](const std::string&) { return problem; };
        out.hardware.availableBytes = [](const std::string&) { return std::optional<uint64_t>(); };
        out.hardware.liveAvailableBytes = [this] { return available; };
        out.hardware.modelPath = [](const std::string& directory, int size) { return directory == std::to_string(size) ? directory : std::string(); };
        out.hardware.run = [this](const std::string&, int size, const std::string&, const auto& fillInput, const auto& stop) {
            levels.push_back(size);
            std::vector<float> input(size_t(size) * size * 3);
            fillInput(input.data());
            return fine(size, input, stop);
        };
        auto fake = model;
        out.networks.encode = [fake](const std::string&, bool save, const auto& fillInput, const auto& stop, ai::ObjectFeatures& features) {
            return fake->encode(save, fillInput, stop, features);
        };
        out.networks.decode = [fake](const std::string&, const ai::ObjectFeatures& features, const Question& question, const auto& stop, ai::ObjectAnswer& answer) {
            return fake->decode(features, question, stop, answer);
        };
        out.networks.release = [fake] { ++fake->releases; fake->decoderLoaded = false; };
        out.networks.releaseBeforeLargeModels = releaseFirst;
        if (apple) out.networks.fineMask = [fake](const subject::Picture&, const subject::Crop& crop, const auto& stop, const auto& found) {
            ++fake->fines;
            return fake->instances(crop, stop, found);
        };
        out.findModel = [this](const std::string&) { return installed ? std::optional<ai::ObjectModel>({"encoder", "decoder"}) : std::nullopt; };
        out.encodeBytes = 2000 * kMiB;
        out.savingEncodeBytes = savingBytes;
        return out;
    }

    std::unique_ptr<Session> open(const TestPicture& picture, Result& result, const std::function<bool()>& cancelled = {}) {
        OpenRequest request;
        request.picture = picture.view();
        request.modelDirectory = "model";
        request.cancelled = cancelled;
        return Session::open(request, runtime(), result);
    }
    std::unique_ptr<Session> open(const TestPicture& picture) {
        Result result;
        auto session = open(picture, result);
        REQUIRE(session && result.outcome == Outcome::Ok, "the stand-in session opens");
        model->questions.clear();
        return session;
    }
};

// 结果放回整张照片：照片上 (x, y) 这个像素处的值。
int valueAt(const Result& result, double x, double y) {
    const StoredMask& mask = result.mask;
    const double u = ((x + 0.5) / kWidth - mask.rect[0]) / (mask.rect[2] - mask.rect[0]);
    const double v = ((y + 0.5) / kHeight - mask.rect[1]) / (mask.rect[3] - mask.rect[1]);
    if (u < 0.0 || u >= 1.0 || v < 0.0 || v >= 1.0) return 0;
    return mask.pixels[size_t(v * mask.height) * mask.width + size_t(u * mask.width)];
}
bool selected(const Result& result, double x, double y) { return valueAt(result, x, y) >= 128; }
bool sameMask(const Result& a, const Result& b) {
    return a.outcome == b.outcome && a.edge == b.edge && a.source == b.source && a.mask.data == b.mask.data && a.mask.pixels == b.mask.pixels &&
           std::equal(std::begin(a.mask.rect), std::end(a.mask.rect), std::begin(b.mask.rect));
}
bool close(double a, double b, double tolerance = 0.01) { return std::abs(a - b) <= tolerance; }

void testPictureAndPromptReachTheModel() {
    const TestPicture picture = scene();
    TestPicture blueFirst = picture;
    for (size_t i = 0; i < blueFirst.rgba.size(); i += 4) std::swap(blueFirst.rgba[i], blueFirst.rgba[i + 2]);
    for (const bool bgr : {false, true}) {
        FakeApp app;
        OpenRequest request;
        request.picture = bgr ? blueFirst.view() : picture.view();
        request.picture.bgr = bgr;
        Result opened;
        const auto session = Session::open(request, app.runtime(), opened);
        REQUIRE(session != nullptr, "opens");
        const auto& input = app.model->input;
        // 1200×800 压成 1024×1024，不保持比例；红色在第一个平面。
        const auto plane = [&](int channel, double x, double y) { return input[(size_t(channel) * kNetworkSize + size_t(y / kHeight * kNetworkSize)) * kNetworkSize + size_t(x / kWidth * kNetworkSize)]; };
        CHECK(close(plane(0, 500, 300), (1.0 - 0.485) / 0.229) && close(plane(0, 280, 300), -0.485 / 0.229) && close(plane(0, 500, 180), -0.485 / 0.229),
              "red fills the first plane exactly where the object is");
        CHECK(close(plane(1, 950, 400), (1.0 - 0.456) / 0.224) && close(plane(2, 500, 300), -0.406 / 0.225), "green and blue keep their own planes");
    }

    FakeApp app;
    const auto session = app.open(picture);
    const Result boxed = session->select({picture.box(240, 160, 720, 640), {}}, kNever);
    REQUIRE(boxed.outcome == Outcome::Ok && app.model->questions.size() == 1, "one box is one question");
    const Question& question = app.model->questions[0];
    CHECK(close(question.points[0], (0.2 - 0.03 * 0.4) * 1024) && close(question.points[1], (0.2 - 0.03 * 0.6) * 1024) &&
          close(question.points[2], (0.6 + 0.03 * 0.4) * 1024) && close(question.points[3], (0.8 + 0.03 * 0.6) * 1024), "the box grows by 3 % on each side");
    CHECK(question.labels[0] == 2.0f && question.labels[1] == 3.0f && question.labels[2] == -1.0f && question.mask.empty(), "and is the only prompt");
    CHECK(boxed.edge == Edge::Coarse && boxed.source == "sam2.1-small/object/1;edge=none", "a preview is not refined");
    CHECK(selected(boxed, 500, 300) && !selected(boxed, 280, 300) && !selected(boxed, 500, 180) && !selected(boxed, 950, 400), "the preview covers the object");
    const auto decoded = decodeRasterMask(boxed.mask.width, boxed.mask.height, boxed.mask.data);
    CHECK(decoded && decoded->pixels == boxed.mask.pixels, "data and pixels are the same mask");
    const double across = boxed.mask.width / double(boxed.mask.rect[2] - boxed.mask.rect[0]);
    CHECK(close(across, 512, 0.1), "the preview is 512 along the long edge");

    session->select({Box{0.0f, 0.0f, 1.0f, 1.0f}, {}}, kNever);
    CHECK(app.model->questions[1].points[0] == 0.0f && app.model->questions[1].points[3] == 1024.0f, "a box along the border stays inside");
}

void testPointsBuildOnEachOther() {
    const TestPicture picture = scene();
    FakeApp app;
    const auto session = app.open(picture);
    const Box box = picture.box(280, 180, 720, 620);
    REQUIRE(session->select({box, {green(picture)}}, kNever).outcome == Outcome::Ok, "a point outside the box works");
    REQUIRE(app.model->questions.size() == 2, "the box is asked first, then the point");
    const Question& second = app.model->questions[1];
    CHECK(second.mask.size() == kCells && *std::max_element(second.mask.begin(), second.mask.end()) == 4.0f, "the second question carries the first answer");
    const double right = (950.5 + 1.0) / kWidth, left = 280.0 / kWidth;
    CHECK(close(second.points[2], (right + 0.03 * (right - left)) * 1024, 0.05) && close(second.points[0], (left - 0.03 * (right - left)) * 1024, 0.05),
          "the box grows until it covers the added point");
    CHECK(close(second.points[4], 950.5 / kWidth * 1024) && close(second.points[5], 400.5 / kHeight * 1024) && second.labels[2] == 1.0f, "the point keeps its place");

    // 一个点：候选里取边缘稳定的里面最大的；都不稳定时取自评最高的。
    const auto candidate = [&](bool stable) {
        FakeApp fixed;
        const auto opened = fixed.open(picture);
        Runtime runtime = fixed.runtime();
        runtime.networks.decode = [stable](const std::string&, const auto&, const Question&, const auto&, ai::ObjectAnswer& answer) {
            answer.masks.assign(kCells * kCandidates, -10.0f);
            answer.quality = {0.99f, 0.5f, 0.8f, 0.6f};
            // 1、2、3 号分别选中照片左边的四分之一、一半、四分之三。
            for (int k = 1; k < kCandidates; ++k)
                for (size_t cell = 0; cell < kCells; ++cell)
                    if (cell % kLogitSize < size_t(k) * kLogitSize / 4) answer.masks[k * kCells + cell] = !stable || k == 3 ? 0.5f : 10.0f;
            return FakeModel::ok();
        };
        OpenRequest request;
        request.picture = picture.view();
        Result result;
        const auto session = Session::open(request, std::move(runtime), result);
        return session->select({std::nullopt, {red(picture)}}, kNever);
    };
    const Result steady = candidate(true), shaky = candidate(false);
    CHECK(selected(steady, 500, 100) && !selected(steady, 700, 100), "one click takes the largest steady candidate");
    CHECK(selected(shaky, 500, 100) && !selected(shaky, 700, 100), "and the best rated one when none is steady");
}

void testSamePromptSameAnswer() {
    const TestPicture picture = scene();
    const Prompt box{picture.box(280, 180, 720, 620), {}};
    const auto with = [&](std::vector<Point> points) { return Prompt{box.box, std::move(points)}; };
    const Prompt full = with({green(picture), red(picture), green(picture, false)});

    FakeApp app;
    const auto fresh = app.open(picture)->select(full, kNever);
    REQUIRE(fresh.outcome == Outcome::Ok && app.model->questions.size() == 4, "a box and three points are four questions");

    const auto session = app.open(picture);
    const auto asked = [&](const Prompt& prompt, Result& result) {
        app.model->questions.clear();
        result = session->select(prompt, kNever);
        return app.model->questions.size();
    };
    Result one, two, back, again;
    CHECK(asked(box, one) == 1 && asked(with({green(picture)}), two) == 1, "one more point is one more question");
    CHECK(!sameMask(one, two), "and changes the answer");
    CHECK(asked(box, back) == 0 && sameMask(back, one), "going back asks nothing and gives the same mask");
    CHECK(asked(with({red(picture, false)}), back) == 1 && back.outcome == Outcome::NoSubject, "another branch starts at the shared part");
    CHECK(asked(full, again) == 2 && sameMask(again, fresh), "the same prompt gives the same bytes whatever was asked before");
    session->idle();
    CHECK(app.model->releases == 1 && asked(full, again) == 0 && sameMask(again, fresh), "answers survive idle");
    // 换一个稍有不同的提示，不能拿错答案。
    CHECK(asked(with({green(picture), red(picture), green(picture)}), again) == 1 && !sameMask(again, fresh), "add and remove are told apart");
    CHECK(asked({std::nullopt, {green(picture)}}, again) == 1 && app.model->questions[0].firstClick, "a click without the box is its own prompt");
    CHECK(asked({std::nullopt, {red(picture, false), green(picture)}}, again) == 1 && app.model->questions[0].labels[2] == 1.0f,
          "without a box the added point is asked first, so its answer is shared");

    // 最多记 31 步：问满以后最早的忘掉，再问一遍结果不变。
    for (int i = 0; i < 40; ++i) session->select({picture.box(280, 180, 720 + i, 620), {}}, kNever);
    CHECK(asked(full, again) == 4 && sameMask(again, fresh), "forgotten answers are asked again");
}

void testCancel() {
    const TestPicture picture = scene();
    const Prompt prompt{std::nullopt, {red(picture)}};
    FakeApp app;
    Result result;
    std::atomic<bool> cancel{true};
    const std::function<bool()> cancelled = [&] { return cancel.load(); };
    CHECK(!app.open(picture, result, cancelled) && result.outcome == Outcome::Cancelled && app.model->encodes.empty(), "cancelled before anything ran");

    // 命令交给显卡以后停不下来，而且照样报告成功。
    cancel = false;
    app.model->beforeEncode = [&](const auto&) { cancel = true; return FakeModel::ok(); };
    CHECK(!app.open(picture, result, cancelled) && result.outcome == Outcome::Cancelled && app.model->questions.empty(),
          "a run that finished anyway still counts as cancelled");
    app.model->beforeEncode = nullptr;
    cancel = false;
    app.model->beforeDecode = [&](const auto&) { cancel = true; return FakeModel::ok(); };
    CHECK(!app.open(picture, result, cancelled) && result.outcome == Outcome::Cancelled, "also while the decoder warms up");
    app.model->beforeDecode = nullptr;

    const auto session = app.open(picture);
    Result expected = FakeApp().open(picture)->refine(prompt, kGenerous, kNever);
    REQUIRE(expected.outcome == Outcome::Ok, "refines");

    // 排队：另一个会话占着显卡时也能马上取消。
    cancel = false;
    std::promise<void> held, release;
    std::thread other([&] {
        const auto turn = subject::waitForMaskGpu([] { return false; });
        held.set_value();
        release.get_future().wait();
    });
    held.get_future().wait();
    auto waiting = std::async(std::launch::async, [&] { return session->select(prompt, cancelled).outcome; });
    CHECK(waiting.wait_for(std::chrono::milliseconds(120)) == std::future_status::timeout, "a second call waits for its turn");
    cancel = true;
    const bool prompted = waiting.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    release.set_value();
    other.join();
    CHECK(prompted && waiting.get() == Outcome::Cancelled && app.model->questions.empty(), "and can be cancelled while it waits");

    cancel = false;
    app.model->beforeDecode = [&](const auto&) { cancel = true; return FakeModel::ok(); };
    CHECK(session->select(prompt, cancelled).outcome == Outcome::Cancelled, "cancelled while answering");
    app.model->beforeDecode = nullptr;
    cancel = false;
    app.fine = [&, fine = app.fine](int size, std::vector<float>& input, const std::function<bool()>& stop) {
        cancel = true;
        CHECK(stop(), "the running network is told to stop");
        return fine(size, input, stop);
    };
    CHECK(session->refine(prompt, kGenerous, cancelled).outcome == Outcome::Cancelled && app.levels.size() == 1, "cancelled while refining, nothing else is tried");
    app.levels.clear();
    app.fine = [&](int, std::vector<float>&, const auto&) { cancel = true; return ai::SubjectRun{SubjectRunStatus::Stopped, {}, "stopped"}; };
    cancel = false;
    CHECK(session->refine(prompt, kGenerous, cancelled).outcome == Outcome::Cancelled && app.levels.size() == 1, "a stopped level is not a reason to step down");
    app.fine = [&](int, std::vector<float>&, const auto&) { return ai::SubjectRun{}; };
    app.model->beforeEncode = [&](const auto&) { cancel = true; return ObjectRun{SubjectRunStatus::Stopped, "stopped"}; };
    cancel = false;
    CHECK(session->refine(prompt, kGenerous, cancelled).outcome == Outcome::Cancelled, "cancelled while reading the crop");
    app.model->beforeEncode = nullptr;
    app.fine = FakeApp().fine;
    CHECK(sameMask(session->refine(prompt, kGenerous, kNever), expected), "the same session goes on and gives the same mask");
}

// 照片上一块矩形，切到裁切里：给细蒙版的替身画图用。
void paint(std::vector<float>& mask, const subject::Crop& crop, int x0, int y0, int x1, int y1, float value = 1.0f) {
    for (int y = std::max(y0, int(crop.y)); y < std::min(y1, int(crop.y + crop.height)); ++y)
        for (int x = std::max(x0, int(crop.x)); x < std::min(x1, int(crop.x + crop.width)); ++x)
            mask[size_t(y - int(crop.y)) * crop.width + size_t(x - int(crop.x))] = value;
}

void testRefine() {
    TestPicture picture = scene();
    const Prompt click{std::nullopt, {red(picture)}};
    FakeApp app;
    const auto session = app.open(picture);
    std::fill(picture.rgba.begin(), picture.rgba.end(), uint8_t(0));  // 会话自己留了一份
    const Result fine = session->refine(click, kGenerous, kNever);
    REQUIRE(fine.outcome == Outcome::Ok, "refines");
    CHECK(fine.edge == Edge::Fine && fine.source == "sam2.1-small/object/1;edge=birefnet-1024" && app.levels == std::vector<int>{1024}, "the chosen level is used once");
    CHECK(!selected(session->select(click, kNever), 740, 399) && selected(fine, 740, 399), "the refined mask has the thin hair the model cannot see");
    CHECK(fine.mask.data.size() > 0 && fine.message.empty(), "without anything to report");
    // 细丝上的点：加的留下，去的去掉，别处不变。
    const Result kept = session->refine({std::nullopt, {red(picture), hair(picture)}}, kGenerous, kNever);
    const Result gone = session->refine({std::nullopt, {red(picture), hair(picture, false)}}, kGenerous, kNever);
    CHECK(selected(kept, 740, 399) && !selected(gone, 740, 399) && selected(gone, 500, 300) && selected(gone, 310, 590), "a point on the hair decides about the hair");

    // 细蒙版丢了内部：换成 SAM 在裁切上再跑一次。
    app.fine = [](int, std::vector<float>& input, const auto&) { return ai::SubjectRun{SubjectRunStatus::Ok, std::vector<float>(input.size() / 3, 0.0f), {}}; };
    app.model->encodes.clear();
    app.model->questions.clear();
    const Result closer = session->refine(click, kGenerous, kNever);
    CHECK(closer.edge == Edge::Sam && closer.source == "sam2.1-small/object/1;edge=sam" && app.model->encodes.size() == 1, "an unusable mask leads to a second look at the crop");
    REQUIRE(app.model->questions.size() == 1, "which is one question");
    CHECK(app.model->questions[0].labels[0] == 2.0f && app.model->questions[0].labels[2] == -1.0f && app.model->questions[0].mask.size() == kCells,
          "asked with the box around the selection and its answer");
    CHECK(selected(closer, 500, 300) && !selected(closer, 950, 400), "the same object");
    CHECK(closer.message == "birefnet-1024: Misses too much of the selection", "the log says why the fine mask was given up");
    app.model->blindInCrop = true;
    const Result neither = session->refine(click, kGenerous, kNever);
    CHECK(neither.edge == Edge::Coarse && neither.message == "birefnet-1024: Misses too much of the selection; sam: Misses too much of the selection",
          "and why the second look was");
    app.model->blindInCrop = false;
    // 都不行：粗选区还在。
    app.model->beforeEncode = [](const auto&) { return ObjectRun{SubjectRunStatus::Failed, "device lost"}; };
    const Result coarse = session->refine(click, kGenerous, kNever);
    CHECK(coarse.outcome == Outcome::Ok && coarse.edge == Edge::Coarse && coarse.source == "sam2.1-small/object/1;edge=none" && selected(coarse, 500, 300),
          "when nothing works the coarse selection is kept");
    CHECK(coarse.message.find("sam: device lost") != std::string::npos, "and the log says why");
    app.model->beforeEncode = [](const auto&) -> ObjectRun { throw std::runtime_error("unexpected"); };
    CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Coarse, "an exception while refining keeps it too");
    app.model->beforeEncode = nullptr;

    // 没装模型的档位跳过；一档都没装时直接看裁切。
    app.fine = FakeApp().fine;
    app.levels.clear();
    RefineOptions options = kGenerous;
    options.fineModelDirectories = {"512", "", ""};
    CHECK(session->refine(click, options, kNever).source == "sam2.1-small/object/1;edge=birefnet-512" && app.levels == std::vector<int>{512}, "uses the level that is installed");
    options.fineLevel = Level::Balanced;
    options.fineModelDirectories = {"512", "", "1024"};
    CHECK(session->refine(click, options, kNever).source == "sam2.1-small/object/1;edge=birefnet-512", "never above the chosen level");
    options.fineModelDirectories = {};
    CHECK(session->refine(click, options, kNever).edge == Edge::Sam, "no fine model leaves the second look");

    CHECK(session->refine({picture.box(20, 20, 200, 150), {}}, kGenerous, kNever).outcome == Outcome::NoSubject, "an empty selection has no mask");
}

void testAppleInstances() {
    const TestPicture picture = scene();
    const Prompt click{std::nullopt, {red(picture)}};
    FakeApp app;
    app.apple = true;
    // 系统把红物体认成上下两个，另外找到旁边的绿物体，它有一根细枝挨着红物体；红物体下面还多认了一大块。
    bool bulge = false;
    app.model->instances = [&](const subject::Crop& crop, const auto&, const auto& found) {
        std::vector<float> mask(size_t(crop.width) * crop.height, 0.0f);
        paint(mask, crop, 300, 200, 700, 400);
        paint(mask, crop, 700, 398, 760, 400);
        found(mask.data());
        std::fill(mask.begin(), mask.end(), 0.0f);
        paint(mask, crop, 300, 400, 700, 600);
        if (bulge) paint(mask, crop, 400, 600, 600, 680);
        found(mask.data());
        std::fill(mask.begin(), mask.end(), 0.0f);
        paint(mask, crop, 850, 300, 1050, 500);
        paint(mask, crop, 700, 300, 850, 303);
        found(mask.data());
        return FakeModel::ok();
    };
    const auto session = app.open(picture);
    const Result result = session->refine(click, kGenerous, kNever);
    CHECK(result.edge == Edge::Fine && result.source == "sam2.1-small/object/1;edge=vision" && app.levels.empty(), "the system masks are used, no other model");
    CHECK(result.message.empty(), "without anything to report");
    CHECK(selected(result, 500, 250) && selected(result, 500, 550) && selected(result, 740, 399), "all parts that belong to the selection are joined");
    CHECK(!selected(result, 720, 301) && !selected(result, 730, 340), "the neighbour stays out, with its twig");
    bulge = true;
    CHECK(!selected(session->refine(click, kGenerous, kNever), 500, 650), "a large extra piece is refused");
    CHECK(!selected(session->refine({std::nullopt, {red(picture), picture.at(500, 590)}}, kGenerous, kNever), 500, 650), "also with a point on the object right beside it");
    app.model->instances = [](const auto&, const auto&, const auto&) { return FakeModel::ok(); };
    CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Sam, "nothing found leads to the second look");
    app.model->instances = [](const auto&, const auto&, const auto&) { return ObjectRun{SubjectRunStatus::Unsupported, "no device"}; };
    const Result fallback = session->refine(click, kGenerous, kNever);
    CHECK(fallback.edge == Edge::Sam && fallback.message == "vision: no device", "a failing system request too");
}

// 物体被照片下边切断：预览里一直选到边，修过边缘以后也要一直选到边。
void testObjectCutOffByThePicture() {
    TestPicture picture(kWidth, kHeight);
    picture.fill(300, 500, 700, kHeight, 0);
    const Prompt click{std::nullopt, {picture.at(500, 650)}};
    FakeApp app;
    app.apple = true;
    app.model->instances = [&](const subject::Crop& crop, const auto&, const auto& found) {
        std::vector<float> mask(size_t(crop.width) * crop.height, 0.0f);
        paint(mask, crop, 300, 500, 700, int(kHeight));
        for (uint32_t y : {0u, crop.height - 1u})  // 系统给的蒙版在四边淡出，400 像素左右时最外一个像素剩八成
            for (uint32_t x = 0; x < crop.width; ++x) mask[size_t(y) * crop.width + x] *= 0.8f;
        found(mask.data());
        return FakeModel::ok();
    };
    const auto session = app.open(picture);
    REQUIRE(valueAt(session->select(click, kNever), 500, 799) == 255, "the preview reaches the edge");
    const Result system = session->refine(click, kGenerous, kNever);
    CHECK(system.edge == Edge::Fine && valueAt(system, 500, 799) >= 250 && valueAt(system, 500, 798) >= 250, "so does the system mask");
    app.model->instances = [](const auto&, const auto&, const auto&) { return FakeModel::ok(); };
    app.model->shortAtBorder = true;
    const Result closer = session->refine(click, kGenerous, kNever);
    CHECK(closer.edge == Edge::Sam && valueAt(closer, 500, 799) >= 250 && valueAt(closer, 500, 798) >= 250, "and the second look at the crop");
    CHECK(valueAt(closer, 290, 799) == 0 && valueAt(system, 290, 799) == 0, "without growing sideways");
}

// 只框一个很小的东西：预览里有，修边缘时就不能说没有物体。
void testSmallObject() {
    for (uint32_t size : {4u, 6u, 8u, 10u, 12u}) {
        TestPicture picture(kWidth, kHeight);
        picture.fill(500, 300, 500 + size, 300 + size, 0);
        FakeApp app;
        const auto session = app.open(picture);
        const Prompt prompt{picture.box(480, 280, 530, 330), {}};
        const Result coarse = session->select(prompt, kNever), fine = session->refine(prompt, kGenerous, kNever);
        CHECK(coarse.outcome == fine.outcome, "both steps say the same about a small object");
        const auto shown = [](const Result& result) { return result.outcome == Outcome::Ok && valueAt(result, 502, 302) >= 128; };
        CHECK(size < 8 || (shown(coarse) && shown(fine)), "one that the model sees stays selected");
        CHECK(size != 8 || (fine.edge == Edge::Coarse && fine.message == "refine: The selection is too small"), "the log says when there is too little to refine");
    }
}

// 先框一个很小的东西，再点别处的大物体：先框的那个还在，只看见大物体的细蒙版也去不掉它。
void testBoxedSmallObjectBesideALargeOne() {
    TestPicture picture(kWidth, kHeight);
    picture.fill(100, 100, 110, 110, 0).fill(850, 300, 1050, 500, 1);
    const Prompt prompt{picture.box(90, 90, 120, 120), {green(picture)}};
    FakeApp app;
    app.fine = [](int, std::vector<float>& input, const auto&) {
        const size_t count = input.size() / 3;
        ai::SubjectRun run{SubjectRunStatus::Ok, std::vector<float>(count), {}};
        for (size_t i = 0; i < count; ++i) run.mask[i] = std::clamp(input[count + i] * 0.224f + 0.456f, 0.0f, 1.0f);
        return run;
    };
    const auto session = app.open(picture);
    const Result coarse = session->select(prompt, kNever), fine = session->refine(prompt, kGenerous, kNever);
    CHECK(selected(coarse, 105, 105) && selected(coarse, 950, 400), "the preview shows both");
    CHECK(fine.edge == Edge::Fine && selected(fine, 105, 105) && selected(fine, 950, 400), "so does the mask to save");
}

void testStorageLimits() {
    const TestPicture picture = scene();
    const Prompt click{std::nullopt, {red(picture)}};
    FakeApp app;
    const auto session = app.open(picture);
    const auto size = [](const Result& result) { return uint64_t(result.mask.width) * result.mask.height; };
    uint64_t pixels = kRasterMaskMaxStackPixels, chars = kRasterMaskMaxStackDataChars;
    for (int i = 0; i < 8; ++i) {
        RefineOptions options = kGenerous;
        options.freePixels = pixels;
        options.freeChars = chars;
        const Result result = session->refine(click, options, kNever);
        REQUIRE(result.outcome == Outcome::Ok, "eight objects in a row all fit");
        const auto decoded = decodeRasterMask(result.mask.width, result.mask.height, result.mask.data);
        CHECK(decoded && decoded->pixels == result.mask.pixels && size(result) <= pixels && result.mask.data.size() <= chars, "and stay within what is left");
        pixels -= size(result);
        chars -= result.mask.data.size();
    }
    RefineOptions options = kGenerous;
    options.freePixels = 100000;
    const Result smaller = session->refine(click, options, kNever);
    CHECK(smaller.outcome == Outcome::Ok && size(smaller) <= 100000 && selected(smaller, 500, 300), "a tight budget gives a smaller mask");
    options.freePixels = 1000;
    const Result none = session->refine(click, options, kNever);
    CHECK(none.outcome == Outcome::MaskTooLarge && none.mask.data.empty() && none.source.empty(), "no room even for the smallest is reported");
    options = kGenerous;
    options.freeChars = 10;
    CHECK(session->refine(click, options, kNever).outcome == Outcome::MaskTooLarge, "the text length counts too");
}

void testFailures() {
    const TestPicture picture = scene();
    const Prompt click{std::nullopt, {red(picture)}};
    const auto refused = [&](const std::function<void(FakeApp&)>& change) {
        FakeApp app;
        change(app);
        Result result;
        REQUIRE(!app.open(picture, result), "does not open");
        CHECK(result.mask.data.empty() && result.source.empty(), "a refused picture has no mask");
        return result;
    };
    CHECK(refused([](FakeApp& app) { app.gpu = app.installed = false; }).outcome == Outcome::Unsupported, "no hardware comes before a missing model");
    CHECK(refused([](FakeApp& app) { app.installed = false; }).outcome == Outcome::ModelMissing, "a missing model is named");
    CHECK(refused([](FakeApp& app) { app.available = 1999 * kMiB; }).outcome == Outcome::OutOfMemory, "too little memory does not start");
    const auto broken = [&](SubjectRunStatus status, bool decoder) {
        return refused([=](FakeApp& app) { (decoder ? app.model->beforeDecode : app.model->beforeEncode) = [=](const auto&) { return ObjectRun{status, "reason"}; }; });
    };
    for (const bool decoder : {false, true}) {
        CHECK(broken(SubjectRunStatus::OutOfMemory, decoder).outcome == Outcome::OutOfMemory, "memory runs out");
        CHECK(broken(SubjectRunStatus::Unsupported, decoder).outcome == Outcome::Unsupported, "the driver lacks something");
        const Result bad = broken(SubjectRunStatus::BadModel, decoder);
        CHECK(bad.outcome == Outcome::Failed && bad.message == "reason", "a broken model");
    }
    {
        FakeApp app;
        app.problem = "The selected AI GPU is gone";
        OpenRequest request;
        request.picture = picture.view();
        request.device = "gpu-1";
        Result result;
        CHECK(!Session::open(request, app.runtime(), result) && result.outcome == Outcome::Failed && result.message == app.problem && app.model->encodes.empty(),
              "a selected GPU that is gone is not replaced");
    }

    // Linux：不够时换省显存的跑法；够但还是没跑成时也换一次。
    FakeApp saving;
    saving.savingBytes = 1600 * kMiB;
    saving.available = 1700 * kMiB;
    saving.open(picture);
    CHECK(saving.model->encodes == std::vector<bool>{true}, "less memory switches to the saving mode");
    saving.available = 16000 * kMiB;
    saving.model->encodes.clear();
    saving.model->beforeEncode = [&](const auto&) { return saving.model->encodes.back() ? FakeModel::ok() : ObjectRun{SubjectRunStatus::Failed, "device lost"}; };
    saving.open(picture);
    CHECK(saving.model->encodes == (std::vector<bool>{false, true}), "a failed run tries the saving mode once");

    FakeApp app;
    const auto session = app.open(picture);
    app.model->beforeDecode = [](const auto&) { return ObjectRun{SubjectRunStatus::OutOfMemory, "no memory"}; };
    CHECK(session->select(click, kNever).outcome == Outcome::OutOfMemory, "memory runs out while answering");
    app.model->beforeDecode = nullptr;
    CHECK(session->select(click, kNever).outcome == Outcome::Ok, "and the session can go on");
    Runtime runtime = app.runtime();
    const auto decode = runtime.networks.decode;
    bool spoiled = false;
    runtime.networks.decode = [&](const auto& path, const auto& features, const auto& question, const auto& stop, auto& answer) {
        const ObjectRun run = decode(path, features, question, stop, answer);
        if (spoiled) answer.masks[7] = std::numeric_limits<float>::quiet_NaN();
        return run;
    };
    OpenRequest request;
    request.picture = picture.view();
    Result opened;
    const auto careful = Session::open(request, std::move(runtime), opened);
    spoiled = true;
    CHECK(careful->select(click, kNever).outcome == Outcome::Failed, "invalid numbers are an error, not an empty selection");

    // 内存只够小一档：先放掉小模型再降档。
    app.model->releases = 0;
    app.available = 3000 * kMiB;
    const Result balanced = session->refine(click, kGenerous, kNever);
    CHECK(balanced.source == "sam2.1-small/object/1;edge=birefnet-768" && app.model->releases == 1 && balanced.message == "birefnet-1024: Not enough memory",
          "steps down to the level that fits");
    app.available = 16000 * kMiB;
    app.levels.clear();
    app.model->releases = 0;
    app.model->decoderLoaded = true;
    app.fine = [&](int size, std::vector<float>& input, const auto& stop) {
        if (size == 1024) return ai::SubjectRun{SubjectRunStatus::Failed, {}, "device lost"};
        CHECK(!app.model->decoderLoaded, "the small model is gone before the next level");
        return FakeApp().fine(size, input, stop);
    };
    CHECK(session->refine(click, kGenerous, kNever).source == "sam2.1-small/object/1;edge=birefnet-768" && app.levels == (std::vector<int>{1024, 768}), "a failed level steps down");
    CHECK(app.model->decoderLoaded, "and is back before the user clicks again");

    // 安卓：小模型不放掉，大模型用过的内存就不还。
    FakeApp phone;
    phone.releaseFirst = true;
    const auto held = phone.open(picture);
    bool together = false;
    phone.fine = [&](int size, std::vector<float>& input, const auto& stop) {
        together = together || phone.model->decoderLoaded;
        return FakeApp().fine(size, input, stop);
    };
    CHECK(held->refine(click, kGenerous, kNever).edge == Edge::Fine && !together && phone.model->decoderLoaded, "a large model runs alone, then the small one comes back");
    phone.fine = [](int, std::vector<float>&, const auto&) { return ai::SubjectRun{}; };
    phone.model->beforeEncode = [&](const auto&) { together = together || phone.model->decoderLoaded; return FakeModel::ok(); };
    CHECK(held->refine(click, kGenerous, kNever).edge == Edge::Sam && !together && phone.model->decoderLoaded, "also for the second look");
    phone.fine = FakeApp().fine;
    phone.model->beforeDecode = [](const auto&) { return ObjectRun{SubjectRunStatus::Failed, "device lost"}; };
    CHECK(held->refine(click, kGenerous, kNever).edge == Edge::Fine, "a small model that does not come back costs nothing yet");
    bool leaving = false;
    phone.model->beforeDecode = [&](const auto&) { leaving = true; return FakeModel::ok(); };
    CHECK(held->refine(click, kGenerous, [&] { return leaving; }).outcome == Outcome::Cancelled, "leaving while the small one comes back cancels");
    // 手机上快没内存了：停下，不等系统杀进程。
    app.levels.clear();
    app.fine = [&](int, std::vector<float>&, const std::function<bool()>& stop) {
        app.available = 100 * kMiB;
        CHECK(stop(), "a run stops before the system runs out of memory");
        return ai::SubjectRun{SubjectRunStatus::Stopped, {}, "terminated"};
    };
    const Result low = session->refine(click, kGenerous, kNever);
    CHECK(low.outcome == Outcome::Ok && low.edge == Edge::Coarse && app.levels.size() == 1 && selected(low, 500, 300), "and the coarse selection is still there");
    CHECK(low.message.find("birefnet-1024: Stopped before the system ran out of memory") == 0, "with the reason");
}

void testModelFiles() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / fs::u8path("rawlab-object-model-\u6a21\u578b-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "encoder.mlmodelc" / "weights");
    const auto put = [&](const char* name, const std::string& bytes) { std::ofstream(root / name, std::ios::binary) << bytes; };
    const auto manifest = [&](const nlohmann::json& value) { put("manifest.json", value.dump()); };
    put("encoder.onnx", "12345");
    put("decoder.onnx", "123");
    put("encoder.mlmodelc/coremldata.bin", "1");
    put("encoder.mlmodelc/weights/weight.bin", "1234");
    const nlohmann::json onnx = {{"protocol", "rawlab-object-mask-v1"}, {"form", "onnx-mixed"}, {"input_size", 1024},
        {"encoder", {{"file", "encoder.onnx"}, {"bytes", 5}}}, {"decoder", {{"file", "decoder.onnx"}, {"bytes", 3}}}};
    const std::string directory = root.u8string();
    manifest(onnx);
    const auto found = ai::findObjectModel(directory, "onnx-mixed");
    CHECK(found && fs::u8path(found->encoder) == root / "encoder.onnx" && fs::u8path(found->decoder) == root / "decoder.onnx", "finds both files");
    CHECK(!ai::findObjectModel(directory, "coreml") && !ai::findObjectModel("", "onnx-mixed") && !ai::findObjectModel(directory + "-missing", "onnx-mixed"),
          "another form or folder is not taken");
    for (const char* field : {"protocol", "form", "input_size", "encoder", "decoder"}) {
        nlohmann::json changed = onnx;
        changed[field] = field == std::string("input_size") ? nlohmann::json(768) : nlohmann::json("other");
        manifest(changed);
        CHECK(!ai::findObjectModel(directory, "onnx-mixed"), "every field must match");
    }
    manifest(onnx);
    put("decoder.onnx", "12");
    CHECK(!ai::findObjectModel(directory, "onnx-mixed"), "a truncated file is not taken");
    nlohmann::json coreml = onnx;
    coreml["form"] = "coreml";
    coreml["encoder"] = {{"directory", "encoder.mlmodelc"}, {"files", {{{"path", "coremldata.bin"}, {"bytes", 1}}, {{"path", "weights/weight.bin"}, {"bytes", 4}}}}};
    coreml["decoder"] = coreml["encoder"];
    manifest(coreml);
    const auto compiled = ai::findObjectModel(directory, "coreml");
    CHECK(compiled && fs::u8path(compiled->encoder) == root / "encoder.mlmodelc", "a compiled Core ML model is a folder");
    fs::remove(root / "encoder.mlmodelc" / "weights" / "weight.bin");
    CHECK(!ai::findObjectModel(directory, "coreml"), "every file in it must be there");
    fs::remove_all(root);
}

// 只看参数和打开；识别由替身会话接上。
void testCOpen() {
    const TestPicture picture(64, 32);
    sony2fuji_object_open_request_v1 request{};
    request.version = SONY2FUJI_OBJECT_MASK_VERSION;
    request.struct_size = sizeof(request);
    request.pixels = picture.rgba.data();
    request.width = 64;
    request.height = 32;
    request.row_bytes = 256;
    request.pixel_format = SONY2FUJI_PIXEL_RGBA8;
    int marker = 0;
    sony2fuji_object_session* session = nullptr;
    sony2fuji_object_result_v1 result{};
    const bool available = sony2fuji_object_mask_available() != 0;
    CHECK(sony2fuji_object_session_open(&request, &session, &result) == SONY2FUJI_STATUS_OK && !session, "a valid request is answered");
    CHECK(result.outcome == (available ? SONY2FUJI_SUBJECT_MODEL_MISSING : SONY2FUJI_SUBJECT_UNSUPPORTED), "without a model or a GPU it says so");
    sony2fuji_object_result_release(&result);
    if (available) CHECK(sony2fuji_object_mask_catalog_key() != nullptr, "a supported machine knows which model to download");
    if (!sony2fuji_object_mask_catalog_key()) CHECK(!available, "and the other way round");

    const auto refuses = [&](const std::function<void(sony2fuji_object_open_request_v1&)>& change) {
        auto bad = request;
        change(bad);
        session = reinterpret_cast<sony2fuji_object_session*>(&marker);
        result.width = 7;
        return sony2fuji_object_session_open(&bad, &session, &result) == SONY2FUJI_STATUS_INVALID_ARGUMENT && !session && result.width == 0;
    };
    using Request = sony2fuji_object_open_request_v1;
    CHECK(refuses([](Request& bad) { bad.version = 2; }) && refuses([](Request& bad) { bad.struct_size = 8; }), "another version or layout");
    CHECK(refuses([](Request& bad) { bad.width = 2049; bad.row_bytes = 2049 * 4; }) && refuses([](Request& bad) { bad.height = 0; }), "the size of the picture");
    CHECK(refuses([](Request& bad) { bad.row_bytes = 255; }) && refuses([](Request& bad) { bad.pixels = nullptr; }), "the pixels");
    CHECK(refuses([](Request& bad) { bad.pixel_format = SONY2FUJI_PIXEL_RGBA16; }), "16-bit pixels");
    const std::string longName(257, 'x');
    CHECK(refuses([&](Request& bad) { bad.ai_device = longName.c_str(); }), "an endless device name");
    CHECK(sony2fuji_object_session_open(nullptr, &session, &result) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
          sony2fuji_object_session_open(&request, nullptr, &result) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
          sony2fuji_object_session_open(&request, &session, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "missing pointers");
    request.is_cancelled = [](void* context) -> int32_t { return *static_cast<int*>(context); };
    int cancel = 1;
    request.cancel_context = &cancel;
    CHECK(sony2fuji_object_session_open(&request, &session, &result) == SONY2FUJI_STATUS_OK && !session && result.outcome == SONY2FUJI_SUBJECT_CANCELLED, "cancelled");
    sony2fuji_object_session_idle(nullptr);
    sony2fuji_object_session_close(nullptr);
    sony2fuji_object_result_release(nullptr);
}

void testCSession() {
    const TestPicture picture = scene();
    FakeApp app;
    auto* session = new sony2fuji_object_session{app.open(picture)};
    const Point on = red(picture), off = hair(picture, false);
    std::vector<sony2fuji_object_point> points{{on.x, on.y, 1}, {off.x, off.y, 0}};
    sony2fuji_object_prompt_v1 prompt{};
    prompt.version = SONY2FUJI_OBJECT_MASK_VERSION;
    prompt.struct_size = sizeof(prompt);
    prompt.points = points.data();
    prompt.point_count = 1;
    sony2fuji_object_refine_options_v1 options{};
    options.version = SONY2FUJI_OBJECT_MASK_VERSION;
    options.struct_size = sizeof(options);
    options.fine_model_directories[SONY2FUJI_SUBJECT_FINE] = "1024";
    options.fine_level = SONY2FUJI_SUBJECT_FINE;
    options.free_pixels = options.free_chars = 100000000;
    sony2fuji_object_result_v1 result{};

    const Result expected = FakeApp().open(picture)->refine({std::nullopt, {on}}, kGenerous, kNever);
    CHECK(sony2fuji_object_session_refine(session, &prompt, &options, &result) == SONY2FUJI_STATUS_OK && result.outcome == SONY2FUJI_SUBJECT_OK, "refines");
    REQUIRE(result.data && result.source && result.pixels, "and gives a mask");
    CHECK(result.data == expected.mask.data && result.source == std::string("sam2.1-small/object/1;edge=birefnet-1024") && result.edge == SONY2FUJI_OBJECT_EDGE_FINE &&
          result.width == expected.mask.width && result.height == expected.mask.height, "the same as the session");
    CHECK(std::equal(std::begin(result.rect), std::end(result.rect), std::begin(expected.mask.rect)) &&
          std::equal(expected.mask.pixels.begin(), expected.mask.pixels.end(), result.pixels), "with its place and its pixels");
    sony2fuji_object_result_release(&result);
    CHECK(!result.data && !result.pixels && result.width == 0, "released");

    prompt.has_box = 1;
    const Box box = picture.box(280, 180, 720, 620);
    const float corners[4]{box.x0, box.y0, box.x1, box.y1};
    std::copy(std::begin(corners), std::end(corners), prompt.box);
    prompt.point_count = 2;
    app.model->questions.clear();
    CHECK(sony2fuji_object_session_select(session, &prompt, &result) == SONY2FUJI_STATUS_OK && result.outcome == SONY2FUJI_SUBJECT_OK, "a box and two points");
    CHECK(app.model->questions.size() == 3 && app.model->questions[2].labels[2] == 1.0f && app.model->questions[2].labels[3] == 0.0f, "all of them arrive");
    sony2fuji_object_result_release(&result);

    const auto refuses = [&](const std::function<void(sony2fuji_object_prompt_v1&)>& change) {
        auto bad = prompt;
        change(bad);
        result.width = 7;
        const bool select = sony2fuji_object_session_select(session, &bad, &result) == SONY2FUJI_STATUS_INVALID_ARGUMENT && result.width == 0;
        return select && sony2fuji_object_session_refine(session, &bad, &options, &result) == SONY2FUJI_STATUS_INVALID_ARGUMENT;
    };
    using Prompted = sony2fuji_object_prompt_v1;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    app.model->questions.clear();
    CHECK(refuses([](Prompted& bad) { bad.version = 2; }) && refuses([](Prompted& bad) { bad.struct_size = 8; }), "another version or layout");
    CHECK(refuses([](Prompted& bad) { bad.box[0] = -0.1f; }) && refuses([=](Prompted& bad) { bad.box[2] = nan; }) &&
          refuses([](Prompted& bad) { std::swap(bad.box[0], bad.box[2]); }) && refuses([](Prompted& bad) { std::swap(bad.box[1], bad.box[3]); }), "a bad box");
    CHECK(refuses([](Prompted& bad) { bad.points = nullptr; }), "points that are not there");
    CHECK(refuses([](Prompted& bad) { bad.has_box = 0; bad.point_count = 0; }), "nothing at all");
    for (const float value : {-0.01f, 1.01f, nan, std::numeric_limits<float>::infinity()}) {
        points[1].y = value;
        CHECK(refuses([](Prompted&) {}), "a point outside the picture");
    }
    points[1].y = off.y;
    points[0].add = 0;
    CHECK(refuses([](Prompted& bad) { bad.has_box = 0; }), "removed points alone");
    points.assign(31, {0.5f, 0.5f, 1});
    CHECK(refuses([&](Prompted& bad) { bad.points = points.data(); bad.point_count = 31; }) &&
          refuses([&](Prompted& bad) { bad.points = points.data(); bad.point_count = UINT32_MAX; }), "31 points, or a count that is no count");
    prompt.points = points.data();
    prompt.point_count = 30;
    CHECK(!refuses([](Prompted&) {}), "30 are fine");
    sony2fuji_object_result_release(&result);
    prompt.point_count = 0;
    auto wrong = options;
    wrong.fine_level = static_cast<sony2fuji_subject_level>(3);
    CHECK(sony2fuji_object_session_refine(session, &prompt, &wrong, &result) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "an unknown level");
    wrong = options;
    wrong.version = 0;
    CHECK(sony2fuji_object_session_refine(session, &prompt, &wrong, &result) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
          sony2fuji_object_session_refine(session, &prompt, nullptr, &result) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "or options of another version");
    CHECK(sony2fuji_object_session_select(nullptr, &prompt, &result) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
          sony2fuji_object_session_select(session, nullptr, &result) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
          sony2fuji_object_session_select(session, &prompt, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "missing pointers");

    prompt.is_cancelled = [](void* context) -> int32_t { return *static_cast<int*>(context); };
    int cancel = 1;
    prompt.cancel_context = &cancel;
    CHECK(sony2fuji_object_session_select(session, &prompt, &result) == SONY2FUJI_STATUS_OK && result.outcome == SONY2FUJI_SUBJECT_CANCELLED && !result.data, "cancelled");
    CHECK(sony2fuji_object_session_refine(session, &prompt, &options, &result) == SONY2FUJI_STATUS_OK && result.outcome == SONY2FUJI_SUBJECT_CANCELLED && !result.data, "while refining too");
    cancel = 0;
    prompt.box[0] = 0.01f;
    app.model->beforeDecode = [](const auto&) -> ObjectRun { throw std::bad_alloc(); };
    CHECK(sony2fuji_object_session_select(session, &prompt, &result) == SONY2FUJI_STATUS_OK && result.outcome == SONY2FUJI_SUBJECT_OUT_OF_MEMORY, "no exception leaves the interface");
    app.model->beforeDecode = [](const auto&) -> ObjectRun { throw std::runtime_error("unexpected"); };
    CHECK(sony2fuji_object_session_select(session, &prompt, &result) == SONY2FUJI_STATUS_OK && result.outcome == SONY2FUJI_SUBJECT_FAILED, "whatever it is");
    app.model->beforeDecode = [](const auto&) { return ObjectRun{SubjectRunStatus::Failed, "device lost"}; };
    CHECK(sony2fuji_object_session_select(session, &prompt, &result) == SONY2FUJI_STATUS_OK && result.message == std::string("device lost"), "the reason is there for the log");
    sony2fuji_object_result_release(&result);
    app.model->releases = 0;
    sony2fuji_object_session_idle(session);
    CHECK(app.model->releases == 1, "idle releases the model");
    sony2fuji_object_session_close(session);
}

// 计数替身：核查常驻精细网络的装载次数、全部释放点、显存余量门槛、安卓行为与显存礼让。
void testResidentFineModel() {
    struct FakeFineGraph {
        ai::FineNetworkKey key;
        int* liveCount = nullptr;
        FakeFineGraph(ai::FineNetworkKey k, int* live) : key(std::move(k)), liveCount(live) { ++(*liveCount); }
        ~FakeFineGraph() { --(*liveCount); }
    };

    const auto defaultClassify = [](const std::string&) { return SubjectRunStatus::Failed; };

    // 1. 直接验证 FineNetworkCache：以 (path, inputSize, device) 为唯一键；切换任一字段先释放旧实例再装载；
    //    失败/礼让均立刻丢弃，被叫停的留着；运行中收到礼让则在跑完后立刻释放。
    {
        int loads = 0, runs = 0, live = 0, maxLive = 0;
        auto cache = ai::FineNetworkCache<FakeFineGraph>::create();
        const auto load = [&](const ai::FineNetworkKey& key) {
            ++loads;
            auto g = std::make_unique<FakeFineGraph>(key, &live);
            maxLive = std::max(maxLive, live);
            return g;
        };
        const auto okExec = [&](FakeFineGraph& g, const std::function<void(float*)>& fill, const std::function<bool()>&) {
            ++runs;
            const size_t pixels = size_t(g.key.inputSize) * g.key.inputSize;
            std::vector<float> input(3u * pixels, 0.0f);
            fill(input.data());
            return ai::SubjectRun{SubjectRunStatus::Ok, std::vector<float>(pixels, 1.0f), {}};
        };
        const auto noopFill = [](float*) {};

        const ai::FineNetworkKey k1{"/m/1024.onnx", 1024, "gpu-a"};
        CHECK(cache->run(k1, noopFill, kNever, load, okExec, defaultClassify).status == SubjectRunStatus::Ok, "first run loads");
        CHECK(loads == 1 && runs == 1 && live == 1 && cache->loaded(), "fine network stays loaded after first run");
        CHECK(cache->run(k1, noopFill, kNever, load, okExec, defaultClassify).status == SubjectRunStatus::Ok, "second run reuses");
        CHECK(loads == 1 && runs == 2 && live == 1, "same (path, size, device) key does not reload");

        // 切换 path / inputSize / device 均先销毁旧实例再装新实例，绝不同时占两份显存。
        const ai::FineNetworkKey kPath{"/m/1024-b.onnx", 1024, "gpu-a"};
        CHECK(cache->run(kPath, noopFill, kNever, load, okExec, defaultClassify).status == SubjectRunStatus::Ok, "path change reloads");
        CHECK(loads == 2 && live == 1 && maxLive == 1, "path change replaces without holding two graphs");

        const ai::FineNetworkKey kSize{"/m/1024-b.onnx", 768, "gpu-a"};
        CHECK(cache->run(kSize, noopFill, kNever, load, okExec, defaultClassify).status == SubjectRunStatus::Ok, "size change reloads");
        CHECK(loads == 3 && live == 1 && maxLive == 1, "input size change replaces without holding two graphs");

        const ai::FineNetworkKey kDev{"/m/1024-b.onnx", 768, "gpu-b"};
        CHECK(cache->run(kDev, noopFill, kNever, load, okExec, defaultClassify).status == SubjectRunStatus::Ok, "device change reloads");
        CHECK(loads == 4 && live == 1 && maxLive == 1, "device change replaces without holding two graphs");

        // 运行失败（如设备丢失/驱动重置）立刻丢弃，下次重新装载并恢复正常。
        const auto failExec = [&](FakeFineGraph&, const std::function<void(float*)>&, const std::function<bool()>&) {
            return ai::SubjectRun{SubjectRunStatus::Failed, {}, "device lost"};
        };
        CHECK(cache->run(kDev, noopFill, kNever, load, failExec, defaultClassify).status == SubjectRunStatus::Failed, "failure reported");
        CHECK(live == 0 && !cache->loaded(), "failed run drops the cached network");
        CHECK(cache->run(kDev, noopFill, kNever, load, okExec, defaultClassify).status == SubjectRunStatus::Ok && loads == 5 && live == 1,
              "next run reloads cleanly after device loss");

        // 中途取消（即使底层推理返回 Ok，只要 shouldStop 为真也必须报 Stopped）：结果不要，网络留着。
        std::atomic<bool> cancel{false};
        const auto cancelDuringExec = [&](FakeFineGraph& g, const std::function<void(float*)>& fill, const std::function<bool()>& stop) {
            cancel = true;
            CHECK(stop(), "cancel flag observed during execution");
            return okExec(g, fill, stop);
        };
        CHECK(cache->run(kDev, noopFill, [&] { return cancel.load(); }, load, cancelDuringExec, defaultClassify).status == SubjectRunStatus::Stopped,
              "cancelled run reports Stopped");
        const auto stoppedExec = [](FakeFineGraph&, const std::function<void(float*)>&, const std::function<bool()>&) {
            return ai::SubjectRun{SubjectRunStatus::Stopped, {}, "terminated"};
        };
        CHECK(cache->run(kDev, noopFill, kNever, load, stoppedExec, defaultClassify).status == SubjectRunStatus::Stopped, "stopped run reports Stopped");
        CHECK(cache->run(kDev, noopFill, kNever, load, okExec, defaultClassify).status == SubjectRunStatus::Ok && loads == 5 && live == 1,
              "a stopped run does not cost a reload");

        // 空闲时收到外部显存礼让请求：立刻释放；运行中收到礼让：绝不中途销毁，跑完立刻释放。
        CHECK(requestGpuMemoryYield() && live == 0 && !cache->loaded(), "idle yield releases the resident network");
        CHECK(!requestGpuMemoryYield(), "second yield is a no-op when already empty");
        CHECK(cache->run(kDev, noopFill, kNever, load, okExec, defaultClassify).status == SubjectRunStatus::Ok && loads == 6 && live == 1,
              "reloads after yield");

        const auto yieldWhileBusy = [&](FakeFineGraph& g, const std::function<void(float*)>& fill, const std::function<bool()>& stop) {
            CHECK(!requestGpuMemoryYield(), "yield during active run does not destroy in-flight graph");
            CHECK(live == 1, "graph stays alive while running");
            return okExec(g, fill, stop);
        };
        CHECK(cache->run(kDev, noopFill, kNever, load, yieldWhileBusy, defaultClassify).status == SubjectRunStatus::Ok, "in-flight run finishes");
        CHECK(live == 0 && !cache->loaded(), "graph is dropped as soon as in-flight run finishes after yield");

        const int loadsBefore = loads;
        for (int i = 0; i < 2; ++i) CHECK(cache->run(kDev, noopFill, kNever, load, okExec, defaultClassify).status == SubjectRunStatus::Ok, "runs after the yield");
        CHECK(loads == loadsBefore + 1 && live == 1, "a yield during a run counts for that run only");

        // ONNX Runtime 的失败以异常出来，同样不能再用。
        const auto throwExec = [](FakeFineGraph&, const std::function<void(float*)>&, const std::function<bool()>&) -> ai::SubjectRun {
            throw std::runtime_error("device removed");
        };
        CHECK(cache->run(kDev, noopFill, kNever, load, throwExec, defaultClassify).status == SubjectRunStatus::Failed && live == 0 && !cache->loaded(),
              "a run that throws drops the cached network");
    }

    // 2. 通过 Session 端到端验证：装入次数、全部释放点、显存门槛（峰值 + 编码器 + 1 GiB）、Linux 核显（无数值）与安卓。
    const TestPicture picture = scene();
    const Prompt click{std::nullopt, {red(picture)}};
    const Prompt clickHair{std::nullopt, {red(picture), hair(picture)}};

    struct CountingSessionHarness {
        FakeApp app;
        std::shared_ptr<ai::FineNetworkCache<FakeFineGraph>> cache = ai::FineNetworkCache<FakeFineGraph>::create();
        int loads = 0, runs = 0, live = 0, maxLive = 0;
        std::string device = "gpu-0";
        std::function<ai::SubjectRun(int, std::vector<float>&, const std::function<bool()>&)> execOverride;
        std::function<void()> whileLoading;

        Runtime runtime() {
            Runtime out = app.runtime();
            auto sharedCache = cache;
            out.networks.runFineModel = [this, sharedCache](const std::string& path, int size,
                                                            const std::function<void(float*)>& fillInput,
                                                            const std::function<bool()>& stop) {
                const ai::FineNetworkKey key{path, size, device};
                return sharedCache->run(
                    key, fillInput, stop,
                    [this](const ai::FineNetworkKey& wanted) {
                        ++loads;
                        if (whileLoading) whileLoading();
                        auto g = std::make_unique<FakeFineGraph>(wanted, &live);
                        maxLive = std::max(maxLive, live);
                        return g;
                    },
                    [this](FakeFineGraph& g, const std::function<void(float*)>& fill, const std::function<bool()>& stopCheck) {
                        ++runs;
                        app.levels.push_back(g.key.inputSize);
                        std::vector<float> input(size_t(g.key.inputSize) * g.key.inputSize * 3);
                        fill(input.data());
                        return execOverride ? execOverride(g.key.inputSize, input, stopCheck)
                                            : app.fine(g.key.inputSize, input, stopCheck);
                    },
                    [](const std::string&) { return SubjectRunStatus::Failed; });
            };
            out.networks.releaseFineModel = [sharedCache] { (void)sharedCache->release(); };
            out.networks.fineModelLoaded = [this, sharedCache](const std::string& path, int size) { return sharedCache->holds({path, size, device}); };
            auto baseRelease = out.networks.release;
            out.networks.release = [baseRelease, sharedCache] {
                (void)sharedCache->release();
                baseRelease();
            };
            out.hardware.run = [runFine = out.networks.runFineModel](
                                   const std::string& path, int size, const std::string&,
                                   const std::function<void(float*)>& fillInput,
                                   const std::function<bool()>& stop) {
                return runFine(path, size, fillInput, stop);
            };
            return out;
        }

        std::unique_ptr<Session> open(const TestPicture& pic) {
            OpenRequest req;
            req.picture = pic.view();
            req.modelDirectory = "model";
            req.device = device;
            Result opened;
            auto s = Session::open(req, runtime(), opened);
            REQUIRE(s && opened.outcome == Outcome::Ok, "counting session opens");
            return s;
        }
    };

    // 2a. 显存充裕（16 GB）：连续三次精修只装 1 次，输出逐字节一致；切档位先放旧再装新；idle / close 释放。
    {
        CountingSessionHarness h;
        h.app.available = 16000 * kMiB;
        auto session = h.open(picture);
        const Result r1 = session->refine(click, kGenerous, kNever);
        CHECK(r1.outcome == Outcome::Ok && r1.edge == Edge::Fine && h.loads == 1 && h.runs == 1 && h.live == 1,
              "first refine loads fine model once and keeps it");
        const Result r2 = session->refine(click, kGenerous, kNever);
        CHECK(sameMask(r1, r2) && h.loads == 1 && h.runs == 2 && h.live == 1,
              "second refine reuses resident fine model with byte-identical output");
        const Result r3 = session->refine(clickHair, kGenerous, kNever);
        CHECK(r3.outcome == Outcome::Ok && h.loads == 1 && h.runs == 3 && h.live == 1,
              "third refine with updated prompt still reuses resident fine model");

        // 切换档位（1024 -> 768）：键变化释放旧模型并重新装载。
        RefineOptions opt768 = kGenerous;
        opt768.fineLevel = Level::Balanced;
        CHECK(session->refine(click, opt768, kNever).source == "sam2.1-small/object/1;edge=birefnet-768", "switches to 768");
        CHECK(h.loads == 2 && h.live == 1 && h.maxLive == 1, "level switch replaces fine model cleanly");

        // idle() 释放；再次 refine 重新装载。
        session->idle();
        CHECK(h.live == 0 && !h.cache->loaded(), "idle releases the resident fine model");
        CHECK(session->refine(click, kGenerous, kNever).outcome == Outcome::Ok && h.loads == 3 && h.live == 1,
              "refine after idle reloads fine model");

        // 失败（设备丢失）释放，下次 refine 重新装载恢复。
        RefineOptions only1024 = kGenerous;
        only1024.fineModelDirectories = {"", "", "1024"};
        h.execOverride = [](int, std::vector<float>&, const auto&) {
            return ai::SubjectRun{SubjectRunStatus::Failed, {}, "device lost"};
        };
        (void)session->refine(click, only1024, kNever);
        CHECK(h.live == 0 && !h.cache->loaded(), "failed refine releases resident fine model");
        h.execOverride = nullptr;
        CHECK(sameMask(session->refine(click, kGenerous, kNever), r1) && h.loads == 4 && h.live == 1,
              "recovers and reloads after device loss");

        // 中途取消不释放，下次 refine 接着用。
        std::atomic<bool> cancel{false};
        h.execOverride = [&](int size, std::vector<float>& input, const std::function<bool()>& stop) {
            cancel = true;
            return h.app.fine(size, input, stop);
        };
        CHECK(session->refine(click, kGenerous, [&] { return cancel.load(); }).outcome == Outcome::Cancelled, "cancelled refine");
        h.execOverride = nullptr;
        CHECK(sameMask(session->refine(click, kGenerous, kNever), r1) && h.loads == 4 && h.live == 1,
              "a cancelled refine does not cost a reload");

        // 下一步显存吃紧（不足 1024 档峰值）：释放旧常驻模型并降档，降档后因仍不满足常驻门槛不保留。
        h.app.available = 3000 * kMiB;
        const Result stepped = session->refine(click, kGenerous, kNever);
        CHECK(stepped.source == "sam2.1-small/object/1;edge=birefnet-768" && h.live == 0,
              "low VRAM releases old model, steps down, and does not keep");

        // 恢复 16 GB 重新驻留，然后清空精细模型目录：releaseFineModel 生效。
        h.app.available = 16000 * kMiB;
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.live == 1, "reloaded with room");
        RefineOptions noFine = kGenerous;
        noFine.fineModelDirectories = {};
        CHECK(session->refine(click, noFine, kNever).edge == Edge::Sam && h.live == 0,
              "clearing fine model directories releases resident fine model");

        // 重新驻留后，外部显存礼让（模拟 AI 降噪/导出）释放空闲精细模型。
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.live == 1, "resident before yield");
        CHECK(requestGpuMemoryYield() && h.live == 0, "external GPU memory yield releases resident fine model");

        // 重新驻留后关闭会话：和产品里一样，模型只归会话所有，会话没了它就没了。
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.live == 1, "resident before close");
        h.cache.reset();
        session.reset();
        CHECK(h.live == 0, "closing session releases resident fine model");
    }

    // 2b. 显存余量精确门槛（走桌面端 availableBytes，liveAvailableBytes 为空）：
    //     peakBytes(3700 MiB) + encodeBytes(2000 MiB) + 1024 MiB = 6724 MiB。
    {
        constexpr uint64_t kKeep1024 = 3700 * kMiB + 2000 * kMiB + 1024 * kMiB;
        CountingSessionHarness h;
        std::optional<uint64_t> desktopVram = kKeep1024 - 1;
        h.app.available = std::nullopt;
        Runtime rt = h.runtime();
        rt.hardware.availableBytes = [&](const std::string&) { return desktopVram; };
        OpenRequest req;
        req.picture = picture.view();
        req.modelDirectory = "model";
        req.device = h.device;
        Result opened;
        auto session = Session::open(req, std::move(rt), opened);
        REQUIRE(session && opened.outcome == Outcome::Ok, "desktop VRAM session opens");
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.loads == 1 && h.live == 0,
              "1 byte below threshold does not keep fine model");
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.loads == 2 && h.live == 0,
              "reloads on every refine when below threshold");

        desktopVram = kKeep1024;
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.loads == 3 && h.live == 1,
              "at exact threshold keeps fine model");
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.loads == 3 && h.live == 1,
              "reuses resident fine model at exact threshold");

        // 查不到显存数值（如 Linux 集成显卡 availableBytes = nullopt）：绝不保留。
        desktopVram = std::nullopt;
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.loads == 4 && h.live == 0,
              "unknown VRAM (integrated GPU) does not keep the fine model");
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.loads == 5 && h.live == 0,
              "unknown VRAM reloads on every refine");
    }

    // Windows 的余量是实时的，装好以后就少掉模型占的那份（4090 D 实测约等于峰值）。预算 7100 MiB（8 GB 卡）装载前够 6724，
    //      所以要留住；只看装好以后的 3400 MiB 就会每次都放掉。
    {
        CountingSessionHarness h;
        int64_t budget = 7100;
        Runtime rt = h.runtime();
        rt.hardware.liveAvailableBytes = [] { return std::optional<uint64_t>(); };
        rt.hardware.availableBytes = [&](const std::string&) {
            int64_t held = 0;
            for (const Level level : {Level::Fast, Level::Balanced, Level::Fine}) {
                const auto& spec = subject::spec(level);
                if (h.cache->holds({std::to_string(spec.inputSize), spec.inputSize, h.device})) held = int64_t(spec.peakBytes / kMiB);
            }
            return std::optional<uint64_t>(uint64_t(std::max<int64_t>(0, budget - held)) * kMiB);
        };
        OpenRequest req;
        req.picture = picture.view();
        req.modelDirectory = "model";
        req.device = h.device;
        Result opened;
        auto session = Session::open(req, std::move(rt), opened);
        REQUIRE(session && opened.outcome == Outcome::Ok, "live budget session opens");
        for (int i = 0; i < 3; ++i) CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine, "refines on a live budget");
        CHECK(h.loads == 1 && h.live == 1, "the loaded model is not counted twice against a live budget");
        RefineOptions opt768 = kGenerous;
        opt768.fineLevel = Level::Balanced;
        (void)session->refine(click, opt768, kNever);
        CHECK(h.loads == 2 && h.live == 1, "the model of another level is given back before the room is measured");
        (void)session->refine(click, kGenerous, kNever);
        CHECK(h.loads == 3 && h.live == 1, "and the other way round");
        budget = 6723;  // 别的程序拿走了显存
        CHECK(session->refine(click, kGenerous, kNever).source == "sam2.1-small/object/1;edge=birefnet-1024" && h.live == 0,
              "the kept model gives way when the live budget shrinks, without a lower level");
    }

    // 装载停不下来（Windows 约 2.4 秒），期间又点了一下：装好的模型留给下一次，没有余量的卡照样放掉。
    for (const bool room : {true, false}) {
        CountingSessionHarness h;
        h.app.available = (room ? 16000 : 6000) * kMiB;
        auto session = h.open(picture);
        std::atomic<bool> cancel{false};
        h.whileLoading = [&] { cancel = true; };
        CHECK(session->refine(click, kGenerous, [&] { return cancel.load(); }).outcome == Outcome::Cancelled && h.runs == 0, "cancelled while loading");
        CHECK(h.live == (room ? 1 : 0), room ? "a model that was loaded but never ran is kept" : "but not without room");
        h.whileLoading = nullptr;
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.loads == (room ? 1 : 2), "the next refine uses it");
    }

    // 显存不够看照片或修边时，先请别处（如另一个窗口的常驻模型）让出来；让出来了就不必省着跑，也不降档。
    {
        FakeApp app;
        app.savingBytes = 1600 * kMiB;
        app.available = 1700 * kMiB;
        const uint64_t token = registerGpuMemoryYieldCallback([&app] {
            app.available = 16000 * kMiB;
            return true;
        });
        auto session = app.open(picture);
        CHECK(app.model->encodes == std::vector<bool>{false}, "reading the picture asks for memory before it saves memory");
        app.available = 3000 * kMiB;
        CHECK(session->refine(click, kGenerous, kNever).source == "sam2.1-small/object/1;edge=birefnet-1024", "refining asks for memory before it steps down");
        unregisterGpuMemoryYieldCallback(token);
    }

    // 别的线程在装载期间来要显存：马上返回，不等装载；跑完再放。
    {
        CountingSessionHarness h;
        auto session = h.open(picture);
        std::future<bool> asked;
        h.whileLoading = [&] {
            asked = std::async(std::launch::async, [] { return requestGpuMemoryYield(); });
            CHECK(asked.wait_for(std::chrono::seconds(5)) == std::future_status::ready, "asking for memory does not wait for the load");
        };
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && !asked.get(), "the refine finishes, nothing was freed under it");
        CHECK(h.live == 0, "and the model is given back after the run");
    }

    // 要显存的时候连抄名单的内存都没有：回答“没放掉”，不能让程序退出。
    {
        struct ThrowsWhenCopied {
            std::shared_ptr<bool> armed = std::make_shared<bool>(false);
            ThrowsWhenCopied() = default;
            ThrowsWhenCopied(const ThrowsWhenCopied& other) : armed(other.armed) { if (*armed) throw std::bad_alloc(); }
            bool operator()() const { return true; }
        };
        ThrowsWhenCopied callback;
        const uint64_t token = registerGpuMemoryYieldCallback(callback);
        *callback.armed = true;
        CHECK(!requestGpuMemoryYield(), "asking for memory survives a failed allocation");
        *callback.armed = false;
        CHECK(requestGpuMemoryYield(), "and works again afterwards");
        unregisterGpuMemoryYieldCallback(token);
    }

    // 2c. 安卓（releaseBeforeLargeModels == true）：即使显存余量充足也绝不保留。
    {
        CountingSessionHarness h;
        h.app.available = 16000 * kMiB;
        h.app.releaseFirst = true;
        auto session = h.open(picture);
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.loads == 1 && h.live == 0,
              "Android never keeps fine model even with abundant memory");
        CHECK(session->refine(click, kGenerous, kNever).edge == Edge::Fine && h.loads == 2 && h.live == 0,
              "Android reloads fine model on every refine as today");
    }
}

}

TEST_MAIN(
    testPictureAndPromptReachTheModel();
    testPointsBuildOnEachOther();
    testSamePromptSameAnswer();
    testCancel();
    testRefine();
    testAppleInstances();
    testObjectCutOffByThePicture();
    testSmallObject();
    testBoxedSmallObjectBesideALargeOne();
    testStorageLimits();
    testFailures();
    testModelFiles();
    testCOpen();
    testCSession();
    testResidentFineModel();
)

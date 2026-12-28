#include "tests/test_harness.h"

#include "backends/ai/linux/linux_ai_device.h"
#include "base/gpu_memory_budget.h"
#include "domain/effects/raster_mask_codec.h"
#include "pipeline/sdr/subject_mask_detector.h"
#include "sony2fuji/ffi/sony2fuji_subject_mask.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#define CHECK(condition, message) rawlab::test::check((condition), (message), __FILE__, __LINE__)
#define REQUIRE(condition, message) rawlab::test::require((condition), (message), __FILE__, __LINE__)

namespace {

using namespace sony2fuji;
using namespace sony2fuji::subject;
using ai::SubjectRun;
using ai::SubjectRunStatus;

constexpr LevelSet kAll{true, true, true};

struct TestPicture {
    uint32_t width, height;
    std::vector<uint8_t> rgba;
    TestPicture(uint32_t w, uint32_t h) : width(w), height(h), rgba(size_t(w) * h * 4, 0) {}
    void fill(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, int channel) {
        for (uint32_t y = y0; y < y1; ++y)
            for (uint32_t x = x0; x < x1; ++x) rgba[(size_t(y) * width + x) * 4 + channel] = 255;
    }
    Picture view() const { return {rgba.data(), width, height, size_t(width) * 4, 4, false}; }
};

// 替身：把输入的红色当成主体，用来核对整条路径的坐标、通道顺序和归一化。
SubjectRun redIsSubject(int size, const std::function<void(float*)>& fillInput) {
    const size_t count = size_t(size) * size;
    std::vector<float> input(count * 3);
    fillInput(input.data());
    SubjectRun run;
    run.status = SubjectRunStatus::Ok;
    run.mask.resize(count);
    for (size_t i = 0; i < count; ++i) run.mask[i] = std::clamp(input[i] * 0.229f + 0.485f, 0.0f, 1.0f);
    return run;
}

struct FakeHardware {
    std::vector<int> sizes;            // 依次跑了哪些边长
    std::vector<std::string> devices;  // 依次问了哪块显卡
    std::optional<uint64_t> available = 16000 * kMiB;
    std::function<SubjectRun(int, const std::function<void(float*)>&, const std::function<bool()>&)> run =
        [](int size, const auto& fillInput, const auto&) { return redIsSubject(size, fillInput); };

    Runtime runtime() {
        Runtime out;
        out.gpuAvailable = [] { return true; };
        out.deviceProblem = [this](const std::string& device) {
            devices.push_back("check " + device);
            return std::string();
        };
        out.availableBytes = [this](const std::string& device) {
            devices.push_back("memory " + device);
            return available;
        };
        out.liveAvailableBytes = [this] { return available; };
        out.modelPath = [](const std::string& directory, int) { return directory; };
        out.run = [this](const std::string&, int size, const std::string& device, const auto& fillInput, const auto& shouldStop) {
            sizes.push_back(size);
            devices.push_back("run " + device);
            return run(size, fillInput, shouldStop);
        };
        return out;
    }
};

DetectRequest requestFor(const TestPicture& picture, Level level = Level::Fast) {
    DetectRequest request;
    request.picture = picture.view();
    request.level = level;
    request.modelDirectories = {"a", "b", "c"};
    return request;
}

std::vector<uint8_t> decoded(const DetectResult& result) {
    const auto image = decodeRasterMask(result.width, result.height, result.data);
    REQUIRE(image != nullptr, "the mask decodes with the reported size");
    return image->pixels;
}

void testLevelPolicy() {
    const auto choose = [](Level level, LevelSet installed, std::optional<uint64_t> mib) {
        return chooseLevel(level, installed, mib ? std::optional<uint64_t>(*mib * kMiB) : std::nullopt);
    };
    using Kind = LevelChoice::Kind;
    const auto fine = choose(Level::Fine, kAll, 8000);
    CHECK(fine.kind == Kind::Run && fine.level == Level::Fine, "enough memory keeps the requested level");
    const auto balanced = choose(Level::Fine, kAll, 3000);
    CHECK(balanced.kind == Kind::Run && balanced.level == Level::Balanced, "3 GB steps down from 1024 to 768");
    const auto fast = choose(Level::Balanced, kAll, 2000);
    CHECK(fast.kind == Kind::Run && fast.level == Level::Fast, "2 GB steps down to 512");
    CHECK(choose(Level::Fine, kAll, 800).kind == Kind::OutOfMemory, "below 512 there is nothing to run");
    CHECK(choose(Level::Fine, kAll, 0).kind == Kind::OutOfMemory, "zero is a real value, not unknown");
    const auto unknown = choose(Level::Fine, kAll, std::nullopt);
    CHECK(unknown.kind == Kind::Run && unknown.level == Level::Fine, "unknown memory tries the requested level");
    const auto requested = choose(Level::Balanced, {true, false, true}, 8000);
    CHECK(requested.kind == Kind::ModelMissing && requested.level == Level::Balanced,
          "a missing model is reported instead of silently using another level");
    const auto smaller = choose(Level::Fine, {false, false, true}, 2000);
    CHECK(smaller.kind == Kind::ModelMissing && smaller.level == Level::Fast, "names the level that would fit");
}

void testInputScalingMatchesTraining() {
    // 期望值来自 Pillow 对 8 位图的 BILINEAR 缩放，模型就是按它训练的。横竖两步各取整一次，
    // 只在最后取整会得到 85 和 142，而不是 86 和 143。
    const uint8_t gray[5][7] = {{193, 88, 107, 214, 72, 3, 249}, {66, 100, 113, 251, 27, 99, 234}, {105, 76, 30, 177, 239, 105, 31},
                                {25, 113, 208, 253, 111, 134, 115}, {157, 205, 135, 23, 213, 228, 186}};
    std::vector<uint8_t> pixels;
    for (const auto& row : gray)
        for (uint8_t value : row) pixels.insert(pixels.end(), 3, value);
    const Picture picture{pixels.data(), 7, 5, 21, 3, false};
    std::vector<float> input(27);
    fillNetworkInput(picture, {0, 0, 7, 5}, 3, input.data());
    const float shrunk[] = {113, 141, 117, 86, 158, 116, 143, 150, 172};
    for (int i = 0; i < 9; ++i) {
        CHECK(std::abs((input[i] * 0.229f + 0.485f) * 255.0f - shrunk[i]) < 0.01f, "antialiased and rounded when shrinking");
        CHECK(std::abs((input[18 + i] * 0.225f + 0.406f) * 255.0f - shrunk[i]) < 0.01f, "blue uses its own mean");
    }
    // 恰好落在 .5 附近的和，取决于权重怎样舍入：按双精度直接算会得到 115 和 89。
    const uint8_t ties[2][8] = {{164, 140, 21, 7, 221, 192, 214, 137}, {109, 10, 183, 135, 223, 117, 94, 15}};
    const float rounded[2][3] = {{108, 114, 187}, {90, 163, 87}};
    for (int i = 0; i < 2; ++i) {
        std::vector<uint8_t> row;
        for (uint8_t value : ties[i]) row.insert(row.end(), 3, value);
        fillNetworkInput({row.data(), 8, 1, 24, 3, false}, {0, 0, 8, 1}, 3, input.data());
        for (int x = 0; x < 3; ++x)
            CHECK(std::abs((input[x] * 0.229f + 0.485f) * 255.0f - rounded[i][x]) < 0.01f, "rounds ties like Pillow");
    }
    const uint8_t line[] = {0, 0, 0, 10, 10, 10, 200, 200, 200};
    std::vector<float> wide(3 * 49);
    fillNetworkInput({line, 3, 1, 9, 3, false}, {0, 0, 3, 1}, 7, wide.data());
    const float enlarged[] = {0, 1, 6, 10, 91, 173, 200};
    for (int x = 0; x < 7; ++x)
        CHECK(std::abs((wide[21 + x] * 0.229f + 0.485f) * 255.0f - enlarged[x]) < 0.01f, "linear when enlarging");
}

void testMaskFollowsThePicture() {
    TestPicture picture(900, 600);
    picture.fill(600, 60, 780, 480, 0);  // 红：右侧偏上，横竖都不对称
    picture.fill(100, 100, 300, 500, 2);  // 蓝：通道顺序弄反就会选中它
    FakeHardware hardware;
    const auto result = detect(requestFor(picture), hardware.runtime());
    REQUIRE(result.outcome == Outcome::Ok, "finds the red rectangle");
    CHECK(result.width == 900 && result.height == 600, "keeps the aspect ratio and never enlarges the picture");
    const auto mask = decoded(result);
    const auto at = [&](uint32_t x, uint32_t y) { return mask[size_t(y) * result.width + x]; };
    CHECK(at(610, 70) > 250 && at(770, 470) > 250, "covers the rectangle corner to corner");
    CHECK(at(590, 270) < 5 && at(790, 270) < 5 && at(690, 50) < 5 && at(690, 490) < 5, "stops at its edges");
    CHECK(at(200, 300) < 5, "blue is not red");
}

void testBoxLimitsTheMask() {
    TestPicture picture(1000, 500);
    picture.fill(100, 100, 300, 400, 0);
    picture.fill(400, 100, 700, 400, 0);
    auto request = requestFor(picture);
    request.box = Box{0.45f, 0.1f, 0.9f, 0.6f};
    FakeHardware hardware;
    const auto result = detect(request, hardware.runtime());
    REQUIRE(result.outcome == Outcome::Ok, "finds what is inside the box");
    const auto mask = decoded(result);
    const auto at = [&](uint32_t x, uint32_t y) { return mask[size_t(y) * result.width + x]; };
    CHECK(at(452, 110) > 250 && at(690, 290) > 250, "keeps the position inside the box");
    CHECK(at(710, 200) < 5, "the crop is scaled back to the right width");
    CHECK(at(445, 200) == 0 && at(500, 305) == 0 && at(200, 200) == 0, "nothing outside the box");

    // 框外多带一圈环境给模型看；到图边为止。
    const Crop crop = cropFor(1000, 500, request.box);
    CHECK(crop.x == 337 && crop.width == 663 && crop.y == 0 && crop.height == 363, "25 percent margin, clamped");
    const Crop tiny = cropFor(1000, 500, Box{0.9999f, 0.9999f, 1.0f, 1.0f});
    CHECK(tiny.width >= 1 && tiny.height >= 1 && tiny.x + tiny.width <= 1000 && tiny.y + tiny.height <= 500,
          "a tiny box still has pixels");
}

void testNoSubject() {
    TestPicture picture(300, 200);
    picture.fill(0, 0, 60, 200, 0);
    FakeHardware hardware;
    auto request = requestFor(picture);
    request.box = Box{0.5f, 0.0f, 1.0f, 1.0f};
    CHECK(detect(request, hardware.runtime()).outcome == Outcome::NoSubject, "a subject outside the box does not count");
    request.box.reset();
    hardware.run = [](int size, const auto&, const auto&) {
        SubjectRun run;
        run.status = SubjectRunStatus::Ok;
        run.mask.assign(size_t(size) * size, 0.3f);
        return run;
    };
    CHECK(detect(request, hardware.runtime()).outcome == Outcome::NoSubject, "a faint haze is not a subject");
}

void testComplexMaskShrinks() {
    FakeHardware hardware;
    hardware.run = [](int size, const auto&, const auto&) {
        SubjectRun run;
        run.status = SubjectRunStatus::Ok;
        run.mask.resize(size_t(size) * size);
        uint32_t state = 7;
        for (float& value : run.mask) {
            state = state * 1664525u + 1013904223u;
            value = float(state >> 24) / 255.0f;
        }
        return run;
    };
    // 噪声压不小：2:1 的图缩到 512×256 才放得下，正方形缩到最小也放不下。
    const TestPicture wide(2048, 1024), square(2048, 2048);
    const auto smaller = detect(requestFor(wide, Level::Fine), hardware.runtime());
    REQUIRE(smaller.outcome == Outcome::Ok, "a rough outline is stored at a smaller size");
    CHECK(smaller.width == 512 && smaller.height == 256, "with the same aspect ratio");
    CHECK(smaller.data.size() <= kRasterMaskMaxDataChars, "within the length limit");
    CHECK(detect(requestFor(square, Level::Fine), hardware.runtime()).outcome == Outcome::MaskTooLarge,
          "says so when even the smallest size is too long");
}

void testStepsDownWhenMemoryRunsOut() {
    TestPicture picture(300, 200);
    picture.fill(0, 0, 150, 200, 0);
    FakeHardware failing;
    failing.run = [](int size, const auto& fillInput, const auto&) {
        if (size > 512) {
            SubjectRun run;
            run.status = SubjectRunStatus::OutOfMemory;
            run.message = "allocation failed";
            return run;
        }
        return redIsSubject(size, fillInput);
    };
    const auto result = detect(requestFor(picture, Level::Fine), failing.runtime());
    CHECK(result.outcome == Outcome::Ok && result.level == Level::Fast, "reports the level that worked");
    CHECK((failing.sizes == std::vector<int>{1024, 768, 512}), "tries every level once");

    // 运行中系统内存见底：不等分配失败，自己先停。
    FakeHardware draining;
    draining.run = [&draining](int size, const auto& fillInput, const auto& shouldStop) {
        if (size == 768) {
            draining.available = 100 * kMiB;
            SubjectRun run;
            run.status = shouldStop() ? SubjectRunStatus::Stopped : SubjectRunStatus::Failed;
            draining.available = 2000 * kMiB;
            return run;
        }
        return redIsSubject(size, fillInput);
    };
    const auto drained = detect(requestFor(picture, Level::Balanced), draining.runtime());
    CHECK(drained.outcome == Outcome::Ok && drained.level == Level::Fast, "stops early and uses the next level");

    // “选择物体”的常驻模型占着显存：先请它让出来，再决定降不降档。
    FakeHardware crowded;
    crowded.available = 3000 * kMiB;
    const uint64_t token = registerGpuMemoryYieldCallback([&crowded] {
        crowded.available = 16000 * kMiB;
        return true;
    });
    const auto freed = detect(requestFor(picture, Level::Fine), crowded.runtime());
    unregisterGpuMemoryYieldCallback(token);
    CHECK(freed.outcome == Outcome::Ok && freed.level == Level::Fine && crowded.sizes == std::vector<int>{1024},
          "asks for the memory of an idle model before it steps down");

    FakeHardware hopeless;
    hopeless.run = [](int, const auto&, const auto&) {
        SubjectRun run;
        run.status = SubjectRunStatus::OutOfMemory;
        return run;
    };
    CHECK(detect(requestFor(picture, Level::Fine), hopeless.runtime()).outcome == Outcome::OutOfMemory,
          "gives up after the smallest level");
    hopeless.sizes.clear();
    hopeless.available = 500 * kMiB;
    CHECK(detect(requestFor(picture, Level::Fine), hopeless.runtime()).outcome == Outcome::OutOfMemory && hopeless.sizes.empty(),
          "does not start when nothing fits");
}

// Android 上限制显存后真实得到的两种报错，以及提交命令时出错得到的报错（内存不够和驱动崩溃是同一句）。
constexpr const char* kInvalidBufferOnRead =
    "DualDn inference failed: ort/src/onnxruntime/core/providers/webgpu/buffer_manager.cc:669 void onnxruntime::webgpu::"
    "BufferManager::Download(CommandRecordingState &, WGPUBuffer, void *, size_t) const map_async_result.status == "
    "wgpu::MapAsyncStatus::Success was false. Failed to download data from buffer. wgpu::MapAsyncStatus value: 3, "
    "message: [Invalid Buffer (unlabeled)] is invalid due to a previous error.";
constexpr const char* kInvalidBufferInScope =
    "DualDn inference failed: WebGPU error scope failed. type=2. [Invalid Buffer (unlabeled)] is invalid due to a previous error.";
constexpr const char* kDeviceLost =
    "DualDn inference failed: Failed to download data from buffer. wgpu::MapAsyncStatus value: 4, message: [Device] is lost.";

// 边长大于 largestWorking 的档位都以这句报错失败。
FakeHardware failingAbove(int largestWorking, const std::string& error) {
    FakeHardware hardware;
    hardware.run = [largestWorking, error](int size, const auto& fillInput, const auto&) {
        if (size <= largestWorking) return redIsSubject(size, fillInput);
        SubjectRun run;
        run.status = ai::classifySubjectError(error);
        run.message = error;
        return run;
    };
    return hardware;
}

void testGpuFailuresStepDown() {
    TestPicture picture(300, 200);
    picture.fill(0, 0, 150, 200, 0);
    const auto detectFine = [&](FakeHardware& hardware) { return detect(requestFor(picture, Level::Fine), hardware.runtime()); };

    for (const char* error : {kInvalidBufferOnRead, kInvalidBufferInScope, kDeviceLost, "a text no version has used yet"}) {
        auto fineFails = failingAbove(768, error);
        const auto result = detectFine(fineFails);
        CHECK(result.outcome == Outcome::Ok && result.level == Level::Balanced, "uses the next level");
        CHECK((fineFails.sizes == std::vector<int>{1024, 768}), "after one attempt at the requested one");
        CHECK(result.message.find(error) != std::string::npos, "and still says what went wrong");
    }
    for (const char* error : {kInvalidBufferOnRead, kInvalidBufferInScope}) {
        auto nothingFits = failingAbove(0, error);
        CHECK(detectFine(nothingFits).outcome == Outcome::OutOfMemory, "GPU memory is short at every level");
    }

    for (const char* error : {"WebGPU device error(2): validation", kDeviceLost}) {
        auto alwaysFails = failingAbove(0, error);
        const auto defect = detectFine(alwaysFails);
        CHECK(defect.outcome == Outcome::Failed, "a defect at every level is reported as a failure");
        CHECK((alwaysFails.sizes == std::vector<int>{1024, 768, 512}), "after trying every level once");
        CHECK(defect.message.find("1024: ") == 0 && defect.message.find("; 512: ") != std::string::npos, "with the reason for each level");
    }

    FakeHardware damaged;
    damaged.run = [](int, const auto&, const auto&) {
        SubjectRun run;
        run.status = SubjectRunStatus::BadModel;
        run.message = "Invalid AI graph";
        return run;
    };
    const auto bad = detectFine(damaged);
    CHECK(bad.outcome == Outcome::Failed && bad.level == Level::Fine && damaged.sizes.size() == 1,
          "a damaged model is reported, not hidden behind a lower level");

    auto fineFails = failingAbove(768, kInvalidBufferOnRead);
    auto onlyFine = requestFor(picture, Level::Fine);
    onlyFine.modelDirectories = {"", "", "c"};
    const auto missing = detect(onlyFine, fineFails.runtime());
    CHECK(missing.outcome == Outcome::ModelMissing && missing.level == Level::Balanced, "names the level to download");
    CHECK(missing.message.find("1024: ") == 0, "and says why the requested one did not do");

    auto removedMeanwhile = failingAbove(768, kInvalidBufferOnRead);
    auto removed = removedMeanwhile.runtime();
    removed.modelPath = [&](const std::string& directory, int) { return removedMeanwhile.sizes.empty() ? directory : ""; };
    const auto gone = detect(requestFor(picture, Level::Fine), removed);
    CHECK(gone.outcome == Outcome::ModelMissing && gone.level == Level::Balanced && removedMeanwhile.sizes.size() == 1,
          "a model removed during the first attempt has to be downloaded again");
}

void testGpuNeedsSixteenBitFloats() {
    const auto usable = [](uint32_t vendor, uint32_t device, bool hardware, bool float16) {
        ai::LinuxVulkanDeviceInfo gpu;
        gpu.vendorId = vendor;
        gpu.deviceId = device;
        gpu.hardware = hardware;
        gpu.shaderFloat16 = float16;
        return ai::canRunSubjectModel(gpu);
    };
    CHECK(usable(0x5143, 0x43050a01, true, true), "Adreno 740");
    CHECK(!usable(0x5143, 0x43050a01, true, false), "a GPU without 16-bit floats cannot run the model");
    CHECK(!usable(0x5143, 0x43050a01, false, true), "a software renderer is too slow");
    CHECK(!usable(0x19e5, 0x10000001, true, true) && !usable(0x19e5, 0x20000001, true, true), "Dawn refuses 16-bit floats on Maleoon");
}

void testStaleMemoryHint() {
    TestPicture picture(300, 200);
    picture.fill(0, 0, 150, 200, 0);
    // 应用登记的提示停在过去的内存警告（剩 0），而整机此刻有 4.5 GB。
    FakeHardware hardware;
    auto runtime = hardware.runtime();
    runtime.availableBytes = [](const std::string&) { return std::optional<uint64_t>(0); };
    runtime.liveAvailableBytes = [] { return std::optional<uint64_t>(4500 * kMiB); };
    const auto fine = detect(requestFor(picture, Level::Fine), runtime);
    CHECK(fine.outcome == Outcome::Ok && fine.level == Level::Fine, "an old warning does not lower the level");

    // 高一档自己占满内存时，系统也会发警告；它释放之后不能再按那条警告选档位。
    auto fineFails = failingAbove(768, "Out of memory");
    runtime.run = fineFails.runtime().run;
    const auto balanced = detect(requestFor(picture, Level::Fine), runtime);
    CHECK(balanced.outcome == Outcome::Ok && balanced.level == Level::Balanced, "nor does a warning caused by the level above");

    runtime.liveAvailableBytes = [] { return std::optional<uint64_t>(2000 * kMiB); };
    CHECK(detect(requestFor(picture, Level::Fine), runtime).level == Level::Fast, "memory that is really short still does");
    runtime.liveAvailableBytes = [] { return std::optional<uint64_t>(); };
    CHECK(detect(requestFor(picture, Level::Fine), runtime).outcome == Outcome::OutOfMemory,
          "without a live value the reported one counts");
}

void testChosenDevice() {
    TestPicture picture(300, 200);
    picture.fill(0, 0, 150, 200, 0);
    using Calls = std::vector<std::string>;
    auto request = requestFor(picture, Level::Balanced);
    request.device = "pci:2";
    auto small = failingAbove(512, "Out of memory");
    auto runtime = small.runtime();
    runtime.liveAvailableBytes = [] { return std::optional<uint64_t>(); };  // 桌面没有实时值，按显卡查余量
    CHECK(detect(request, runtime).outcome == Outcome::Ok, "runs on the chosen GPU");
    CHECK((small.devices == Calls{"check pci:2", "memory pci:2", "run pci:2", "memory pci:2", "run pci:2"}),
          "whose memory decides the level, also after stepping down");

    // 选定的显卡被拔掉或没有驱动：不换一块，也不先叫用户去下载模型。
    FakeHardware unplugged;
    runtime = unplugged.runtime();
    runtime.deviceProblem = [](const std::string&) { return std::string("The selected AI GPU is missing"); };
    request.modelDirectories = {"", "", ""};
    const auto missing = detect(request, runtime);
    CHECK(missing.outcome == Outcome::Failed && missing.message == "The selected AI GPU is missing", "says why");
    CHECK(unplugged.sizes.empty(), "and never uses another GPU");
    runtime.gpuAvailable = [] { return false; };
    CHECK(detect(request, runtime).outcome == Outcome::Unsupported, "without any GPU the choice does not matter");

    FakeHardware automatic;
    runtime = automatic.runtime();
    runtime.liveAvailableBytes = [] { return std::optional<uint64_t>(); };
    CHECK(detect(requestFor(picture), runtime).outcome == Outcome::Ok, "no choice");
    CHECK((automatic.devices == Calls{"memory ", "run "}), "leaves the choice to the runtime");
}

// 像 Vision 那样出图：512×512 的蒙版先柔化再放大，图外一律当成 0。cell(列, 行) 是没淡出时的值，竖着才有变化。
std::vector<float> visionLike(uint32_t width, uint32_t height, size_t stride, const std::function<float(int)>& cell) {
    constexpr int kGrid = 512;
    constexpr double kBlur[] = {0.532, 0.2187, 0.0153};  // 中间一格，和左右第 1、2 格
    const auto sample = [&](double at, const auto& value) {
        const auto soft = [&](int i) {
            double sum = 0.0;
            for (int k = -2; k <= 2; ++k) sum += i + k < 0 || i + k >= kGrid ? 0.0 : kBlur[std::abs(k)] * value(i + k);
            return i < 0 || i >= kGrid ? 0.0 : sum;
        };
        const int first = int(std::floor(at));
        return soft(first) + (soft(first + 1) - soft(first)) * (at - first);
    };
    std::vector<float> mask(stride * height, -1.0f);
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
            mask[y * stride + x] = float(sample((x + 0.5) / width * kGrid - 0.5, [](int) { return 1.0; }) * sample((y + 0.5) / height * kGrid - 0.5, cell));
    return mask;
}

void testVisionBorderIsRestored() {
    constexpr uint32_t kWide = 700, kTall = 2048;
    static constexpr size_t kStride = kWide + 20;  // 行尾有空隙
    const auto restored = [&](const std::function<float(int)>& cell, bool restore = true) {
        std::vector<float> mask = visionLike(kWide, kTall, kStride, cell);
        if (restore) CHECK(sony2fuji_subject_restore_vision_border(mask.data(), kWide, kTall, kStride * sizeof(float)) == SONY2FUJI_STATUS_OK, "restores");
        return [mask](uint32_t x, uint32_t y) { return mask[y * kStride + x]; };
    };
    const auto everywhere = [](int) { return 1.0f; };
    const auto full = restored(everywhere), before = restored(everywhere, false);
    REQUIRE(before(350, 0) < 0.5f && before(350, 5) < 0.97f && before(0, 0) < 0.4f, "the system mask fades towards the edge of the picture");
    float lowest = 1.0f, highest = 0.0f;
    for (uint32_t y = 0; y < kTall; ++y)
        for (uint32_t x = 0; x < kWide; ++x) lowest = std::min(lowest, full(x, y)), highest = std::max(highest, full(x, y));
    CHECK(lowest > 0.995f && highest <= 1.0f, "an object cut off by the picture is full up to the edge and into the corners");
    CHECK(full(kWide, 0) == -1.0f, "padding is not touched");
    const auto hair = restored([](int) { return 0.4f; });
    CHECK(std::abs(hair(350, 0) - 0.4f) < 0.003f && std::abs(hair(350, 2047) - 0.4f) < 0.003f && hair(350, 1000) == restored([](int) { return 0.4f; }, false)(350, 1000),
          "soft parts that cross the edge stay as soft as inside");
    const auto beside = restored([](int row) { return row >= 2 && row < 510 ? 1.0f : 0.0f; });  // 离边 8 个像素
    CHECK(beside(350, 0) < 0.1f && beside(350, 2047) < 0.1f && beside(350, 14) > 0.95f, "an object that ends before the edge is not stretched to it");

    float value = 1.0f;
    CHECK(sony2fuji_subject_restore_vision_border(nullptr, 1, 1, 4) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
          sony2fuji_subject_restore_vision_border(&value, 0, 1, 4) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
          sony2fuji_subject_restore_vision_border(&value, 1, 0, 4) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
          sony2fuji_subject_restore_vision_border(&value, 2, 1, 4) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "bad arguments");
}

// 真实的硬件部分不能悄悄忽略选定的显卡；没有显卡的机器上也查得出来。
void testHardwareLooksForTheChosenDevice() {
    const Runtime runtime = hardwareRuntime();
    if (!runtime.run) {
        CHECK(!runtime.gpuAvailable(), "a build without the inference runtime finds no GPU");
        return;
    }
#if defined(__APPLE__)
    // 带 AI 的 Mac 版也编进了这一套，但它在 Mac 上没有显卡可用，拒绝的理由是平台不支持；Mac 用系统识别。
    CHECK(!runtime.gpuAvailable(), "this runtime has no GPU on a Mac");
    const auto names = [](const std::string& message) { return message.find("unavailable on this platform") != std::string::npos; };
#else
    const auto names = [](const std::string& message) { return message.find("The selected AI GPU is ") != std::string::npos; };
#endif
    CHECK(names(runtime.deviceProblem("no-such-gpu")), "checking an unknown GPU");
    CHECK(!runtime.availableBytes("no-such-gpu"), "the memory of an unknown GPU is unknown");
    const auto run = runtime.run("no-such-model.onnx", 512, "no-such-gpu", [](float*) {}, [] { return false; });
    CHECK(run.status == SubjectRunStatus::Failed && names(run.message), "nothing runs instead on another GPU");
}

void testClearFailures() {
    TestPicture picture(300, 200);
    FakeHardware hardware;
    auto request = requestFor(picture, Level::Balanced);
    request.modelDirectories = {"", "", ""};
    auto runtime = hardware.runtime();
    CHECK(detect(request, runtime).outcome == Outcome::ModelMissing, "asks for the model");
    runtime.gpuAvailable = [] { return false; };
    CHECK(detect(request, runtime).outcome == Outcome::Unsupported, "no GPU wins, so nobody downloads a useless model");
    hardware.run = [](int, const auto&, const auto&) {
        SubjectRun run;
        run.status = SubjectRunStatus::Unsupported;
        return run;
    };
    CHECK(detect(requestFor(picture, Level::Fine), hardware.runtime()).outcome == Outcome::Unsupported &&
              hardware.sizes.size() == 1,
          "a graph that needs the CPU is not retried at other levels");

    using ai::classifySubjectError;
    CHECK(classifySubjectError("This session contains graph nodes that are assigned to the default CPU EP, but fallback to "
                               "CPU EP has been explicitly disabled by the user.") == SubjectRunStatus::Unsupported, "CPU nodes");
    CHECK(classifySubjectError("Program MatMul requires f16 but the device does not support it.") ==
              SubjectRunStatus::Unsupported, "no 16-bit float");
    CHECK(classifySubjectError("WebGPU device error(3): Out of memory") == SubjectRunStatus::OutOfMemory, "WebGPU memory");
    CHECK(classifySubjectError("WebGPU device error(3): vkAllocateMemory") == SubjectRunStatus::OutOfMemory, "by error type");
    CHECK(classifySubjectError("8007000E Not enough memory resources are available") == SubjectRunStatus::OutOfMemory, "DirectML");
    CHECK(classifySubjectError("Buffer size (1073741824) exceeds the max buffer size limit (268435456).") ==
              SubjectRunStatus::OutOfMemory, "a buffer too large for this GPU needs a smaller level");
    CHECK(classifySubjectError(kInvalidBufferOnRead) == SubjectRunStatus::OutOfMemory, "a buffer that was never allocated");
    CHECK(classifySubjectError("WebGPU error scope failed. type=3. ") == SubjectRunStatus::OutOfMemory, "by error type, checked");
    CHECK(classifySubjectError("WebGPU device error(2): validation") == SubjectRunStatus::Failed, "anything else");
}

void testCancel() {
    TestPicture picture(300, 200);
    FakeHardware hardware;
    auto request = requestFor(picture);
    std::atomic<bool> cancelled{true};
    request.cancelled = [&cancelled] { return cancelled.load(); };
    CHECK(detect(request, hardware.runtime()).outcome == Outcome::Cancelled && hardware.sizes.empty(), "before it starts");

    // 第一个占着显卡，第二个在排队时取消，不用等第一个跑完。
    cancelled = false;
    std::promise<void> started, release;
    auto released = release.get_future().share();
    hardware.run = [&started, released](int, const auto&, const auto& shouldStop) {
        started.set_value();
        released.wait();
        SubjectRun run;
        run.status = shouldStop() ? SubjectRunStatus::Stopped : SubjectRunStatus::Failed;
        return run;
    };
    std::atomic<bool> firstCancelled{false};
    auto first = requestFor(picture);
    first.cancelled = [&firstCancelled] { return firstCancelled.load(); };
    const auto runtime = hardware.runtime();
    auto running = std::async(std::launch::async, [&] { return detect(first, runtime); });
    started.get_future().wait();
    FakeHardware other;
    const auto otherRuntime = other.runtime();
    auto waiting = std::async(std::launch::async, [&] { return detect(request, otherRuntime); });
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    CHECK(other.sizes.empty(), "the second request waits for its turn");
    cancelled = true;
    CHECK(waiting.wait_for(std::chrono::seconds(10)) == std::future_status::ready, "waiting can be cancelled");
    firstCancelled = true;
    release.set_value();
    CHECK(waiting.get().outcome == Outcome::Cancelled, "the queued request is cancelled");
    CHECK(running.get().outcome == Outcome::Cancelled, "the running request is cancelled");
}

sony2fuji_subject_mask_request_v1 cRequest(const TestPicture& picture) {
    sony2fuji_subject_mask_request_v1 request{};
    request.version = SONY2FUJI_SUBJECT_MASK_REQUEST_VERSION;
    request.struct_size = sizeof(request);
    request.pixels = picture.rgba.data();
    request.width = picture.width;
    request.height = picture.height;
    request.row_bytes = size_t(picture.width) * 4;
    request.pixel_format = SONY2FUJI_PIXEL_RGBA8;
    request.level = SONY2FUJI_SUBJECT_BALANCED;
    return request;
}

void testCInterface() {
    TestPicture picture(64, 32);
    const auto request = cRequest(picture);
    const auto detectStatus = [](const sony2fuji_subject_mask_request_v1& value) {
        sony2fuji_subject_mask_result_v1 result{};
        const auto status = sony2fuji_subject_mask_detect(&value, &result);
        sony2fuji_subject_mask_release(&result);
        return status;
    };
    sony2fuji_subject_mask_result_v1 result{};
    CHECK(sony2fuji_subject_mask_detect(&request, &result) == SONY2FUJI_STATUS_OK, "a valid request is answered");
    if (!sony2fuji_subject_mask_available())
        CHECK(result.outcome == SONY2FUJI_SUBJECT_UNSUPPORTED, "without a GPU the answer is unsupported");
    else
        CHECK(result.outcome == SONY2FUJI_SUBJECT_MODEL_MISSING, "without a model the answer is model missing");
    CHECK(result.data == nullptr, "no mask without a subject");
    sony2fuji_subject_mask_release(&result);

    auto bad = request;
    bad.width = 2049;
    bad.row_bytes = 2049 * 4;
    CHECK(detectStatus(bad) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "too wide");
    bad = request;
    bad.row_bytes = 10;
    CHECK(detectStatus(bad) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "short rows");
    bad = request;
    bad.pixel_format = SONY2FUJI_PIXEL_RGBA16;
    CHECK(detectStatus(bad) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "16-bit pixels");
    bad = request;
    bad.struct_size = 8;
    CHECK(detectStatus(bad) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "another struct layout");
    bad = request;
    bad.level = static_cast<sony2fuji_subject_level>(3);
    CHECK(detectStatus(bad) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "unknown level");
    for (const auto& box : {std::array<float, 4>{0.5f, 0.0f, 0.5f, 1.0f}, std::array<float, 4>{-0.1f, 0.0f, 0.5f, 1.0f},
                            std::array<float, 4>{0.0f, NAN, 1.0f, 1.0f}}) {
        bad = request;
        bad.has_box = 1;
        std::copy(box.begin(), box.end(), bad.box);
        CHECK(detectStatus(bad) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "bad box");
    }
}

void testCInterfaceChoosesTheDevice() {
    TestPicture picture(64, 32);
    const auto request = cRequest(picture);
    const auto outcome = [&](const char* device) {
        sony2fuji_subject_mask_result_v1 result{};
        CHECK(sony2fuji_subject_mask_detect_on(&request, device, &result) == SONY2FUJI_STATUS_OK, "a valid request is answered");
        const auto value = result.outcome;
        CHECK((value == SONY2FUJI_SUBJECT_FAILED) == (result.message != nullptr), "a GPU that cannot be used is explained");
        sony2fuji_subject_mask_release(&result);
        return value;
    };
    // 没有显卡的机器上两种选择的结果相同；有显卡时才分得出选的是哪一块。
    const bool available = sony2fuji_subject_mask_available() != 0;
    const auto automatic = available ? SONY2FUJI_SUBJECT_MODEL_MISSING : SONY2FUJI_SUBJECT_UNSUPPORTED;
    CHECK(outcome(nullptr) == automatic && outcome("") == automatic, "no device means automatic");
    CHECK(outcome("no-such-gpu") == (available ? SONY2FUJI_SUBJECT_FAILED : SONY2FUJI_SUBJECT_UNSUPPORTED), "an unknown GPU");
    const auto devices = nlohmann::json::parse(sony2fuji_ai_get_devices());
    for (const auto& device : devices.at("devices")) {
        const bool usable = device.at("available").get<bool>();
        CHECK((outcome(device.at("id").get<std::string>().c_str()) == SONY2FUJI_SUBJECT_FAILED) == (available && !usable),
              "every usable GPU of the inventory can be chosen");
    }
    sony2fuji_subject_mask_result_v1 result{};
    result.width = 7;
    CHECK(sony2fuji_subject_mask_detect_on(&request, std::string(257, 'a').c_str(), &result) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
              result.width == 0, "an overlong device ID clears the result");
    CHECK(outcome(std::string(256, 'a').c_str()) == outcome("no-such-gpu"), "256 bytes are still a device ID");
}

void testLensMark() {
    struct Mark {
        char text[16];
        sony2fuji_status status;
        Mark(bool active, bool autoCrop, const char* profile, std::optional<double> focal, std::optional<double> crop) {
            std::fill(std::begin(text), std::end(text), '?');
            status = sony2fuji_subject_lens_mark(active, autoCrop, profile, focal.has_value(), focal.value_or(-1.0),
                                                 crop.has_value(), crop.value_or(-1.0), text);
        }
    };
    std::ifstream file(RAWLAB_SUBJECT_LENS_MARKS);
    const auto cases = nlohmann::json::parse(file).at("cases");
    const auto number = [](const nlohmann::json& value) {
        return value.is_null() ? std::optional<double>() : std::optional<double>(value.get<double>());
    };
    CHECK(!cases.empty(), "the shared cases are there");
    for (const auto& item : cases) {
        const std::string profile = item.at("profile").is_null() ? "" : item.at("profile").get<std::string>();
        const Mark mark(item.at("distortion").get<bool>(), item.at("autoCrop").get<bool>(),
                        item.at("profile").is_null() ? nullptr : profile.c_str(), number(item.at("focalLength")), number(item.at("cropFactor")));
        CHECK(mark.status == SONY2FUJI_STATUS_OK && item.at("mark") == mark.text,
              "the same text as SubjectMaskLensMark.swift: " + item.dump());
    }
    // JSON 写不出的数，Swift 也有固定写法："nan"、"inf"、"-inf"。
    const double infinity = std::numeric_limits<double>::infinity();
    CHECK(std::string(Mark(true, true, "", NAN, infinity).text) == ";lens=c2d78d2e" &&
              std::string(Mark(true, true, "", -NAN, -infinity).text) == ";lens=14e5f3a5", "numbers that are not finite");
    CHECK(sony2fuji_subject_lens_mark(1, 1, "", 0, 0, 0, 0, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "nowhere to write");
}

}

int main() {
    try {
        testLevelPolicy();
        testInputScalingMatchesTraining();
        testMaskFollowsThePicture();
        testBoxLimitsTheMask();
        testNoSubject();
        testVisionBorderIsRestored();
        testComplexMaskShrinks();
        testStepsDownWhenMemoryRunsOut();
        testGpuFailuresStepDown();
        testGpuNeedsSixteenBitFloats();
        testStaleMemoryHint();
        testChosenDevice();
        testHardwareLooksForTheChosenDevice();
        testClearFailures();
        testCancel();
        testCInterface();
        testCInterfaceChoosesTheDevice();
        testLensMark();
    } catch (const std::exception& error) {
        std::cerr << "subject_mask_tests aborted: " << error.what() << '\n';
        return 1;
    }
    std::cout << "subject_mask_tests: " << rawlab::test::checkCount() << " checks, "
              << rawlab::test::failureCount() << " failures\n";
    return rawlab::test::exitCode();
}

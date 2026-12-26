#include "pipeline/sdr/masks/object_mask_session.h"

#include "base/gpu_memory_budget.h"
#include "pipeline/sdr/masks/mask_gpu_queue.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace sony2fuji::object {
namespace {

using ai::ObjectRun;
using ai::SubjectRunStatus;
using subject::Crop;
using subject::kMiB;

constexpr size_t kRememberedAnswers = 1 + kMaxPoints;  // 每个 256 KB；一条最长的提示正好记得下
constexpr const char* kSource = "sam2.1-small/object/1;edge=";
constexpr uint64_t kFineResidentMarginBytes = 1024 * kMiB;  // 常驻精细模型额外预留 1 GiB 余量

Result failure(Outcome outcome, std::string message = {}) {
    Result result;
    result.outcome = outcome;
    result.message = std::move(message);
    return result;
}

bool samePoint(const Point& a, const Point& b) noexcept { return a.x == b.x && a.y == b.y && a.add == b.add; }

bool sameBox(const std::optional<subject::Box>& a, const std::optional<subject::Box>& b) noexcept {
    if (!a || !b) return !a && !b;
    return a->x0 == b->x0 && a->y0 == b->y0 && a->x1 == b->x1 && a->y1 == b->y1;
}

void append(std::string& failures, const std::string& what, const std::string& reason) {
    if (!failures.empty()) failures += "; ";
    failures += what + ": " + reason;
}

std::optional<subject::MaskPixels> refineOrExplain(const Selection& coarse, const float* fine, const Crop& crop, const std::vector<Point>& points,
                                                   const std::string& what, std::string& failures) {
    auto mask = refineEdges(coarse, fine, crop, points);
    if (!mask) append(failures, what, "Misses too much of the selection");
    return mask;
}

}

// 模型运行时反复问：用户取消了，或者系统内存快用完了（赶在手机杀进程之前停下）。
class Session::Stop {
public:
    Stop(const std::function<bool()>& cancelled, const subject::Runtime& hardware) : cancelled_(cancelled), hardware_(hardware) {}

    bool cancelled() const { return cancelled_ && cancelled_(); }
    std::function<bool()> check() {
        memoryShort_ = false;
        return [this] {
            if (cancelled()) return true;
            const auto live = hardware_.liveAvailableBytes();
            if (live && *live < subject::kRunFloorBytes) memoryShort_ = true;
            return memoryShort_.load();
        };
    }
    // 停不下来的运行照样算完了，就用它；真的停下了才说是内存不够。
    template <typename Run>
    Run settled(Run run) const {
        if (run.status == SubjectRunStatus::Ok || !memoryShort_) return run;
        run.status = SubjectRunStatus::OutOfMemory;
        run.message = "Stopped before the system ran out of memory";
        return run;
    }
    Result explain(const ObjectRun& run) const {
        if (cancelled()) return failure(Outcome::Cancelled);
        switch (run.status) {
            case SubjectRunStatus::OutOfMemory: return failure(Outcome::OutOfMemory, run.message);
            case SubjectRunStatus::Unsupported: return failure(Outcome::Unsupported, run.message);
            default: return failure(Outcome::Failed, run.message);
        }
    }

private:
    const std::function<bool()>& cancelled_;
    const subject::Runtime& hardware_;
    std::atomic<bool> memoryShort_{false};
};

struct Session::Refined {
    std::optional<subject::MaskPixels> mask;  // 空表示细蒙版没拿到，或者与粗选区差得太多不能用
    Edge edge = Edge::Coarse;
    std::string source;
};

Runtime hardwareRuntime(const std::string& device) {
    Runtime runtime;
#if defined(__APPLE__)
    runtime.hardware.gpuAvailable = ai::objectHardwareAvailable;
    runtime.hardware.deviceProblem = [](const std::string&) { return std::string(); };
    runtime.hardware.availableBytes = [](const std::string&) { return std::optional<uint64_t>(); };
    // 只有 iPhone 查得到；Mac 的内存会换出，不查。
    runtime.hardware.liveAvailableBytes = [] {
        const uint64_t bytes = iosProcessAvailableMemoryBytes();
        return bytes > 0u ? std::optional<uint64_t>(bytes) : std::nullopt;
    };
    runtime.networks = ai::objectNetworks(device);
    runtime.findModel = [](const std::string& directory) { return ai::findObjectModel(directory, "coreml"); };
    runtime.encodeBytes = 700 * kMiB;  // M3 Max 实测 0.72 GB，其中特征 0.13 GB
#elif defined(SONY2FUJI_ENABLE_SUBJECT_MASK)
    runtime.hardware = subject::hardwareRuntime();
    runtime.networks = ai::objectNetworks(device);
    if (runtime.networks.runFineModel) {
        auto runFine = runtime.networks.runFineModel;
        runtime.hardware.run = [runFine = std::move(runFine)](
                                   const std::string& path, int inputSize, const std::string&,
                                   const std::function<void(float*)>& fillInput,
                                   const std::function<bool()>& shouldStop) {
            return runFine(path, inputSize, fillInput, shouldStop);
        };
    }
    runtime.findModel = [](const std::string& directory) { return ai::findObjectModel(directory, "onnx-mixed"); };
#if defined(__ANDROID__)
    runtime.encodeBytes = 2200 * kMiB;  // 骁龙 8+ Gen 1 实测 1.88 GB
#else
    runtime.encodeBytes = 2000 * kMiB;  // 实测 RTX 4090 D 1.43 GB，Tesla T10 1.73 GB
#if !defined(_WIN32)
    runtime.savingEncodeBytes = 1600 * kMiB;  // Tesla T10 实测 1.34 GB，慢一半
#endif
#endif
#else
    (void)device;
    runtime.hardware = subject::hardwareRuntime();
#endif
    return runtime;
}

const char* catalogKey() noexcept {
#if defined(__APPLE__)
    return ai::objectHardwareAvailable() ? "object-mask-coreml" : nullptr;
#elif defined(SONY2FUJI_ENABLE_SUBJECT_MASK)
    return "object-mask-onnx-mixed";
#else
    return nullptr;
#endif
}

Session::Session(const OpenRequest& request, Runtime runtime)
    : modelDirectory_(request.modelDirectory), device_(request.device), runtime_(std::move(runtime)) {
    const subject::Picture& from = request.picture;
    const size_t rowBytes = static_cast<size_t>(from.width) * from.channels;
    pixels_.resize(rowBytes * from.height);
    for (uint32_t y = 0; y < from.height; ++y) std::memcpy(pixels_.data() + y * rowBytes, from.pixels + y * from.rowBytes, rowBytes);
    picture_ = {pixels_.data(), from.width, from.height, rowBytes, from.channels, from.bgr};
}

Session::~Session() { releaseFineModel(); }

std::unique_ptr<Session> Session::open(const OpenRequest& request, Runtime runtime, Result& result) {
    std::unique_ptr<Session> session(new Session(request, std::move(runtime)));
    Stop stop(request.cancelled, session->runtime_.hardware);
    const auto turn = subject::waitForMaskGpu([&stop] { return stop.cancelled(); });
    const auto fail = [&result](Result reason) {
        result = std::move(reason);
        return nullptr;
    };
    if (!turn) return fail(failure(Outcome::Cancelled));
    const Runtime& used = session->runtime_;
    if (!used.hardware.gpuAvailable()) return fail(failure(Outcome::Unsupported));
    // 与“选择主体”一样，选定的显卡用不了就报错，不换一块。
    if (!request.device.empty()) {
        std::string problem = used.hardware.deviceProblem(request.device);
        if (!problem.empty()) return fail(failure(Outcome::Failed, std::move(problem)));
    }
    auto model = used.findModel(request.modelDirectory);
    if (!model) return fail(failure(Outcome::ModelMissing));
    session->model_ = std::move(*model);

    ObjectRun run = session->encode({0, 0, request.picture.width, request.picture.height}, stop, session->features_);
    if (stop.cancelled() || run.status != SubjectRunStatus::Ok) return fail(stop.explain(run));
    run = session->warmUp(stop);
    if (stop.cancelled() || run.status != SubjectRunStatus::Ok) return fail(stop.explain(run));
    result = failure(Outcome::Ok);
    return session;
}

// 手机上 availableBytes 是应用上次登记的系统提示，可能早已过去，所以先看此刻的数。查不到按够用处理。
bool Session::enoughFor(uint64_t bytes) const {
    const auto live = runtime_.hardware.liveAvailableBytes();
    const auto available = live ? live : runtime_.hardware.availableBytes(device_);
    return !available || *available >= bytes;
}

// 仅在显存充裕时保持桌面精细模型常驻：需要至少（本档峰值 + 下一张照片编码器 + 1 GiB）余量。
// 要在装载之前问：Windows 的余量是实时的，装好以后已经扣掉了模型，再要一次峰值就重复算了。已经装着时峰值传 0。
// 安卓绝不常驻；查不到显存数值（如 Linux 核显）绝不常驻。
bool Session::canKeepFineModel(uint64_t peakBytes) const {
    if (runtime_.networks.releaseBeforeLargeModels) return false;
    if (!runtime_.networks.releaseFineModel) return false;
    if (runtime_.networks.fineMask) return true;
    const auto live = runtime_.hardware.liveAvailableBytes();
    const auto available = live ? live : runtime_.hardware.availableBytes(device_);
    if (!available) return false;
    return *available >= peakBytes + runtime_.encodeBytes + kFineResidentMarginBytes;
}

ObjectRun Session::encode(const Crop& crop, Stop& stop, ai::ObjectFeatures& features) {
    ObjectRun run{SubjectRunStatus::OutOfMemory, "Not enough memory to read the picture"};
    for (const bool saving : {false, true}) {
        const uint64_t needed = saving ? runtime_.savingEncodeBytes : runtime_.encodeBytes;
        if (saving && needed == 0u) break;
        if (!enoughFor(needed)) {
            releaseFineModel();
            (void)requestGpuMemoryYield();
        }
        if (!enoughFor(needed)) continue;
        run = stop.settled(runtime_.networks.encode(
            model_.encoder, saving, [&](float* input) { subject::fillNetworkInput(picture_, crop, kNetworkSize, input); }, stop.check(), features));
        // 报错文字随驱动变化，内存不够不一定认得出来，所以除了明确与内存无关的，都换省显存的跑法再试一次。
        if (run.status != SubjectRunStatus::OutOfMemory && run.status != SubjectRunStatus::Failed) break;
        if (stop.cancelled()) break;
        releaseFineModel();
    }
    return run;
}

ObjectRun Session::decode(const ai::ObjectFeatures& features, const Question& question, Stop& stop, std::vector<float>& logits) {
    ai::ObjectAnswer answer;
    ObjectRun run = stop.settled(runtime_.networks.decode(model_.decoder, features, question, stop.check(), answer));
    if (run.status != SubjectRunStatus::Ok) return run;
    decoderLoaded_ = true;
    const auto finite = [](const std::vector<float>& values) {
        return std::all_of(values.begin(), values.end(), [](float value) { return std::isfinite(value); });
    };
    if (!finite(answer.masks) || !finite(answer.quality)) return {SubjectRunStatus::Failed, "The object model returned invalid numbers"};
    constexpr std::ptrdiff_t kLogits = static_cast<std::ptrdiff_t>(kLogitSize) * kLogitSize;
    const auto first = answer.masks.begin() + pickCandidate(answer.masks.data(), answer.quality.data(), question.firstClick) * kLogits;
    logits.assign(first, first + kLogits);
    return run;
}

// 装好解码器并空跑一次，免得用户的第一个框或下一次点击多等约一秒。
ObjectRun Session::warmUp(Stop& stop) {
    Question blank;
    blank.labels.fill(-1.0f);
    std::vector<float> ignored;
    return decode(features_, blank, stop, ignored);
}

void Session::releaseFineModel() {
    if (runtime_.networks.releaseFineModel) runtime_.networks.releaseFineModel();
}

void Session::release() {
    releaseFineModel();
    runtime_.networks.release();
    decoderLoaded_ = false;
}

const Session::Answer* Session::remembered(const Prompt& prompt, size_t count) {
    const auto found = std::find_if(answers_.begin(), answers_.end(), [&](const Answer& answer) {
        return answer.points.size() == count && sameBox(answer.box, prompt.box) &&
               std::equal(answer.points.begin(), answer.points.end(), prompt.points.begin(), samePoint);
    });
    if (found == answers_.end()) return nullptr;
    answers_.splice(answers_.begin(), answers_, found);
    return &answers_.front();
}

// 一个点一个点问，每次带上前一次的结果；问过的前几步直接用。成功时返回空，logits 在下次提问前有效。
std::optional<Result> Session::answer(const Prompt& prompt, Stop& stop, const float*& logits) {
    const Prompt ordered = askingOrder(prompt);
    const size_t first = ordered.box ? 0 : 1, last = ordered.points.size();
    const Answer* previous = nullptr;
    size_t next = last + 1;
    while (next > first && !previous) previous = remembered(ordered, --next);
    if (previous) ++next;
    for (; next <= last; ++next) {
        Answer answer{ordered.box, {ordered.points.begin(), ordered.points.begin() + static_cast<std::ptrdiff_t>(next)}, {}};
        const Question question = ask(ordered, next, previous ? previous->logits.data() : nullptr, picture_.width, picture_.height);
        const ObjectRun run = decode(features_, question, stop, answer.logits);
        if (stop.cancelled() || run.status != SubjectRunStatus::Ok) return stop.explain(run);
        answers_.push_front(std::move(answer));
        if (answers_.size() > kRememberedAnswers) answers_.pop_back();
        previous = &answers_.front();
    }
    logits = previous->logits.data();
    return std::nullopt;
}

Result Session::select(const Prompt& prompt, const std::function<bool()>& cancelled) {
    Stop stop(cancelled, runtime_.hardware);
    const auto turn = subject::waitForMaskGpu([&stop] { return stop.cancelled(); });
    if (!turn) return failure(Outcome::Cancelled);
    const float* logits = nullptr;
    if (auto failed = answer(prompt, stop, logits)) return *std::move(failed);

    const auto [width, height] = previewSize(picture_.width, picture_.height);
    const Selection selection = tidy(logits, width, height, prompt.points, prompt.box);
    if (selection.empty()) return failure(Outcome::NoSubject);
    Result result;
    constexpr uint64_t kUnlimited = std::numeric_limits<uint64_t>::max();
    const StoreStatus stored = store(selection.pixels(), {kUnlimited, kUnlimited, true}, result.mask);
    if (stored != StoreStatus::Ok) return failure(stored == StoreStatus::TooLarge ? Outcome::MaskTooLarge : Outcome::Failed);
    result.outcome = Outcome::Ok;
    result.source = std::string(kSource) + "none";
    return result;
}

Session::Refined Session::refineWithNetwork(const Selection& coarse, const float*, const Crop& crop, const Prompt& prompt,
                                            const RefineOptions& options, Stop& stop, std::string& notes) {
    const auto refined = [&](const std::vector<float>& fine, std::string source) {
        return Refined{refineOrExplain(coarse, fine.data(), crop, prompt.points, source, notes), Edge::Fine, std::move(source)};
    };
    if (runtime_.networks.fineMask) {
        std::vector<float> fine;
        const ObjectRun run = stop.settled(runtime_.networks.fineMask(picture_, crop, stop.check(), [&](const float* instance) {
            if (!belongsTo(coarse, instance, crop)) return;
            fine.resize(static_cast<size_t>(crop.width) * crop.height);
            for (size_t i = 0; i < fine.size(); ++i) fine[i] = std::max(fine[i], std::min(instance[i], 1.0f));
        }));
        if (run.status == SubjectRunStatus::Ok && !fine.empty()) {
            subject::restoreVisionBorder(fine.data(), crop.width, crop.height, crop.width * sizeof(float));
            return refined(fine, "vision");
        }
        append(notes, "vision", run.status == SubjectRunStatus::Ok ? "No object matches the selection" : run.message);
        return {};
    }
    const subject::Runtime& hardware = runtime_.hardware;
    bool triedFineModel = false;
    for (int level = static_cast<int>(options.fineLevel); level >= 0; --level) {
        const auto [size, peakBytes] = subject::spec(static_cast<subject::Level>(level));
        const std::string name = "birefnet-" + std::to_string(size);
        const std::string path = hardware.modelPath(options.fineModelDirectories[static_cast<size_t>(level)], size);
        if (path.empty()) continue;
        triedFineModel = true;
        const auto& loaded = runtime_.networks.fineModelLoaded;
        bool keep = loaded && loaded(path, size) && canKeepFineModel(0);
        if (!keep) {
            if (loaded) releaseFineModel();
            if (!enoughFor(peakBytes)) {
                release();
                (void)requestGpuMemoryYield();
            }
            if (!enoughFor(peakBytes)) {
                append(notes, name, "Not enough memory");
                continue;
            }
            keep = canKeepFineModel(peakBytes);
        }
        const int side = size;
        const ai::SubjectRun run = stop.settled(hardware.run(
            path, side, device_, [&](float* input) { subject::fillNetworkInput(picture_, crop, side, input); }, stop.check()));
        if (!keep) releaseFineModel();
        if (stop.cancelled()) return {};
        if (run.status == SubjectRunStatus::Ok) return refined(fitToCrop(run.mask.data(), size, crop), name);
        append(notes, name, run.message);
        if (run.status == SubjectRunStatus::Unsupported) break;
        // 失败多半是内存不够（见 subject::detect），所以放掉小模型与精细模型，再低一档试。
        release();
    }
    if (!triedFineModel) releaseFineModel();
    return {};
}

Session::Refined Session::refineWithSam(const Selection& coarse, const float* logits, const Crop& crop, const Prompt& prompt,
                                        const RefineOptions&, Stop& stop, std::string& notes) {
    ai::ObjectFeatures features;
    std::vector<float> closer;
    ObjectRun run = encode(crop, stop, features);
    if (stop.cancelled()) return {};
    if (run.status == SubjectRunStatus::Ok) run = decode(features, askInCrop(logits, crop, picture_.width, picture_.height), stop, closer);
    if (stop.cancelled()) return {};
    if (run.status != SubjectRunStatus::Ok) {
        append(notes, "sam", run.message);
        return {};
    }
    mendPhotoBorder(closer.data(), coarse, crop);
    const Selection again = tidy(closer.data(), crop.width, crop.height, {});
    return {refineOrExplain(coarse, again.soft.data(), crop, prompt.points, "sam", notes), Edge::Sam, "sam"};
}

Result Session::refine(const Prompt& prompt, const RefineOptions& options, const std::function<bool()>& cancelled) {
    Stop stop(cancelled, runtime_.hardware);
    const auto turn = subject::waitForMaskGpu([&stop] { return stop.cancelled(); });
    if (!turn) return failure(Outcome::Cancelled);
    const float* logits = nullptr;
    if (auto failed = answer(prompt, stop, logits)) return *std::move(failed);

    const Selection coarse = tidy(logits, picture_.width, picture_.height, prompt.points, prompt.box);
    if (coarse.empty()) return failure(Outcome::NoSubject);
    Result result;
    Refined best;
    if (const auto crop = cropAround(logits, picture_.width, picture_.height)) {
        if (runtime_.networks.releaseBeforeLargeModels) release();
        for (const auto attempt : {&Session::refineWithNetwork, &Session::refineWithSam}) {
            // 已经有粗选区了，修边缘出什么错都不能让用户什么也拿不到。
            try {
                best = (this->*attempt)(coarse, logits, *crop, prompt, options, stop, result.message);
            } catch (const std::exception& error) {
                append(result.message, "refine", error.what());
            }
            if (stop.cancelled()) return failure(Outcome::Cancelled);
            if (best.mask) break;
        }
        if (!decoderLoaded_) (void)warmUp(stop);  // 给大模型让过路；装不回来也不要紧，下次用到再装
        if (stop.cancelled()) return failure(Outcome::Cancelled);
    } else {
        append(result.message, "refine", "The selection is too small");
    }
    const StoreStatus stored = store(best.mask ? *best.mask : coarse.pixels(), {options.freePixels, options.freeChars, true}, result.mask);
    if (stored != StoreStatus::Ok)
        return failure(stored == StoreStatus::TooLarge ? Outcome::MaskTooLarge : Outcome::Failed, std::move(result.message));
    result.outcome = Outcome::Ok;
    result.edge = best.mask ? best.edge : Edge::Coarse;
    result.source = kSource + (best.mask ? best.source : std::string("none"));
    return result;
}

void Session::idle() { release(); }

}

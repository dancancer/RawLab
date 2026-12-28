#include "pipeline/sdr/subject_mask_detector.h"

#include "domain/effects/raster_mask_codec.h"
#include "base/gpu_memory_budget.h"
#include "pipeline/sdr/masks/mask_gpu_queue.h"

#include <atomic>

namespace sony2fuji::subject {
namespace {

// 与 Apple 端相同：先用 1536；轮廓太碎、编码超过长度上限时再逐级缩小。
constexpr uint32_t kMaskLongEdges[] = {1536, 1024, 512};

DetectResult encodeMask(const DetectRequest& request, const Crop& crop, Level level, const std::vector<float>& network) {
    DetectResult result;
    result.level = level;
    for (const uint32_t longEdge : kMaskLongEdges) {
        const MaskPixels mask = maskFromNetwork(network.data(), spec(level).inputSize, request.picture.width,
                                                request.picture.height, crop, request.box, longEdge);
        // 只在最大的一份上判断：缩小会抹淡细小的主体。
        if (longEdge == kMaskLongEdges[0] && !hasSubject(mask)) {
            result.outcome = Outcome::NoSubject;
            return result;
        }
        switch (encodeRasterMask(mask.values.data(), mask.width, mask.height, mask.width, result.data)) {
            case RasterMaskEncodeStatus::Ok:
                result.outcome = Outcome::Ok;
                result.width = mask.width;
                result.height = mask.height;
                return result;
            case RasterMaskEncodeStatus::TooLarge: continue;
            default:
                result.message = "Cannot encode the mask";
                return result;
        }
    }
    result.outcome = Outcome::MaskTooLarge;
    return result;
}

}

Runtime hardwareRuntime() {
#ifdef SONY2FUJI_ENABLE_SUBJECT_MASK
    return {ai::subjectGpuAvailable, ai::subjectDeviceProblem, ai::subjectAvailableBytes, ai::subjectLiveAvailableBytes,
            ai::subjectModelPath, ai::runSubjectNetwork};
#else
    Runtime none;
    none.gpuAvailable = [] { return false; };
    return none;
#endif
}

DetectResult detect(const DetectRequest& request, const Runtime& runtime) {
    const auto cancelled = [&request] { return request.cancelled && request.cancelled(); };
    const auto finish = [](Outcome outcome, Level level, std::string message = {}) {
        DetectResult result;
        result.outcome = outcome;
        result.level = level;
        result.message = std::move(message);
        return result;
    };

    const auto turn = waitForMaskGpu(cancelled);
    if (!turn) return finish(Outcome::Cancelled, request.level);
    if (!runtime.gpuAvailable()) return finish(Outcome::Unsupported, request.level);
    // 与 AI 降噪一样，选定的显卡用不了就报错，不换一块。先查：免得用户白下载模型，也免得每一档都失败一遍。
    if (!request.device.empty()) {
        std::string problem = runtime.deviceProblem(request.device);
        if (!problem.empty()) return finish(Outcome::Failed, request.level, std::move(problem));
    }
    const Crop crop = cropFor(request.picture.width, request.picture.height, request.box);
    std::string failures;
    for (Level highest = request.level;; highest = static_cast<Level>(static_cast<int>(highest) - 1)) {
        // 上一档可能跑了几秒，期间模型会被用户删掉，所以每次都重新找。
        std::array<std::string, kLevelCount> paths;
        LevelSet installed{};
        for (size_t i = 0; i < paths.size(); ++i) {
            paths[i] = runtime.modelPath(request.modelDirectories[i], kLevels[i].inputSize);
            installed[i] = !paths[i].empty();
        }
        // 手机上 availableBytes 是应用上次登记的系统提示，可能还停在早已过去的内存警告，或上一档占满内存的时候。
        const auto queryAvailable = [&] {
            const auto live = runtime.liveAvailableBytes();
            return live ? live : runtime.availableBytes(request.device);
        };
        LevelChoice choice = chooseLevel(highest, installed, queryAvailable());
        const bool squeezed = choice.kind == LevelChoice::Kind::OutOfMemory ||
                              (choice.kind == LevelChoice::Kind::Run && choice.level != highest &&
                               installed[static_cast<size_t>(highest)]);
        if (squeezed && requestGpuMemoryYield()) {
            choice = chooseLevel(highest, installed, queryAvailable());
        }
        if (choice.kind == LevelChoice::Kind::ModelMissing) return finish(Outcome::ModelMissing, choice.level, failures);
        if (choice.kind == LevelChoice::Kind::OutOfMemory)
            return finish(Outcome::OutOfMemory, highest, failures.empty() ? "Not enough memory for any level" : failures);

        const int size = spec(choice.level).inputSize;
        std::atomic<bool> memoryShort{false};
        const ai::SubjectRun run = runtime.run(
            paths[static_cast<size_t>(choice.level)], size, request.device,
            [&](float* input) { fillNetworkInput(request.picture, crop, size, input); },
            [&] {
                if (cancelled()) return true;
                const auto live = runtime.liveAvailableBytes();
                if (live && *live < kRunFloorBytes) memoryShort = true;
                return memoryShort.load();
            });
        if (cancelled()) return finish(Outcome::Cancelled, choice.level);
        if (run.status == ai::SubjectRunStatus::Ok) {
            DetectResult result = encodeMask(request, crop, choice.level, run.mask);
            if (result.message.empty()) result.message = std::move(failures);
            return result;
        }
        if (!failures.empty()) failures += "; ";
        failures += std::to_string(size) + ": " + (memoryShort ? "Stopped before the system ran out of memory" : run.message);
        if (run.status == ai::SubjectRunStatus::Unsupported) return finish(Outcome::Unsupported, choice.level, failures);
        if (run.status == ai::SubjectRunStatus::BadModel) return finish(Outcome::Failed, choice.level, failures);
        // 其余失败都低一档再试，不要求认出是内存不够：报错文字随驱动和运行库版本变化，提交命令时才发现内存
        // 不够的驱动只会说显卡掉线。会话已经释放；档位只降不升，最多跑三次，每一档的原因都留在 message 里。
        if (choice.level == Level::Fast) {
            const bool outOfMemory = memoryShort || run.status == ai::SubjectRunStatus::OutOfMemory;
            return finish(outOfMemory ? Outcome::OutOfMemory : Outcome::Failed, choice.level, failures);
        }
        highest = choice.level;
    }
}

}

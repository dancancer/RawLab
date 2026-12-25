#pragma once

#include "backends/ai/ai_errors.h"
#include "backends/ai/subject/subject_mask_network.h"
#include "base/gpu_memory_budget.h"
#include "domain/effects/object/object_prompt.h"

#include <array>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// “选择物体”的模型运行部分：SAM 2.1 small 分成看照片的编码器和回答提示的解码器，苹果另有系统的前景识别。
// 头文件不依赖任何推理库；这里不管取舍，内存够不够、换不换别的办法由会话决定。
namespace sony2fuji::ai {

struct ObjectModel {
    std::string encoder, decoder;  // ONNX 是文件，Core ML 是编译好的文件夹
};
// 目录里的清单是给 form 的、文件一个不少而且大小相同时返回，否则为空。
std::optional<ObjectModel> findObjectModel(const std::string& directory, const std::string& form);

// 看过一遍照片记下的三张特征图，共约 16 MB。
inline constexpr std::array<size_t, 3> kObjectFeatureSizes{256u * 64 * 64, 32u * 256 * 256, 64u * 128 * 128};
struct ObjectFeatures {
    std::array<std::vector<float>, 3> maps;
};
struct ObjectAnswer {
    std::vector<float> masks;    // object::kCandidates 张原始值
    std::vector<float> quality;  // 模型给每张的自评
};
struct ObjectRun {
    SubjectRunStatus status = SubjectRunStatus::Failed;
    std::string message;
};

// 一个会话一份，不能同时在两个线程上用。shouldStop 会在别的线程上反复调用；命令交给显卡以后停不下来，
// 而且照样报告成功，所以每次返回后调用方还要自己再问一次。
struct ObjectNetworks {
    // 看一遍照片，返回前放掉编码器。fillInput 写入 3×1024×1024 的输入。
    std::function<ObjectRun(const std::string& encoder, bool saveMemory, const std::function<void(float*)>& fillInput,
                            const std::function<bool()>& shouldStop, ObjectFeatures& features)> encode;
    // 回答一次提示。解码器第一次用到时装入，一直留到 release。
    std::function<ObjectRun(const std::string& decoder, const ObjectFeatures& features, const object::Question& question,
                            const std::function<bool()>& shouldStop, ObjectAnswer& answer)> decode;
    // 只有苹果有：找出 crop 里的每个前景物体，一个一个交给 found（crop 那么大，0..1，返回后失效）。
    // 是系统给的原样，四边会淡出，见 subject::restoreVisionBorder。
    std::function<ObjectRun(const subject::Picture& picture, const subject::Crop& crop, const std::function<bool()>& shouldStop,
                            const std::function<void(const float*)>& found)> fineMask;
    // 在裁切上跑常驻精细边缘模型（如 BiRefNet），模型常驻到 release 或 releaseFineModel。
    std::function<SubjectRun(const std::string& modelPath, int inputSize,
                             const std::function<void(float*)>& fillInput,
                             const std::function<bool()>& shouldStop)> runFineModel;
    std::function<void()> releaseFineModel;
    std::function<void()> release;
    // 安卓：大模型用过的内存要等显卡上下文销毁才还给系统，而解码器留着，上下文就还在（实测占着 1.2–3.5 GB）。
    // 所以跑大模型之前要先 release。
    bool releaseBeforeLargeModels = false;
};

// 常驻精细边缘模型的唯一键：模型路径、输入边长、显卡标识。
struct FineNetworkKey {
    std::string path;
    int inputSize = 0;
    std::string device;

    bool operator==(const FineNetworkKey& other) const noexcept {
        return path == other.path && inputSize == other.inputSize && device == other.device;
    }
    bool operator!=(const FineNetworkKey& other) const noexcept { return !(*this == other); }
};

// 单一所有者，持有至多一个精细边缘网络实例：键变化先放旧再装新；失败、异常或中途取消一律立即丢弃；
// release() / 析构 / requestGpuMemoryYield() 可安全释放空闲实例。
template <typename Graph>
class FineNetworkCache : public std::enable_shared_from_this<FineNetworkCache<Graph>> {
public:
    static std::shared_ptr<FineNetworkCache> create() {
        auto cache = std::shared_ptr<FineNetworkCache>(new FineNetworkCache());
        std::weak_ptr<FineNetworkCache> weak = cache;
        cache->yieldToken_ = registerGpuMemoryYieldCallback([weak] {
            if (auto locked = weak.lock()) return locked->release();
            return false;
        });
        return cache;
    }

    ~FineNetworkCache() {
        unregisterGpuMemoryYieldCallback(yieldToken_);
        std::lock_guard<std::mutex> lock(mutex_);
        resetLocked();
    }

    FineNetworkCache(const FineNetworkCache&) = delete;
    FineNetworkCache& operator=(const FineNetworkCache&) = delete;

    template <typename LoadFn, typename ExecuteFn, typename ClassifyFn>
    SubjectRun run(const FineNetworkKey& wanted,
                   const std::function<void(float*)>& fillInput,
                   const std::function<bool()>& shouldStop,
                   const LoadFn& load,
                   const ExecuteFn& execute,
                   const ClassifyFn& classifyError) {
        const auto stoppedNow = [&shouldStop] { return shouldStop && shouldStop(); };
        Graph* active = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stoppedNow()) {
                resetLocked();
                return {SubjectRunStatus::Stopped, {}, "Stopped before loading the fine edge model"};
            }
            if (!graph_ || key_ != wanted) {
                resetLocked();
                try {
                    graph_ = load(wanted);
                } catch (const std::bad_alloc&) {
                    return {SubjectRunStatus::OutOfMemory, {}, "Out of memory"};
                } catch (const ModelContractError& error) {
                    return {SubjectRunStatus::BadModel, {}, error.what()};
                } catch (const std::exception& error) {
                    return {classifyError(error.what()), {}, error.what()};
                }
                if (!graph_) return {SubjectRunStatus::Failed, {}, "Cannot create fine edge network"};
                key_ = wanted;
            }
            if (stoppedNow()) {
                resetLocked();
                return {SubjectRunStatus::Stopped, {}, "Stopped after loading the fine edge model"};
            }
            busy_ = true;
            yieldRequested_ = false;
            active = graph_.get();
        }

        SubjectRun result;
        try {
            result = execute(*active, fillInput, shouldStop);
        } catch (const std::bad_alloc&) {
            result = {SubjectRunStatus::OutOfMemory, {}, "Out of memory"};
        } catch (const ModelContractError& error) {
            result = {SubjectRunStatus::BadModel, {}, error.what()};
        } catch (const std::exception& error) {
            result = {stoppedNow() ? SubjectRunStatus::Stopped : classifyError(error.what()), {}, error.what()};
        }

        const bool cancelled = stoppedNow();
        if (result.status == SubjectRunStatus::Ok && cancelled) {
            result.status = SubjectRunStatus::Stopped;
            result.mask.clear();
            result.message = "Stopped during fine edge model run";
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            busy_ = false;
            if (result.status != SubjectRunStatus::Ok || cancelled || yieldRequested_) {
                resetLocked();
            }
            yieldRequested_ = false;
        }
        return result;
    }

    bool release() noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!graph_) return false;
        if (busy_) {
            yieldRequested_ = true;
            return false;
        }
        resetLocked();
        return true;
    }

    bool loaded() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return graph_ != nullptr;
    }

private:
    FineNetworkCache() = default;
    void resetLocked() noexcept {
        graph_.reset();
        key_ = {};
    }

    mutable std::mutex mutex_;
    FineNetworkKey key_;
    std::unique_ptr<Graph> graph_;
    bool busy_ = false;
    bool yieldRequested_ = false;
    uint64_t yieldToken_ = 0;
};

// 下面两个只在编进了推理部分的平台有：苹果全部，其余平台要有 SONY2FUJI_ENABLE_SUBJECT_MASK。
// device 是设置里选定的显卡，空串为自动；苹果只有一块，不看。
ObjectNetworks objectNetworks(const std::string& device);
#if defined(__APPLE__)
bool objectHardwareAvailable() noexcept;  // 很快，不装入模型
#endif
}

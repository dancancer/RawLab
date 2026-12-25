#pragma once

#include "backends/ai/object/object_networks.h"
#include "domain/effects/object/object_edges.h"
#include "domain/effects/object/object_prompt.h"
#include "pipeline/sdr/subject_mask_detector.h"

#include <array>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sony2fuji::object {

using subject::Outcome;

enum class Edge : int32_t { Coarse = 0, Sam = 1, Fine = 2 };

// 碰硬件的部分，测试用替身换掉。
struct Runtime {
    subject::Runtime hardware;  // 显卡、内存；没有 networks.fineMask 的平台还用它跑 BiRefNet
    ai::ObjectNetworks networks;
    std::function<std::optional<ai::ObjectModel>(const std::string& directory)> findModel;
    uint64_t encodeBytes = 0;        // 看一遍照片至少要剩这么多，0 表示不查
    uint64_t savingEncodeBytes = 0;  // 省显存的跑法至少要剩这么多，0 表示没有这种跑法
};
// device 是设置里选定的显卡，空串为自动。没有编进推理部分的平台返回“没有显卡”。
Runtime hardwareRuntime(const std::string& device);
// 模型在下载目录里的名字，不支持的平台为 nullptr。不加载运行库。
const char* catalogKey() noexcept;

struct OpenRequest {
    subject::Picture picture;  // 会话自己留一份
    std::string modelDirectory, device;
    std::function<bool()> cancelled;  // 会在别的线程上调用，下同
};
struct RefineOptions {
    std::array<std::string, subject::kLevelCount> fineModelDirectories;  // 空串表示这一档没有下载
    subject::Level fineLevel = subject::Level::Fine;                     // 最多用到这一档
    uint64_t freePixels = 0, freeChars = 0;
};
struct Result {
    Outcome outcome = Outcome::Failed;
    Edge edge = Edge::Coarse;
    StoredMask mask;      // 只有 outcome 是 Ok 时有
    std::string source;   // 同上，raster 组件的 source，不含镜头记录
    std::string message;  // 给日志看的英文细节；修边缘换过办法时即使成功也有
};

// 一张照片一个会话。同一时间只在一个线程上用；与“选择主体”排同一个队，所以每次调用都可能先等。
class Session {
public:
    // 看一遍照片，再把解码器装好并空跑一次，免得第一个框多等一秒。失败时返回空，原因在 result 里。
    static std::unique_ptr<Session> open(const OpenRequest& request, Runtime runtime, Result& result);

    // prompt 要先经过 valid。select 给界面看，长边 512；refine 修过边缘，按额度存。
    Result select(const Prompt& prompt, const std::function<bool()>& cancelled);
    // 只要算得出粗选区就一定有蒙版，修不成时退回粗选区；例外只有取消、选区是空的、最小的一档也存不下。
    Result refine(const Prompt& prompt, const RefineOptions& options, const std::function<bool()>& cancelled);
    // 放掉模型，留着照片、特征和答案。不排队：别的会话在跑也能马上放。
    void idle();
    ~Session();

private:
    class Stop;
    struct Refined;
    struct Answer {
        std::optional<subject::Box> box;
        std::vector<Point> points;
        std::vector<float> logits;
    };

    Session(const OpenRequest& request, Runtime runtime);
    bool enoughFor(uint64_t bytes) const;
    bool canKeepFineModel(uint64_t peakBytes) const;
    ai::ObjectRun encode(const subject::Crop& crop, Stop& stop, ai::ObjectFeatures& features);
    ai::ObjectRun decode(const ai::ObjectFeatures& features, const Question& question, Stop& stop, std::vector<float>& logits);
    ai::ObjectRun warmUp(Stop& stop);
    void releaseFineModel();
    void release();
    const Answer* remembered(const Prompt& prompt, size_t count);
    std::optional<Result> answer(const Prompt& prompt, Stop& stop, const float*& logits);
    // 两种修法，参数相同以便依次试；没成功的原因写进 notes。
    Refined refineWithNetwork(const Selection& coarse, const float* logits, const subject::Crop& crop, const Prompt& prompt,
                              const RefineOptions& options, Stop& stop, std::string& notes);
    Refined refineWithSam(const Selection& coarse, const float* logits, const subject::Crop& crop, const Prompt& prompt,
                          const RefineOptions& options, Stop& stop, std::string& notes);

    std::vector<uint8_t> pixels_;
    subject::Picture picture_;
    std::string modelDirectory_, device_;
    Runtime runtime_;
    ai::ObjectModel model_;
    ai::ObjectFeatures features_;
    std::list<Answer> answers_;  // 最近用过的在前
    bool decoderLoaded_ = false;
};

}

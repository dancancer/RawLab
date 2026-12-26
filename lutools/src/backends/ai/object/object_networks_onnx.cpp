#include "backends/ai/object/object_networks.h"
#include "backends/ai/directml_device.h"
#include "backends/ai/linux/linux_ai_device.h"
#include "backends/ai/onnx_graph.h"
#include "backends/ai/stop_watch.h"
#include "base/cpu_executor.h"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <new>

namespace sony2fuji::ai {
namespace {

#if defined(_WIN32)
constexpr Backend kBackend = Backend::DirectML;
#elif defined(__ANDROID__)
constexpr Backend kBackend = Backend::WebGpu;
#else
constexpr Backend kBackend = Backend::LinuxGpu;
#endif
// Linux 上留着的解码器决定后来的大模型怎么用显存：不留缓存时跑完就还（T10 上从 2.5 GB 降到 0.6 GB），时间没有变长。
constexpr bool kDecoderSavesMemory = kBackend == Backend::LinuxGpu;

struct Tensor {
    const char* name;
    std::vector<int64_t> shape;
};
constexpr int64_t kSide = object::kNetworkSize, kLogitSide = object::kLogitSize, kSlots = object::kPromptSlots;
const std::vector<Tensor>& imageTensors() {
    static const std::vector<Tensor> tensors{{"image", {1, 3, kSide, kSide}}};
    return tensors;
}
const std::vector<Tensor>& featureTensors() {
    static const std::vector<Tensor> tensors{
        {"image_embed", {1, 256, 64, 64}}, {"high_res_0", {1, 32, 256, 256}}, {"high_res_1", {1, 64, 128, 128}}};
    return tensors;
}
const std::vector<Tensor>& questionTensors() {
    static const std::vector<Tensor> tensors = [] {
        std::vector<Tensor> all = featureTensors();
        all.insert(all.end(), {{"points", {1, kSlots, 2}}, {"labels", {1, kSlots}}, {"mask", {1, 1, kLogitSide, kLogitSide}}, {"has_mask", {1}}});
        return all;
    }();
    return tensors;
}
const std::vector<Tensor>& answerTensors() {
    static const std::vector<Tensor> tensors{
        {"masks", {1, object::kCandidates, kLogitSide, kLogitSide}}, {"quality", {1, object::kCandidates}}};
    return tensors;
}

class Network {
public:
    Network(const std::string& path, const std::string& device, bool saveMemory, const std::vector<Tensor>& inputs,
            const std::vector<Tensor>& outputs)
        : inputs_(inputs), outputs_(outputs) {
        std::optional<DirectMLAdapter> chosen;
        if (!device.empty()) chosen = kBackend == Backend::DirectML ? findDirectMLAdapter(device) : findLinuxAiAdapter(device);
        Ort::SessionOptions options;
        options.DisablePerSessionThreads();
        options.SetIntraOpNumThreads(CpuExecutor::aiIntraOpThreads()).SetInterOpNumThreads(1);
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        AIExecution execution;
        execution.device = chosen ? &*chosen : nullptr;
        execution.saveMemory = saveMemory;
        appendHardwareProvider(options, kBackend, execution, provider_);
        // 与 BiRefNet 一致：不把整张图融合成一个节点。
        if (kBackend == Backend::DirectML) options.AddConfigEntry("ep.dml.disable_graph_fusion", "1");
        session_ = Ort::Session(sharedOrtEnvironment(), std::filesystem::u8path(path).c_str(), options);
        checkContract();
    }

    // in 和 out 按张量表的顺序；结果直接写进 out。返回是不是在运行库报错时叫过停。
    void run(const std::vector<const float*>& in, const std::vector<float*>& out, const std::function<bool()>& shouldStop, bool& stopped) {
        const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const auto bind = [&memory](const std::vector<Tensor>& tensors, const auto& data, std::vector<const char*>& names, std::vector<Ort::Value>& values) {
            for (size_t i = 0; i < tensors.size(); ++i) {
                int64_t count = 1;
                for (const int64_t side : tensors[i].shape) count *= side;
                names.push_back(tensors[i].name);
                values.push_back(Ort::Value::CreateTensor<float>(memory, const_cast<float*>(data[i]), static_cast<size_t>(count),
                                                                 tensors[i].shape.data(), tensors[i].shape.size()));
            }
        };
        std::vector<const char*> inputNames, outputNames;
        std::vector<Ort::Value> inputValues, outputValues;
        bind(inputs_, in, inputNames, inputValues);
        bind(outputs_, out, outputNames, outputValues);
        Ort::RunOptions options;  // 每次新建：叫停过的不能再用
        StopWatch watch([&options] { options.SetTerminate(); }, shouldStop);
        try {
            session_.Run(options, inputNames.data(), inputValues.data(), inputValues.size(), outputNames.data(), outputValues.data(), outputValues.size());
        } catch (...) {
            stopped = watch.finish();
            throw;
        }
    }

private:
    void checkContract() const {
        Ort::AllocatorWithDefaultOptions allocator;
        const auto check = [&allocator](const std::vector<Tensor>& expected, size_t count, const auto& nameAt, const auto& typeAt) {
            for (const Tensor& tensor : expected) {
                bool found = false;
                for (size_t i = 0; i < count && !found; ++i) {
                    if (std::string(nameAt(i).get()) != tensor.name) continue;
                    const auto info = typeAt(i);
                    const auto type = info.GetTensorTypeAndShapeInfo();
                    found = type.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT && type.GetShape() == tensor.shape;
                }
                if (!found) throw ModelContractError(std::string("The object model has no matching tensor ") + tensor.name);
            }
        };
        if (session_.GetInputCount() != inputs_.size()) throw ModelContractError("The object model has unexpected inputs");
        check(inputs_, inputs_.size(), [&](size_t i) { return session_.GetInputNameAllocated(i, allocator); },
              [&](size_t i) { return session_.GetInputTypeInfo(i); });
        check(outputs_, session_.GetOutputCount(), [&](size_t i) { return session_.GetOutputNameAllocated(i, allocator); },
              [&](size_t i) { return session_.GetOutputTypeInfo(i); });
    }

    const std::vector<Tensor>& inputs_;
    const std::vector<Tensor>& outputs_;
    HardwareProvider provider_;  // 先于会话声明：会话要先析构
    Ort::Session session_{nullptr};
};

// 把一次装载加运行的异常变成状态。body 的参数在被叫停时设为真。
template <typename Body>
ObjectRun guarded(const Body& body) {
    bool stopped = false;
    try {
        body(stopped);
        return {SubjectRunStatus::Ok, {}};
    } catch (const std::bad_alloc&) {
        return {SubjectRunStatus::OutOfMemory, "Out of memory"};
    } catch (const ModelContractError& error) {
        return {SubjectRunStatus::BadModel, error.what()};
    } catch (const Ort::Exception& error) {
        const std::string text = nativeErrorText(error.what());
        const auto code = error.GetOrtErrorCode();
        if (stopped) return {SubjectRunStatus::Stopped, text};
        if (code == ORT_INVALID_PROTOBUF || code == ORT_INVALID_GRAPH || code == ORT_NO_SUCHFILE) return {SubjectRunStatus::BadModel, text};
        return {classifySubjectError(text), text};
    } catch (const std::exception& error) {
        return {stopped ? SubjectRunStatus::Stopped : classifySubjectError(error.what()), error.what()};
    }
}

}

ObjectNetworks objectNetworks(const std::string& device) {
    auto decoder = std::make_shared<std::unique_ptr<Network>>();
    ObjectNetworks networks;
    networks.encode = [device](const std::string& path, bool saveMemory, const std::function<void(float*)>& fillInput,
                               const std::function<bool()>& shouldStop, ObjectFeatures& features) {
        return guarded([&](bool& stopped) {
            Network encoder(path, device, saveMemory, imageTensors(), featureTensors());
            stopped = shouldStop();
            if (stopped) throw std::runtime_error("Stopped before the picture was read");
            std::vector<float> input(3u * kSide * kSide);
            fillInput(input.data());
            std::vector<float*> out;
            for (size_t i = 0; i < features.maps.size(); ++i) {
                features.maps[i].resize(kObjectFeatureSizes[i]);
                out.push_back(features.maps[i].data());
            }
            encoder.run({input.data()}, out, shouldStop, stopped);
        });
    };
    networks.decode = [device, decoder](const std::string& path, const ObjectFeatures& features, const object::Question& question,
                                        const std::function<bool()>& shouldStop, ObjectAnswer& answer) {
        return guarded([&](bool& stopped) {
            if (!*decoder) *decoder = std::make_unique<Network>(path, device, kDecoderSavesMemory, questionTensors(), answerTensors());
            std::vector<float> none;
            if (question.mask.empty()) none.resize(static_cast<size_t>(kLogitSide * kLogitSide));
            const float hasMask = question.mask.empty() ? 0.0f : 1.0f;
            answer.masks.resize(static_cast<size_t>(object::kCandidates * kLogitSide * kLogitSide));
            answer.quality.resize(object::kCandidates);
            (*decoder)->run({features.maps[0].data(), features.maps[1].data(), features.maps[2].data(), question.points.data(),
                             question.labels.data(), question.mask.empty() ? none.data() : question.mask.data(), &hasMask},
                            {answer.masks.data(), answer.quality.data()}, shouldStop, stopped);
        });
    };
    networks.release = [decoder] { decoder->reset(); };
    networks.releaseBeforeLargeModels = kBackend == Backend::WebGpu;
    // 桌面端（Windows / Linux）由 objectNetworks 持有常驻 BiRefNet；安卓保持今日行为（每次单次加载即放）。
    if (kBackend != Backend::WebGpu) {
        auto fine = FineNetworkCache<OnnxGraph>::create();
        networks.runFineModel = [device, fine](const std::string& path, int inputSize,
                                               const std::function<void(float*)>& fillInput,
                                               const std::function<bool()>& shouldStop) {
            const FineNetworkKey key{path, inputSize, device};
            return fine->run(
                key, fillInput, shouldStop,
                [](const FineNetworkKey& wanted) {
                    std::optional<DirectMLAdapter> chosen;
                    if (!wanted.device.empty()) {
                        chosen = kBackend == Backend::DirectML ? findDirectMLAdapter(wanted.device) : findLinuxAiAdapter(wanted.device);
                    }
                    return std::make_unique<OnnxGraph>(
                        wanted.path, GraphKind::SubjectMask, wanted.inputSize, kBackend,
                        AIExecution{chosen ? &*chosen : nullptr, nullptr});
                },
                [](OnnxGraph& graph, const std::function<void(float*)>& fill, const std::function<bool()>& stop) {
                    SubjectRun result;
                    bool stopped = false;
                    try {
                        fill(graph.inputSlotData(0, 0));
                        if (stop && stop()) {
                            result.status = SubjectRunStatus::Stopped;
                            result.message = "Stopped before running the fine edge model";
                            return result;
                        }
                        StopWatch watch([&graph] { graph.terminate(); }, stop);
                        try {
                            const float* output = graph.runSlot(0);
                            stopped = watch.finish();
                            if (stopped || (stop && stop())) {
                                result.status = SubjectRunStatus::Stopped;
                                result.message = "Stopped during fine edge model run";
                                return result;
                            }
                            result.mask.assign(output, output + graph.outputElementCount());
                            result.status = SubjectRunStatus::Ok;
                        } catch (...) {
                            stopped = watch.finish();
                            throw;
                        }
                    } catch (const std::bad_alloc&) {
                        result.status = SubjectRunStatus::OutOfMemory;
                        result.message = "Out of memory";
                    } catch (const ModelContractError& error) {
                        result.status = SubjectRunStatus::BadModel;
                        result.message = error.what();
                    } catch (const std::exception& error) {
                        result.status = stopped ? SubjectRunStatus::Stopped : classifySubjectError(error.what());
                        result.message = error.what();
                    }
                    return result;
                },
                classifySubjectError);
        };
        networks.releaseFineModel = [fine] { (void)fine->release(); };
        networks.fineModelLoaded = [device, fine](const std::string& path, int inputSize) { return fine->holds({path, inputSize, device}); };
        networks.release = [decoder, fine] {
            (void)fine->release();
            decoder->reset();
        };
    }
    return networks;
}
}

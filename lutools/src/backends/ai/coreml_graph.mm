#include "backends/ai/coreml_graph.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <numeric>
#include <stdexcept>
#import <CoreML/CoreML.h>
#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#include <mach/vm_page_size.h>

namespace sony2fuji::ai {
namespace {
size_t elements(const std::vector<int64_t>& shape) {
    return std::accumulate(shape.begin(), shape.end(), size_t(1), std::multiplies<size_t>());
}
bool allFiniteFloats(const float* data, size_t count) noexcept {
    uint32_t bad = 0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t bits = 0;
        std::memcpy(&bits, data + i, sizeof(bits));
        bad |= ((bits & 0x7f800000u) == 0x7f800000u) ? 1u : 0u;
    }
    return bad == 0;
}
std::vector<int64_t> contiguousStrides(const std::vector<int64_t>& shape) {
    std::vector<int64_t> strides(shape.size(), 1);
    for (size_t j = shape.size() - 1; j > 0; --j) strides[j - 1] = strides[j] * shape[j];
    return strides;
}
float* allocatePageAlignedFloats(size_t count) {
    const size_t pageSize = std::max<size_t>(vm_page_size, 4096);
    const size_t rawBytes = std::max<size_t>(count * sizeof(float), sizeof(float));
    const size_t alignedBytes = ((rawBytes + pageSize - 1) / pageSize) * pageSize;
    void* ptr = nullptr;
    if (posix_memalign(&ptr, pageSize, alignedBytes) != 0 || !ptr) {
        throw std::bad_alloc();
    }
    std::memset(ptr, 0, rawBytes);
    return static_cast<float*>(ptr);
}
NSString* name(const std::string& value) { return [NSString stringWithUTF8String:value.c_str()]; }
std::string message(NSError* error) { return error ? error.localizedDescription.UTF8String : "unknown Core ML error"; }
NSArray<NSNumber*>* dimensions(const std::vector<int64_t>& shape) {
    NSMutableArray<NSNumber*>* result = [NSMutableArray arrayWithCapacity:shape.size()];
    for (auto value : shape) [result addObject:@(value)];
    return result;
}
bool matches(NSArray<NSNumber*>* actual, const std::vector<int64_t>& expected) {
    if (actual.count != expected.size()) return false;
    for (size_t i = 0; i < expected.size(); ++i) if (actual[i].longLongValue != expected[i]) return false;
    return true;
}
void validate(MLFeatureDescription* feature, const std::vector<int64_t>& shape) {
    if (!feature || feature.type != MLFeatureTypeMultiArray || feature.multiArrayConstraint.dataType != MLMultiArrayDataTypeFloat32 ||
        !matches(feature.multiArrayConstraint.shape, shape))
        throw ModelContractError("Core ML tensor contract mismatch");
}
MLModelConfiguration* gpuConfiguration() {
    MLModelConfiguration* configuration = [MLModelConfiguration new];
    configuration.computeUnits = MLComputeUnitsCPUAndGPU;
    configuration.allowLowPrecisionAccumulationOnGPU = NO;
    return configuration;
}

const char* kindLabel(GraphKind kind) {
    switch (kind) {
        case GraphKind::Raw: return "RAW";
        case GraphKind::RGB: return "RGB";
        case GraphKind::BlindRGB: return "Scene RGB";
        case GraphKind::AnselCoarseBayer: return "Ansel Coarse Bayer";
        case GraphKind::AnselCoarseXTrans: return "Ansel Coarse X-Trans";
        case GraphKind::AnselFine: return "Ansel Fine";
        case GraphKind::ISP: throw std::invalid_argument("Official ISP must use ONNX CPU");
        case GraphKind::SubjectMask: throw std::invalid_argument("The subject mask network has no Core ML model");
    }
    throw std::invalid_argument("Invalid Core ML graph kind");
}

API_AVAILABLE(macos(14.4))
bool verifyGPUBlock(MLComputePlan* plan, MLModelStructureProgramBlock* block, const char* label) {
    bool hasGPU = false;
    for (MLModelStructureProgramOperation* operation in block.operations) {
        const auto cost = [plan estimatedCostOfMLProgramOperation:operation];
        if (cost && cost.weight > 0) {
            const auto usage = [plan computeDeviceUsageForMLProgramOperation:operation];
            if (![usage.preferredComputeDevice isKindOfClass:MLGPUComputeDevice.class]) {
                const char* opName = operation.operatorName.UTF8String;
                throw std::runtime_error(
                    std::string("Core ML scheduled a ") + label + " model operation (" +
                    (opName ? opName : "unknown") + ") outside the GPU");
            }
            hasGPU = true;
        }
        for (MLModelStructureProgramBlock* child in operation.blocks)
            hasGPU = verifyGPUBlock(plan, child, label) || hasGPU;
    }
    return hasGPU;
}
}

struct CoreMLGraph::Impl {
    struct Slot {
        bool initialized = false;
        std::vector<float*> inputPtrs;
        std::vector<size_t> inputCounts;
        std::vector<MLMultiArray*> inputArrays;
        MLDictionaryFeatureProvider* provider = nil;
        float* outputPtr = nullptr;
        size_t outputCount = 0;
        MLMultiArray* outputBacking = nil;
        MLPredictionOptions* predOptions = nil;
    };

    MLModel* model;
    GraphSignature signature;
    NSString* outputName = nil;
    std::vector<size_t> inputCounts;
    size_t outputCount = 0;
    std::array<Slot, CoreMLGraph::kRingSlots> slots;
    std::mutex slotMutex;
    std::mutex runMutex;
    bool lastZeroCopy = false;

    Impl(const std::string& path, GraphKind kind, int size) : signature(graphSignature(kind, size)) {
        if (kind == GraphKind::ISP) throw std::invalid_argument("Official ISP must use ONNX CPU");
        if (!CoreMLGraph::available())
            throw std::runtime_error("Native Core ML requires an Apple Silicon GPU and macOS 14.4 or newer");
        @autoreleasepool {
            NSError* error = nil;
            model = [MLModel modelWithContentsOfURL:[NSURL fileURLWithPath:name(path)] configuration:gpuConfiguration() error:&error];
            if (!model) throw std::runtime_error("Cannot load native Core ML model: " + message(error));
            const auto description = model.modelDescription;
            if (description.inputDescriptionsByName.count != signature.inputNames.size() || description.outputDescriptionsByName.count != 1)
                throw ModelContractError("Core ML input/output count mismatch");
            for (size_t i = 0; i < signature.inputNames.size(); ++i) {
                validate(description.inputDescriptionsByName[name(signature.inputNames[i])], signature.inputShapes[i]);
                inputCounts.push_back(elements(signature.inputShapes[i]));
            }
            validate(description.outputDescriptionsByName[name(signature.outputName)], signature.outputShape);
            outputName = name(signature.outputName);
            outputCount = elements(signature.outputShape);
        }
        CoreMLGraph::verifyGPUPlacement(path, kind);
    }

    Slot& ensureSlot(int slotIndex) {
        if (slotIndex < 0 || slotIndex >= CoreMLGraph::kRingSlots) {
            throw std::invalid_argument("Core ML ring slot index out of range");
        }
        std::lock_guard<std::mutex> lock(slotMutex);
        Slot& slot = slots[static_cast<size_t>(slotIndex)];
        if (slot.initialized) return slot;
        @autoreleasepool {
            NSError* error = nil;
            NSMutableDictionary<NSString*, MLFeatureValue*>* features =
                [NSMutableDictionary dictionaryWithCapacity:signature.inputShapes.size()];
            slot.inputPtrs.resize(signature.inputShapes.size(), nullptr);
            slot.inputCounts = inputCounts;
            slot.inputArrays.resize(signature.inputShapes.size(), nil);
            for (size_t i = 0; i < signature.inputShapes.size(); ++i) {
                const auto& shape = signature.inputShapes[i];
                const auto strides = contiguousStrides(shape);
                float* ptr = allocatePageAlignedFloats(inputCounts[i]);
                MLMultiArray* array = [[MLMultiArray alloc] initWithDataPointer:ptr
                    shape:dimensions(shape) dataType:MLMultiArrayDataTypeFloat32 strides:dimensions(strides)
                    deallocator:^(void* p) { std::free(p); } error:&error];
                if (!array) {
                    std::free(ptr);
                    throw std::runtime_error("Cannot create Core ML input backing: " + message(error));
                }
                slot.inputPtrs[i] = ptr;
                slot.inputArrays[i] = array;
                features[name(signature.inputNames[i])] = [MLFeatureValue featureValueWithMultiArray:array];
            }
            slot.provider = [[MLDictionaryFeatureProvider alloc] initWithDictionary:features error:&error];
            if (!slot.provider) {
                slot = Slot{};
                throw std::runtime_error("Cannot create Core ML features: " + message(error));
            }
            const auto outStrides = contiguousStrides(signature.outputShape);
            float* outPtr = allocatePageAlignedFloats(outputCount);
            slot.outputBacking = [[MLMultiArray alloc] initWithDataPointer:outPtr
                shape:dimensions(signature.outputShape) dataType:MLMultiArrayDataTypeFloat32 strides:dimensions(outStrides)
                deallocator:^(void* p) { std::free(p); } error:&error];
            if (!slot.outputBacking) {
                std::free(outPtr);
                slot = Slot{};
                throw std::runtime_error("Cannot create Core ML output backing: " + message(error));
            }
            slot.outputPtr = outPtr;
            slot.outputCount = outputCount;
            slot.predOptions = [MLPredictionOptions new];
            slot.predOptions.outputBackings = @{outputName: slot.outputBacking};
            slot.initialized = true;
        }
        return slot;
    }
};

CoreMLGraph::CoreMLGraph(const std::string& path, GraphKind kind, int size) {
    @try { impl_ = std::make_unique<Impl>(path, kind, size); }
    @catch (NSException* error) { throw std::runtime_error(std::string("Core ML initialization failed: ") + (error.reason ?: error.name).UTF8String); }
}
CoreMLGraph::~CoreMLGraph() = default;

bool CoreMLGraph::available() {
#if defined(__aarch64__)
    if (@available(macOS 14.4, *)) {
        @autoreleasepool {
            @try {
                for (id<MLComputeDeviceProtocol> device in MLModel.availableComputeDevices)
                    if ([device isKindOfClass:MLGPUComputeDevice.class]) return true;
            } @catch (NSException*) {
                return false;
            }
        }
    }
#endif
    return false;
}

bool CoreMLGraph::gpuPlanAvailable() {
    return available();
}

void CoreMLGraph::verifyGPUPlacement(const std::string& path, GraphKind kind) {
    const char* label = kindLabel(kind);
    if (@available(macOS 14.4, *)) {
        @try { @autoreleasepool {
            if (!CoreMLGraph::available())
                throw std::runtime_error("Native Core ML requires an Apple Silicon GPU and macOS 14.4 or newer");
            if (path.empty())
                throw std::runtime_error(std::string("Native Core ML ") + label + " model is not installed");
            namespace fs = std::filesystem;
            std::error_code fileError;
            if (!fs::is_regular_file(fs::u8path(path) / "coremldata.bin", fileError) || fileError)
                throw std::runtime_error(std::string("Cannot verify Core ML ") + label + " GPU placement: missing coremldata.bin");
            __block MLComputePlan* plan = nil;
            __block NSError* failure = nil;
            const auto ready = dispatch_semaphore_create(0);
            [MLComputePlan loadContentsOfURL:[NSURL fileURLWithPath:name(path)] configuration:gpuConfiguration()
                completionHandler:^(MLComputePlan* value, NSError* error) {
                    plan = value;
                    failure = error;
                    dispatch_semaphore_signal(ready);
                }];
            if (dispatch_semaphore_wait(ready, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC)) != 0)
                throw std::runtime_error(std::string("Core ML ") + label + " GPU compute plan timed out");
            if (!plan)
                throw std::runtime_error(std::string("Cannot verify Core ML ") + label + " GPU placement: " + message(failure));
            const auto main = plan.modelStructure.program.functions[@"main"];
            if (!main || !verifyGPUBlock(plan, main.block, label))
                throw std::runtime_error(std::string("Core ML ") + label + " model has no verified GPU placement");
            return;
        }} @catch (NSException* error) {
            throw std::runtime_error(std::string("Core ML ") + label + " GPU plan failed: " + (error.reason ?: error.name).UTF8String);
        }
    }
    throw std::runtime_error(std::string("Core ML ") + label + " GPU placement verification requires macOS 14.4 or newer");
}

void CoreMLGraph::verifyRawGPUPlacement(const std::string& path) {
    verifyGPUPlacement(path, GraphKind::Raw);
}

std::string CoreMLGraph::runtimeVersion() {
    const auto version = NSProcessInfo.processInfo.operatingSystemVersion;
    return "coreml-native-fp32-v1:" + std::to_string(version.majorVersion) + "." +
        std::to_string(version.minorVersion) + "." + std::to_string(version.patchVersion);
}

const GraphSignature& CoreMLGraph::signature() const noexcept {
    return impl_->signature;
}

size_t CoreMLGraph::outputElementCount() const noexcept {
    return impl_->outputCount;
}

bool CoreMLGraph::lastOutputZeroCopy() const noexcept {
    return impl_->lastZeroCopy;
}

float* CoreMLGraph::inputSlotData(int slotIndex, size_t inputIndex) {
    auto& slot = impl_->ensureSlot(slotIndex);
    if (inputIndex >= slot.inputPtrs.size()) {
        throw std::invalid_argument("Core ML input index out of range");
    }
    return slot.inputPtrs[inputIndex];
}

const float* CoreMLGraph::runSlot(int slotIndex, const std::vector<const float*>& externalInputs) {
    auto& slot = impl_->ensureSlot(slotIndex);
    if (!externalInputs.empty()) {
        if (externalInputs.size() != impl_->inputCounts.size()) {
            throw std::invalid_argument("Core ML input count mismatch");
        }
        for (size_t i = 0; i < externalInputs.size(); ++i) {
            if (!externalInputs[i]) {
                throw std::invalid_argument("Core ML input pointer is null");
            }
            if (externalInputs[i] != slot.inputPtrs[i]) {
                std::memcpy(slot.inputPtrs[i], externalInputs[i], impl_->inputCounts[i] * sizeof(float));
            }
        }
    }
    for (size_t i = 0; i < slot.inputPtrs.size(); ++i) {
        if (!allFiniteFloats(slot.inputPtrs[i], slot.inputCounts[i])) {
            throw std::invalid_argument("Core ML input is nonfinite or has the wrong shape");
        }
    }
    std::lock_guard<std::mutex> runLock(impl_->runMutex);
    @try { @autoreleasepool {
        NSError* error = nil;
        id<MLFeatureProvider> result = [impl_->model predictionFromFeatures:slot.provider options:slot.predOptions error:&error];
        if (!result) throw std::runtime_error("Core ML inference failed: " + message(error));
        MLMultiArray* output = [result featureValueForName:impl_->outputName].multiArrayValue;
        if (!output || output.dataType != MLMultiArrayDataTypeFloat32 || !matches(output.shape, impl_->signature.outputShape))
            throw ModelContractError("Core ML output contract changed");
        const auto& shape = impl_->signature.outputShape;
        const size_t cs = output.strides[1].unsignedLongLongValue;
        const size_t ys = output.strides[2].unsignedLongLongValue;
        const size_t xs = output.strides[3].unsignedLongLongValue;
        const size_t H = static_cast<size_t>(shape[2]);
        const size_t W = static_cast<size_t>(shape[3]);
        const size_t C = static_cast<size_t>(shape[1]);
        const bool backingUsed = (output == slot.outputBacking) ||
            (output.dataPointer == slot.outputPtr && xs == 1 && ys == W && cs == H * W);
        impl_->lastZeroCopy = backingUsed;
        if (!backingUsed) {
            const float* data = static_cast<const float*>(output.dataPointer);
            if (xs == 1 && ys == W && cs == H * W) {
                std::memcpy(slot.outputPtr, data, slot.outputCount * sizeof(float));
            } else if (xs == 1) {
                for (size_t c = 0; c < C; ++c) {
                    for (size_t y = 0; y < H; ++y) {
                        std::memcpy(slot.outputPtr + (c * H + y) * W, data + c * cs + y * ys, W * sizeof(float));
                    }
                }
            } else {
                for (size_t c = 0; c < C; ++c) {
                    for (size_t y = 0; y < H; ++y) {
                        for (size_t x = 0; x < W; ++x) {
                            slot.outputPtr[(c * H + y) * W + x] = data[c * cs + y * ys + x * xs];
                        }
                    }
                }
            }
        }
        if (!allFiniteFloats(slot.outputPtr, slot.outputCount))
            throw ModelContractError("Core ML returned nonfinite pixels");
        return slot.outputPtr;
    }} @catch (NSException* error) {
        throw std::runtime_error(std::string("Core ML inference exception: ") + (error.reason ?: error.name).UTF8String);
    }
}

std::vector<float> CoreMLGraph::run(const std::vector<std::vector<float>>& inputs) {
    if (inputs.size() != impl_->inputCounts.size()) throw std::invalid_argument("Core ML input count mismatch");
    std::vector<const float*> ptrs(inputs.size());
    for (size_t i = 0; i < inputs.size(); ++i) {
        if (inputs[i].size() != impl_->inputCounts[i])
            throw std::invalid_argument("Core ML input is nonfinite or has the wrong shape");
        ptrs[i] = inputs[i].data();
    }
    const float* outPtr = runSlot(0, ptrs);
    return {outPtr, outPtr + impl_->outputCount};
}
}

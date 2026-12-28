#include "backends/ai/object/object_networks.h"
#include "backends/ai/ai_errors.h"
#include "backends/ai/stop_watch.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>
#include <utility>

#import <CoreGraphics/CoreGraphics.h>
#import <CoreML/CoreML.h>
#import <Foundation/Foundation.h>
#import <TargetConditionals.h>
#import <Vision/Vision.h>

namespace sony2fuji::ai {
namespace {

std::string text(NSError* error) { return error ? error.localizedDescription.UTF8String : "unknown error"; }

struct Tensor {
    NSString* name;
    NSArray<NSNumber*>* shape;
};
std::vector<Tensor> imageTensors() { return {{@"image", @[@1, @3, @1024, @1024]}}; }
std::vector<Tensor> featureTensors() {
    return {{@"image_embed", @[@1, @256, @64, @64]}, {@"high_res_0", @[@1, @32, @256, @256]}, {@"high_res_1", @[@1, @64, @128, @128]}};
}
std::vector<Tensor> questionTensors() {
    std::vector<Tensor> all = featureTensors();
    all.insert(all.end(), {{@"points", @[@1, @32, @2]}, {@"labels", @[@1, @32]}, {@"mask", @[@1, @1, @256, @256]}, {@"has_mask", @[@1]}});
    return all;
}
std::vector<Tensor> answerTensors() { return {{@"masks", @[@1, @4, @256, @256]}, {@"quality", @[@1, @4]}}; }
static_assert(object::kNetworkSize == 1024 && object::kLogitSize == 256 && object::kPromptSlots == 32 && object::kCandidates == 4);

// 输出的内存排列由 Core ML 决定，行与行之间可能有空隙。
void copyOut(MLMultiArray* from, float* to) {
    const NSUInteger rank = from.shape.count;
    const NSInteger columns = from.shape[rank - 1].integerValue, step = from.strides[rank - 1].integerValue;
    [from getBytesWithHandler:^(const void* bytes, NSInteger) {
        const float* base = static_cast<const float*>(bytes);
        float* out = to;
        std::vector<NSInteger> index(rank, 0);
        for (NSInteger row = 0; row < from.count / columns; ++row) {
            NSInteger offset = 0;
            for (NSUInteger axis = 0; axis + 1 < rank; ++axis) offset += index[axis] * from.strides[axis].integerValue;
            if (step == 1) std::memcpy(out, base + offset, static_cast<size_t>(columns) * sizeof(float));
            else for (NSInteger x = 0; x < columns; ++x) out[x] = base[offset + x * step];
            out += columns;
            for (NSInteger axis = static_cast<NSInteger>(rank) - 2; axis >= 0; --axis) {
                if (++index[axis] < from.shape[axis].integerValue) break;
                index[axis] = 0;
            }
        }
    }];
}

class Network {
public:
    Network(const std::string& path, std::vector<Tensor> inputs, std::vector<Tensor> outputs)
        : inputs_(std::move(inputs)), outputs_(std::move(outputs)) {
        MLModelConfiguration* configuration = [MLModelConfiguration new];
        // 解码器放到神经网络引擎上结果是错的；Core ML 没有“只用显卡”的选项。
        configuration.computeUnits = MLComputeUnitsCPUAndGPU;
        configuration.allowLowPrecisionAccumulationOnGPU = NO;
        NSError* error = nil;
        model_ = [MLModel modelWithContentsOfURL:[NSURL fileURLWithPath:@(path.c_str()) isDirectory:YES] configuration:configuration error:&error];
        if (!model_) throw std::runtime_error("Cannot load the object model: " + text(error));
        MLModelDescription* description = model_.modelDescription;
        if (description.inputDescriptionsByName.count != inputs_.size()) throw ModelContractError("The object model has unexpected inputs");
        check(description.inputDescriptionsByName, inputs_);
        check(description.outputDescriptionsByName, outputs_);
    }

    void run(const std::vector<const float*>& in, const std::vector<float*>& out) const {
        NSError* error = nil;
        NSMutableDictionary<NSString*, MLFeatureValue*>* features = [NSMutableDictionary dictionary];
        for (size_t i = 0; i < inputs_.size(); ++i) {
            NSArray<NSNumber*>* shape = inputs_[i].shape;
            NSMutableArray<NSNumber*>* strides = [shape mutableCopy];
            NSInteger step = 1;
            for (NSInteger axis = static_cast<NSInteger>(shape.count) - 1; axis >= 0; --axis) {
                strides[axis] = @(step);
                step *= shape[axis].integerValue;
            }
            MLMultiArray* array = [[MLMultiArray alloc] initWithDataPointer:const_cast<float*>(in[i]) shape:shape
                dataType:MLMultiArrayDataTypeFloat32 strides:strides deallocator:nil error:&error];
            if (!array) throw std::runtime_error("Cannot prepare the object model input: " + text(error));
            features[inputs_[i].name] = [MLFeatureValue featureValueWithMultiArray:array];
        }
        MLDictionaryFeatureProvider* provider = [[MLDictionaryFeatureProvider alloc] initWithDictionary:features error:&error];
        id<MLFeatureProvider> result = provider ? [model_ predictionFromFeatures:provider error:&error] : nil;
        if (!result) throw std::runtime_error("The object model failed: " + text(error));
        for (size_t i = 0; i < outputs_.size(); ++i) {
            MLMultiArray* array = [result featureValueForName:outputs_[i].name].multiArrayValue;
            if (!array || array.dataType != MLMultiArrayDataTypeFloat32 || ![array.shape isEqualToArray:outputs_[i].shape])
                throw ModelContractError("The object model returned an unexpected tensor");
            copyOut(array, out[i]);
        }
    }

private:
    static void check(NSDictionary<NSString*, MLFeatureDescription*>* actual, const std::vector<Tensor>& expected) {
        for (const Tensor& tensor : expected) {
            MLMultiArrayConstraint* constraint = actual[tensor.name].multiArrayConstraint;
            if (!constraint || constraint.dataType != MLMultiArrayDataTypeFloat32 || ![constraint.shape isEqualToArray:tensor.shape])
                throw ModelContractError(std::string("The object model has no matching tensor ") + tensor.name.UTF8String);
        }
    }

    std::vector<Tensor> inputs_, outputs_;
    MLModel* model_ = nil;
};

template <typename Body>
ObjectRun guarded(const Body& body) {
    @autoreleasepool {
        @try {
            try {
                return body();
            } catch (const std::bad_alloc&) {
                return {SubjectRunStatus::OutOfMemory, "Out of memory"};
            } catch (const ModelContractError& error) {
                return {SubjectRunStatus::BadModel, error.what()};
            } catch (const std::exception& error) {
                return {SubjectRunStatus::Failed, error.what()};
            }
        } @catch (NSException* error) {
            return {SubjectRunStatus::Failed, (error.reason ?: error.name).UTF8String};
        }
    }
}

// 照片的内存借给系统用，返回的图不能活得比它久。
CGImageRef croppedImage(const subject::Picture& picture, const subject::Crop& crop) {
    const uint8_t* origin = picture.pixels + crop.y * picture.rowBytes + static_cast<size_t>(crop.x) * picture.channels;
    const size_t bytes = (crop.height - 1u) * picture.rowBytes + static_cast<size_t>(crop.width) * picture.channels;
    CGBitmapInfo info = kCGImageAlphaNone;
    if (picture.channels == 4) info = picture.bgr ? kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little : kCGImageAlphaNoneSkipLast | kCGBitmapByteOrder32Big;
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGDataProviderRef provider = CGDataProviderCreateWithData(nullptr, origin, bytes, nullptr);
    CGImageRef image = CGImageCreate(crop.width, crop.height, 8, 8u * picture.channels, picture.rowBytes, space, info, provider, nullptr, false, kCGRenderingIntentDefault);
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(space);
    return image;
}

// 与 SubjectMaskDetector.hardwareDevice 相同：先神经网络引擎，再显卡，不用处理器。
API_AVAILABLE(macos(14.0), ios(17.0))
id<MLComputeDeviceProtocol> visionDevice(VNRequest* request) {
    NSArray<id<MLComputeDeviceProtocol>>* devices = [request supportedComputeStageDevicesAndReturnError:nil][VNComputeStageMain];
    for (Class wanted in @[MLNeuralEngineComputeDevice.class, MLGPUComputeDevice.class])
        for (id<MLComputeDeviceProtocol> device in devices)
            if ([device isKindOfClass:wanted]) return device;
    return nil;
}

ObjectRun findForeground(const subject::Picture& picture, const subject::Crop& crop, const std::function<bool()>& shouldStop,
                         const std::function<void(const float*)>& found) {
    if (@available(macOS 14.0, iOS 17.0, *)) {
        const std::unique_ptr<CGImage, decltype(&CGImageRelease)> image(croppedImage(picture, crop), CGImageRelease);
        if (!image) return {SubjectRunStatus::Failed, "Cannot crop the picture"};
        VNGenerateForegroundInstanceMaskRequest* request = [VNGenerateForegroundInstanceMaskRequest new];
        id<MLComputeDeviceProtocol> device = visionDevice(request);
        if (!device) return {SubjectRunStatus::Unsupported, "Vision has no hardware device"};
        [request setComputeDevice:device forComputeStage:VNComputeStageMain];
        VNImageRequestHandler* handler = [[VNImageRequestHandler alloc] initWithCGImage:image.get() options:@{}];
        NSError* error = nil;
        bool done = false;
        {
            StopWatch watch([request] { [request cancel]; }, shouldStop);
            done = [handler performRequests:@[request] error:&error];
            if (watch.finish()) return {SubjectRunStatus::Stopped, "Stopped"};
        }
        if (!done) return {SubjectRunStatus::Failed, "Vision failed: " + text(error)};
        VNInstanceMaskObservation* observation = request.results.firstObject;
        std::vector<float> mask(static_cast<size_t>(crop.width) * crop.height);
        __block std::vector<NSUInteger> instances;
        [observation.allInstances enumerateIndexesUsingBlock:^(NSUInteger index, BOOL*) { instances.push_back(index); }];
        for (const NSUInteger instance : instances) {
            @autoreleasepool {
                CVPixelBufferRef buffer = [observation generateScaledMaskForImageForInstances:[NSIndexSet indexSetWithIndex:instance]
                                                                           fromRequestHandler:handler error:&error];
                if (!buffer) return {SubjectRunStatus::Failed, "Vision gave no mask: " + text(error)};
                const std::unique_ptr<__CVBuffer, decltype(&CVPixelBufferRelease)> owner(buffer, CVPixelBufferRelease);
                if (CVPixelBufferGetPixelFormatType(buffer) != kCVPixelFormatType_OneComponent32Float ||
                    CVPixelBufferGetWidth(buffer) != crop.width || CVPixelBufferGetHeight(buffer) != crop.height ||
                    CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
                    return {SubjectRunStatus::Failed, "Vision gave an unexpected mask"};
                const auto* rows = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(buffer));
                for (uint32_t y = 0; y < crop.height; ++y)
                    std::memcpy(mask.data() + static_cast<size_t>(y) * crop.width, rows + y * CVPixelBufferGetBytesPerRow(buffer), crop.width * sizeof(float));
                CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
                found(mask.data());
            }
        }
        return {SubjectRunStatus::Ok, {}};
    }
    return {SubjectRunStatus::Unsupported, "Vision foreground masks need macOS 14 or iOS 17"};
}

}

bool objectHardwareAvailable() noexcept {
#if defined(__aarch64__) && !TARGET_OS_SIMULATOR
    if (@available(macOS 14.4, iOS 17.4, *)) {
        @try {
            for (id<MLComputeDeviceProtocol> device in MLModel.availableComputeDevices)
                if ([device isKindOfClass:MLGPUComputeDevice.class]) return true;
        } @catch (NSException*) {
        }
    }
#endif
    return false;
}

ObjectNetworks objectNetworks(const std::string&) {
    auto decoder = std::make_shared<std::unique_ptr<Network>>();
    ObjectNetworks networks;
    networks.encode = [](const std::string& path, bool, const std::function<void(float*)>& fillInput,
                         const std::function<bool()>& shouldStop, ObjectFeatures& features) {
        return guarded([&]() -> ObjectRun {
            const Network encoder(path, imageTensors(), featureTensors());
            if (shouldStop()) return {SubjectRunStatus::Stopped, "Stopped before the picture was read"};
            std::vector<float> input(3u * object::kNetworkSize * object::kNetworkSize);
            fillInput(input.data());
            std::vector<float*> out;
            for (size_t i = 0; i < features.maps.size(); ++i) {
                features.maps[i].resize(kObjectFeatureSizes[i]);
                out.push_back(features.maps[i].data());
            }
            encoder.run({input.data()}, out);
            return {SubjectRunStatus::Ok, {}};
        });
    };
    networks.decode = [decoder](const std::string& path, const ObjectFeatures& features, const object::Question& question,
                                const std::function<bool()>&, ObjectAnswer& answer) {
        return guarded([&]() -> ObjectRun {
            if (!*decoder) *decoder = std::make_unique<Network>(path, questionTensors(), answerTensors());
            constexpr size_t kLogits = static_cast<size_t>(object::kLogitSize) * object::kLogitSize;
            const std::vector<float> none(question.mask.empty() ? kLogits : 0u);
            const float hasMask = question.mask.empty() ? 0.0f : 1.0f;
            answer.masks.resize(object::kCandidates * kLogits);
            answer.quality.resize(object::kCandidates);
            (*decoder)->run({features.maps[0].data(), features.maps[1].data(), features.maps[2].data(), question.points.data(),
                             question.labels.data(), question.mask.empty() ? none.data() : question.mask.data(), &hasMask},
                            {answer.masks.data(), answer.quality.data()});
            return {SubjectRunStatus::Ok, {}};
        });
    };
    networks.fineMask = [](const subject::Picture& picture, const subject::Crop& crop, const std::function<bool()>& shouldStop,
                           const std::function<void(const float*)>& found) {
        return guarded([&] { return findForeground(picture, crop, shouldStop, found); });
    };
    networks.release = [decoder] { decoder->reset(); };
    return networks;
}
}

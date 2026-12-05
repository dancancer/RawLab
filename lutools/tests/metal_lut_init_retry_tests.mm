#import <Metal/Metal.h>

#include <cstdlib>
#include <iostream>

// 替身只实现初始化使用的消息，测试不要求宿主机有 Metal 硬件。
@interface LutInitDevice : NSObject
- (id<MTLCommandQueue>)newCommandQueue;
- (id<MTLLibrary>)newLibraryWithSource:(NSString*)source options:(MTLCompileOptions*)options error:(NSError**)error;
- (id<MTLFunction>)newFunctionWithName:(NSString*)name;
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)function error:(NSError**)error;
@end

@implementation LutInitDevice
- (id<MTLCommandQueue>)newCommandQueue { return (id<MTLCommandQueue>)[NSObject new]; }
- (id<MTLLibrary>)newLibraryWithSource:(NSString*)source options:(MTLCompileOptions*)options error:(NSError**)error {
    return (id<MTLLibrary>)[LutInitDevice new];
}
- (id<MTLFunction>)newFunctionWithName:(NSString*)name { return (id<MTLFunction>)[NSObject new]; }
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)function error:(NSError**)error {
    return (id<MTLComputePipelineState>)[NSObject new];
}
@end

// Simulates a macOS x86_64 VM / paravirtual MTLDevice whose -architecture returns nil despite
// supporting -newLibraryWithData:error: and -newBinaryArchiveWithDescriptor:error:.
@interface NilArchMetallibDevice : LutInitDevice
@property (nonatomic, assign) BOOL calledPrecompiled;
@property (nonatomic, assign) BOOL calledBinaryArchive;
- (id)architecture;
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError**)error;
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor*)descriptor error:(NSError**)error;
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor*)descriptor
                                                             options:(MTLPipelineOption)options
                                                          reflection:(MTLAutoreleasedComputePipelineReflection*)reflection
                                                               error:(NSError**)error;
@end

@implementation NilArchMetallibDevice
- (id)architecture { return nil; }
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError**)error {
    (void)data;
    (void)error;
    self.calledPrecompiled = YES;
    return (id<MTLLibrary>)[LutInitDevice new];
}
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor*)descriptor error:(NSError**)error {
    (void)descriptor;
    (void)error;
    self.calledBinaryArchive = YES;
    return (id<MTLBinaryArchive>)[NSObject new];
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor*)descriptor
                                                             options:(MTLPipelineOption)options
                                                          reflection:(MTLAutoreleasedComputePipelineReflection*)reflection
                                                               error:(NSError**)error {
    (void)descriptor;
    (void)options;
    (void)reflection;
    (void)error;
    return (id<MTLComputePipelineState>)[NSObject new];
}
@end

@interface ValidArchMetallibDevice : NilArchMetallibDevice
@end

@implementation ValidArchMetallibDevice
- (id)architecture { return [NSObject new]; }
@end

static int deviceAttempts = 0;
static id<MTLDevice> createTestDevice() {
    ++deviceAttempts;
    return deviceAttempts == 1 ? nil : (id<MTLDevice>)[LutInitDevice new];
}

// 仅此测试翻译单元替换设备工厂，直接执行真实私有初始化代码，不改变公共 ABI。
#define MTLCreateSystemDefaultDevice createTestDevice
#include "../src/gpu/metal_lut.mm"
#undef MTLCreateSystemDefaultDevice

static void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << std::endl;
        std::exit(1);
    }
}

int main() {
    require(getMetalContext() == nullptr, "first Metal device failure returns no context");
    auto* recovered = getMetalContext();
    require(recovered != nullptr, "second Metal call retries instead of caching initialization failure");
    require(recovered->queue != nil && recovered->pipeline != nil, "retry publishes a complete Metal context");
    require(deviceAttempts == 2, "failed Metal initialization is attempted again");
    require(getMetalContext() == recovered && deviceAttempts == 2, "successful Metal context remains cached");
    static const uint8_t kFakeMetallib[4] = {0x4d, 0x54, 0x4c, 0x42};
    auto fallbackLoaded = sony2fuji::loadMetalLibraryWithFallback(
        (id<MTLDevice>)[LutInitDevice new], "lut", kFakeMetallib, sizeof(kFakeMetallib), @"kernel void k(){}", nil);
    require(fallbackLoaded.library != nil && !fallbackLoaded.usedPrecompiled,
            "mock device without newLibraryWithData:error: falls back to source compile");

    NilArchMetallibDevice* nilArchDev = [NilArchMetallibDevice new];
    auto nilArchLoaded = sony2fuji::loadMetalLibraryWithFallback(
        (id<MTLDevice>)nilArchDev, "lut", kFakeMetallib, sizeof(kFakeMetallib), @"kernel void k(){}", nil);
    require(nilArchLoaded.library != nil && !nilArchLoaded.usedPrecompiled &&
            !nilArchDev.calledPrecompiled && !nilArchDev.calledBinaryArchive &&
            nilArchLoaded.binaryArchive == nil,
            "device with nil architecture skips precompiled metallib and binary archive");

    ValidArchMetallibDevice* validArchDev = [ValidArchMetallibDevice new];
    auto validArchLoaded = sony2fuji::loadMetalLibraryWithFallback(
        (id<MTLDevice>)validArchDev, "lut", kFakeMetallib, sizeof(kFakeMetallib), @"kernel void k(){}", nil);
#if defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR
    require(validArchLoaded.library != nil && !validArchLoaded.usedPrecompiled,
            "simulator always skips precompiled metallib");
#else
    require(validArchLoaded.library != nil && validArchLoaded.usedPrecompiled && validArchDev.calledPrecompiled,
            "device with non-nil architecture uses precompiled metallib");
#endif
    return 0;
}

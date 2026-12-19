#import <Metal/Metal.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <unistd.h>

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

@interface FakeMetalArchitecture : NSObject
@property (nonatomic, copy) NSString* name;
+ (instancetype)architectureWithName:(NSString*)name;
@end

@implementation FakeMetalArchitecture
+ (instancetype)architectureWithName:(NSString*)name {
    FakeMetalArchitecture* arch = [FakeMetalArchitecture new];
    arch.name = name;
    return arch;
}
@end

@interface UnknownArchMetallibDevice : NilArchMetallibDevice
@end

@implementation UnknownArchMetallibDevice
- (id)architecture { return [FakeMetalArchitecture architectureWithName:@"Unknown"]; }
@end

@interface EmptyArchMetallibDevice : NilArchMetallibDevice
@end

@implementation EmptyArchMetallibDevice
- (id)architecture { return [FakeMetalArchitecture architectureWithName:@""]; }
@end

@interface WhitespaceArchMetallibDevice : NilArchMetallibDevice
@end

@implementation WhitespaceArchMetallibDevice
- (id)architecture { return [FakeMetalArchitecture architectureWithName:@"   "]; }
@end

@interface ValidArchMetallibDevice : NilArchMetallibDevice
@end

@implementation ValidArchMetallibDevice
- (id)architecture { return [FakeMetalArchitecture architectureWithName:@"applegpu_g15s"]; }
@end

#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
@interface NilTargetArchMetallibDevice : ValidArchMetallibDevice
- (id)targetDeviceArchitecture;
@end

@implementation NilTargetArchMetallibDevice
- (id)targetDeviceArchitecture { return nil; }
@end

@interface ValidTargetArchMetallibDevice : ValidArchMetallibDevice
- (id)targetDeviceArchitecture;
@end

@implementation ValidTargetArchMetallibDevice
- (id)targetDeviceArchitecture { return [FakeMetalArchitecture architectureWithName:@"applegpu_g15s"]; }
@end
#endif

static int deviceAttempts = 0;
static id<MTLDevice> createTestDevice() {
    ++deviceAttempts;
    return deviceAttempts == 1 ? nil : (id<MTLDevice>)[LutInitDevice new];
}

// 仅此测试翻译单元替换设备工厂，直接执行真实私有初始化代码，不改变公共 ABI。
#define MTLCreateSystemDefaultDevice createTestDevice
#include "../src/backends/gpu/metal/metal_lut.mm"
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

    const char* prevArchiveDir = std::getenv("RAWLAB_METAL_ARCHIVE_DIR");
    std::string savedArchiveDir = prevArchiveDir ? prevArchiveDir : "";
    NSString* tmpArchiveDir = [NSTemporaryDirectory() stringByAppendingPathComponent:
        [NSString stringWithFormat:@"rawlab-metal-lut-retry-%d", getpid()]];
    setenv("RAWLAB_METAL_ARCHIVE_DIR", tmpArchiveDir.UTF8String, 1);

    NilArchMetallibDevice* nilArchDev = [NilArchMetallibDevice new];
    auto nilArchLoaded = sony2fuji::loadMetalLibraryWithFallback(
        (id<MTLDevice>)nilArchDev, "lut", kFakeMetallib, sizeof(kFakeMetallib), @"kernel void k(){}", nil);
    require(nilArchLoaded.library != nil && !nilArchLoaded.usedPrecompiled &&
            !nilArchDev.calledPrecompiled && !nilArchDev.calledBinaryArchive &&
            nilArchLoaded.binaryArchive == nil,
            "device with nil architecture skips precompiled metallib and binary archive");

    UnknownArchMetallibDevice* unknownArchDev = [UnknownArchMetallibDevice new];
    auto unknownArchLoaded = sony2fuji::loadMetalLibraryWithFallback(
        (id<MTLDevice>)unknownArchDev, "lut", kFakeMetallib, sizeof(kFakeMetallib), @"kernel void k(){}", nil);
    require(unknownArchLoaded.library != nil && !unknownArchLoaded.usedPrecompiled &&
            !unknownArchDev.calledPrecompiled && !unknownArchDev.calledBinaryArchive &&
            unknownArchLoaded.binaryArchive == nil,
            "device with Unknown architecture name skips precompiled metallib and binary archive");

    EmptyArchMetallibDevice* emptyArchDev = [EmptyArchMetallibDevice new];
    auto emptyArchLoaded = sony2fuji::loadMetalLibraryWithFallback(
        (id<MTLDevice>)emptyArchDev, "lut", kFakeMetallib, sizeof(kFakeMetallib), @"kernel void k(){}", nil);
    require(emptyArchLoaded.library != nil && !emptyArchLoaded.usedPrecompiled &&
            !emptyArchDev.calledPrecompiled && !emptyArchDev.calledBinaryArchive &&
            emptyArchLoaded.binaryArchive == nil,
            "device with empty architecture name skips precompiled metallib and binary archive");

    WhitespaceArchMetallibDevice* wsArchDev = [WhitespaceArchMetallibDevice new];
    auto wsArchLoaded = sony2fuji::loadMetalLibraryWithFallback(
        (id<MTLDevice>)wsArchDev, "lut", kFakeMetallib, sizeof(kFakeMetallib), @"kernel void k(){}", nil);
    require(wsArchLoaded.library != nil && !wsArchLoaded.usedPrecompiled &&
            !wsArchDev.calledPrecompiled && !wsArchDev.calledBinaryArchive &&
            wsArchLoaded.binaryArchive == nil,
            "device with whitespace architecture name skips precompiled metallib and binary archive");

#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
    NilTargetArchMetallibDevice* nilTargetArchDev = [NilTargetArchMetallibDevice new];
    auto nilTargetArchLoaded = sony2fuji::loadMetalLibraryWithFallback(
        (id<MTLDevice>)nilTargetArchDev, "lut", kFakeMetallib, sizeof(kFakeMetallib), @"kernel void k(){}", nil);
    require(nilTargetArchLoaded.library != nil && !nilTargetArchLoaded.usedPrecompiled &&
            !nilTargetArchDev.calledPrecompiled && !nilTargetArchDev.calledBinaryArchive &&
            nilTargetArchLoaded.binaryArchive == nil,
            "macOS device with nil targetDeviceArchitecture skips precompiled metallib and binary archive");

    const char* shaderVal = std::getenv("MTL_SHADER_VALIDATION");
    const bool shaderValidationActive = shaderVal && shaderVal[0] == '1';
    ValidTargetArchMetallibDevice* validTargetArchDev = [ValidTargetArchMetallibDevice new];
    auto validTargetArchLoaded = sony2fuji::loadMetalLibraryWithFallback(
        (id<MTLDevice>)validTargetArchDev, "lut", kFakeMetallib, sizeof(kFakeMetallib), @"kernel void k(){}", nil);
    require(validTargetArchLoaded.library != nil && validTargetArchLoaded.usedPrecompiled &&
            validTargetArchDev.calledPrecompiled &&
            (shaderValidationActive || (validTargetArchDev.calledBinaryArchive && validTargetArchLoaded.binaryArchive != nil)),
            "macOS device with explicit non-nil targetDeviceArchitecture uses precompiled metallib and binary archive");
#endif

    ValidArchMetallibDevice* validArchDev = [ValidArchMetallibDevice new];
    auto validArchLoaded = sony2fuji::loadMetalLibraryWithFallback(
        (id<MTLDevice>)validArchDev, "lut", kFakeMetallib, sizeof(kFakeMetallib), @"kernel void k(){}", nil);
#if defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR
    require(validArchLoaded.library != nil && !validArchLoaded.usedPrecompiled,
            "simulator always skips precompiled metallib");
#else
    require(validArchLoaded.library != nil && validArchLoaded.usedPrecompiled && validArchDev.calledPrecompiled,
            "device with valid architecture uses precompiled metallib");
#endif
    [[NSFileManager defaultManager] removeItemAtPath:tmpArchiveDir error:nil];
    if (prevArchiveDir) setenv("RAWLAB_METAL_ARCHIVE_DIR", savedArchiveDir.c_str(), 1);
    else unsetenv("RAWLAB_METAL_ARCHIVE_DIR");
    return 0;
}

#pragma once

#include "gpu/metal_embedded_libraries.h"

#include <CommonCrypto/CommonDigest.h>
#include <Foundation/Foundation.h>
#include <Metal/Metal.h>
#include <TargetConditionals.h>
#include <dispatch/dispatch.h>
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
#include <objc/message.h>
#include <objc/runtime.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>

namespace sony2fuji {

inline MTLCompileOptions* createSafeMetalCompileOptions(bool strictMath) {
    MTLCompileOptions* options = [MTLCompileOptions new];
    if (!strictMath) {
        return options;
    }
    if (@available(macOS 15.0, iOS 18.0, *)) {
        options.mathMode = MTLMathModeSafe;
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        options.fastMathEnabled = NO;
#pragma clang diagnostic pop
    }
    return options;
}

inline std::string computeMetalArchiveKey(const char* libraryName, const char* sourceUtf8, id<MTLDevice> device) {
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    if (libraryName) {
        CC_SHA256_Update(&ctx, libraryName, static_cast<CC_LONG>(std::strlen(libraryName)));
    }
    CC_SHA256_Update(&ctx, "\n", 1);
    if (sourceUtf8) {
        CC_SHA256_Update(&ctx, sourceUtf8, static_cast<CC_LONG>(std::strlen(sourceUtf8)));
    }
    CC_SHA256_Update(&ctx, "\n", 1);
    const char* devName = (device && [device respondsToSelector:@selector(name)] && device.name)
        ? [device.name UTF8String]
        : "";
    if (devName) {
        CC_SHA256_Update(&ctx, devName, static_cast<CC_LONG>(std::strlen(devName)));
    }
    CC_SHA256_Update(&ctx, "\n", 1);
    const char* osVer = [[NSProcessInfo processInfo].operatingSystemVersionString UTF8String];
    if (osVer) {
        CC_SHA256_Update(&ctx, osVer, static_cast<CC_LONG>(std::strlen(osVer)));
    }
    uint8_t digest[CC_SHA256_DIGEST_LENGTH]{};
    CC_SHA256_Final(digest, &ctx);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (int i = 0; i < 16; ++i) {
        out.push_back(kHex[(digest[i] >> 4) & 0xF]);
        out.push_back(kHex[digest[i] & 0xF]);
    }
    return out;
}

inline NSURL* resolveMetalArchiveURL(const char* libraryName, const std::string& digestHex) {
    if (!libraryName || digestHex.empty()) return nil;
    NSString* baseDir = nil;
    if (const char* overrideDir = std::getenv("RAWLAB_METAL_ARCHIVE_DIR")) {
        if (*overrideDir) {
            baseDir = [NSString stringWithUTF8String:overrideDir];
        }
    }
    if (!baseDir) {
        NSArray<NSString*>* caches =
            NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES);
        NSString* root = caches.firstObject ? caches.firstObject : NSTemporaryDirectory();
        baseDir = [[root stringByAppendingPathComponent:@"RawLab"]
            stringByAppendingPathComponent:@"MetalArchives"];
    }
    if (!baseDir) return nil;
    [[NSFileManager defaultManager] createDirectoryAtPath:baseDir
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    NSString* filename = [NSString stringWithFormat:@"%s_%s.metallibarchive",
                                                    libraryName, digestHex.c_str()];
    return [NSURL fileURLWithPath:[baseDir stringByAppendingPathComponent:filename]];
}

struct MetalLibraryLoadResult {
    id<MTLLibrary> library = nil;
    id<MTLBinaryArchive> binaryArchive = nil;
    NSURL* archiveURL = nil;
    bool usedPrecompiled = false;
    bool archiveLoadedFromDisk = false;
    bool archiveDirty = false;
};

inline bool metalDeviceAllowsPrecompiledAndArchive(id<MTLDevice> device) {
#if defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR
    // Apple's iOS Simulator MTLDevice has nil targetDeviceArchitecture; calling
    // newLibraryWithData: or MTLBinaryArchive triggers an abort in
    // +[MTLLoader sliceIDForDevice:...]. Use source compile.
    (void)device;
    return false;
#else
    if (!device) return false;
    if (@available(macOS 14.0, iOS 17.0, *)) {
        if ([device respondsToSelector:@selector(architecture)]) {
            // Although MTLDevice.architecture is annotated nonnull, virtualized Metal devices
            // either return nil (e.g. MTLSimDevice) or inherit -[_MTLDevice architecture], which
            // wraps a nil underlying targetDeviceArchitecture into MTLArchitecture(0, 0) whose
            // name is @"Unknown" — while +[MTLLoader sliceIDForDevice:...] aborts on nil target
            // architecture during newLibraryWithData: and MTLBinaryArchive operations.
            id arch = device.architecture;
            if (arch == nil) {
                return false;
            }
            if ([arch respondsToSelector:@selector(name)]) {
                NSString* archName = ((MTLArchitecture*)arch).name;
                NSString* trimmed = archName
                    ? [archName stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
                    : nil;
                if (!trimmed || trimmed.length == 0 ||
                    [trimmed caseInsensitiveCompare:@"unknown"] == NSOrderedSame) {
                    return false;
                }
            }
        }
    }
#if defined(TARGET_OS_OSX) && TARGET_OS_OSX
    // +[MTLLoader sliceIDForDevice:legacyDriverVersion:airntDriverVersion:] asserts directly on
    // -[MTLDevice targetDeviceArchitecture] != nil. Guard with dynamic lookup and return-type
    // inspection on macOS desktop only so even virtual drivers that synthesize a non-"Unknown"
    // public architecture name safely fall back to newLibraryWithSource:.
    const SEL targetArchSel = NSSelectorFromString(@"targetDeviceArchitecture");
    if (Method targetArchMethod = class_getInstanceMethod(object_getClass(device), targetArchSel)) {
        char retType[8] = {};
        method_getReturnType(targetArchMethod, retType, sizeof(retType));
        if (retType[0] == '@') {
            auto getTargetArch = reinterpret_cast<id (*)(id, SEL)>(objc_msgSend);
            if (getTargetArch(device, targetArchSel) == nil) {
                return false;
            }
        }
    }
#endif
    return true;
#endif
}

inline MetalLibraryLoadResult loadMetalLibraryWithFallback(
    id<MTLDevice> device,
    const char* libraryName,
    const uint8_t* embeddedBytes,
    size_t embeddedSize,
    NSString* fallbackSource,
    MTLCompileOptions* compileOptions,
    NSError** outError = nullptr
) {
    MetalLibraryLoadResult result;
    if (!device) return result;
    const bool allowPrecompiledAndArchive = metalDeviceAllowsPrecompiledAndArchive(device);
    if (allowPrecompiledAndArchive && embeddedBytes && embeddedSize > 0 &&
        [device respondsToSelector:@selector(newLibraryWithData:error:)]) {
        dispatch_data_t data = dispatch_data_create(
            embeddedBytes, embeddedSize, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0),
            DISPATCH_DATA_DESTRUCTOR_DEFAULT);
        if (data) {
            NSError* preErr = nil;
            id<MTLLibrary> lib = [device newLibraryWithData:data error:&preErr];
            if (lib && !preErr) {
                result.library = lib;
                result.usedPrecompiled = true;
            }
        }
    }
    if (!result.library && fallbackSource) {
        NSError* srcErr = nil;
        result.library = [device newLibraryWithSource:fallbackSource options:compileOptions error:&srcErr];
        if (outError && srcErr) *outError = srcErr;
    }
    if (!result.library) return result;

    const char* shaderVal = std::getenv("MTL_SHADER_VALIDATION");
    const bool shaderValidationActive = shaderVal && shaderVal[0] == '1';
    const bool deviceSupportsArchive =
        allowPrecompiledAndArchive &&
        [device respondsToSelector:@selector(newBinaryArchiveWithDescriptor:error:)] &&
        [device respondsToSelector:@selector(newComputePipelineStateWithDescriptor:options:reflection:error:)];
    if (!shaderValidationActive && deviceSupportsArchive) {
        if (@available(macOS 11.0, iOS 14.0, *)) {
            const char* sourceUtf8 = fallbackSource ? [fallbackSource UTF8String] : "";
            const std::string key = computeMetalArchiveKey(libraryName, sourceUtf8, device);
            result.archiveURL = resolveMetalArchiveURL(libraryName, key);
            if (result.archiveURL) {
                const bool exists = [[NSFileManager defaultManager] fileExistsAtPath:result.archiveURL.path];
                MTLBinaryArchiveDescriptor* desc = [MTLBinaryArchiveDescriptor new];
                if (exists) {
                    desc.url = result.archiveURL;
                    NSError* loadErr = nil;
                    result.binaryArchive = [device newBinaryArchiveWithDescriptor:desc error:&loadErr];
                    if (result.binaryArchive && !loadErr) {
                        result.archiveLoadedFromDisk = true;
                    } else {
                        result.binaryArchive = nil;
                    }
                }
                if (!result.binaryArchive) {
                    desc.url = nil;
                    NSError* createErr = nil;
                    result.binaryArchive = [device newBinaryArchiveWithDescriptor:desc error:&createErr];
                    if (!result.binaryArchive || createErr) {
                        result.binaryArchive = nil;
                    }
                }
            }
        }
    }
    return result;
}

inline MetalLibraryLoadResult loadMetalLibraryForName(
    id<MTLDevice> device,
    const char* libraryName,
    NSString* fallbackSource,
    MTLCompileOptions* compileOptions,
    NSError** outError = nullptr
) {
    size_t size = 0;
    const uint8_t* data = embeddedMetalLibraryData(libraryName, size);
    return loadMetalLibraryWithFallback(device, libraryName, data, size, fallbackSource, compileOptions, outError);
}

inline id<MTLComputePipelineState> makeMetalComputePipeline(
    id<MTLDevice> device,
    MetalLibraryLoadResult& loaded,
    NSString* functionName,
    NSError** outError = nullptr
) {
    if (!device || !loaded.library || !functionName) return nil;
    id<MTLFunction> function = [loaded.library newFunctionWithName:functionName];
    if (!function) return nil;
    if (@available(macOS 11.0, iOS 14.0, *)) {
        if (loaded.binaryArchive) {
            MTLComputePipelineDescriptor* desc = [MTLComputePipelineDescriptor new];
            desc.computeFunction = function;
            desc.binaryArchives = @[loaded.binaryArchive];
            NSError* err = nil;
            id<MTLComputePipelineState> pipeline =
                [device newComputePipelineStateWithDescriptor:desc
                                                      options:MTLPipelineOptionNone
                                                   reflection:nil
                                                        error:&err];
            if (!loaded.archiveLoadedFromDisk) {
                NSError* addErr = nil;
                if ([loaded.binaryArchive addComputePipelineFunctionsWithDescriptor:desc error:&addErr] && !addErr) {
                    loaded.archiveDirty = true;
                }
            }
            if (pipeline && !err) return pipeline;
            if (outError && err) *outError = err;
        }
    }
    return [device newComputePipelineStateWithFunction:function error:outError];
}

inline bool commitMetalBinaryArchive(MetalLibraryLoadResult& loaded) {
    if (@available(macOS 11.0, iOS 14.0, *)) {
        if (!loaded.binaryArchive || !loaded.archiveURL || !loaded.archiveDirty) {
            return false;
        }
        NSError* err = nil;
        const bool ok = [loaded.binaryArchive serializeToURL:loaded.archiveURL error:&err] && !err;
        if (ok) {
            loaded.archiveDirty = false;
            loaded.archiveLoadedFromDisk = true;
        }
        return ok;
    }
    return false;
}

inline NSUInteger clampMetalPow2Threads(id<MTLComputePipelineState> pipeline, NSUInteger desired) noexcept {
    const NSUInteger maxT = pipeline ? pipeline.maxTotalThreadsPerThreadgroup : 0;
    const NSUInteger limit = std::min(desired, maxT);
    if (limit == 0) return 0;
    NSUInteger p = 1;
    while (p <= (limit >> 1)) p <<= 1;
    return p;
}

} // namespace sony2fuji

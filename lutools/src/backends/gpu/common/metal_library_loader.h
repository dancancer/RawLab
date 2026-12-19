#pragma once

#include "backends/gpu/metal/metal_embedded_libraries.h"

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
#include <cerrno>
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
        // The embedded libraries are built with -fno-fast-math, which also selects the precise
        // pow/exp/log/rsqrt. mathMode alone keeps the fast fp32 functions, so the source fallback
        // would differ from the precompiled path by up to a few DN. fastMathEnabled = NO below
        // already implies precise functions.
        options.mathFloatingPointFunctions = MTLMathFloatingPointFunctionsPrecise;
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        options.fastMathEnabled = NO;
#pragma clang diagnostic pop
    }
    return options;
}

// Compile options that change the library binary built from source. nil means Metal's defaults.
inline std::string metalCompileOptionsTag(MTLCompileOptions* options) {
    if (!options) return "default";
    std::string tag = "lang=" + std::to_string(static_cast<unsigned long>(options.languageVersion));
    if (@available(macOS 15.0, iOS 18.0, *)) {
        tag += ";math=" + std::to_string(static_cast<long>(options.mathMode));
        tag += ";fp32=" + std::to_string(static_cast<long>(options.mathFloatingPointFunctions));
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        tag += options.fastMathEnabled ? ";fast=1" : ";fast=0";
#pragma clang diagnostic pop
    }
    return tag;
}

inline std::string computeMetalArchiveKey(const char* libraryName, const char* sourceUtf8, id<MTLDevice> device,
                                          const uint8_t* precompiledBytes, size_t precompiledSize,
                                          MTLCompileOptions* compileOptions) {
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
    CC_SHA256_Update(&ctx, "\n", 1);
    // An archive only serves pipelines built from the same library binary, and an archive loaded
    // from disk is never added to. Without the library origin and options in the key, an archive
    // left by a runtime-compiled build (0.17.x) would be loaded and missed on every launch after
    // switching to the precompiled libraries or to different compile options.
    if (precompiledBytes && precompiledSize > 0) {
        CC_SHA256_Update(&ctx, "precompiled\n", 12);
        CC_SHA256_Update(&ctx, precompiledBytes, static_cast<CC_LONG>(precompiledSize));
    } else {
        const std::string tag = "source\n" + metalCompileOptionsTag(compileOptions);
        CC_SHA256_Update(&ctx, tag.data(), static_cast<CC_LONG>(tag.size()));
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

// 二进制归档只是加速缓存：任何一步失败，管线都照常用普通方式创建。
// 下面记录哪一步失败、Metal 给的错误是什么，只供测试和排查使用（#914）。
enum class MetalArchiveStep : uint8_t {
    None = 0,
    LoadFromDisk,  // 已有归档文件读不进来（随后会新建一个）
    Create,        // newBinaryArchiveWithDescriptor 新建失败
    ResolveUrl,    // 算不出归档文件路径
    AddFunctions,  // addComputePipelineFunctionsWithDescriptor 失败
    Serialize,     // 写盘失败，或归档目录不可用
};

inline const char* metalArchiveStepName(MetalArchiveStep step) {
    switch (step) {
        case MetalArchiveStep::None: return "none";
        case MetalArchiveStep::LoadFromDisk: return "load-from-disk";
        case MetalArchiveStep::Create: return "create";
        case MetalArchiveStep::ResolveUrl: return "resolve-url";
        case MetalArchiveStep::AddFunctions: return "add-functions";
        case MetalArchiveStep::Serialize: return "serialize";
    }
    return "unknown";
}

struct MetalLibraryLoadResult {
    id<MTLLibrary> library = nil;
    id<MTLBinaryArchive> binaryArchive = nil;
    NSURL* archiveURL = nil;
    std::string libraryName;
    bool usedPrecompiled = false;
    bool archiveLoadedFromDisk = false;
    bool archiveDirty = false;
    // 最近一次失败的归档步骤和错误（错误可能为 nil：Metal 失败时不一定给出 NSError）。
    MetalArchiveStep archiveFailedStep = MetalArchiveStep::None;
    NSError* archiveError = nil;
};

inline void recordMetalArchiveFailure(MetalLibraryLoadResult& result, MetalArchiveStep step, NSError* error) {
    result.archiveFailedStep = step;
    result.archiveError = error;
}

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
    if (libraryName) {
        result.libraryName = libraryName;
    }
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
            const std::string key = computeMetalArchiveKey(libraryName, sourceUtf8, device,
                result.usedPrecompiled ? embeddedBytes : nullptr, result.usedPrecompiled ? embeddedSize : 0,
                compileOptions);
            result.archiveURL = resolveMetalArchiveURL(libraryName, key);
            if (!result.archiveURL) {
                recordMetalArchiveFailure(result, MetalArchiveStep::ResolveUrl, nil);
            } else {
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
                        recordMetalArchiveFailure(result, MetalArchiveStep::LoadFromDisk, loadErr);
                    }
                }
                if (!result.binaryArchive) {
                    desc.url = nil;
                    NSError* createErr = nil;
                    result.binaryArchive = [device newBinaryArchiveWithDescriptor:desc error:&createErr];
                    if (!result.binaryArchive || createErr) {
                        result.binaryArchive = nil;
                        recordMetalArchiveFailure(result, MetalArchiveStep::Create, createErr);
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
                } else {
                    recordMetalArchiveFailure(loaded, MetalArchiveStep::AddFunctions, addErr);
                }
            }
            if (pipeline && !err) return pipeline;
            if (outError && err) *outError = err;
        }
    }
    return [device newComputePipelineStateWithFunction:function error:outError];
}

inline bool isLowerHexArchiveDigest(NSString* str) {
    const NSUInteger len = str ? str.length : 0;
    if (len == 0) return false;
    for (NSUInteger i = 0; i < len; ++i) {
        const unichar c = [str characterAtIndex:i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

inline void pruneStaleMetalArchives(NSURL* keepURL, const std::string& libraryName) {
    if (!keepURL || libraryName.empty()) return;
    @autoreleasepool {
        NSString* dirPath = keepURL.URLByDeletingLastPathComponent.path;
        NSString* keepName = keepURL.lastPathComponent;
        if (!dirPath || !keepName || keepName.length == 0) return;
        NSString* prefix = [NSString stringWithFormat:@"%s_", libraryName.c_str()];
        NSString* suffix = @".metallibarchive";
        NSFileManager* fm = [NSFileManager defaultManager];
        NSArray<NSString*>* entries = [fm contentsOfDirectoryAtPath:dirPath error:nil];
        for (NSString* entry in entries) {
            if ([entry caseInsensitiveCompare:keepName] == NSOrderedSame) continue;
            if (![entry hasPrefix:prefix] || ![entry hasSuffix:suffix]) continue;
            if (entry.length <= prefix.length + suffix.length) continue;
            NSString* digest = [entry substringWithRange:NSMakeRange(
                prefix.length, entry.length - prefix.length - suffix.length)];
            if (!isLowerHexArchiveDigest(digest)) continue;
            NSString* fullPath = [dirPath stringByAppendingPathComponent:entry];
            // Only delete regular files; attributesOfItemAtPath: does not follow symlinks,
            // so symlinks, directories, and special files matching the pattern are preserved.
            NSDictionary* attrs = [fm attributesOfItemAtPath:fullPath error:nil];
            if (!attrs || ![attrs[NSFileType] isEqualToString:NSFileTypeRegular]) continue;
            [fm removeItemAtPath:fullPath error:nil];
        }
    }
}

inline bool commitMetalBinaryArchive(MetalLibraryLoadResult& loaded) {
    if (@available(macOS 11.0, iOS 14.0, *)) {
        if (!loaded.binaryArchive || !loaded.archiveURL || !loaded.archiveDirty) {
            return false;
        }
        // 归档目录的路径上有同名普通文件时，serializeToURL 不返回错误而是直接让进程崩溃
        // （macOS 27.0.1 / M3 Max 实测 abort）；目录不存在时它会正常报错。先确认目录可用。
        NSString* dirPath = loaded.archiveURL.URLByDeletingLastPathComponent.path;
        BOOL isDirectory = NO;
        const bool dirExists =
            dirPath && [[NSFileManager defaultManager] fileExistsAtPath:dirPath isDirectory:&isDirectory];
        if (!dirExists || !isDirectory) {
            NSDictionary* info = dirPath ? @{NSFilePathErrorKey: dirPath} : nil;
            recordMetalArchiveFailure(loaded, MetalArchiveStep::Serialize,
                [NSError errorWithDomain:NSPOSIXErrorDomain code:(dirExists ? ENOTDIR : ENOENT) userInfo:info]);
            return false;
        }
        NSError* err = nil;
        const bool ok = [loaded.binaryArchive serializeToURL:loaded.archiveURL error:&err] && !err;
        if (ok) {
            loaded.archiveDirty = false;
            loaded.archiveLoadedFromDisk = true;
            pruneStaleMetalArchives(loaded.archiveURL, loaded.libraryName);
        } else {
            recordMetalArchiveFailure(loaded, MetalArchiveStep::Serialize, err);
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

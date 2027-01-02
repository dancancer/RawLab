#include "analog_engine.h"

#if defined(__APPLE__)
#import <Foundation/Foundation.h>
#include <mach-o/dyld.h>
#include <string>

namespace rawlab::analog {

std::string appleBundleAnalogAssetsDir() {
    @autoreleasepool {
        NSFileManager* fm = [NSFileManager defaultManager];
        NSMutableArray<NSString*>* roots = [NSMutableArray array];
        NSBundle* mainBundle = [NSBundle mainBundle];
        if (mainBundle.resourcePath.length > 0) {
            [roots addObject:[mainBundle.resourcePath stringByAppendingPathComponent:@"AnalogAssets"]];
        }
        // 通过软链接（如 ~/.local/bin/sony2fuji）启动包内命令行时，NSBundle.mainBundle 不一定解析到 .app，
        // 按可执行文件真实路径回退到 Contents/Resources/AnalogAssets。
        uint32_t exeSize = 0;
        _NSGetExecutablePath(nullptr, &exeSize);
        if (exeSize > 0) {
            std::string exeBuf(exeSize, '\0');
            if (_NSGetExecutablePath(exeBuf.data(), &exeSize) == 0) {
                NSString* exePath = [NSString stringWithUTF8String:exeBuf.c_str()];
                NSString* resolvedExe = [exePath stringByResolvingSymlinksInPath];
                if (resolvedExe.length > 0) {
                    NSString* contentsDir = [[resolvedExe stringByDeletingLastPathComponent] stringByDeletingLastPathComponent];
                    [roots addObject:[[contentsDir stringByAppendingPathComponent:@"Resources"]
                        stringByAppendingPathComponent:@"AnalogAssets"]];
                }
            }
        }
        if (mainBundle.privateFrameworksPath.length > 0) {
            [roots addObject:[[mainBundle.privateFrameworksPath stringByAppendingPathComponent:@"sony2fuji.framework"]
                stringByAppendingPathComponent:@"AnalogAssets"]];
        }
        NSBundle* fwBundle = [NSBundle bundleWithIdentifier:@"com.sony2fuji.lib"];
        if (fwBundle.bundlePath.length > 0) {
            [roots addObject:[fwBundle.bundlePath stringByAppendingPathComponent:@"AnalogAssets"]];
        }
        for (NSString* dir in roots) {
            NSString* probe = [dir stringByAppendingPathComponent:@"diffusion_catalog.roptics"];
            if ([fm fileExistsAtPath:probe]) {
                const char* utf8 = [dir UTF8String];
                if (utf8) return std::string(utf8);
            }
        }
        return {};
    }
}

}
#endif

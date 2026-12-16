#include "analog_engine.h"

#if defined(__APPLE__)
#import <Foundation/Foundation.h>

namespace rawlab::analog {

std::string appleBundleAnalogAssetsDir() {
    @autoreleasepool {
        NSFileManager* fm = [NSFileManager defaultManager];
        NSMutableArray<NSString*>* roots = [NSMutableArray array];
        NSBundle* mainBundle = [NSBundle mainBundle];
        if (mainBundle.resourcePath.length > 0) {
            [roots addObject:[mainBundle.resourcePath stringByAppendingPathComponent:@"AnalogAssets"]];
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

} // namespace rawlab::analog
#endif

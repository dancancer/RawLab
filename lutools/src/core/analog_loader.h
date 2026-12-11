#pragma once

#include "sony2fuji/ffi/analog_extension.h"

#include <string>

namespace sony2fuji {

// 运行时取得 Analog 引擎函数表的结果，只给注册表用。
struct AnalogEngineLoad {
    bool loaded = false;                 // 函数表已取到，且已通过 validateAnalogProvider
    bool libraryMissing = false;         // 桌面端：库文件不存在（正常的开源版，不记日志）
    rawlab_analog_v1 provider{};
    rawlab_analog_set_assets_dir_fn setAssetsDir = nullptr;  // 引擎可不导出
    std::string reason;                  // 失败原因，供日志
};

// 外部注册与加载来的引擎共用同一套校验：abi_version、struct_size 严格相等，
// 声明的能力必须有对应回调；有任一 run_* 回调就必须有 query_roi_halo_px，
// 声明任一 GPU 能力就必须有 release_gpu_device。通过返回 nullptr，否则返回失败原因。
const char* validateAnalogProvider(const rawlab_analog_v1& provider);

// 平台查找 / 测试覆盖路径 / iOS 静态入口。入口失败或校验不过时库已卸载；
// 成功时库永不卸载，因为函数表里的指针都指向库内代码。
AnalogEngineLoad loadAnalogEngine();

} // namespace sony2fuji

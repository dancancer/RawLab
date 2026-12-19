#pragma once

#include "sony2fuji/ffi/analog_extension.h"

#include <string>

namespace sony2fuji {

using AnalogSetAssetsDirFn = void (*)(const char*);

// 取得内置 Analog 引擎函数表的结果，只给注册表用。
struct AnalogEngineLoad {
    bool loaded = false;                 // 函数表已取到，且已通过 validateAnalogProvider
    bool engineMissing = false;          // 未链接内置引擎（独立测试目标，不记日志）
    rawlab_analog_v1 provider{};
    AnalogSetAssetsDirFn setAssetsDir = nullptr;
    std::string reason;                  // 失败原因，供日志
};

// 外部注册与内置引擎共用同一套校验：abi_version、struct_size 严格相等，
// 声明的能力必须有对应回调；有任一 run_* 回调就必须有 query_roi_halo_px，
// 声明任一 GPU 能力就必须有 release_gpu_device。通过返回 nullptr，否则返回失败原因。
const char* validateAnalogProvider(const rawlab_analog_v1& provider);

// 静态入口（定义 RAWLAB_ANALOG_LINKED 时）或“无内置引擎”分支。
AnalogEngineLoad loadAnalogEngine();

} // namespace sony2fuji

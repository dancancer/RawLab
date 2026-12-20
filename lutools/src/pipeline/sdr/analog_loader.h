#pragma once

#include "sony2fuji/ffi/analog_extension.h"

#include <string>

namespace sony2fuji {

using AnalogSetAssetsDirFn = void (*)(const char*);

struct AnalogEngineLoad {
    bool loaded = false;
    bool engineMissing = false;
    rawlab_analog_v1 provider{};
    AnalogSetAssetsDirFn setAssetsDir = nullptr;
    std::string reason;
};

const char* validateAnalogProvider(const rawlab_analog_v1& provider);

AnalogEngineLoad loadAnalogEngine();

}

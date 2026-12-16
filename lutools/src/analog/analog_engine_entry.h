#pragma once

#include "sony2fuji/ffi/analog_extension.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Internal static-link entry points resolved by lutools/src/core/analog_loader.cpp.
int32_t rawlab_analog_get_provider_v1(rawlab_analog_v1* out_provider);
void rawlab_analog_set_assets_dir(const char* dir);

#ifdef __cplusplus
} // extern "C"
#endif

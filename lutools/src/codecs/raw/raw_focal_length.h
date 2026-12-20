#pragma once

#include <libraw/libraw.h>

namespace sony2fuji {

float resolveRawFocalLength35mm(const libraw_data_t& data) noexcept;

}

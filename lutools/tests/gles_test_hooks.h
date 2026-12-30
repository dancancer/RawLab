#pragma once

#include <chrono>
#include <filesystem>

namespace sony2fuji::gles_test {

inline std::chrono::steady_clock::time_point now{};
inline std::filesystem::path drmClassRootOverride{};

}

#include "analog_engine.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <filesystem>
#include <string>
#include <vector>

namespace rawlab::analog {

namespace {

std::filesystem::path moduleDir(HMODULE mod) {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(mod, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() - 1) {
            buf.resize(len);
            return std::filesystem::path(buf).parent_path();
        }
        if (buf.size() >= 32768) return {};
        buf.resize(buf.size() * 2);
    }
}

} // namespace

std::vector<std::filesystem::path> windowsAnalogAssetsDirs() {
    std::vector<std::filesystem::path> dirs;
    HMODULE selfMod = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&windowsAnalogAssetsDirs),
            &selfMod) &&
        selfMod != nullptr) {
        const auto dllDir = moduleDir(selfMod);
        if (!dllDir.empty()) {
            dirs.push_back(dllDir / L"AnalogAssets");
        }
    }
    const auto exeDir = moduleDir(nullptr);
    if (!exeDir.empty()) {
        const auto exeAssets = exeDir / L"AnalogAssets";
        if (dirs.empty() || dirs.front() != exeAssets) {
            dirs.push_back(exeAssets);
        }
    }
    return dirs;
}

} // namespace rawlab::analog

#endif

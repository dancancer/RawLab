#include "analog_engine.h"

#include <dlfcn.h>

#include <filesystem>
#include <vector>

namespace rawlab::analog {

// Installed layout: <prefix>/{bin,lib}/<module> next to <prefix>/Shared/AnalogAssets.
std::vector<std::filesystem::path> linuxAnalogAssetsDirs() {
    std::vector<std::filesystem::path> dirs;
    const auto addPrefixOf = [&dirs](const std::filesystem::path& module) {
        std::error_code ec;
        const auto canonical = std::filesystem::canonical(module, ec);
        if (ec) return;
        auto dir = canonical.parent_path().parent_path() / "Shared" / "AnalogAssets";
        if (dirs.empty() || dirs.front() != dir) dirs.push_back(std::move(dir));
    };
    // For a main program dli_fname is argv[0], which may be a bare command name.
    Dl_info info{};
    if (::dladdr(reinterpret_cast<const void*>(&linuxAnalogAssetsDirs), &info) != 0 && info.dli_fname) {
        const std::filesystem::path module(info.dli_fname);
        if (module.is_absolute()) addPrefixOf(module);
    }
    addPrefixOf("/proc/self/exe");
    return dirs;
}

}

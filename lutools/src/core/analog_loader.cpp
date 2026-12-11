#include "core/analog_loader.h"

#include "core/analog_internal.h"

#include <mutex>
#include <string>

#if defined(RAWLAB_ANALOG_LINKED)
// iOS 不能另外加载可执行代码，引擎静态链接进核心；入口与动态库导出的是同名符号。
extern "C" int32_t rawlab_analog_get_provider_v1(rawlab_analog_v1* out_provider);
extern "C" void rawlab_analog_set_assets_dir(const char* dir);
#else
#include <filesystem>
#include <system_error>
#include <vector>
#if defined(_WIN32)
// windows.h 会定义 near/far/min/max 等宏，只取精简声明并关掉 min/max。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#endif

namespace sony2fuji {
namespace {

struct TestingLibraryPath {
    std::mutex mutex;
    bool active = false;
    std::string path;
};

TestingLibraryPath& testingLibraryPath() {
    static auto* instance = new TestingLibraryPath();
    return *instance;
}

AnalogEngineLoad resolveEntry(rawlab_analog_get_provider_v1_fn entry, rawlab_analog_set_assets_dir_fn setAssetsDir) {
    AnalogEngineLoad out;
    rawlab_analog_v1 provider{};
    const int32_t status = entry(&provider);
    if (status != RAWLAB_ANALOG_OK) {
        out.reason = std::string(RAWLAB_ANALOG_ENTRY_SYMBOL_V1) + " returned status " + std::to_string(status);
        return out;
    }
    if (const char* failure = validateAnalogProvider(provider)) {
        out.reason = failure;
        return out;
    }
    out.loaded = true;
    out.provider = provider;
    out.setAssetsDir = setAssetsDir;
    return out;
}

#if !defined(RAWLAB_ANALOG_LINKED)

namespace fs = std::filesystem;

std::string toUtf8(const fs::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

bool activeTestingLibraryPath(std::string& out) {
    auto& testing = testingLibraryPath();
    std::lock_guard<std::mutex> lock(testing.mutex);
    if (!testing.active) return false;
    out = testing.path;
    return true;
}

#if defined(_WIN32)
using LibraryHandle = HMODULE;

LibraryHandle openLibrary(const fs::path& library, std::string& error) {
    // 只按全路径加载；引擎自己的依赖先在它所在目录找，再走系统默认目录，不搜当前目录和 PATH。
    HMODULE handle = LoadLibraryExW(library.c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!handle) error = "Windows error " + std::to_string(GetLastError());
    return handle;
}

template <typename Fn>
Fn findSymbol(LibraryHandle handle, const char* name) {
    return reinterpret_cast<Fn>(GetProcAddress(handle, name));
}

void closeLibrary(LibraryHandle handle) {
    FreeLibrary(handle);
}
#else
using LibraryHandle = void*;

LibraryHandle openLibrary(const fs::path& library, std::string& error) {
    void* handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char* reason = dlerror();
        error = reason ? reason : "dlopen failed";
    }
    return handle;
}

template <typename Fn>
Fn findSymbol(LibraryHandle handle, const char* name) {
    return reinterpret_cast<Fn>(dlsym(handle, name));
}

void closeLibrary(LibraryHandle handle) {
    dlclose(handle);
}
#endif

#if !defined(__ANDROID__)
// 用本函数的地址反查核心代码所在的映像（核心静态链接时就是可执行文件本身）。
// 引擎只在这个目录的固定相对位置找，与当前工作目录和环境变量无关。
bool coreImageDirectory(fs::path& out, std::string& error) {
#if defined(_WIN32)
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&coreImageDirectory), &module)) {
        error = "cannot locate the core module: Windows error " + std::to_string(GetLastError());
        return false;
    }
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            error = "cannot read the core module path: Windows error " + std::to_string(GetLastError());
            return false;
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(buffer.size() * 2u);
    }
    out = fs::path(buffer).parent_path();
    return true;
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&coreImageDirectory), &info) == 0 || !info.dli_fname || !*info.dli_fname) {
        error = "cannot locate the core image";
        return false;
    }
    fs::path image(info.dli_fname);
#if defined(__linux__)
    // glibc 对主程序里的地址给出的是 argv[0]，可能是相对路径；相对路径会随当前目录变，改用内核记录的路径。
    if (image.is_relative()) {
        std::error_code ec;
        image = fs::read_symlink("/proc/self/exe", ec);
        if (ec) image.clear();
    }
#endif
    if (image.empty() || image.is_relative()) {
        error = "core image path is not absolute: " + std::string(info.dli_fname);
        return false;
    }
    out = image.parent_path();
    return true;
#endif
}

std::vector<fs::path> defaultLibraryCandidates(const fs::path& coreDir) {
#if defined(_WIN32)
    return {coreDir / "rawlab_analog.dll"};
#elif defined(__APPLE__)
    // 核心静态链接进 Contents/MacOS 里的主程序时，引擎在 Contents/Frameworks；核心本身在 Frameworks 时引擎与它同目录。
    return {coreDir / ".." / "Frameworks" / "librawlab_analog.dylib", coreDir / "librawlab_analog.dylib"};
#else
    return {coreDir / "librawlab_analog.so"};
#endif
}
#endif

#endif // !RAWLAB_ANALOG_LINKED

} // namespace

const char* validateAnalogProvider(const rawlab_analog_v1& provider) {
    if (provider.abi_version != RAWLAB_ANALOG_ABI_VERSION) return "abi_version mismatch";
    if (provider.struct_size != sizeof(rawlab_analog_v1)) return "struct_size mismatch";
    const uint32_t caps = provider.capabilities;
    if ((caps & RAWLAB_ANALOG_CAP_CPU) != 0u && (!provider.run_diffusion_cpu || !provider.run_film_cpu)) {
        return "CPU capability declared without CPU callbacks";
    }
    if ((caps & RAWLAB_ANALOG_CAP_METAL) != 0u && (!provider.run_diffusion_metal || !provider.run_film_metal)) {
        return "Metal capability declared without Metal callbacks";
    }
    if ((caps & RAWLAB_ANALOG_CAP_GLES) != 0u && (!provider.run_diffusion_gles || !provider.run_film_gles)) {
        return "GLES capability declared without GLES callbacks";
    }
    if ((caps & RAWLAB_ANALOG_CAP_D3D11) != 0u && (!provider.run_diffusion_d3d11 || !provider.run_film_d3d11)) {
        return "D3D11 capability declared without D3D11 callbacks";
    }
    // 放大预览按引擎报告的预留边多渲染一圈；有渲染回调却不报，视口边缘会被截断。
    const bool hasRunCallback = provider.run_diffusion_cpu || provider.run_film_cpu ||
        provider.run_diffusion_metal || provider.run_film_metal ||
        provider.run_diffusion_gles || provider.run_film_gles ||
        provider.run_diffusion_d3d11 || provider.run_film_d3d11;
    if (hasRunCallback && !provider.query_roi_halo_px) {
        return "render callbacks without query_roi_halo_px";
    }
    // 会话销毁设备前只释放绑在该设备上的引擎缓存，不能退回进程级 trim。
    const uint32_t gpuCaps = RAWLAB_ANALOG_CAP_METAL | RAWLAB_ANALOG_CAP_GLES | RAWLAB_ANALOG_CAP_D3D11;
    if ((caps & gpuCaps) != 0u && !provider.release_gpu_device) {
        return "GPU capability declared without release_gpu_device";
    }
    return nullptr;
}

void setAnalogLibraryPathForTesting(const char* path) {
    auto& testing = testingLibraryPath();
    std::lock_guard<std::mutex> lock(testing.mutex);
    testing.active = path != nullptr;
    testing.path = path ? path : "";
}

AnalogEngineLoad loadAnalogEngine() {
#if defined(RAWLAB_ANALOG_LINKED)
    // 静态链接时没有库文件可选，测试覆盖路径不起作用。
    return resolveEntry(&rawlab_analog_get_provider_v1, &rawlab_analog_set_assets_dir);
#else
    AnalogEngineLoad out;
    fs::path library;
    std::string testingPath;
    if (activeTestingLibraryPath(testingPath)) {
        library = fs::u8path(testingPath).make_preferred();
        std::error_code ec;
        if (!fs::exists(library, ec)) {
            out.libraryMissing = true;
            return out;
        }
    } else {
#if defined(__ANDROID__)
        // 应用的链接器命名空间已包含 nativeLibraryDir 和 APK 内的 lib/<abi>/，按库名加载即可；
        // 事先无法判断文件在不在，所以开源版也会记一行原因。
        library = "librawlab_analog.so";
#else
        fs::path coreDir;
        std::string error;
        if (!coreImageDirectory(coreDir, error)) {
            out.reason = error;
            return out;
        }
        for (const fs::path& candidate : defaultLibraryCandidates(coreDir)) {
            std::error_code ec;
            if (fs::exists(candidate, ec)) {
                library = candidate;
                break;
            }
        }
        if (library.empty()) {
            out.libraryMissing = true;
            return out;
        }
#endif
    }

    std::string error;
    LibraryHandle handle = openLibrary(library, error);
    if (!handle) {
        out.reason = "cannot load " + toUtf8(library) + ": " + error;
        return out;
    }
    const auto entry = findSymbol<rawlab_analog_get_provider_v1_fn>(handle, RAWLAB_ANALOG_ENTRY_SYMBOL_V1);
    if (!entry) {
        closeLibrary(handle);
        out.reason = toUtf8(library) + " does not export " RAWLAB_ANALOG_ENTRY_SYMBOL_V1;
        return out;
    }
    const auto setAssetsDir =
        findSymbol<rawlab_analog_set_assets_dir_fn>(handle, RAWLAB_ANALOG_SET_ASSETS_DIR_SYMBOL);
    out = resolveEntry(entry, setAssetsDir);
    if (!out.loaded) {
        closeLibrary(handle);
        out.reason = toUtf8(library) + ": " + out.reason;
    }
    // 登记成功时故意不保存句柄：库要常驻到进程结束。
    return out;
#endif
}

} // namespace sony2fuji

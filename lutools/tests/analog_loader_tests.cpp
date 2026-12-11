// Analog 引擎运行时加载器测试。注册表只解析一次引擎，之后不再重试，
// 所以每个用例都在单独的进程里跑：analog_loader_tests --case <name> [--module <path>]。
#include "core/analog_internal.h"
#include "sony2fuji/ffi/analog_extension.h"

#include "nlohmann/json.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
// windows.h 会定义 near/far/min/max 等宏；在 MSVC 下它们曾把断言悄悄变成恒真的逗号表达式。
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

namespace {

namespace fs = std::filesystem;

#if defined(_WIN32)
constexpr const char* kEngineFileName = "rawlab_analog.dll";
#elif defined(__APPLE__)
constexpr const char* kEngineFileName = "librawlab_analog.dylib";
#else
constexpr const char* kEngineFileName = "librawlab_analog.so";
#endif

constexpr const char* kFakeAssetsDir = "/tmp/rawlab-fake-assets";

int g_failures = 0;

void expectTrue(bool ok, const char* what, int line) {
    if (ok) return;
    std::fprintf(stderr, "analog_loader_tests FAIL (line %d): %s\n", line, what);
    ++g_failures;
}

#define EXPECT_TRUE(expr) expectTrue((expr), #expr, __LINE__)

std::string toUtf8(const fs::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

// 只查询模块是否仍映射在进程里，不改变它的引用计数，用来确认坏引擎被卸载、好引擎常驻。
bool moduleIsLoaded(const std::string& path) {
#if defined(_WIN32)
    const fs::path native = fs::u8path(path).make_preferred();
    HMODULE module = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, native.c_str(), &module) != 0;
#else
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (!handle) return false;
    dlclose(handle);
    return true;
#endif
}

fs::path makeScratchDir(const char* tag) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path dir = fs::temp_directory_path() /
        ("rawlab-analog-loader-" + std::string(tag) + "-" + std::to_string(stamp));
    fs::create_directories(dir);
    return dir;
}

struct CatalogResult {
    int32_t status = -1;
    nlohmann::json json;
};

CatalogResult copyCatalog() {
    CatalogResult out;
    char* raw = nullptr;
    out.status = sony2fuji_analog_copy_catalog_json(&raw);
    if (raw) {
        out.json = nlohmann::json::parse(raw, nullptr, false);
        sony2fuji_analog_free_string(raw);
    }
    return out;
}

int entryCalls(const CatalogResult& catalog) {
    if (!catalog.json.is_object() || !catalog.json.contains("entry_calls")) return -1;
    return catalog.json["entry_calls"].get<int>();
}

void expectOpenSourceBehaviour() {
    uint32_t caps = 0xffffffffu;
    EXPECT_TRUE(sony2fuji_analog_available(&caps) == 0);
    EXPECT_TRUE(caps == RAWLAB_ANALOG_CAP_NONE);
    char* json = nullptr;
    EXPECT_TRUE(sony2fuji_analog_copy_catalog_json(&json) == RAWLAB_ANALOG_UNAVAILABLE);
    EXPECT_TRUE(json == nullptr);
}

void runMissing(const std::string& module) {
    const fs::path scratch = makeScratchDir("missing");
    const fs::path absent = scratch / "absent" / kEngineFileName;
    sony2fuji::setAnalogLibraryPathForTesting(toUtf8(absent).c_str());

    expectOpenSourceBehaviour();
    EXPECT_TRUE(sony2fuji_analog_set_assets_dir("/x") == RAWLAB_ANALOG_UNAVAILABLE);

    if (!module.empty()) {
        // 解析一次后不再重试：之后才出现的引擎库在本进程里不生效。
        fs::create_directories(absent.parent_path());
        fs::copy_file(fs::u8path(module), absent, fs::copy_options::overwrite_existing);
        expectOpenSourceBehaviour();
        EXPECT_TRUE(!moduleIsLoaded(toUtf8(absent)));
    }

    std::error_code ec;
    fs::remove_all(scratch, ec);
}

void runOk(const std::string& module) {
    sony2fuji::setAnalogLibraryPathForTesting(module.c_str());

    EXPECT_TRUE(sony2fuji_analog_set_assets_dir(nullptr) == RAWLAB_ANALOG_INVALID_ARGUMENT);
    EXPECT_TRUE(sony2fuji_analog_set_assets_dir("") == RAWLAB_ANALOG_INVALID_ARGUMENT);
    EXPECT_TRUE(sony2fuji_analog_set_assets_dir(kFakeAssetsDir) == RAWLAB_ANALOG_OK);

    uint32_t caps = RAWLAB_ANALOG_CAP_NONE;
    EXPECT_TRUE(sony2fuji_analog_available(&caps) == 1);
    EXPECT_TRUE(caps == RAWLAB_ANALOG_CAP_CPU);

    const CatalogResult first = copyCatalog();
    EXPECT_TRUE(first.status == RAWLAB_ANALOG_OK);
    EXPECT_TRUE(first.json.is_object() && first.json.value("fake", false));
    EXPECT_TRUE(first.json.is_object() && first.json.value("assets_dir", std::string()) == kFakeAssetsDir);
    EXPECT_TRUE(entryCalls(first) == 1);

    EXPECT_TRUE(sony2fuji_analog_available(nullptr) == 1);
    EXPECT_TRUE(entryCalls(copyCatalog()) == 1);

    // 登记成功的引擎永不卸载：函数表里的指针都指向库内代码。
    EXPECT_TRUE(moduleIsLoaded(module));
}

void runRejected(const std::string& module) {
    sony2fuji::setAnalogLibraryPathForTesting(module.c_str());

    expectOpenSourceBehaviour();
    EXPECT_TRUE(sony2fuji_analog_set_assets_dir(kFakeAssetsDir) == RAWLAB_ANALOG_UNAVAILABLE);
    // 入口失败或校验不过的库要卸载，进程里不能留着一份不会再用的引擎代码。
    EXPECT_TRUE(!moduleIsLoaded(module));
}

void runConcurrent(const std::string& module) {
    sony2fuji::setAnalogLibraryPathForTesting(module.c_str());

    constexpr int kThreads = 8;
    std::promise<void> startSignal;
    std::shared_future<void> start = startSignal.get_future().share();
    std::vector<std::future<int32_t>> results;
    results.reserve(kThreads);
    for (int i = 0; i < kThreads; ++i) {
        results.push_back(std::async(std::launch::async, [start]() {
            start.wait();
            return sony2fuji_analog_available(nullptr);
        }));
    }
    startSignal.set_value();
    for (auto& result : results) {
        EXPECT_TRUE(result.get() == 1);
    }
    EXPECT_TRUE(entryCalls(copyCatalog()) == 1);
}

int32_t mockCatalogJson(void*, char** outJson) {
    static const char kJson[] = R"({"mock":true})";
    *outJson = static_cast<char*>(std::malloc(sizeof(kJson)));
    if (!*outJson) return RAWLAB_ANALOG_OUT_OF_MEMORY;
    std::memcpy(*outJson, kJson, sizeof(kJson));
    return RAWLAB_ANALOG_OK;
}

void mockFreeString(char* ptr) { std::free(ptr); }

void runRegisterFirst(const std::string& module) {
    sony2fuji::setAnalogLibraryPathForTesting(module.c_str());

    rawlab_analog_v1 mock{};
    mock.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    mock.struct_size = sizeof(mock);
    mock.capabilities = RAWLAB_ANALOG_CAP_NONE;
    mock.query_catalog_json = mockCatalogJson;
    mock.free_string = mockFreeString;
    EXPECT_TRUE(sony2fuji_register_analog_extension(&mock) == RAWLAB_ANALOG_OK);

    const CatalogResult catalog = copyCatalog();
    EXPECT_TRUE(catalog.status == RAWLAB_ANALOG_OK);
    EXPECT_TRUE(catalog.json.is_object() && catalog.json.value("mock", false));
    EXPECT_TRUE(catalog.json.is_object() && !catalog.json.contains("fake"));
    // 先注册的提供者优先，加载器根本不该去打开引擎库。
    EXPECT_TRUE(!moduleIsLoaded(module));
}

void runIgnoresCwd(const std::string& module) {
    // 不设覆盖路径：只按核心映像所在目录查找，当前工作目录里的同名库不能被加载。
    const fs::path scratch = makeScratchDir("cwd");
    const fs::path planted = scratch / kEngineFileName;
    fs::copy_file(fs::u8path(module), planted, fs::copy_options::overwrite_existing);
    const fs::path previous = fs::current_path();
    fs::current_path(scratch);

    expectOpenSourceBehaviour();
    EXPECT_TRUE(!moduleIsLoaded(toUtf8(planted)));

    fs::current_path(previous);
    std::error_code ec;
    fs::remove_all(scratch, ec);
}

} // namespace

int main(int argc, char** argv) {
    std::string caseName;
    std::string module;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--case") == 0) {
            caseName = argv[i + 1];
        } else if (std::strcmp(argv[i], "--module") == 0) {
            module = argv[i + 1];
        } else {
            std::fprintf(stderr, "analog_loader_tests: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    const bool needsModule = caseName != "missing";
    if (caseName.empty() || (needsModule && module.empty())) {
        std::fprintf(stderr, "usage: analog_loader_tests --case <name> [--module <path>]\n");
        return 2;
    }

    if (caseName == "missing") {
        runMissing(module);
    } else if (caseName == "ok") {
        runOk(module);
    } else if (caseName == "bad-abi" || caseName == "bad-size" || caseName == "no-entry" ||
               caseName == "entry-error" || caseName == "no-halo" || caseName == "gpu-no-release") {
        runRejected(module);
    } else if (caseName == "concurrent") {
        runConcurrent(module);
    } else if (caseName == "register-first") {
        runRegisterFirst(module);
    } else if (caseName == "ignores-cwd") {
        runIgnoresCwd(module);
    } else {
        std::fprintf(stderr, "analog_loader_tests: unknown case %s\n", caseName.c_str());
        return 2;
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "analog_loader_tests %s: %d failure(s)\n", caseName.c_str(), g_failures);
        return 1;
    }
    std::printf("analog_loader_tests %s: PASS\n", caseName.c_str());
    return 0;
}

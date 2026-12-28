#include <onnxruntime_c_api.h>

#include <dlfcn.h>

// 运行库有几十 MB，只有选择主体才用得到。直接链接会让每次启动都加载它，所以改在第一次调用时加载。
// C++ 封装的初始化也是第一次使用时才调用这个函数。运行库不在包里时返回空指针。
extern "C" const OrtApiBase* ORT_API_CALL OrtGetApiBase() noexcept {
    static const OrtApiBase* const base = []() -> const OrtApiBase* {
        void* library = ::dlopen("libonnxruntime.so", RTLD_NOW | RTLD_LOCAL);
        if (!library) return nullptr;
        const auto entry = reinterpret_cast<const OrtApiBase* (*)()>(::dlsym(library, "OrtGetApiBase"));
        return entry ? entry() : nullptr;
    }();
    return base;
}

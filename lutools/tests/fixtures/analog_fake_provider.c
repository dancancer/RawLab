/* 加载器测试用的假 Analog 引擎：同一份源文件按 RAWLAB_FAKE_MODE_* 编成 5 个模块，
 * 分别模拟正常引擎和各种应当被当作开源版处理的坏引擎。 */
#include "sony2fuji/ffi/analog_extension.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(RAWLAB_FAKE_MODE_OK) && !defined(RAWLAB_FAKE_MODE_BAD_ABI) && \
    !defined(RAWLAB_FAKE_MODE_BAD_SIZE) && !defined(RAWLAB_FAKE_MODE_NO_ENTRY) && \
    !defined(RAWLAB_FAKE_MODE_ENTRY_ERROR)
#error "analog_fake_provider.c needs exactly one RAWLAB_FAKE_MODE_* definition"
#endif

#if defined(_WIN32)
#define RAWLAB_FAKE_EXPORT __declspec(dllexport)
#else
#define RAWLAB_FAKE_EXPORT __attribute__((visibility("default")))
#endif

/* NO_ENTRY 模式把入口导出成别的名字：库能正常加载，只是宿主找不到 v1 入口。 */
#if defined(RAWLAB_FAKE_MODE_NO_ENTRY)
#define RAWLAB_FAKE_ENTRY_NAME rawlab_analog_get_provider_v0
#else
#define RAWLAB_FAKE_ENTRY_NAME rawlab_analog_get_provider_v1
#endif

/* 宿主只在注册表锁内调用入口，因此计数不需要原子操作；测试靠它确认入口只被调用一次。 */
static int g_entry_calls = 0;
static char g_assets_dir[1024];

static int32_t fake_run_diffusion_cpu(
    void* context,
    const rawlab_analog_linear_view_v1* image,
    const rawlab_analog_diffusion_exec_v1* exec
) {
    (void)context;
    (void)image;
    (void)exec;
    return RAWLAB_ANALOG_OK;
}

static int32_t fake_run_film_cpu(
    void* context,
    const rawlab_analog_linear_view_v1* linear_in,
    const rawlab_analog_linear_view_v1* display_out,
    const rawlab_analog_film_exec_v1* exec
) {
    (void)context;
    (void)linear_in;
    (void)display_out;
    (void)exec;
    return RAWLAB_ANALOG_OK;
}

static void fake_free_string(char* ptr) {
    free(ptr);
}

static int32_t fake_query_catalog_json(void* context, char** out_json) {
    char buffer[1200];
    size_t length;
    char* copy;
    (void)context;
    if (!out_json) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    *out_json = NULL;
    snprintf(buffer, sizeof(buffer), "{\"fake\":true,\"entry_calls\":%d,\"assets_dir\":\"%s\"}",
             g_entry_calls, g_assets_dir);
    length = strlen(buffer) + 1u;
    copy = (char*)malloc(length);
    if (!copy) return RAWLAB_ANALOG_OUT_OF_MEMORY;
    memcpy(copy, buffer, length);
    *out_json = copy;
    return RAWLAB_ANALOG_OK;
}

RAWLAB_FAKE_EXPORT int32_t RAWLAB_FAKE_ENTRY_NAME(rawlab_analog_v1* out_provider) {
    ++g_entry_calls;
    if (!out_provider) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    memset(out_provider, 0, sizeof(*out_provider));
    out_provider->abi_version = RAWLAB_ANALOG_ABI_VERSION;
    out_provider->struct_size = (uint32_t)sizeof(rawlab_analog_v1);
#if defined(RAWLAB_FAKE_MODE_BAD_ABI)
    out_provider->abi_version = RAWLAB_ANALOG_ABI_VERSION + 1u;
#endif
#if defined(RAWLAB_FAKE_MODE_BAD_SIZE)
    out_provider->struct_size = (uint32_t)sizeof(rawlab_analog_v1) - 8u;
#endif
    out_provider->capabilities = RAWLAB_ANALOG_CAP_CPU;
    out_provider->query_catalog_json = fake_query_catalog_json;
    out_provider->free_string = fake_free_string;
    out_provider->run_diffusion_cpu = fake_run_diffusion_cpu;
    out_provider->run_film_cpu = fake_run_film_cpu;
#if defined(RAWLAB_FAKE_MODE_ENTRY_ERROR)
    /* 函数表本身完整有效，只有返回码报错：宿主必须以返回码为准，不能照用这张表。 */
    return RAWLAB_ANALOG_UNAVAILABLE;
#else
    return RAWLAB_ANALOG_OK;
#endif
}

RAWLAB_FAKE_EXPORT void rawlab_analog_set_assets_dir(const char* dir) {
    if (!dir) {
        g_assets_dir[0] = '\0';
        return;
    }
    snprintf(g_assets_dir, sizeof(g_assets_dir), "%s", dir);
}

/* 加载器测试用的假 Analog 引擎：同一份源文件按 RAWLAB_FAKE_MODE_* 编成多个模块，
 * 分别模拟正常引擎、报告 ROI 预留边的引擎，以及各种应当被当作开源版处理的坏引擎。 */
#include "sony2fuji/ffi/analog_extension.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(RAWLAB_FAKE_MODE_OK) && !defined(RAWLAB_FAKE_MODE_BAD_ABI) && \
    !defined(RAWLAB_FAKE_MODE_BAD_SIZE) && !defined(RAWLAB_FAKE_MODE_NO_ENTRY) && \
    !defined(RAWLAB_FAKE_MODE_ENTRY_ERROR) && !defined(RAWLAB_FAKE_MODE_HALO48) && \
    !defined(RAWLAB_FAKE_MODE_NO_HALO) && !defined(RAWLAB_FAKE_MODE_GPU_NO_RELEASE)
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

/* HALO48 模式记下最近一次 Hook 1 收到的视图和最近一次预留边查询，经目录 JSON 的
 * last_view / last_halo_query 回显给测试。管线按顺序调用，测试读取时没有并发写入。 */
static int g_has_last_view = 0;
static rawlab_analog_linear_view_v1 g_last_view;
static int g_has_last_query = 0;
static rawlab_analog_halo_query_v1 g_last_query;

static int32_t fake_run_diffusion_cpu(
    void* context,
    const rawlab_analog_linear_view_v1* image,
    const rawlab_analog_diffusion_exec_v1* exec
) {
    (void)context;
    (void)exec;
#if defined(RAWLAB_FAKE_MODE_HALO48)
    if (image) {
        g_last_view = *image;
        g_last_view.rgb = NULL;
        g_has_last_view = 1;
    }
#else
    (void)image;
#endif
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

#if !defined(RAWLAB_FAKE_MODE_NO_HALO)
static int32_t fake_query_roi_halo_px(
    void* context,
    const rawlab_analog_halo_query_v1* query,
    int32_t* out_halo_px
) {
    (void)context;
    if (!query || !out_halo_px) return RAWLAB_ANALOG_INVALID_ARGUMENT;
#if defined(RAWLAB_FAKE_MODE_HALO48)
    g_last_query = *query;
    g_has_last_query = 1;
    *out_halo_px = 48;
#else
    *out_halo_px = 0;
#endif
    return RAWLAB_ANALOG_OK;
}
#endif

#if defined(RAWLAB_FAKE_MODE_GPU_NO_RELEASE)
/* 声明 Metal 能力且两个 Metal 回调齐全，只缺 release_gpu_device：校验只能因这一条拒绝它。 */
static int32_t fake_run_diffusion_metal(
    void* context,
    const rawlab_analog_metal_view_v1* view,
    const rawlab_analog_diffusion_exec_v1* exec
) {
    (void)context;
    (void)view;
    (void)exec;
    return RAWLAB_ANALOG_OK;
}

static int32_t fake_run_film_metal(
    void* context,
    const rawlab_analog_metal_view_v1* view,
    const rawlab_analog_film_exec_v1* exec
) {
    (void)context;
    (void)view;
    (void)exec;
    return RAWLAB_ANALOG_OK;
}
#endif

static void fake_free_string(char* ptr) {
    free(ptr);
}

static int32_t fake_query_catalog_json(void* context, char** out_json) {
    char buffer[2000];
    char last_view[512];
    char last_query[256];
    size_t length;
    char* copy;
    (void)context;
    if (!out_json) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    *out_json = NULL;
    if (g_has_last_view) {
        snprintf(last_view, sizeof(last_view),
                 ",\"last_view\":{\"width\":%d,\"height\":%d,\"full_width\":%d,\"full_height\":%d,"
                 "\"roi_x0\":%.17g,\"roi_y0\":%.17g,\"roi_span_x\":%.17g,\"roi_span_y\":%.17g,"
                 "\"roi_active\":%d}",
                 (int)g_last_view.width, (int)g_last_view.height,
                 (int)g_last_view.full_width, (int)g_last_view.full_height,
                 g_last_view.roi_x0, g_last_view.roi_y0, g_last_view.roi_span_x, g_last_view.roi_span_y,
                 (int)g_last_view.roi_active);
    } else {
        last_view[0] = '\0';
    }
    if (g_has_last_query) {
        snprintf(last_query, sizeof(last_query),
                 ",\"last_halo_query\":{\"struct_size\":%u,\"purpose\":%u,\"has_diffusion\":%d,"
                 "\"has_film\":%d,\"full_width\":%d,\"full_height\":%d}",
                 (unsigned)g_last_query.struct_size, (unsigned)g_last_query.purpose,
                 g_last_query.diffusion_json != NULL, g_last_query.film_json != NULL,
                 (int)g_last_query.full_width, (int)g_last_query.full_height);
    } else {
        last_query[0] = '\0';
    }
    snprintf(buffer, sizeof(buffer), "{\"fake\":true,\"entry_calls\":%d,\"assets_dir\":\"%s\"%s%s}",
             g_entry_calls, g_assets_dir, last_view, last_query);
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
#if !defined(RAWLAB_FAKE_MODE_NO_HALO)
    out_provider->query_roi_halo_px = fake_query_roi_halo_px;
#endif
#if defined(RAWLAB_FAKE_MODE_GPU_NO_RELEASE)
    out_provider->capabilities |= RAWLAB_ANALOG_CAP_METAL;
    out_provider->run_diffusion_metal = fake_run_diffusion_metal;
    out_provider->run_film_metal = fake_run_film_metal;
#endif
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

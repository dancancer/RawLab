#pragma once

#include "sony2fuji_subject_mask.h"

#ifdef __cplusplus
extern "C" {
#endif

// 选择物体：用户在照片上画框或点几下，得到一个栅格蒙版（Edit JSON v28 `raster` 组件）。
// 一张照片打开一个会话：open 看一遍照片，之后每个框或点只要几十毫秒，refine 再用更细的模型修边缘。
// 只用硬件显卡，不会退回处理器。模型由客户端下载，目录名见 sony2fuji_object_mask_catalog_key。

#define SONY2FUJI_OBJECT_MASK_VERSION 1u
#define SONY2FUJI_OBJECT_MAX_POINTS 30u  // 模型有 32 个位置，框占 2 个

typedef struct sony2fuji_object_session sony2fuji_object_session;

typedef struct sony2fuji_object_open_request_v1 {
    uint32_t version;
    uint32_t struct_size;
    // 蒙版坐标系里的 8 位 sRGB 图：镜头校正之后，裁剪旋转透视之前。长边 1..2048，左上原点。会话自己留一份拷贝。
    const uint8_t* pixels;
    uint32_t width;
    uint32_t height;
    size_t row_bytes;
    sony2fuji_pixel_format pixel_format;  // RGB8、RGBA8 或 BGRA8；不看 alpha
    const char* model_directory;          // 没下载填 NULL，返回 MODEL_MISSING
    const char* ai_device;                // 设置里选的 AI 显卡，NULL 为自动
    // 返回非 0 取消，可为 NULL。会在内部线程上反复调用，必须线程安全，本次调用返回后不再使用。下同。
    sony2fuji_cancel_callback is_cancelled;
    void* cancel_context;
} sony2fuji_object_open_request_v1;

typedef struct sony2fuji_object_point {
    float x;  // 0..1，左上原点
    float y;
    int32_t add;  // 0 表示去掉
} sony2fuji_object_point;

typedef struct sony2fuji_object_prompt_v1 {
    uint32_t version;
    uint32_t struct_size;
    int32_t has_box;
    float box[4];                          // x0 y0 x1 y1，用户画的原样，放大由核心做
    const sony2fuji_object_point* points;  // 按放下的顺序；没有框时至少要有一个“加”的点
    uint32_t point_count;
    sony2fuji_cancel_callback is_cancelled;
    void* cancel_context;
} sony2fuji_object_prompt_v1;

typedef struct sony2fuji_object_refine_options_v1 {
    uint32_t version;
    uint32_t struct_size;
    // 每档“选择主体”模型包的目录（UTF-8），没装的填 NULL。Mac 和 iPhone 用系统自带的识别，不看。
    const char* fine_model_directories[SONY2FUJI_SUBJECT_LEVEL_COUNT];
    sony2fuji_subject_level fine_level;  // 最多用到这一档；内存不够时自动降档
    uint64_t free_pixels;                // 这张照片的蒙版额度还剩多少，见 sony2fuji_raster_mask.h
    uint64_t free_chars;
} sony2fuji_object_refine_options_v1;

typedef enum sony2fuji_object_edge {
    SONY2FUJI_OBJECT_EDGE_COARSE = 0,  // 整理过的粗选区
    SONY2FUJI_OBJECT_EDGE_SAM = 1,     // 同一个模型在裁切上再看一次
    SONY2FUJI_OBJECT_EDGE_FINE = 2     // 更细的模型
} sony2fuji_object_edge;

typedef struct sony2fuji_object_result_v1 {
    sony2fuji_subject_outcome outcome;  // NO_SUBJECT 表示选区是空的
    sony2fuji_object_edge edge;
    // 仅 OK 时有值；open 成功时也没有。width、height、rect、data、source 直接写进 raster 组件。
    uint32_t width;
    uint32_t height;
    float rect[4];  // 这张图盖住照片的哪一块：左 上 右 下，0..1
    char* data;
    char* source;
    uint8_t* pixels;  // 同一张蒙版，width*height，用来判断一个点在里面还是外面：128 及以上是里面
    char* message;    // 英文细节，只写日志，可能为 NULL；修边缘换过办法时成功也有
} sony2fuji_object_result_v1;

// 本机有没有能用的硬件显卡。第一次调用会加载推理运行库，不要放在界面线程。
int32_t sony2fuji_object_mask_available(void);
// 模型目录（Shared/ai-models/catalog.json）里的平台键，静态字符串。不支持的平台返回 NULL。
const char* sony2fuji_object_mask_catalog_key(void);

// 会话的所有调用（含 idle、close）由客户端放在一个串行后台队列里，与“选择主体”共用一次一个的显卡，可能先等。
// 命令交给显卡后停不下来，所以取消以后最长要等当前这一次运行结束。
// 参数不对返回 INVALID_ARGUMENT 并把结果清零；其余情况返回 OK，看 out_result->outcome，结果用
// sony2fuji_object_result_release 释放。取消过、报过内存不够的会话还能继续用。

// 看一遍照片并装好模型。outcome 不是 OK 时 *out_session 为 NULL。
sony2fuji_status sony2fuji_object_session_open(const sony2fuji_object_open_request_v1* request,
                                               sony2fuji_object_session** out_session,
                                               sony2fuji_object_result_v1* out_result);
// 框和点选中了什么，长边 512，给界面看。结果只由照片、框和点决定，与之前问过什么无关。
sony2fuji_status sony2fuji_object_session_select(sony2fuji_object_session* session,
                                                 const sony2fuji_object_prompt_v1* prompt,
                                                 sony2fuji_object_result_v1* out_result);
// 修过边缘、可以保存的蒙版。只要算得出粗选区就一定有，修不成时退回粗选区，看 edge。
sony2fuji_status sony2fuji_object_session_refine(sony2fuji_object_session* session,
                                                 const sony2fuji_object_prompt_v1* prompt,
                                                 const sony2fuji_object_refine_options_v1* options,
                                                 sony2fuji_object_result_v1* out_result);
void sony2fuji_object_session_idle(sony2fuji_object_session* session);   // 放掉模型，留照片和特征；可传 NULL
void sony2fuji_object_session_close(sony2fuji_object_session* session);  // 可传 NULL
void sony2fuji_object_result_release(sony2fuji_object_result_v1* result);

#ifdef __cplusplus
}
#endif

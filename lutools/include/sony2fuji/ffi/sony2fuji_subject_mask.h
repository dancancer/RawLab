#pragma once

#include "sony2fuji_c.h"

#ifdef __cplusplus
extern "C" {
#endif

// 自动选择主体：在本机显卡上找出照片里的主体，结果是一个栅格蒙版（Edit JSON v28 `raster` 组件）。
// 只用硬件显卡，不会退回处理器。模型由客户端按档位下载，目录通过请求传入。
// Mac 和 iPhone 用系统自带的识别，不走这里。

typedef enum sony2fuji_subject_level {
    SONY2FUJI_SUBJECT_FAST = 0,      // 512，内存最少，照片里小的主体可能找不到
    SONY2FUJI_SUBJECT_BALANCED = 1,  // 768
    SONY2FUJI_SUBJECT_FINE = 2       // 1024
} sony2fuji_subject_level;
#define SONY2FUJI_SUBJECT_LEVEL_COUNT 3

typedef enum sony2fuji_subject_outcome {
    SONY2FUJI_SUBJECT_OK = 0,
    SONY2FUJI_SUBJECT_NO_SUBJECT = 1,
    SONY2FUJI_SUBJECT_UNSUPPORTED = 2,     // 没有可用的硬件显卡，或这个版本不含推理运行库
    SONY2FUJI_SUBJECT_MODEL_MISSING = 3,   // level 是需要下载的档位；内存紧张时可能比请求的低
    SONY2FUJI_SUBJECT_OUT_OF_MEMORY = 4,   // 最低档也放不下
    SONY2FUJI_SUBJECT_CANCELLED = 5,
    SONY2FUJI_SUBJECT_MASK_TOO_LARGE = 6,  // 轮廓太碎，缩到最小仍超过 data 的长度上限
    SONY2FUJI_SUBJECT_FAILED = 7
} sony2fuji_subject_outcome;

#define SONY2FUJI_SUBJECT_MASK_REQUEST_VERSION 1u
typedef struct sony2fuji_subject_mask_request_v1 {
    uint32_t version;
    uint32_t struct_size;
    // 蒙版坐标系里的 8 位 sRGB 图：镜头校正之后，裁剪旋转透视之前。长边 1..2048，左上原点。
    const uint8_t* pixels;
    uint32_t width;
    uint32_t height;
    size_t row_bytes;
    sony2fuji_pixel_format pixel_format;  // RGB8、RGBA8 或 BGRA8；不看 alpha
    sony2fuji_subject_level level;        // 最多用到这一档；内存不够时自动降档
    int32_t has_box;                      // 非 0 时只在 box 里找，框外一律为空
    float box[4];                         // x0 y0 x1 y1，归一化，x0<x1、y0<y1
    // 每档模型包的目录（UTF-8），没有下载的填 NULL。
    const char* model_directories[SONY2FUJI_SUBJECT_LEVEL_COUNT];
    // 返回非 0 取消，可为 NULL。会在内部线程上反复调用，必须线程安全，本次调用返回后不再使用。
    sony2fuji_cancel_callback is_cancelled;
    void* cancel_context;
} sony2fuji_subject_mask_request_v1;

typedef struct sony2fuji_subject_mask_result_v1 {
    sony2fuji_subject_outcome outcome;
    sony2fuji_subject_level level;  // 实际使用的档位
    // 仅 OK 时有值，直接写进 raster 组件；字符串都由 release 释放。
    uint32_t width;
    uint32_t height;
    char* data;
    char* source;
    char* message;  // 失败的英文细节，只用于日志，可能为 NULL；高一档失败后才成功时也有
} sony2fuji_subject_mask_result_v1;

// 这台设备能不能用。第一次调用会加载推理运行库，不要放在界面线程。
int32_t sony2fuji_subject_mask_available(void);

// 目录、下载都以这个键为准（Shared/ai-models/catalog.json 的 platforms）。没有对应模型的平台返回 NULL。
const char* sony2fuji_subject_mask_catalog_key(sony2fuji_subject_level level);

// 同步执行，约几秒；多个调用会排队。返回前释放全部显存。
// 返回 INVALID_ARGUMENT 时 out_result 清零；其余情况返回 OK，结果看 outcome。
sony2fuji_status sony2fuji_subject_mask_detect(const sony2fuji_subject_mask_request_v1* request,
                                               sony2fuji_subject_mask_result_v1* out_result);
// 同上，用设置里选定的 AI 显卡。ai_device 与 sony2fuji_session_set_ai_device 的一样：sony2fuji_ai_get_devices 给的
// ID，最长 256 字节，NULL 或空串为自动。选定的显卡用不了时返回 FAILED，不会换一块。只有 Windows 和 Linux 能选。
sony2fuji_status sony2fuji_subject_mask_detect_on(const sony2fuji_subject_mask_request_v1* request, const char* ai_device,
                                                  sony2fuji_subject_mask_result_v1* out_result);
void sony2fuji_subject_mask_release(sony2fuji_subject_mask_result_v1* result);

// 生成蒙版时的镜头设置，形如 ";lens=ed07aff9"，接在 source 后面；与现在的不同就提醒重新选择。文字与 Swift 的
// SubjectMaskLensMark 完全相同，换设备打开不会误报。distortion_active：畸变校正开着，而且这张照片能用。
// profile_id 是实际交给核心的配置编号，自动匹配时为空串或 NULL。焦距和系数传 Edit JSON 里的双精度原值：
// 经过单精度会多出尾数，结果就不同了。
sony2fuji_status sony2fuji_subject_lens_mark(int32_t distortion_active, int32_t auto_crop, const char* profile_id,
                                             int32_t has_focal, double focal, int32_t has_crop_factor, double crop_factor,
                                             char out[16]);

// Mac 和 iPhone 用：系统识别（Vision）给的蒙版在四边约半个百分点里会淡出，贴着照片边的主体在边上只剩一半。
// 原地补回来，其余不动。values 是 0..1 的单精度数，row_bytes 是一行的字节数，至少 width*4。
sony2fuji_status sony2fuji_subject_restore_vision_border(float* values, uint32_t width, uint32_t height, size_t row_bytes);

#ifdef __cplusplus
}
#endif

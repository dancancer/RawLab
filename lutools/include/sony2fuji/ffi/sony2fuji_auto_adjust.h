#pragma once

#include "sony2fuji_c.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 场景自动调整的跨端 C 接口：
// 以原片外观（处理版本、曝光基准、输入配置、X3F 模式）和拍摄时白平衡测光，
// 不渲染、不修改会话里的编辑参数，输出界面方向的基础滑杆建议值。
// 各端客户端与命令行共用同一份规则。

#define SONY2FUJI_AUTO_ADJUST_RESULT_VERSION 1u

// 可选的场景提示；AUTO 只看画面，其余提示只收紧或放宽对应场景的幅度，不会套用风格。
typedef enum sony2fuji_auto_adjust_scene {
    SONY2FUJI_AUTO_ADJUST_SCENE_AUTO = 0,
    SONY2FUJI_AUTO_ADJUST_SCENE_NIGHT = 1,
    SONY2FUJI_AUTO_ADJUST_SCENE_SUNSET = 2,
    SONY2FUJI_AUTO_ADJUST_SCENE_SILHOUETTE = 3,
    SONY2FUJI_AUTO_ADJUST_SCENE_SNOW = 4,
    SONY2FUJI_AUTO_ADJUST_SCENE_STAGE = 5,
    SONY2FUJI_AUTO_ADJUST_SCENE_HIGH_KEY = 6,
    SONY2FUJI_AUTO_ADJUST_SCENE_LOW_KEY = 7,
    SONY2FUJI_AUTO_ADJUST_SCENE_BACKLIT = 8
} sony2fuji_auto_adjust_scene;

// 白平衡建议状态，用来区分“没有可用标定”“沿用拍摄时设置”与需要改写色温/色调的情况。
typedef enum sony2fuji_auto_adjust_white_balance {
    SONY2FUJI_AUTO_ADJUST_WB_UNAVAILABLE = 0,  // 没有可用白平衡标定（例如正常 X3F 或无标定 RAW），保持原样
    SONY2FUJI_AUTO_ADJUST_WB_AS_SHOT = 1,      // RAW 沿用拍摄时白平衡
    SONY2FUJI_AUTO_ADJUST_WB_TEMPERATURE = 2,  // RAW 绝对色温（K）与色调
    SONY2FUJI_AUTO_ADJUST_WB_RELATIVE = 3      // 栅格图相对 6500 K 的色温与色调（6500 / 0 即原片）
} sony2fuji_auto_adjust_white_balance;

typedef struct sony2fuji_auto_adjust_result_v1 {
    uint32_t version;      // 调用方置 SONY2FUJI_AUTO_ADJUST_RESULT_VERSION
    uint32_t struct_size;  // 调用方置 sizeof(sony2fuji_auto_adjust_result_v1)

    // 曝光（EV），界面方向：正值提亮，负值压暗。
    float exposure_ev;

    // 白平衡建议状态及数值。
    // white_balance == TEMPERATURE 时，temperature/tint 为 RAW 绝对色温（K）与色调（正值偏洋红，负值偏绿）。
    // white_balance == RELATIVE 时，temperature/tint 为相对 6500 K 的色温与色调（6500/0 表示原片）。
    // white_balance == AS_SHOT 时，temperature/tint 为拍摄时色温与色调，客户端应切回拍摄时白平衡。
    // white_balance == UNAVAILABLE 时，客户端应保留原有白平衡不动。
    sony2fuji_auto_adjust_white_balance white_balance;
    float temperature;
    float tint;

    // RAW 拍摄时白平衡换算出的色温（K）与色调；仅 RAW 有标定时为正，其余为 0。
    float as_shot_temperature;
    float as_shot_tint;

    // 界面方向的对比度增量（0 为不变，+0.08 对应界面 +8%）；配方里的 tone.contrast 存 1 + contrast。
    float contrast;
    // 界面方向的高光（负值压暗高光，正值提亮高光；-1..1 对应界面 -100%..100%）；配方里的 tone.highlights 取反存储。
    float highlights;
    // 界面方向的阴影（正值提亮阴影，负值压暗阴影；-1..1 对应界面 -100%..100%）。
    float shadows;
    // 界面方向的黑点/黑场（负值压暗黑场，正值提亮黑场；-1..1 对应界面 -100%..100%）。
    float black_point;
    // 界面方向的白点/白场（正值提亮白场，负值压暗白场；-1..1 对应界面 -100%..100%）。
    float white_point;
    // 界面方向的自然饱和度（正值增加饱和度，负值降低饱和度；-1..1 对应界面 -100%..100%）。
    float vibrance;
} sony2fuji_auto_adjust_result_v1;

// 以当前编辑状态中的原片外观项（处理版本、曝光基准、输入配置、X3F 模式）估算自动调整。
// - edit_state_json 可直接传当前编辑状态，无需先归零：曝光、白平衡、对比度等滑杆一律忽略；
//   传 NULL 时沿用会话里已提交的状态。
// - 不修改会话里的编辑参数。
// - 当前会话已有别的设置下的解码缓存时，调用期间会临时多占一份全尺寸解码的内存，返回前释放。
// - 仅支持 SDR 处理版本 v3 及以上；HDR、处理版本 v1/v2、旧版（伪红外）X3F 返回 SONY2FUJI_STATUS_UNSUPPORTED。
// - 同一个 session 同一时间只能有一个调用（不可跨线程并发调用同一会话）。
// - 支持会话的取消回调（sony2fuji_session_set_cancellation_callback），取消时返回 SONY2FUJI_STATUS_CANCELLED。
// - 失败时不会留下脏输出字段，返回对应的 sony2fuji_status。
sony2fuji_status sony2fuji_session_estimate_auto_adjust_json(
    sony2fuji_session* session,
    const sony2fuji_render_options_v1* options,
    const char* edit_state_json,
    sony2fuji_auto_adjust_scene scene,
    sony2fuji_auto_adjust_result_v1* out_result
);

#ifdef __cplusplus
}
#endif

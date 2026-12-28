#pragma once

#include "sony2fuji_c.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Agent 蒙版按差异合并的唯一核心入口：
// 输入照片当前存储的规范蒙版 JSON 与 Agent 提交的蒙版变更 JSON，
// 直接在 JSON 值层面合并并原样透传未点名的图层、组件与未知字段，
// 输出合并后的完整规范蒙版 JSON（{"layers":[...]}）及图层增改删计数，或整块拒绝及原因码。
// 已存图层或组件缺少 id 时，输出里按同一规则补上最小空余 id；只补 id 不计入改动。
// 编辑点名的图层若已不是 Agent 最后看到的样子，整块拒绝，用户后来的修改留着。
// 客户端用现有严格解码器读取结果，不再维护各自的简写解析器。

#define SONY2FUJI_AGENT_MASK_EDIT_RESULT_VERSION 1u

typedef enum sony2fuji_agent_mask_edit_reason {
    SONY2FUJI_AGENT_MASK_EDIT_OK = 0,               // 接受（含 null / [] / {"layers":[]} 等无变化编辑）
    SONY2FUJI_AGENT_MASK_EDIT_HDR_UNSUPPORTED = 1,  // 仅由客户端在 HDR 模式拒绝实际改动时使用；核心永不返回
    SONY2FUJI_AGENT_MASK_EDIT_MULTIPLE_LISTS = 2,   // 仅由客户端在编辑含多份非 null 蒙版列表时使用；核心永不返回
    SONY2FUJI_AGENT_MASK_EDIT_MALFORMED = 3,        // JSON 无效、列表/条目/字段类型或格式不可读、同一滑块双拼写异值
    SONY2FUJI_AGENT_MASK_EDIT_DUPLICATE_ID = 4,     // 编辑中同一图层 id 或同一图层内组件 id 重复出现（或引用存储中重复 id）
    SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED = 5,   // 超出数量、长度、嵌套深度、栅格预算或取值范围（点位/中心/半径/旋转/亮度/色相/low>high）上限
    SONY2FUJI_AGENT_MASK_EDIT_UNKNOWN_KIND = 6,     // 未知的图层或组件 kind
    SONY2FUJI_AGENT_MASK_EDIT_MISSING_DATA = 7,     // 新建画笔缺笔画、切换组件 kind 缺完整的新形状、或试图删光图层最后一个组件
    SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH = 8,  // 图像（栅格）蒙版无法与已存蒙版匹配或 data 损坏无法解码
    SONY2FUJI_AGENT_MASK_EDIT_CHANGED_SINCE_READ = 9  // 编辑点名的图层在 Agent 读取后被改过、删掉或新出现，或 Agent 从没读过
} sony2fuji_agent_mask_edit_reason;

typedef struct sony2fuji_agent_mask_edit_result_v1 {
    uint32_t version;                         // 调用方置 SONY2FUJI_AGENT_MASK_EDIT_RESULT_VERSION
    uint32_t struct_size;                     // 调用方置 sizeof(sony2fuji_agent_mask_edit_result_v1)
    sony2fuji_agent_mask_edit_reason reason;  // 0 表示接受；非 0 表示整块蒙版拒绝原因码
    uint32_t added_layers;                    // 相对 stored 新增的图层数（拒绝时为 0）
    uint32_t changed_layers;                  // 相对 stored 发生实际变更的已有图层数（拒绝时为 0）
    uint32_t removed_layers;                  // 相对 stored 被移除的已有图层数（拒绝时为 0）
    sony2fuji_blob canonical_masks_json;      // 接受时为 UTF-8 JSON {"layers":[...]}，拒绝时为空；由 sony2fuji_release_blob 释放
    sony2fuji_blob detail_utf8;               // 拒绝时的英文诊断细节；接受时也记录被忽略字段、被钳位滑块或未知删除 id（无事可说时为空）；由 sony2fuji_release_blob 释放
} sony2fuji_agent_mask_edit_result_v1;

// stored_masks_json：当前已存蒙版的 JSON（{"layers":[...]}），无蒙版时可传 NULL 或空串。
// known_masks_json：Agent 最后看到的蒙版（读取状态时，或它自己的修改写入后），由调用方用与 stored_masks_json 相同的编码保存。
//         NULL 或空串表示 Agent 从没读过；不需要这项检查的调用（在自己的副本上推演、只读预览）传与 stored_masks_json 相同的内容。
//         每个被点名的图层整层比较：全部字段都算，包括未知字段和图像数据；缺少的 id 先按同一规则补齐；
//         单精度误差内的数值算相同；图层先后不算；没有点名的图层不影响结果。
// edit_json：Agent 提交的蒙版字段 JSON 文本（null / 数组 / {"layers":[...]}）。
// 返回值：仅 out_result 无效、version 不匹配或 struct_size 小于本结构体时返回 INVALID_ARGUMENT，内存不足返回 OUT_OF_MEMORY，
//         合并中出现意外的内部错误（例如已存蒙版里某个数值字段不是数字）时返回 PROCESSING_ERROR；
//         其余所有正常接受或拒绝均返回 SONY2FUJI_STATUS_OK，由 out_result->reason 区分。
//         stored_masks_json 或 known_masks_json 不是带 layers 数组的对象时也属于拒绝，原因是 MALFORMED；嵌套过深是 LIMIT_EXCEEDED。
//         凡状态不是 OK 或 reason 不是 OK，调用方都应保留现有蒙版。
sony2fuji_status sony2fuji_apply_agent_mask_edit(
    const char* stored_masks_json,
    const char* known_masks_json,
    const char* edit_json,
    sony2fuji_agent_mask_edit_result_v1* out_result
);

#ifdef __cplusplus
}
#endif

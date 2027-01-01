#pragma once

#include "sony2fuji_c.h"

#ifdef __cplusplus
extern "C" {
#endif

// 按照片内容认编辑（桌面端 Mac、Windows、Linux 共用；iOS 和 Android 原样旁路）：
// - 位置、大小、时间（含文件号线索）对得上时直接返回，不读照片内容。
// - 否则按大小筛候选并比对 16 字节 BLAKE2b 内容指纹（不超过 256 KiB 读全文，超过读头/中/尾各 64 KiB），
//   命中后把编辑与命名快照复制到当前位置，旧位置记录保留。
// - 同一位置换成不同内容的照片时保留旧编辑，返回 needs_decision，只问用户一次要不要沿用。
// - 后台扫描与后台补算传 allow_cloud_download = 0，跳过云盘“仅在线”文件，不触发整张照片下载。

// 计算单张照片文件的字节大小与 32 字符小写十六进制内容指纹（命中进程内缓存时免读盘）。
// allow_cloud_download 为 0 且文件是云盘仅在线占位文件时，返回 OK 且 out_fp_hex 为空（data = NULL, size_bytes = 0）。
// 文件不存在、非常规文件或读取中途文件被修改时返回 IO_ERROR。out_file_size 可传 NULL。
sony2fuji_status sony2fuji_photo_fingerprint_file(
    const char* photo_path_utf8,
    int32_t allow_cloud_download,
    uint64_t* out_file_size,
    sony2fuji_blob* out_fp_hex
);

// 解析照片当前应使用的编辑记录（必要时按内容指纹复制接回编辑与快照）。
// current_identity_json 可传客户端已读好的身份 JSON，也可传 NULL 或空串由核心自读。
// 用户主动打开/导出/同步传 allow_cloud_download = 1；文件夹后台扫描传 0。
// out_blob 返回 UTF-8 JSON：
//   {
//     "resolution": "exact" | "relinked" | "copied" | "needs_decision" | "none",
//     "found": true | false,
//     "matched_from_key": "...",
//     "copied_snapshot_count": 0,
//     "record": { ... } | null,
//     "previous_record": { ... } | null,
//     "current_fingerprint": "..."
//   }
sony2fuji_status sony2fuji_edits_resolve(
    sony2fuji_store* store,
    const char* photo_key,
    const char* current_identity_json,
    int32_t allow_cloud_download,
    sony2fuji_blob* out_blob
);

// 处理 needs_decision 的用户一次性选择：
// adopt_previous 非 0：先将旧记录备份一份至 displaced_edits，再把当前记录身份与指纹更新为当前新照片（返回 relinked）。
// adopt_previous 为 0：将旧记录与旧快照移入 displaced_edits 并清空当前位置记录与旧迁移回执（返回 none，之后不再重复询问）。
// current_identity_json 与 current_fingerprint 可传 NULL 或空串。
sony2fuji_status sony2fuji_edits_resolve_decision(
    sony2fuji_store* store,
    const char* photo_key,
    const char* current_identity_json,
    const char* current_fingerprint,
    int32_t adopt_previous,
    sony2fuji_blob* out_blob
);

// 零读盘列出所有活跃编辑与快照的路径身份摘要，以及全库可接回候选的去重字节大小集合（供文件夹首屏“已编辑”标记初筛）。
// out_blob 返回 UTF-8 JSON：{"entries": [...], "candidate_sizes": [...]}。
sony2fuji_status sony2fuji_edits_list_index(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
);

// 后台分批补算旧编辑记录的内容指纹（不修改 notify_seq，跳过未挂载硬盘与云盘仅在线文件）。
// max_items 为 0 时默认每步最多处理 16 条；cancel_cb 可为 NULL，返回非 0 时立即中止并返回 CANCELLED。
// out_blob 返回 UTF-8 JSON：
//   {"processed", "updated", "skipped_missing", "skipped_cloud_only", "remaining_estimate", "done_for_session"}。
sony2fuji_status sony2fuji_edits_backfill_step(
    sony2fuji_store* store,
    uint32_t max_items,
    sony2fuji_cancel_callback cancel_cb,
    void* cancel_ctx,
    sony2fuji_blob* out_blob
);

#ifdef __cplusplus
}
#endif

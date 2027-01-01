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
//
// 共同约定（本文件的全部函数）：
// - 句柄：同一个 sony2fuji_store* 可以同时给多个线程用，核心内部自己加锁，调用方不需要再套一把外锁；
//   但不能在任何线程的调用途中 sony2fuji_store_close。一个会话里请一直用同一个句柄：后台补算
//   “这次会话已经跳过哪些照片”（盘没插、云盘仅在线）记在句柄里，每次新开句柄都会从头再试。
// - 错误：sony2fuji_store_last_error 返回当前线程最近一次句柄调用的错误文字（成功时为空串），
//   各线程互不覆盖；返回的指针在本线程下一次句柄调用前有效。
// - sony2fuji_blob 出参：传入前必须清零（sony2fuji_blob b = {0}）或是上一次返回、尚未释放的 blob，
//   函数开头会先释放它；返回的内存归调用方，用完调用 sony2fuji_release_blob 释放。
//   任何失败返回时出参都是 {NULL, 0}。blob 里的 JSON 是 UTF-8，没有结尾的 '\0'，长度以 size_bytes 为准。
// - 时间单位：identity 里的时间沿用各端原有格式（Mac/Linux 的 modified 为 Apple 纪元秒，Windows 的
//   Modified/Created 为 .NET Tick）；本文件新增的 mtime_ns 一律是 Unix 纪元纳秒，updated_at_ms 是 Unix 毫秒。

// 计算单张照片文件的字节大小与内容指纹（命中进程内缓存时免读盘）。
// 成功时 out_fp_hex 是 32 个小写十六进制字符，后面没有结束符 '\0'（size_bytes == 32）。
// allow_cloud_download 为 0 且文件是云盘仅在线占位文件时，返回 OK 且 out_fp_hex 为空（data = NULL, size_bytes = 0）。
// 文件不存在、非常规文件或读取中途文件被修改时返回 IO_ERROR。out_file_size 可传 NULL。
// 不需要句柄，可在任何线程调用。
sony2fuji_status sony2fuji_photo_fingerprint_file(
    const char* photo_path_utf8,
    int32_t allow_cloud_download,
    uint64_t* out_file_size,
    sony2fuji_blob* out_fp_hex
);

// 解析照片当前应使用的编辑记录（必要时按内容指纹复制接回编辑与快照）。
// current_identity_json 可传客户端已读好的身份 JSON，也可传 NULL 或空串由核心自读。
// 用户主动打开/导出/同步传 allow_cloud_download = 1；文件夹后台扫描传 0。
// 锁外读照片期间库里当前位置被改过（别的线程或程序刚保存）时，核心会从头再判断，最多重来 2 次；
// 仍在变时不写库，直接返回当前位置现在的记录。
// out_blob 返回 UTF-8 JSON（sony2fuji_edits_resolve_decision 返回同样的结构）：
//   {
//     "resolution": "exact" | "relinked" | "copied" | "needs_decision" | "none",
//         exact：位置、大小、时间对得上，原样返回；relinked：同一张照片换了身份（从备份恢复、改了时间），已刷新身份；
//         copied：从别的位置按内容接回，编辑与快照已复制到当前位置；needs_decision：这个位置原有编辑，但内容变了，
//         请问用户是否沿用（见 previous_record）；none：这张照片没有编辑（可能仍接回了快照）。
//     "found": true | false,                 // record 不为 null 时为 true
//     "matched_from_key": "...",             // copied 或接回快照时来源的 photo_key，否则为空串
//     "copied_snapshot_count": 0,            // 这次复制到当前位置的命名快照个数
//     "record": {...} | null,                // 当前应使用的编辑记录，字段见下
//     "previous_record": {...} | null,       // 仅 needs_decision：这个位置原有的编辑记录
//     "current_fingerprint": "..."           // 当前照片内容指纹（32 位小写十六进制），没读内容时为空串
//   }
// record / previous_record 的字段与 sony2fuji_edits_get 相同：
//   {"photo_key", "platform_kind", "identity"（各端身份对象）, "state"（调整状态对象）,
//    "unknown_slices"（对象）, "raw_unusable_blob"（字符串）, "is_unusable", "deleted_tombstone",
//    "updated_at_ms"（Unix 毫秒）, "source_kind", "source_note", "source_timestamp_ms"（Unix 毫秒）}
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
// current_identity_json 与 current_fingerprint 可传 NULL 或空串。out_blob 的 JSON 结构与 sony2fuji_edits_resolve 相同。
sony2fuji_status sony2fuji_edits_resolve_decision(
    sony2fuji_store* store,
    const char* photo_key,
    const char* current_identity_json,
    const char* current_fingerprint,
    int32_t adopt_previous,
    sony2fuji_blob* out_blob
);

// 零读盘列出所有活跃编辑与快照的路径身份摘要，以及全库可接回候选的去重字节大小集合（供文件夹首屏“已编辑”标记初筛）。
// out_blob 返回 UTF-8 JSON：
//   {
//     "entries": [
//       {"photo_key": "...", "lookup_key": "...",   // lookup_key 在 Windows 上是小写路径，其余平台同 photo_key
//        "file_size": 0,                             // 字节
//        "mtime_ns": 0,                              // Unix 纪元纳秒（不是 Apple 秒，也不是 .NET Tick）
//        "has_edit": true | false, "has_snapshots": true | false}
//     ],
//     "candidate_sizes": [0, ...]                    // 升序字节大小；文件大小不在其中的照片不可能按内容接回
//   }
sony2fuji_status sony2fuji_edits_list_index(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
);

// 后台分批补算旧编辑记录的内容指纹（不修改 notify_seq，跳过未挂载硬盘与云盘仅在线文件）。
// 请一直用同一个句柄循环调用，直到 done_for_session 为 true（跳过的照片记在句柄里，本会话不再重试）。
// max_items 为 0 时默认每步最多处理 16 条（上限 256）；cancel_cb 可为 NULL，返回非 0 时立即中止并返回 CANCELLED。
// out_blob 返回 UTF-8 JSON（全是整数或布尔）：
//   {"processed": 本步看过的条数, "updated": 写回指纹的条数, "skipped_missing": 文件不在或大小时间对不上而跳过的条数,
//    "skipped_cloud_only": 云盘仅在线而跳过的条数, "remaining_estimate": 本会话还剩多少条待补,
//    "done_for_session": 本会话是否已无可补}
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

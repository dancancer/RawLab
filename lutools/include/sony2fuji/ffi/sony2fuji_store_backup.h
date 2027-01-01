#pragma once

#include "sony2fuji_c.h"

#ifdef __cplusplus
extern "C" {
#endif

// 编辑库与预设库的每日在线备份及损坏自动恢复提示接口。
//
// 内存与参数契约：
// - store 参数不可为 NULL，否则返回 SONY2FUJI_STATUS_INVALID_ARGUMENT。
// - 打开库（sony2fuji_store_open）的错误语义：返回 SONY2FUJI_STATUS_UNSUPPORTED 表示该库由更新版本的 RawLab 写入，
//   原库文件一字节未动；返回 SONY2FUJI_STATUS_IO_ERROR 表示读取或打开失败，原库文件同样一字节未动（不会误判为损坏并隔离）。
// - 所有非 NULL 的 out_blob 在传入前必须由调用方零初始化（例如 sony2fuji_blob blob = {0};），
//   函数内部会先调用 sony2fuji_release_blob(out_blob) 清理旧缓冲；未清零会导致释放野指针。
// - 调用成功后，非空的 out_blob 内存归调用方所有，必须通过 sony2fuji_release_blob(out_blob) 释放。
// - 在后台线程调用 sony2fuji_store_backup_if_due 期间，调用方不得并发调用 sony2fuji_store_close(store)。

// 按需为 edits.db 与 presets.db 创建当天的独立备份（空库、较上一份备份无改动或磁盘余量不足时跳过，
// 每个库保留最近 10 份不同状态）。设计为可从后台线程并发调用，不占住编辑库的读写锁，也不修改 store 的 last_error。
// - out_blob 可为 NULL；非 NULL 时必须先清零。
// - 单个库备份失败（如磁盘满、Backups 目录不可写）时，本函数仍返回 SONY2FUJI_STATUS_OK，
//   具体结果与诊断信息写在 out_blob 的 JSON 中，不影响正常读写。
// - 返回 JSON 格式：
//   {
//     "edits":   {"status":"created|already_exists|skipped_empty|skipped_unchanged|failed","date":"YYYY-MM-DD","path":"...","error":"..."},
//     "presets": {"status":"created|already_exists|skipped_empty|skipped_unchanged|failed","date":"YYYY-MM-DD","path":"...","error":"..."}
//   }
sony2fuji_status sony2fuji_store_backup_if_due(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
);

// 从 edits.db 的 store_meta 取出并删除一次编辑库损坏自动恢复提示；取出后即清空，跨进程与跨连接均不会丢失。
// - 调用方约定：只应由有界面、能向用户展示提示的那一端调用；缩略图预览、后台任务和命令行工具不要调用，以免把提示提前消费掉。
// - store 与 out_blob 均不可为 NULL（传入 NULL 返回 SONY2FUJI_STATUS_INVALID_ARGUMENT），
//   out_blob 在传入前必须清零，非空时由调用方用 sony2fuji_release_blob 释放。
// - 没有待显示的恢复提示时，返回 SONY2FUJI_STATUS_OK 且 out_blob 为空（data == NULL, size_bytes == 0）。
// - 有提示时返回 JSON 格式（库文件缺失恢复时 quarantined_file 为空串）：
//   {"recovered_from_backup":true|false,"backup_date":"YYYY-MM-DD"|"" ,"quarantined_file":"edits.db.corrupt-..."|""}
sony2fuji_status sony2fuji_store_take_recovery_notice(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
);

#ifdef __cplusplus
}
#endif

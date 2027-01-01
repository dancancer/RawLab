#pragma once

#include "sony2fuji_c.h"

#ifdef __cplusplus
extern "C" {
#endif

// 编辑库与预设库的每日在线备份及损坏自动恢复提示接口。

// 按需为 edits.db 与 presets.db 创建当天的独立备份（空库或较上一份备份无改动时跳过，
// 每个库保留最近 10 份）。设计为可从后台线程并发调用，不占住编辑库的读写锁。
// out_blob 可为 NULL；非 NULL 时返回包含各库状态、日期、路径与诊断信息的 JSON。
sony2fuji_status sony2fuji_store_backup_if_due(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
);

// 取出一次编辑库损坏自动恢复的提示信息（是否从备份恢复、备份日期、被隔离文件名），
// 取出后即清空；没有发生恢复时 out_blob 为空（data == NULL, size_bytes == 0）。
sony2fuji_status sony2fuji_store_take_recovery_notice(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
);

#ifdef __cplusplus
}
#endif

#pragma once

#include "../LocalTools/LocalMaskTypes.h"
#include "sony2fuji_subject_mask.h"

#include <QString>

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <string>

namespace rawlab {

// 选择主体的精细程度，数值与 sony2fuji_subject_level 一致。
enum class SubjectMaskLevel : int {
    Fast = SONY2FUJI_SUBJECT_FAST,
    Balanced = SONY2FUJI_SUBJECT_BALANCED,
    Fine = SONY2FUJI_SUBJECT_FINE
};
inline constexpr size_t kSubjectMaskLevelCount = SONY2FUJI_SUBJECT_LEVEL_COUNT;

// 前面几个的数值与 sony2fuji_subject_outcome 一致。
enum class SubjectMaskOutcome : int {
    Ok = SONY2FUJI_SUBJECT_OK,
    NoSubject = SONY2FUJI_SUBJECT_NO_SUBJECT,
    Unsupported = SONY2FUJI_SUBJECT_UNSUPPORTED,
    ModelMissing = SONY2FUJI_SUBJECT_MODEL_MISSING,
    OutOfMemory = SONY2FUJI_SUBJECT_OUT_OF_MEMORY,
    Cancelled = SONY2FUJI_SUBJECT_CANCELLED,
    MaskTooLarge = SONY2FUJI_SUBJECT_MASK_TOO_LARGE,
    Failed = SONY2FUJI_SUBJECT_FAILED,
    DeviceMissing  // 选定的 AI 显卡已经不在。核心只报失败，由调用方查出来。
};

struct SubjectMaskDetection {
    SubjectMaskOutcome outcome = SubjectMaskOutcome::Failed;
    SubjectMaskLevel level = SubjectMaskLevel::Fine;  // 实际用到的一档；缺模型时是要下载的那一档
    std::shared_ptr<const RasterMaskParams> raster;   // 只有 Ok 时才有
    QString message;                                  // 英文细节，只写进日志
};

// 取消以后识别还要一会儿才真正停下；迟到的结果靠比较这个指针认出来。
using SubjectMaskCancel = std::shared_ptr<std::atomic<bool>>;

}  // namespace rawlab

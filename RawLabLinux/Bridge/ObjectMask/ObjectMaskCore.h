#pragma once

#include "ObjectMaskModel.h"
#include "ObjectSelection.h"
#include "../SubjectMask/SubjectMaskTypes.h"

#include <QImage>
#include <QString>

#include <array>
#include <memory>
#include <optional>
#include <string>

namespace rawlab {

struct ObjectMaskReady {
    std::optional<ObjectMaskFailure> failure;
    QString modelDirectory;
    bool modelDamaged = false;
};

struct ObjectMaskAnswer {
    std::optional<ObjectMaskFailure> failure;
    std::optional<ObjectSelection> selection;
    QString message;
};

// 「选择物体」接触核心识别能力的唯一入口，测试用假实现替换后不需要显卡和模型。
// 所有方法均在 ObjectMaskRunner 的串行后台队列上同步调用。
class ObjectMaskCore {
public:
    virtual ~ObjectMaskCore() = default;

    // 顺序同 SubjectMaskCore：available -> device -> model。
    virtual ObjectMaskReady checkReady(const std::string& deviceId) = 0;
    // 打开新会话（会先关闭前一个会话）。
    virtual ObjectMaskAnswer open(
        const QImage& picture,
        const QString& modelDirectory,
        const std::string& deviceId,
        const SubjectMaskCancel& cancel
    ) = 0;
    virtual ObjectMaskAnswer select(const ObjectPrompt& prompt, const SubjectMaskCancel& cancel) = 0;
    virtual ObjectMaskAnswer refine(
        const ObjectPrompt& prompt,
        const ObjectRasterBudget& freeBudget,
        const std::array<std::string, kSubjectMaskLevelCount>& fineModelDirectories,
        const SubjectMaskCancel& cancel
    ) = 0;
    virtual void idle() = 0;
    virtual void close() = 0;
};

std::shared_ptr<ObjectMaskCore> makeNativeObjectMaskCore(std::shared_ptr<ObjectMaskModel> model);

}  // namespace rawlab

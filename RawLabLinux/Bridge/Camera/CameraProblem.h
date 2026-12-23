#pragma once

#include "../../Tether/CameraTypes.h"

#include <QString>
#include <QStringList>

namespace rawlab {

// 给用户看的一次失败：一句话说明发生了什么，再逐条列出可以动手做的事。
struct CameraProblem {
    QString title;
    QStringList steps;
};

// 用户自己取消、以及由专门对话框处理的情况返回空标题。
CameraProblem describeCameraProblem(const CameraError& error, bool wifi);
// 查找过但一台相机都没有。
CameraProblem describeNoCamera(bool wifi);

}  // namespace rawlab

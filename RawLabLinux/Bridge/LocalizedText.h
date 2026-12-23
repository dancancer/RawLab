#pragma once

#include <QString>

namespace rawlab {

// 按当前界面语言翻译一条中文原文：先查 Shared/strings 生成的目录，再查只在 Linux 上出现的文案。
// 都没有时原样返回。
QString localizedText(const QString& key);

}  // namespace rawlab

#pragma once

#include <QString>

namespace rawlab {

// 按当前界面语言翻译一条中文原文：先查相机工作区自己的文案，再查 Shared/strings 生成的目录，最后是只在 Linux 上出现的。
// 都没有时原样返回。
QString localizedText(const QString& key);
// 把原文里的 {0} 换成数量。只有一张时用单独的译文（原文写成“1 张”），多数语言的单数写法不同。
QString localizedCount(const QString& key, int count);

}  // namespace rawlab

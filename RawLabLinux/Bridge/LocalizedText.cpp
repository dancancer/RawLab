#include "LocalizedText.h"

#include "../Generated/Strings.g.h"
#include "Camera/CameraStrings.h"
#include "DesktopChromeStrings.h"

#include <QLocale>

#include <string>

namespace rawlab {
namespace {

QString toQString(std::string_view text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }

template <size_t N>
const DesktopChromeStringEntry* find(const DesktopChromeStringEntry (&table)[N], std::string_view key) {
    for (const DesktopChromeStringEntry& entry : table) {
        if (entry.zh == key) return &entry;
    }
    return nullptr;
}

}  // namespace

QString localizedText(const QString& key) {
    const std::string utf8Key = key.toUtf8().toStdString();
    QString localeName = QLocale().name();
    if (localeName.isEmpty() || localeName == QStringLiteral("C")) localeName = QLocale::system().name();
    const auto locale = generated::localeFromCode(localeName.toStdString());
    const std::string_view translated = generated::translate(utf8Key, locale);
    if (locale == generated::Locale::ZhHans || translated != utf8Key) return toQString(translated);
    const DesktopChromeStringEntry* entry = find(kDesktopChromeFallback, utf8Key);
    if (entry == nullptr) entry = find(kCameraStrings, utf8Key);
    return entry == nullptr ? key : toQString(entry->text[static_cast<size_t>(locale)]);
}

}  // namespace rawlab

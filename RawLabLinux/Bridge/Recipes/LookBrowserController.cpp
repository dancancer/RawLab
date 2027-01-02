#include "LookBrowserController.h"

#include "../DevelopController.h"
#include "../LocalizedText.h"
#include "../../Generated/Catalog.g.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>

namespace rawlab {
namespace {

constexpr int kMaxRecentLooks = 12;

bool matchesQuery(const LookBrowserItem& item, const QString& normalizedTerm) {
    if (normalizedTerm.isEmpty()) return true;
    if (LookBrowserController::normalizeSearchText(item.name).contains(normalizedTerm)) return true;
    for (const QString& alias : item.aliases) {
        if (LookBrowserController::normalizeSearchText(alias).contains(normalizedTerm)) return true;
    }
    return false;
}

bool matchesCategory(const LookBrowserItem& item, LookBrowserCategory cat) {
    switch (cat) {
        case LookBrowserCategory::All:
        case LookBrowserCategory::Recent:
            return true;
        case LookBrowserCategory::Custom:
            return item.isCustom;
        case LookBrowserCategory::Fuji:
            return !item.isCustom && item.group == FilmGroup::Fuji;
        case LookBrowserCategory::Kodak:
            return !item.isCustom && item.group == FilmGroup::Kodak;
        case LookBrowserCategory::Other:
            return item.group == FilmGroup::Other;
    }
    return true;
}

}  // namespace

LookBrowserController::LookBrowserController(DevelopController* owner)
    : QObject(owner), owner_(owner) {}

FilmGroup LookBrowserController::classifyBuiltInFilmGroup(const QString& idOrFileName) {
    const QString id = idOrFileName.endsWith(QStringLiteral(".cube"), Qt::CaseInsensitive)
        ? idOrFileName.left(idOrFileName.size() - 5)
        : idOrFileName;
    for (const auto& entry : rawlab::generated::kBundledLooks) {
        const QString entryId = QString::fromUtf8(entry.id.data(), static_cast<qsizetype>(entry.id.size()));
        const QString entryFile = QString::fromUtf8(entry.fileName.data(), static_cast<qsizetype>(entry.fileName.size()));
        if (entryId == id || entryFile == idOrFileName) {
            return (entryId.startsWith(QStringLiteral("RawLab_look_")) ||
                    entryId == QStringLiteral("EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65"))
                ? FilmGroup::Kodak
                : FilmGroup::Other;
        }
    }
    if (id.startsWith(QStringLiteral("FLog2_to_")) ||
        id.startsWith(QStringLiteral("X100VI_FLog2_FGamut_to_"))) {
        return FilmGroup::Fuji;
    }
    return FilmGroup::Other;
}

QString LookBrowserController::categoryKey(LookBrowserCategory cat) {
    switch (cat) {
        case LookBrowserCategory::All: return QStringLiteral("all");
        case LookBrowserCategory::Fuji: return QStringLiteral("fuji");
        case LookBrowserCategory::Kodak: return QStringLiteral("kodak");
        case LookBrowserCategory::Other: return QStringLiteral("other");
        case LookBrowserCategory::Custom: return QStringLiteral("custom");
        case LookBrowserCategory::Recent: return QStringLiteral("recent");
    }
    return QStringLiteral("all");
}

QString LookBrowserController::categoryTitleKey(LookBrowserCategory cat) {
    switch (cat) {
        case LookBrowserCategory::All: return QStringLiteral("全部外观");
        case LookBrowserCategory::Fuji: return QStringLiteral("Fuji");
        case LookBrowserCategory::Kodak: return QStringLiteral("Kodak");
        case LookBrowserCategory::Other: return QStringLiteral("其他");
        case LookBrowserCategory::Custom: return QStringLiteral("用户外观");
        case LookBrowserCategory::Recent: return QStringLiteral("最近使用");
    }
    return QStringLiteral("全部外观");
}

LookBrowserCategory LookBrowserController::categoryFromKey(const QString& key) {
    const QString k = key.trimmed().toLower();
    if (k == QStringLiteral("fuji")) return LookBrowserCategory::Fuji;
    if (k == QStringLiteral("kodak")) return LookBrowserCategory::Kodak;
    if (k == QStringLiteral("other")) return LookBrowserCategory::Other;
    if (k == QStringLiteral("custom")) return LookBrowserCategory::Custom;
    if (k == QStringLiteral("recent")) return LookBrowserCategory::Recent;
    return LookBrowserCategory::All;
}

QString LookBrowserController::normalizeSearchText(const QString& value) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty()) return {};
    const QString decomposed = trimmed.normalized(QString::NormalizationForm_D);
    QString stripped;
    stripped.reserve(decomposed.size());
    for (const QChar ch : decomposed) {
        if (ch.category() != QChar::Mark_NonSpacing) {
            stripped.append(ch);
        }
    }
    return stripped.toCaseFolded();
}

QStringList LookBrowserController::builtInAliases(const BundledLookInfo& look) {
    QStringList out;
    auto addUnique = [&](const QString& candidate) {
        const QString trimmed = candidate.trimmed();
        if (trimmed.isEmpty() || trimmed == look.name || out.contains(trimmed)) return;
        out.append(trimmed);
    };
    addUnique(localizedText(look.name));
    if (!look.artworkName.isEmpty()) {
        QString shortName = look.artworkName;
        if (shortName.startsWith(QStringLiteral("look-"))) {
            shortName = shortName.mid(5);
        }
        shortName.replace(QLatin1Char('-'), QLatin1Char(' '));
        addUnique(shortName);
    }
    if (look.name.contains(QLatin1Char('-'))) {
        QString noHyphen = look.name;
        noHyphen.remove(QLatin1Char('-'));
        addUnique(noHyphen);
    }
    return out;
}

std::vector<LookBrowserItem> LookBrowserController::buildItemsFromCatalog(const std::vector<BundledLookInfo>& looks) {
    std::vector<LookBrowserItem> items;
    items.reserve(looks.size());
    for (const auto& look : looks) {
        LookBrowserItem item;
        item.id = look.id;
        item.browserId = QStringLiteral("builtin:%1").arg(look.fileName);
        item.name = look.name;
        item.aliases = builtInAliases(look);
        item.group = classifyBuiltInFilmGroup(look.fileName.isEmpty() ? look.id : look.fileName);
        item.isCustom = false;
        items.push_back(std::move(item));
    }
    return items;
}

QStringList LookBrowserController::filterItemIds(
    const std::vector<LookBrowserItem>& items,
    LookBrowserCategory category,
    const QString& query,
    const QStringList& recentIds
) {
    // 对齐 Mac FilmGroup.sections：按 Fuji -> Kodak -> Other 分组排列，组内保留原有顺序。
    std::vector<const LookBrowserItem*> ordered;
    ordered.reserve(items.size());
    for (const FilmGroup grp : {FilmGroup::Fuji, FilmGroup::Kodak, FilmGroup::Other}) {
        for (const auto& item : items) {
            if (item.group == grp) ordered.push_back(&item);
        }
    }

    const QString term = normalizeSearchText(query);
    std::vector<const LookBrowserItem*> matching;
    matching.reserve(ordered.size());
    for (const LookBrowserItem* item : ordered) {
        if (matchesQuery(*item, term) && matchesCategory(*item, category)) {
            matching.push_back(item);
        }
    }

    QStringList out;
    if (category == LookBrowserCategory::Recent) {
        QHash<QString, QString> byKey;
        for (const LookBrowserItem* item : matching) {
            byKey.insert(item->id, item->id);
            if (!item->browserId.isEmpty()) byKey.insert(item->browserId, item->id);
        }
        QSet<QString> emitted;
        for (const QString& recentKey : recentIds) {
            const auto it = byKey.constFind(recentKey);
            if (it != byKey.constEnd() && !emitted.contains(*it)) {
                emitted.insert(*it);
                out.append(*it);
            }
        }
        return out;
    }

    out.reserve(static_cast<qsizetype>(matching.size()));
    for (const LookBrowserItem* item : matching) {
        out.append(item->id);
    }
    return out;
}

QString LookBrowserController::category() const {
    return categoryKey(category_);
}

QVariantList LookBrowserController::categories() const {
    QVariantList list;
    for (const LookBrowserCategory cat : {
             LookBrowserCategory::All,
             LookBrowserCategory::Fuji,
             LookBrowserCategory::Kodak,
             LookBrowserCategory::Other,
             LookBrowserCategory::Custom,
             LookBrowserCategory::Recent}) {
        QVariantMap m;
        m.insert(QStringLiteral("key"), categoryKey(cat));
        m.insert(QStringLiteral("titleKey"), categoryTitleKey(cat));
        m.insert(QStringLiteral("title"), localizedText(categoryTitleKey(cat)));
        list.append(m);
    }
    return list;
}

QStringList LookBrowserController::filteredBundledLookIds() const {
    if (!owner_) return {};
    const auto items = buildItemsFromCatalog(owner_->catalog().bundledLooks());
    return filterItemIds(items, category_, searchQuery_, recentLookIds_);
}

QVariantList LookBrowserController::filteredBundledLooks() const {
    if (!owner_) return {};
    const QStringList visibleIds = filteredBundledLookIds();
    QHash<QString, const BundledLookInfo*> byId;
    for (const auto& look : owner_->catalog().bundledLooks()) {
        byId.insert(look.id, &look);
    }
    QVariantList list;
    list.reserve(visibleIds.size());
    for (const QString& id : visibleIds) {
        const auto it = byId.constFind(id);
        if (it == byId.constEnd()) continue;
        const BundledLookInfo* look = *it;
        QVariantMap m;
        m.insert(QStringLiteral("id"), look->id);
        m.insert(QStringLiteral("name"), look->name);
        m.insert(QStringLiteral("fileName"), look->fileName);
        m.insert(QStringLiteral("artworkUrl"), look->artworkUrl.toString());
        m.insert(QStringLiteral("available"), look->available);
        list.append(m);
    }
    return list;
}

void LookBrowserController::setCategory(const QString& categoryKeyStr) {
    const LookBrowserCategory next = categoryFromKey(categoryKeyStr);
    if (next == category_) return;
    category_ = next;
    emit stateChanged();
}

void LookBrowserController::setCategoryIndex(int index) {
    const int clamped = std::clamp(index, 0, static_cast<int>(LookBrowserCategory::Recent));
    const auto next = static_cast<LookBrowserCategory>(clamped);
    if (next == category_) return;
    category_ = next;
    emit stateChanged();
}

void LookBrowserController::setSearchQuery(const QString& query) {
    if (query == searchQuery_) return;
    searchQuery_ = query;
    emit stateChanged();
}

void LookBrowserController::clearSearch() {
    if (searchQuery_.isEmpty()) return;
    searchQuery_.clear();
    emit stateChanged();
}

void LookBrowserController::clearSearchOrCategory() {
    if (!searchQuery_.isEmpty()) {
        searchQuery_.clear();
        emit stateChanged();
    } else if (category_ != LookBrowserCategory::All) {
        category_ = LookBrowserCategory::All;
        emit stateChanged();
    }
}

void LookBrowserController::setDataDir(const QString& dataDir) {
    recentLookIds_.clear();
    if (!dataDir.isEmpty()) {
        // 若共享数据目录里已存在 Mac/Windows 写下的 recent-looks.json，只读载入；不新建任何文件。
        const QString path = QDir(dataDir).filePath(QStringLiteral("recent-looks.json"));
        const QFileInfo info(path);
        if (info.exists() && info.isFile() && !info.isSymLink()) {
            QFile file(path);
            if (file.open(QIODevice::ReadOnly)) {
                const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
                if (doc.isArray()) {
                    QSet<QString> seen;
                    for (const QJsonValue& val : doc.array()) {
                        const QString id = val.toString();
                        if (!id.isEmpty() && !seen.contains(id)) {
                            seen.insert(id);
                            recentLookIds_.append(id);
                            if (recentLookIds_.size() >= kMaxRecentLooks) break;
                        }
                    }
                }
            }
        }
    }
    pruneRecentToCatalog();
    emit stateChanged();
}

void LookBrowserController::recordRecentLook(const QString& lookId) {
    if (!owner_ || lookId.isEmpty()) return;
    const BundledLookInfo* look = owner_->catalog().findBundledLook(lookId);
    if (!look) return;
    const QString key = QStringLiteral("builtin:%1").arg(look->fileName);
    recentLookIds_.removeAll(key);
    recentLookIds_.removeAll(look->id);
    recentLookIds_.prepend(key);
    while (recentLookIds_.size() > kMaxRecentLooks) {
        recentLookIds_.removeLast();
    }
    if (category_ == LookBrowserCategory::Recent) {
        emit stateChanged();
    }
}

void LookBrowserController::onCatalogChanged() {
    pruneRecentToCatalog();
    emit catalogUpdated();
    emit stateChanged();
}

void LookBrowserController::pruneRecentToCatalog() {
    if (!owner_ || recentLookIds_.isEmpty()) return;
    QSet<QString> available;
    for (const auto& look : owner_->catalog().bundledLooks()) {
        available.insert(look.id);
        available.insert(QStringLiteral("builtin:%1").arg(look.fileName));
    }
    QStringList kept;
    for (const QString& id : recentLookIds_) {
        if (available.contains(id)) kept.append(id);
    }
    recentLookIds_ = std::move(kept);
}

}  // namespace rawlab

#pragma once

#include "../CatalogModels.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <vector>

namespace rawlab {

class DevelopController;

// 与 Shared/RawLabKit/Models/BundledLook.swift 的 FilmGroup 保持一致。
enum class FilmGroup : int {
    Fuji = 0,
    Kodak = 1,
    Other = 2
};

// 与 Shared/RawLabKit/Models/LookBrowser.swift 的 LookBrowserCategory 顺序与文案键保持一致。
enum class LookBrowserCategory : int {
    All = 0,
    Fuji = 1,
    Kodak = 2,
    Other = 3,
    Custom = 4,
    Recent = 5
};

struct LookBrowserItem {
    QString id;
    QString browserId;
    QString name;
    QStringList aliases;
    FilmGroup group = FilmGroup::Other;
    bool isCustom = false;
};

// 外观面板的分类筛选与搜索控制器：按 Mac 规则筛选，换照片保留状态，重启回到“全部外观”。
class LookBrowserController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by DevelopController")

    Q_PROPERTY(QString category READ category WRITE setCategory NOTIFY stateChanged)
    Q_PROPERTY(int categoryIndex READ categoryIndex WRITE setCategoryIndex NOTIFY stateChanged)
    Q_PROPERTY(QString searchQuery READ searchQuery WRITE setSearchQuery NOTIFY stateChanged)
    Q_PROPERTY(bool showNeutral READ showNeutral NOTIFY stateChanged)
    Q_PROPERTY(QVariantList filteredBundledLooks READ filteredBundledLooks NOTIFY stateChanged)
    Q_PROPERTY(QStringList filteredBundledLookIds READ filteredBundledLookIds NOTIFY stateChanged)
    Q_PROPERTY(QVariantList categories READ categories NOTIFY catalogUpdated)

public:
    explicit LookBrowserController(DevelopController* owner);

    QString category() const;
    int categoryIndex() const noexcept { return static_cast<int>(category_); }
    LookBrowserCategory categoryEnum() const noexcept { return category_; }
    QString searchQuery() const { return searchQuery_; }
    bool showNeutral() const noexcept { return category_ == LookBrowserCategory::All && searchQuery_.isEmpty(); }
    QVariantList filteredBundledLooks() const;
    QStringList filteredBundledLookIds() const;
    QVariantList categories() const;
    QStringList recentLookIds() const { return recentLookIds_; }

    Q_INVOKABLE void setCategory(const QString& categoryKey);
    Q_INVOKABLE void setCategoryIndex(int index);
    Q_INVOKABLE void setSearchQuery(const QString& query);
    Q_INVOKABLE void clearSearchOrCategory();
    Q_INVOKABLE void clearSearch();

    // 仅在目录里已有 recent-looks.json 时只读载入，不在 Linux 上新建存储文件。
    void setDataDir(const QString& dataDir);
    void recordRecentLook(const QString& lookId);
    void onCatalogChanged();

    // 纯函数入口：便于测试直接拿共享目录与 Mac 的 LookBrowser 规则逐类核对。
    static FilmGroup classifyBuiltInFilmGroup(const QString& idOrFileName);
    static QString categoryKey(LookBrowserCategory cat);
    static QString categoryTitleKey(LookBrowserCategory cat);
    static LookBrowserCategory categoryFromKey(const QString& key);
    static QString normalizeSearchText(const QString& value);
    static QStringList builtInAliases(const BundledLookInfo& look);
    static std::vector<LookBrowserItem> buildItemsFromCatalog(const std::vector<BundledLookInfo>& looks);
    static QStringList filterItemIds(
        const std::vector<LookBrowserItem>& items,
        LookBrowserCategory category,
        const QString& query,
        const QStringList& recentIds
    );

signals:
    void stateChanged();
    void catalogUpdated();

private:
    void pruneRecentToCatalog();

    DevelopController* owner_ = nullptr;
    LookBrowserCategory category_ = LookBrowserCategory::All;
    QString searchQuery_;
    QStringList recentLookIds_;
};

}  // namespace rawlab

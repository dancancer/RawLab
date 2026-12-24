#pragma once

#include "../../Tether/CameraTypes.h"

#include <QAbstractListModel>
#include <QCache>
#include <QImage>
#include <QVector>
#include <QtQml/qqmlregistration.h>

namespace rawlab {

// 相机卡内照片的列表：文件信息、选择、导入结果和看得见的那部分缩略图。
// 缩略图只留最近用到的几百张，滚走的会被丢掉，滚回来时重新向相机要。
class CameraPhotoModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by CameraLink")
    Q_PROPERTY(int count READ count NOTIFY photosChanged)
    Q_PROPERTY(int newCount READ newCount NOTIFY selectionChanged)
    Q_PROPERTY(int selectedCount READ selectedCount NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedSize READ selectedSize NOTIFY selectionChanged)

public:
    enum Role { NameRole = Qt::UserRole + 1, KindRole, SizeRole, TimeRole, ImportedRole, FailedRole, SelectedRole, ImageRole };
    Q_ENUM(Role)

    explicit CameraPhotoModel(QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // 保留仍在卡上的照片的选择。
    void setPhotos(QVector<CardPhoto> photos);
    void clear();
    int count() const { return static_cast<int>(rows_.size()); }
    int newCount() const;
    int selectedCount() const;
    QString selectedSize() const;
    QVector<CardPhoto> selectedPhotos() const;
    std::optional<CardPhoto> photoAt(int row) const;

    Q_INVOKABLE void select(int row);        // 只选这一张
    Q_INVOKABLE void toggle(int row);
    Q_INVOKABLE void selectRange(int row);   // 从上次点选的位置到这里
    Q_INVOKABLE void selectAllNew();         // 还没导入过的全部
    Q_INVOKABLE void clearSelection();

    // 导入结束的一张：成功则标为已导入并取消选择，失败则保留选择便于重试。
    void finish(const CardPhoto& photo, bool succeeded);
    void setImage(const CardPhoto& photo, const QImage& image);
    // 这一段里还没有缩略图的照片。没有缩略图的照片只要一次。
    QVector<CardPhoto> missingImages(int first, int last) const;

signals:
    void photosChanged();
    void selectionChanged();

private:
    struct Row {
        CardPhoto photo;
        bool selected = false;
        bool failed = false;
        bool withoutImage = false;
    };
    int rowOf(const CardPhoto& photo) const;
    void setSelected(int row, bool selected);
    void rowChanged(int row, Role role);

    QVector<Row> rows_;
    QHash<QString, int> index_;
    mutable QCache<QString, QImage> images_;
    int anchor_ = 0;
};

}  // namespace rawlab

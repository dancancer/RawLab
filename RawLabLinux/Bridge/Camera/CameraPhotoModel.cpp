#include "CameraPhotoModel.h"

#include <QDateTime>
#include <QFileInfo>
#include <QLocale>

#include <algorithm>

namespace rawlab {
namespace {

constexpr int kCachedImages = 300;

QString keyOf(const CardPhoto& photo) { return photo.folder + QLatin1Char('/') + photo.name; }

QString kindOf(const QString& name) {
    const QString suffix = QFileInfo(name).suffix().toUpper();
    if (suffix == QLatin1String("JPG") || suffix == QLatin1String("JPEG")) return QStringLiteral("JPEG");
    if (suffix == QLatin1String("HIF") || suffix == QLatin1String("HEIC") || suffix == QLatin1String("HEIF")) return QStringLiteral("HEIF");
    return QStringLiteral("RAW");
}

}  // namespace

CameraPhotoModel::CameraPhotoModel(QObject* parent) : QAbstractListModel(parent), images_(kCachedImages) {}

int CameraPhotoModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : count(); }

QHash<int, QByteArray> CameraPhotoModel::roleNames() const {
    return {{NameRole, "name"}, {KindRole, "kind"}, {SizeRole, "sizeText"}, {TimeRole, "timeText"}, {ImportedRole, "imported"},
            {FailedRole, "failed"}, {SelectedRole, "selected"}, {ImageRole, "image"}};
}

QVariant CameraPhotoModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= count()) return {};
    const Row& row = rows_[index.row()];
    switch (role) {
        case NameRole: return row.photo.name;
        case KindRole: return kindOf(row.photo.name);
        case SizeRole: return QLocale().formattedDataSize(static_cast<qint64>(row.photo.size), 1, QLocale::DataSizeTraditionalFormat);
        case TimeRole:
            return row.photo.modifiedEpochSec <= 0 ? QString()
                : QLocale().toString(QDateTime::fromSecsSinceEpoch(row.photo.modifiedEpochSec), QLocale::ShortFormat);
        case ImportedRole: return row.photo.imported;
        case FailedRole: return row.failed;
        case SelectedRole: return row.selected;
        case ImageRole: {
            const QImage* image = images_.object(keyOf(row.photo));
            return image == nullptr ? QImage() : *image;
        }
        default: return {};
    }
}

void CameraPhotoModel::setPhotos(QVector<CardPhoto> photos) {
    // 刚拍的在最前面。
    std::stable_sort(photos.begin(), photos.end(), [](const CardPhoto& a, const CardPhoto& b) {
        return a.modifiedEpochSec != b.modifiedEpochSec ? a.modifiedEpochSec > b.modifiedEpochSec : a.name > b.name;
    });
    beginResetModel();
    QVector<Row> rows;
    QHash<QString, int> index;
    rows.reserve(photos.size());
    for (const CardPhoto& photo : std::as_const(photos)) {
        const int before = rowOf(photo);
        const bool known = before >= 0 && rows_[before].photo.size == photo.size && rows_[before].photo.modifiedEpochSec == photo.modifiedEpochSec;
        if (!known) images_.remove(keyOf(photo));
        index.insert(keyOf(photo), static_cast<int>(rows.size()));
        rows.push_back({photo, known && rows_[before].selected && !photo.imported, false, false});
    }
    rows_ = std::move(rows);
    index_ = std::move(index);
    anchor_ = 0;
    endResetModel();
    emit photosChanged();
    emit selectionChanged();
}

void CameraPhotoModel::clear() {
    images_.clear();
    setPhotos({});
}

int CameraPhotoModel::newCount() const {
    return static_cast<int>(std::count_if(rows_.begin(), rows_.end(), [](const Row& row) { return !row.photo.imported; }));
}

int CameraPhotoModel::selectedCount() const {
    return static_cast<int>(std::count_if(rows_.begin(), rows_.end(), [](const Row& row) { return row.selected; }));
}

QString CameraPhotoModel::selectedSize() const {
    quint64 total = 0;
    for (const Row& row : rows_) total += row.selected ? row.photo.size : 0;
    return QLocale().formattedDataSize(static_cast<qint64>(total), 1, QLocale::DataSizeTraditionalFormat);
}

QVector<CardPhoto> CameraPhotoModel::selectedPhotos() const {
    QVector<CardPhoto> photos;
    for (const Row& row : rows_) {
        if (row.selected) photos.push_back(row.photo);
    }
    return photos;
}

std::optional<CardPhoto> CameraPhotoModel::photoAt(int row) const {
    return row >= 0 && row < count() ? std::optional<CardPhoto>(rows_[row].photo) : std::nullopt;
}

int CameraPhotoModel::rowOf(const CardPhoto& photo) const { return index_.value(keyOf(photo), -1); }

void CameraPhotoModel::rowChanged(int row, Role role) { emit dataChanged(index(row), index(row), {role}); }

void CameraPhotoModel::setSelected(int row, bool selected) {
    if (rows_[row].selected == selected) return;
    rows_[row].selected = selected;
    rowChanged(row, SelectedRole);
}

void CameraPhotoModel::select(int row) {
    if (row < 0 || row >= count()) return;
    for (int i = 0; i < count(); ++i) setSelected(i, i == row);
    anchor_ = row;
    emit selectionChanged();
}

void CameraPhotoModel::toggle(int row) {
    if (row < 0 || row >= count()) return;
    setSelected(row, !rows_[row].selected);
    anchor_ = row;
    emit selectionChanged();
}

void CameraPhotoModel::selectRange(int row) {
    if (row < 0 || row >= count()) return;
    const auto [first, last] = std::minmax(anchor_, row);
    for (int i = 0; i < count(); ++i) setSelected(i, i >= first && i <= last);
    emit selectionChanged();
}

void CameraPhotoModel::selectAllNew() {
    for (int i = 0; i < count(); ++i) setSelected(i, !rows_[i].photo.imported);
    emit selectionChanged();
}

void CameraPhotoModel::clearSelection() {
    for (int i = 0; i < count(); ++i) setSelected(i, false);
    emit selectionChanged();
}

void CameraPhotoModel::finish(const CardPhoto& photo, bool succeeded) {
    const int row = rowOf(photo);
    if (row < 0) return;
    if (rows_[row].failed == succeeded) {
        rows_[row].failed = !succeeded;
        rowChanged(row, FailedRole);
    }
    if (!succeeded) return;
    rows_[row].photo.imported = true;
    rowChanged(row, ImportedRole);
    setSelected(row, false);
    emit selectionChanged();
}

void CameraPhotoModel::setImage(const CardPhoto& photo, const QImage& image) {
    const int row = rowOf(photo);
    if (row < 0) return;
    if (image.isNull()) {
        rows_[row].withoutImage = true;
        return;
    }
    images_.insert(keyOf(photo), new QImage(image));
    rowChanged(row, ImageRole);
}

QVector<CardPhoto> CameraPhotoModel::missingImages(int first, int last) const {
    QVector<CardPhoto> missing;
    for (int row = std::max(first, 0); row <= std::min(last, count() - 1); ++row) {
        if (!rows_[row].withoutImage && images_.object(keyOf(rows_[row].photo)) == nullptr) missing.push_back(rows_[row].photo);
    }
    return missing;
}

}  // namespace rawlab

#include "SubjectMaskModels.h"
#include "../AiDenoise/AiModelCatalog.h"

#include <QDir>
#include <QFile>

namespace rawlab {

SubjectMaskModels::Descriptors SubjectMaskModels::bundledDescriptors() {
    Descriptors out;
    for (size_t i = 0u; i < out.size(); ++i) {
        const char* key = sony2fuji_subject_mask_catalog_key(static_cast<sony2fuji_subject_level>(i));
        if (key != nullptr) out[i] = bundledAiModelDescriptor(nullptr, key);
    }
    return out;
}

SubjectMaskModels::SubjectMaskModels(const QString& storageRoot, const Descriptors& descriptors, AiModelDownloadOptions options) {
    options.resume = true;  // 一包约 80 MB，网络断了不该从头再来
    for (size_t i = 0u; i < descriptors.size(); ++i) {
        const char* key = sony2fuji_subject_mask_catalog_key(static_cast<sony2fuji_subject_level>(i));
        stores_.emplace_back(QDir(storageRoot).filePath(QString::fromLatin1(key)), descriptors[i], QString(), options);
    }
}

std::array<std::string, kSubjectMaskLevelCount> SubjectMaskModels::directories() const {
    std::array<std::string, kSubjectMaskLevelCount> out;
    for (size_t i = 0u; i < out.size(); ++i) {
        if (const auto location = stores_[i].resolve()) out[i] = QFile::encodeName(location->directory).toStdString();
    }
    return out;
}

uint64_t SubjectMaskModels::downloadBytes(SubjectMaskLevel level) const {
    const auto& descriptor = stores_[static_cast<size_t>(level)].descriptor();
    return descriptor ? descriptor->archiveBytes : 0u;
}

AiModelResult SubjectMaskModels::download(
    SubjectMaskLevel level,
    const std::atomic<bool>& cancelled,
    const AiModelStore::StageCallback& onStage
) {
    return stores_[static_cast<size_t>(level)].downloadAndInstall(cancelled, onStage);
}

uint64_t SubjectMaskModels::usedBytes() const {
    uint64_t total = 0u;
    for (const AiModelStore& store : stores_) total += store.usedBytes();
    return total;
}

AiModelResult SubjectMaskModels::remove() {
    for (AiModelStore& store : stores_) {
        if (auto failure = store.removeDownloaded()) return failure;
    }
    return std::nullopt;
}

}  // namespace rawlab

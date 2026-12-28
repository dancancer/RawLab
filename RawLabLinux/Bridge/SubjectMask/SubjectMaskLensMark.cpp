#include "SubjectMaskLensMark.h"
#include "sony2fuji_subject_mask.h"

#include <algorithm>

namespace rawlab {
namespace {

const QString kPrefix = QStringLiteral(";lens=");

// 别的工具也可能写出相似的 source，格式不完全相符的不当作记录。
QString recordedMark(const RasterMaskParams& raster) {
    const QString source = raster.json.value(QStringLiteral("source")).toString();
    const qsizetype start = source.lastIndexOf(kPrefix);
    if (start < 0) return {};
    const QString value = source.mid(start + kPrefix.size());
    const bool hash = value.size() == 8 && std::all_of(value.cbegin(), value.cend(), [](QChar ch) {
        return (ch >= u'0' && ch <= u'9') || (ch >= u'a' && ch <= u'f');
    });
    return hash || value == QStringLiteral("off") ? source.mid(start) : QString();
}

}  // namespace

QString subjectLensMark(const DarkroomState& state) {
    const SdrDevelopParams& p = state.params;
    const bool available = !p.rasterInput &&
        !(p.x3fInput && p.x3fMode == static_cast<uint32_t>(SONY2FUJI_X3F_NORMAL));
    // 焦距和系数只能取编辑记录里的双精度原值，别的平台就是按它算的。
    QJsonValue stored = state.preservedSettings.value(QStringLiteral("lensCorrection"));
    if (!stored.isObject()) stored = state.preservedSettings.value(QStringLiteral("lens_correction"));
    const QJsonValue focal = stored.toObject().value(QStringLiteral("focalLength"));
    const QJsonValue crop = stored.toObject().value(QStringLiteral("cropFactor"));
    char mark[16] = {};
    if (sony2fuji_subject_lens_mark(
            available && p.lensCorrection.distortion ? 1 : 0, p.lensCorrection.autoCrop ? 1 : 0,
            p.lensCorrection.coreProfileId(p.rasterInput).c_str(),
            focal.isDouble() ? 1 : 0, focal.toDouble(), crop.isDouble() ? 1 : 0, crop.toDouble(), mark
        ) != SONY2FUJI_STATUS_OK) {
        return {};
    }
    return QString::fromLatin1(mark);
}

bool subjectMasksMisaligned(const LocalMaskStackState& masks, const QString& mark) {
    bool recorded = false;
    for (const LocalMaskLayerState& layer : masks.layers) {
        for (const MaskComponentState& component : layer.components) {
            if (component.kind != MaskComponentKind::Raster || !component.raster) continue;
            const QString made = recordedMark(*component.raster);
            if (made.isEmpty()) continue;
            if (made == mark) return false;
            recorded = true;
        }
    }
    return recorded;
}

std::shared_ptr<const RasterMaskParams> withSubjectLensMark(const RasterMaskParams& raster, const QString& mark) {
    QJsonObject json = raster.json;
    json.insert(QStringLiteral("source"), json.value(QStringLiteral("source")).toString() + mark);
    auto marked = RasterMaskParams::fromJson(json);
    return marked->isValid() ? marked : std::make_shared<const RasterMaskParams>(raster);
}

}  // namespace rawlab

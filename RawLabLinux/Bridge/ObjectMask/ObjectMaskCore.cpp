#include "ObjectMaskCore.h"
#include "../AiDenoise/AiDenoiseCore.h"
#include "sony2fuji_object_mask.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QScopeGuard>

#include <vector>

namespace rawlab {
namespace {

int32_t cancelRequested(void* context) {
    const auto* flag = static_cast<const std::atomic<bool>*>(context);
    return flag != nullptr && flag->load(std::memory_order_acquire) ? 1 : 0;
}

bool isCancelled(const SubjectMaskCancel& cancel) noexcept {
    return cancel && cancel->load(std::memory_order_acquire);
}

std::optional<ObjectMaskFailure> mapOutcome(sony2fuji_subject_outcome outcome) noexcept {
    switch (outcome) {
        case SONY2FUJI_SUBJECT_OK:
        case SONY2FUJI_SUBJECT_NO_SUBJECT:
            return std::nullopt;
        case SONY2FUJI_SUBJECT_MODEL_MISSING:
            return ObjectMaskFailure::ModelMissing;
        case SONY2FUJI_SUBJECT_UNSUPPORTED:
            return ObjectMaskFailure::Unsupported;
        case SONY2FUJI_SUBJECT_OUT_OF_MEMORY:
            return ObjectMaskFailure::OutOfMemory;
        case SONY2FUJI_SUBJECT_MASK_TOO_LARGE:
            return ObjectMaskFailure::MaskTooLarge;
        case SONY2FUJI_SUBJECT_CANCELLED:
            return ObjectMaskFailure::Cancelled;
        default:
            return ObjectMaskFailure::Failed;
    }
}

ObjectMaskAnswer parseAnswer(
    sony2fuji_status status,
    sony2fuji_object_result_v1& result,
    const std::string& deviceId,
    bool expectMask
) {
    ObjectMaskAnswer out;
    if (result.message != nullptr && result.message[0] != '\0') {
        out.message = QString::fromUtf8(result.message);
        qWarning("Select object: %s", qPrintable(out.message));
    }
    if (status != SONY2FUJI_STATUS_OK) {
        out.failure = ObjectMaskFailure::Failed;
        if (out.message.isEmpty()) out.message = QString::fromUtf8(sony2fuji_status_message(status));
        return out;
    }
    if (const auto failure = mapOutcome(result.outcome)) {
        out.failure = (*failure == ObjectMaskFailure::Failed && isAiDeviceMissing(deviceId))
            ? ObjectMaskFailure::DeviceMissing : *failure;
        return out;
    }
    if (!expectMask || result.outcome == SONY2FUJI_SUBJECT_NO_SUBJECT) {
        return out;
    }
    if (result.data == nullptr || result.pixels == nullptr || result.width == 0u || result.height == 0u) {
        out.failure = ObjectMaskFailure::Failed;
        return out;
    }
    const QJsonArray rect{
        static_cast<double>(result.rect[0]),
        static_cast<double>(result.rect[1]),
        static_cast<double>(result.rect[2]),
        static_cast<double>(result.rect[3])
    };
    QJsonObject json{
        {QStringLiteral("width"), static_cast<qint64>(result.width)},
        {QStringLiteral("height"), static_cast<qint64>(result.height)},
        {QStringLiteral("encoding"), QStringLiteral("zlib-r8")},
        {QStringLiteral("data"), QString::fromLatin1(result.data)},
        {QStringLiteral("rect"), rect}
    };
    if (result.source != nullptr && result.source[0] != '\0') {
        json.insert(QStringLiteral("source"), QString::fromLatin1(result.source));
    }
    const auto raster = RasterMaskParams::fromJson(json);
    if (!raster || !raster->isValid()) {
        out.failure = ObjectMaskFailure::Failed;
        return out;
    }
    const qsizetype byteCount = static_cast<qsizetype>(result.width) * static_cast<qsizetype>(result.height);
    QByteArray coverage(reinterpret_cast<const char*>(result.pixels), byteCount);
    out.selection = ObjectSelection{raster, std::move(coverage), result.edge != SONY2FUJI_OBJECT_EDGE_COARSE};
    return out;
}

class NativeObjectMaskCore final : public ObjectMaskCore {
public:
    explicit NativeObjectMaskCore(std::shared_ptr<ObjectMaskModel> model) : model_(std::move(model)) {}

    ~NativeObjectMaskCore() override { close(); }

    ObjectMaskReady checkReady(const std::string& deviceId) override {
        ObjectMaskReady out;
        if (sony2fuji_object_mask_available() == 0) {
            out.failure = ObjectMaskFailure::Unsupported;
            return out;
        }
        if (isAiDeviceMissing(deviceId)) {
            out.failure = ObjectMaskFailure::DeviceMissing;
            return out;
        }
        if (!model_ || !model_->hasDescriptor()) {
            out.failure = ObjectMaskFailure::Unsupported;
            return out;
        }
        const auto resolved = model_->resolveVerified();
        switch (resolved.status) {
            case ObjectMaskModel::Status::Ready:
                out.modelDirectory = resolved.directory;
                return out;
            case ObjectMaskModel::Status::OutOfMemory:
                out.failure = ObjectMaskFailure::OutOfMemory;
                return out;
            case ObjectMaskModel::Status::Failed:
                out.failure = ObjectMaskFailure::Failed;
                return out;
            case ObjectMaskModel::Status::Missing:
            case ObjectMaskModel::Status::Damaged:
                out.failure = ObjectMaskFailure::ModelMissing;
                out.modelDamaged = (resolved.status == ObjectMaskModel::Status::Damaged);
                return out;
        }
        return out;
    }

    ObjectMaskAnswer open(
        const QImage& picture,
        const QString& modelDirectory,
        const std::string& deviceId,
        const SubjectMaskCancel& cancel
    ) override {
        close();
        if (isCancelled(cancel)) return {ObjectMaskFailure::Cancelled, std::nullopt, {}};
        if (picture.isNull()) return {ObjectMaskFailure::Failed, std::nullopt, QStringLiteral("Empty picture")};
        if (modelDirectory.isEmpty()) return {ObjectMaskFailure::ModelMissing, std::nullopt, {}};

        const QImage rgba = picture.format() == QImage::Format_RGBA8888
            ? picture : picture.convertToFormat(QImage::Format_RGBA8888);
        const QByteArray encodedDir = QFile::encodeName(modelDirectory);

        sony2fuji_object_open_request_v1 in{};
        in.version = SONY2FUJI_OBJECT_MASK_VERSION;
        in.struct_size = sizeof(in);
        in.pixels = rgba.constBits();
        in.width = static_cast<uint32_t>(rgba.width());
        in.height = static_cast<uint32_t>(rgba.height());
        in.row_bytes = static_cast<size_t>(rgba.bytesPerLine());
        in.pixel_format = SONY2FUJI_PIXEL_RGBA8;
        in.model_directory = encodedDir.constData();
        in.ai_device = deviceId.empty() ? nullptr : deviceId.c_str();
        in.is_cancelled = cancel ? &cancelRequested : nullptr;
        in.cancel_context = cancel ? cancel.get() : nullptr;

        sony2fuji_object_session* opened = nullptr;
        sony2fuji_object_result_v1 out{};
        const auto release = qScopeGuard([&out] { sony2fuji_object_result_release(&out); });
        const sony2fuji_status status = sony2fuji_object_session_open(&in, &opened, &out);
        ObjectMaskAnswer answer = parseAnswer(status, out, deviceId, false);
        if (!answer.failure && opened != nullptr) {
            session_ = opened;
            deviceId_ = deviceId;
        } else if (opened != nullptr) {
            sony2fuji_object_session_close(opened);
        } else if (!answer.failure) {
            answer.failure = ObjectMaskFailure::Failed;
        }
        return answer;
    }

    ObjectMaskAnswer select(const ObjectPrompt& prompt, const SubjectMaskCancel& cancel) override {
        return ask(prompt, cancel, [this](const sony2fuji_object_prompt_v1* p, sony2fuji_object_result_v1* out) {
            return sony2fuji_object_session_select(session_, p, out);
        });
    }

    ObjectMaskAnswer refine(
        const ObjectPrompt& prompt,
        const ObjectRasterBudget& freeBudget,
        const std::array<std::string, kSubjectMaskLevelCount>& fineModelDirectories,
        const SubjectMaskCancel& cancel
    ) override {
        sony2fuji_object_refine_options_v1 options{};
        options.version = SONY2FUJI_OBJECT_MASK_VERSION;
        options.struct_size = sizeof(options);
        for (size_t i = 0u; i < kSubjectMaskLevelCount; ++i) {
            options.fine_model_directories[i] = fineModelDirectories[i].empty() ? nullptr : fineModelDirectories[i].c_str();
        }
        options.fine_level = SONY2FUJI_SUBJECT_FINE;
        options.free_pixels = freeBudget.pixels;
        options.free_chars = freeBudget.characters;
        return ask(prompt, cancel, [this, &options](const sony2fuji_object_prompt_v1* p, sony2fuji_object_result_v1* out) {
            return sony2fuji_object_session_refine(session_, p, &options, out);
        });
    }

    void idle() override {
        if (session_ != nullptr) sony2fuji_object_session_idle(session_);
    }

    void close() override {
        if (session_ != nullptr) {
            sony2fuji_object_session_close(session_);
            session_ = nullptr;
        }
        deviceId_.clear();
    }

private:
    template <typename Call>
    ObjectMaskAnswer ask(const ObjectPrompt& prompt, const SubjectMaskCancel& cancel, Call&& call) {
        if (isCancelled(cancel)) return {ObjectMaskFailure::Cancelled, std::nullopt, {}};
        if (session_ == nullptr) return {ObjectMaskFailure::Failed, std::nullopt, QStringLiteral("No open session")};

        std::vector<sony2fuji_object_point> points;
        points.reserve(prompt.points.size());
        for (const auto& pt : prompt.points) {
            points.push_back(sony2fuji_object_point{
                static_cast<float>(pt.x),
                static_cast<float>(pt.y),
                pt.add ? 1 : 0
            });
        }

        sony2fuji_object_prompt_v1 asked{};
        asked.version = SONY2FUJI_OBJECT_MASK_VERSION;
        asked.struct_size = sizeof(asked);
        if (prompt.box) {
            asked.has_box = 1;
            asked.box[0] = static_cast<float>(prompt.box->left());
            asked.box[1] = static_cast<float>(prompt.box->top());
            asked.box[2] = static_cast<float>(prompt.box->right());
            asked.box[3] = static_cast<float>(prompt.box->bottom());
        }
        asked.points = points.empty() ? nullptr : points.data();
        asked.point_count = static_cast<uint32_t>(points.size());
        asked.is_cancelled = cancel ? &cancelRequested : nullptr;
        asked.cancel_context = cancel ? cancel.get() : nullptr;

        sony2fuji_object_result_v1 out{};
        const auto release = qScopeGuard([&out] { sony2fuji_object_result_release(&out); });
        const sony2fuji_status status = call(&asked, &out);
        return parseAnswer(status, out, deviceId_, true);
    }

    std::shared_ptr<ObjectMaskModel> model_;
    sony2fuji_object_session* session_ = nullptr;
    std::string deviceId_;
};

}  // namespace

std::shared_ptr<ObjectMaskCore> makeNativeObjectMaskCore(std::shared_ptr<ObjectMaskModel> model) {
    return std::make_shared<NativeObjectMaskCore>(std::move(model));
}

}  // namespace rawlab

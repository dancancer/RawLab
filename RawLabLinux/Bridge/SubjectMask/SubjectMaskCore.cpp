#include "SubjectMaskCore.h"
#include "../AiDenoise/AiDenoiseCore.h"

#include <QScopeGuard>

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

constexpr uint32_t kPictureLongEdge = 2048u;

int32_t requestCancelled(void* context) {
    return static_cast<const SubjectMaskRequest*>(context)->isCancelled() ? 1 : 0;
}

bool deviceMissing(const std::string& deviceId) {
    if (deviceId.empty()) return false;
    const auto inventory = AiDeviceInventory::fromJson(sony2fuji_ai_get_devices());
    return std::none_of(inventory.devices.begin(), inventory.devices.end(), [&deviceId](const AiDevice& device) {
        return device.available && device.id.toStdString() == deviceId;
    });
}

class NativeSubjectMaskCore final : public SubjectMaskCore {
public:
    SubjectMaskDetection detect(const SubjectMaskRequest& request) override {
        // 先查这两项：都不用解码照片，也免得用户白下载模型。
        if (sony2fuji_subject_mask_available() == 0) return result(SubjectMaskOutcome::Unsupported);
        if (deviceMissing(request.deviceId)) return result(SubjectMaskOutcome::DeviceMissing);
        QString error;
        const QImage picture = renderSubjectPicture(request, &error);
        if (request.isCancelled()) return result(SubjectMaskOutcome::Cancelled);
        if (picture.isNull()) return result(SubjectMaskOutcome::Failed, error);

        sony2fuji_subject_mask_request_v1 in{};
        in.version = SONY2FUJI_SUBJECT_MASK_REQUEST_VERSION;
        in.struct_size = sizeof(in);
        in.pixels = picture.constBits();
        in.width = static_cast<uint32_t>(picture.width());
        in.height = static_cast<uint32_t>(picture.height());
        in.row_bytes = static_cast<size_t>(picture.bytesPerLine());
        in.pixel_format = SONY2FUJI_PIXEL_RGBA8;
        in.level = static_cast<sony2fuji_subject_level>(request.limit);
        for (size_t i = 0u; i < kSubjectMaskLevelCount; ++i) {
            in.model_directories[i] = request.modelDirectories[i].empty() ? nullptr : request.modelDirectories[i].c_str();
        }
        in.is_cancelled = &requestCancelled;
        in.cancel_context = const_cast<SubjectMaskRequest*>(&request);
        sony2fuji_subject_mask_result_v1 out{};
        const auto release = qScopeGuard([&out] { sony2fuji_subject_mask_release(&out); });
        const sony2fuji_status status = sony2fuji_subject_mask_detect_on(&in, request.deviceId.c_str(), &out);
        if (status != SONY2FUJI_STATUS_OK) return result(SubjectMaskOutcome::Failed, QString::fromUtf8(sony2fuji_status_message(status)));

        SubjectMaskDetection found = result(static_cast<SubjectMaskOutcome>(out.outcome), QString::fromUtf8(out.message));
        found.level = static_cast<SubjectMaskLevel>(out.level);
        if (found.outcome == SubjectMaskOutcome::Ok) {
            found.raster = RasterMaskParams::fromJson(QJsonObject{
                {QStringLiteral("width"), static_cast<qint64>(out.width)},
                {QStringLiteral("height"), static_cast<qint64>(out.height)},
                {QStringLiteral("encoding"), QStringLiteral("zlib-r8")},
                {QStringLiteral("data"), QString::fromLatin1(out.data)},
                {QStringLiteral("source"), QString::fromLatin1(out.source)}
            });
            if (!found.raster->isValid()) return result(SubjectMaskOutcome::Failed, QStringLiteral("Unexpected mask from the core"));
        } else if (found.outcome == SubjectMaskOutcome::Failed && deviceMissing(request.deviceId)) {
            found.outcome = SubjectMaskOutcome::DeviceMissing;  // 识别期间显卡被拔掉或停用
        }
        return found;
    }

private:
    static SubjectMaskDetection result(SubjectMaskOutcome outcome, const QString& message = {}) {
        SubjectMaskDetection out;
        out.outcome = outcome;
        out.message = message;
        return out;
    }
};

}  // namespace

std::shared_ptr<SubjectMaskCore> makeNativeSubjectMaskCore() { return std::make_shared<NativeSubjectMaskCore>(); }

DarkroomState subjectPictureState(const DarkroomState& state, const CatalogRepository& catalog) {
    const SdrDevelopParams& p = state.params;
    const bool recipe = state.lookKind == QStringLiteral("recipe") && catalog.findMasterRecipe(state.lookId) != nullptr;
    // 配方照片的曝光和影调随配方强度缩放；去掉配方后要先乘好，否则亮度就变了。
    const float scale = recipe && std::isfinite(p.lookStrength) ? std::clamp(p.lookStrength, 0.0f, 2.0f) : 1.0f;
    DarkroomState neutral;
    SdrDevelopParams& out = neutral.params;
    out.schemaVersion = p.schemaVersion;
    out.processingVersion = p.processingVersion;
    out.x3fMode = p.x3fMode;
    out.exposureMode = p.exposureMode;
    out.rawDetail = p.rawDetail;
    out.captureSharpening = p.captureSharpening;
    out.rasterInput = p.rasterInput;
    out.x3fInput = p.x3fInput;
    out.exposureEv = p.exposureEv * scale;
    out.highlights = std::clamp(p.highlights * scale, -1.0f, 1.0f);
    out.shadows = std::clamp(p.shadows * scale, -1.0f, 1.0f);
    out.wbMode = p.wbMode;
    out.wbTempKelvin = p.wbTempKelvin;
    out.wbTint = p.wbTint;
    out.lensCorrection = p.lensCorrection;
    out.spotHeal = p.spotHeal;
    return neutral;
}

QImage renderSubjectPicture(const SubjectMaskRequest& request, QString* errorOut) {
    sony2fuji_session* session = nullptr;
    sony2fuji_buffer raster{};
    sony2fuji_buffer rendered{};
    const auto release = qScopeGuard([&] {
        sony2fuji_release_buffer(&rendered);
        sony2fuji_release_buffer(&raster);
        if (session != nullptr) (void)sony2fuji_session_destroy(session);
    });
    const auto failed = [errorOut](const char* step, sony2fuji_status status) {
        if (errorOut) *errorOut = QStringLiteral("%1: %2").arg(QLatin1String(step), QString::fromUtf8(sony2fuji_status_message(status)));
        return QImage();
    };

    // 自己开一个会话：不改动编辑器正在用的那个，识别期间照样能调整照片。用完就关，识别要占 1 GB 以上显存。
    sony2fuji_status status = sony2fuji_session_create(&session);
    if (status != SONY2FUJI_STATUS_OK || session == nullptr) return failed("Session", status);
    (void)sony2fuji_session_set_cancellation_callback(session, &requestCancelled, const_cast<SubjectMaskRequest*>(&request));
    sony2fuji_gpu_config gpu{};
    gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
    gpu.struct_size = sizeof(gpu);
    gpu.mode = request.gpuMode;
    status = sony2fuji_session_set_gpu_config(session, &gpu);
    if (status != SONY2FUJI_STATUS_OK) return failed("GPU", status);
    if (!request.lensDatabasePath.empty()) {
        (void)sony2fuji_session_set_lens_database(session, request.lensDatabasePath.c_str());
    }
    status = sony2fuji_apply_params_json(session, request.editStateJson.c_str());
    if (status != SONY2FUJI_STATUS_OK) return failed("Parameters", status);

    sony2fuji_render_options_v1 options{};
    options.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    options.struct_size = sizeof(options);
    options.input_color_space = SONY2FUJI_COLOR_SRGB;
    options.intent = SONY2FUJI_INTENT_PREVIEW;
    options.output_target = SONY2FUJI_TARGET_BUFFER;
    options.output_format = SONY2FUJI_OUTPUT_RGBA8;
    options.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
    options.long_edge = kPictureLongEdge;
    options.preview_long_edge = kPictureLongEdge;
    options.interactive_preview = 1;  // RAW 按一半分辨率解码，画面位置不变
    options.viewport_preview = 1;
    if (request.rasterPhoto) {
        status = sony2fuji_load_display_sdr_base(request.photoPath.c_str(), 0u, &raster, nullptr, nullptr, nullptr);
        if (status != SONY2FUJI_STATUS_OK || raster.data == nullptr) return failed("Decode", status);
        options.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        options.input_pixel_format = raster.pixel_format;
        options.input_pixels = raster.data;
        options.input_width = raster.width;
        options.input_height = raster.height;
    } else {
        options.input_type = SONY2FUJI_INPUT_RAW;
        options.input_path = request.photoPath.c_str();
    }
    status = sony2fuji_session_render_committed(session, &options, &rendered, nullptr);
    if (status != SONY2FUJI_STATUS_OK || rendered.data == nullptr) return failed("Render", status);
    return QImage(
        static_cast<const uchar*>(rendered.data), static_cast<int>(rendered.width), static_cast<int>(rendered.height),
        static_cast<qsizetype>(rendered.stride_bytes), QImage::Format_RGBA8888
    ).copy();
}

}  // namespace rawlab

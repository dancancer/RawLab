#include "AgentController.h"
#include "Bridge/DevelopController.h"
#include "Bridge/DevelopWorker.h"
#include "Bridge/Rfb1Encoder.h"

#include <QBuffer>
#include <QMetaObject>

#include <algorithm>
#include <array>
#include <thread>

namespace rawlab {

namespace {

bool renderZeroWritePreviewOnThread(
    const std::string& photoPath,
    const DarkroomState& candidateState,
    const std::string& editStateJson,
    bool isRaster,
    uint32_t maxEdge,
    sony2fuji_gpu_mode gpuMode,
    const std::string& lensDbPath,
    QImage& outImage,
    std::array<uint32_t, 768>& outBins,
    bool& outHasBins,
    QString& outError
) {
    outHasBins = false;
    sony2fuji_session* sess = nullptr;
    if (sony2fuji_session_create(&sess) != SONY2FUJI_STATUS_OK || sess == nullptr) {
        outError = QStringLiteral("Failed to create offscreen preview session");
        return false;
    }

    struct Guard {
        sony2fuji_session* s = nullptr;
        sony2fuji_buffer raster{};
        ~Guard() {
            sony2fuji_release_buffer(&raster);
            if (s) sony2fuji_session_destroy(s);
        }
    } guard{sess, {}};

    sony2fuji_gpu_config gpu{};
    gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
    gpu.struct_size = sizeof(gpu);
    gpu.mode = gpuMode;
    (void)sony2fuji_session_set_gpu_config(sess, &gpu);
    if (!lensDbPath.empty()) {
        (void)sony2fuji_session_set_lens_database(sess, lensDbPath.c_str());
    }

    if (isRaster) {
        if (sony2fuji_load_display_sdr_base(photoPath.c_str(), 0u, &guard.raster, nullptr, nullptr, nullptr) !=
                SONY2FUJI_STATUS_OK || guard.raster.data == nullptr) {
            outError = QStringLiteral("Failed to load raster photo for zero-write preview");
            return false;
        }
    }

    sony2fuji_status commitSt = SONY2FUJI_STATUS_OK;
    if (!editStateJson.empty()) {
        commitSt = sony2fuji_apply_params_json(sess, editStateJson.c_str());
    } else {
        const std::vector<uint8_t> frame = encodeFullSnapshot(candidateState.params);
        commitSt = sony2fuji_apply_params_binary(sess, frame.data(), frame.size());
    }
    if (commitSt != SONY2FUJI_STATUS_OK) {
        outError = QStringLiteral("Failed to apply candidate parameters for zero-write preview");
        return false;
    }

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    opts.intent = SONY2FUJI_INTENT_FINAL;
    opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
    opts.long_edge = maxEdge;
    if (isRaster) {
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        opts.input_pixel_format = guard.raster.pixel_format;
        opts.input_pixels = guard.raster.data;
        opts.input_width = guard.raster.width;
        opts.input_height = guard.raster.height;
        opts.input_is_linear = 0;
    } else {
        opts.input_type = SONY2FUJI_INPUT_RAW;
        opts.input_path = photoPath.c_str();
    }

    sony2fuji_buffer outBuf{};
    const sony2fuji_status renderSt = sony2fuji_session_render_committed(sess, &opts, &outBuf, nullptr);
    if (renderSt != SONY2FUJI_STATUS_OK || outBuf.data == nullptr || outBuf.width == 0u || outBuf.height == 0u) {
        sony2fuji_release_buffer(&outBuf);
        outError = QStringLiteral("Zero-write preview render failed");
        return false;
    }

    uint32_t sh = 0u;
    uint32_t hi = 0u;
    if (sony2fuji_analyze_image(&outBuf, SONY2FUJI_GPU_AUTO, outBins.data(), &sh, &hi, nullptr) == SONY2FUJI_STATUS_OK) {
        outHasBins = true;
    }
    outImage = QImage(
        static_cast<const uchar*>(outBuf.data),
        static_cast<int>(outBuf.width),
        static_cast<int>(outBuf.height),
        static_cast<qsizetype>(outBuf.stride_bytes),
        QImage::Format_RGBA8888
    ).copy();
    sony2fuji_release_buffer(&outBuf);
    if (outImage.isNull()) {
        outError = QStringLiteral("Failed to copy zero-write preview image");
        return false;
    }
    return true;
}

}  // namespace

void AgentController::handleRenderPreview(const QJsonObject& params, AgentIpcServer::RpcReplyFn reply) {
    if (!owner_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("No photo is currently open"));
    }
    verifyTargetPhotoMatches(params);

    QJsonObject rawChanges;
    QString units = params.value(QStringLiteral("units")).toString(QStringLiteral("ui"));
    QString mode = params.value(QStringLiteral("mode")).toString(QStringLiteral("diff"));
    if (params.value(QStringLiteral("adjustments_override")).isObject()) {
        const QJsonObject ov = params.value(QStringLiteral("adjustments_override")).toObject();
        if (ov.value(QStringLiteral("changes")).isObject()) {
            rawChanges = ov.value(QStringLiteral("changes")).toObject();
            units = ov.value(QStringLiteral("units")).toString(units);
            mode = ov.value(QStringLiteral("mode")).toString(mode);
            if (ov.contains(QStringLiteral("mask_stack"))) {
                AgentParameterMapper::addMaskStack(rawChanges, ov.value(QStringLiteral("mask_stack")), owner_->state_.params.localMasks);
            }
        } else {
            rawChanges = ov;  // mask_stack 已在其中
        }
    }

    std::optional<std::pair<double, double>> asShot;
    if (!owner_->isRasterPhoto_ && owner_->hasAsShotWb_) {
        asShot = std::make_pair(static_cast<double>(owner_->asShotTempKelvin_), static_cast<double>(owner_->asShotTint_));
    }
    DarkroomState candidate = owner_->state_;
    if (!rawChanges.isEmpty()) {
        const bool aiPreparing = owner_->ai_ != nullptr &&
            (owner_->ai_->phase() == AiDenoiseController::Phase::Preparing || owner_->ai_->requested());
        const AgentApplyResult pvRes = AgentParameterMapper::applyChanges(
            rawChanges, candidate, owner_->catalog_, mode, units, true,
            owner_->isRasterPhoto_, asShot, session_.windowId(), std::nullopt, aiPreparing
        );
        if (pvRes.maskRefused) {
            const QString detailSuffix = pvRes.maskRefusalDetail.isEmpty()
                ? QString()
                : QStringLiteral(": ") + pvRes.maskRefusalDetail;
            throw AgentRpcException(
                AgentRpcErrorCode::InvalidParams,
                QStringLiteral("Mask edit refused (%1)%2").arg(pvRes.maskRefusalReason, detailSuffix),
                {},
                pvRes.maskRefusalUi
            );
        }
    }

    const int rawEdge = params.contains(QStringLiteral("max_edge_px"))
        ? params.value(QStringLiteral("max_edge_px")).toInt(1024)
        : params.value(QStringLiteral("max_edge")).toInt(1024);
    const uint32_t maxEdge = static_cast<uint32_t>(std::clamp(rawEdge, 128, 2048));
    const QString format = (params.value(QStringLiteral("format")).toString(QStringLiteral("jpeg")).toLower() == QStringLiteral("png"))
        ? QStringLiteral("png")
        : QStringLiteral("jpeg");

    const std::string photoPath = owner_->currentPath_.toStdString();
    const bool isRaster = owner_->isRasterPhoto_;
    const sony2fuji_gpu_mode gpuMode = static_cast<sony2fuji_gpu_mode>(owner_->gpuMode_);
    const std::string lensDb = DevelopWorker::discoverLensDatabasePath();
    std::string editJson;
    if (candidate.requiresJsonCommit()) {
        editJson = buildCanonicalEditStateJson(candidate, owner_->catalog_, isRaster, owner_->currentPath_, nullptr);
    }
    const QString winId = session_.windowId();
    const std::shared_ptr<AsyncLifetime> life = lifetime_;

    std::thread([life, photoPath, candidate, editJson, isRaster, maxEdge, gpuMode, lensDb, format, params, winId, reply = std::move(reply)]() mutable {
        QImage img;
        std::array<uint32_t, 768> bins{};
        bool hasBins = false;
        QString err;
        const bool ok = renderZeroWritePreviewOnThread(
            photoPath, candidate, editJson, isRaster, maxEdge, gpuMode, lensDb, img, bins, hasBins, err
        );

        QJsonObject resultObj;
        QJsonObject errorObj;
        bool hasError = false;
        if (!ok) {
            errorObj = AgentRpcException(AgentRpcErrorCode::InternalError, err).toErrorObject(winId);
            hasError = true;
        } else {
            try {
                const QJsonObject scopes = AgentScopesHelper::analyzeImageScopes(
                    img, hasBins ? &bins : nullptr, params, winId
                );
                QByteArray encoded;
                QBuffer buffer(&encoded);
                buffer.open(QIODevice::WriteOnly);
                const bool saved = (format == QStringLiteral("png"))
                    ? img.save(&buffer, "PNG")
                    : img.save(&buffer, "JPEG", 85);
                if (!saved || encoded.isEmpty()) {
                    throw AgentRpcException(AgentRpcErrorCode::InternalError, QStringLiteral("Failed to encode zero-write preview"));
                }
                resultObj.insert(QStringLiteral("zero_write"), true);
                resultObj.insert(QStringLiteral("window_id"), winId);
                resultObj.insert(QStringLiteral("rendition"), QStringLiteral("sdr"));
                resultObj.insert(QStringLiteral("color_space"), QStringLiteral("sRGB"));
                resultObj.insert(QStringLiteral("format"), format);
                resultObj.insert(QStringLiteral("width"), img.width());
                resultObj.insert(QStringLiteral("height"), img.height());
                resultObj.insert(QStringLiteral("mime_type"), format == QStringLiteral("png") ? QStringLiteral("image/png") : QStringLiteral("image/jpeg"));
                resultObj.insert(QStringLiteral("image_base64"), QString::fromLatin1(encoded.toBase64()));
                resultObj.insert(QStringLiteral("scopes"), scopes);
                // 零写入预览不等 AI 处理；照片启用了 AI 时要告诉 Agent 画面里没有它。
                if (candidate.params.aiDenoiseActive()) resultObj.insert(QStringLiteral("ai_denoise_applied"), false);
            } catch (const AgentRpcException& ex) {
                errorObj = ex.toErrorObject(winId);
                hasError = true;
            }
        }

        std::lock_guard<std::mutex> lock(life->mutex);
        if (!life->alive || life->ptr == nullptr) return;
        QMetaObject::invokeMethod(
            life->ptr,
            [life, hasError, resultObj, errorObj, reply = std::move(reply)]() mutable {
                {
                    std::lock_guard<std::mutex> lk(life->mutex);
                    if (!life->alive) return;
                }
                reply(resultObj, hasError ? &errorObj : nullptr);
            },
            Qt::QueuedConnection
        );
    }).detach();
}

void AgentController::handleGetScopes(const QJsonObject& params, AgentIpcServer::RpcReplyFn reply) {
    if (!owner_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("No photo is currently open"));
    }
    verifyTargetPhotoMatches(params);

    const QString winId = session_.windowId();
    const std::shared_ptr<AsyncLifetime> life = lifetime_;
    const auto frame = owner_->latestEditedFrame_;
    const bool isolating = owner_->localTools_ && owner_->localTools_->isIsolatingLayer();
    const bool frameEligible = frame && frame->hasPixelPayload() &&
                               frame->photoEpoch == owner_->photoEpoch_ &&
                               frame->paramEpoch == owner_->paramEpoch_ &&
                               !frame->interactive &&
                               !frame->isUncroppedFramingPreview &&
                               !frame->isIsolatedMaskPreview &&
                               !isolating;

    const std::string photoPath = owner_->currentPath_.toStdString();
    const DarkroomState st = owner_->state_;
    const bool isRaster = owner_->isRasterPhoto_;
    const sony2fuji_gpu_mode gpuMode = static_cast<sony2fuji_gpu_mode>(owner_->gpuMode_);
    const std::string lensDb = DevelopWorker::discoverLensDatabasePath();
    std::string editJson;
    if (st.requiresJsonCommit()) {
        editJson = buildCanonicalEditStateJson(st, owner_->catalog_, isRaster, owner_->currentPath_, nullptr);
    }

    std::thread([life, frame, frameEligible, photoPath, st, editJson, isRaster, gpuMode, lensDb, params, winId, reply = std::move(reply)]() mutable {
        QImage img;
        std::array<uint32_t, 768> bins{};
        bool hasBins = false;
        QString err;
        QJsonObject resultObj;
        QJsonObject errorObj;
        bool hasError = false;

        if (frameEligible) {
            img = !frame->gamutImage.isNull() ? frame->gamutImage : frame->resolveCpuImage();
            if (!img.isNull() && frame->hasHistogram) {
                bins = frame->rgbBins;
                hasBins = true;
            }
        }
        const bool withoutAi = img.isNull() && st.params.aiDenoiseActive();
        if (img.isNull() &&
            !renderZeroWritePreviewOnThread(photoPath, st, editJson, isRaster, 1024u, gpuMode, lensDb, img, bins, hasBins, err)) {
            errorObj = AgentRpcException(AgentRpcErrorCode::InternalError, err).toErrorObject(winId);
            hasError = true;
        } else {
            try {
                resultObj = AgentScopesHelper::analyzeImageScopes(img, hasBins ? &bins : nullptr, params, winId);
                // 临时渲染的画面没有 AI 降噪，要告诉 Agent 这份统计与编辑器里看到的不同。
                if (withoutAi) resultObj.insert(QStringLiteral("ai_denoise_applied"), false);
            } catch (const AgentRpcException& ex) {
                errorObj = ex.toErrorObject(winId);
                hasError = true;
            }
        }

        std::lock_guard<std::mutex> lock(life->mutex);
        if (!life->alive || life->ptr == nullptr) return;
        QMetaObject::invokeMethod(
            life->ptr,
            [life, hasError, resultObj, errorObj, reply = std::move(reply)]() mutable {
                {
                    std::lock_guard<std::mutex> lk(life->mutex);
                    if (!life->alive) return;
                }
                reply(resultObj, hasError ? &errorObj : nullptr);
            },
            Qt::QueuedConnection
        );
    }).detach();
}

}  // namespace rawlab

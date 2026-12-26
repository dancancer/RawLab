#include "AiDenoiseCore.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <chrono>
#include <mutex>

namespace rawlab {
namespace {

struct SessionDeleter {
    void operator()(sony2fuji_session* session) const noexcept { (void)sony2fuji_session_destroy(session); }
};

struct ProgressContext {
    const AiPrepareProgress& report;
    bool cancelled = false;
};

int32_t onProgress(void* context, int32_t phase, uint64_t completed, uint64_t total) {
    auto* progress = static_cast<ProgressContext*>(context);
    if (!progress->report(phase, completed, total)) progress->cancelled = true;
    return progress->cancelled ? 0 : 1;
}

class NativeAiDenoiseCore final : public AiDenoiseCore {
public:
    AiCapability probe() override {
        AiCapability out;
        out.built = sony2fuji_ai_available() != 0;
        if (!out.built) return out;
        out.hardware = sony2fuji_ai_hardware_available() != 0;
        out.inventory = AiDeviceInventory::fromJson(sony2fuji_ai_get_devices());
        return out;
    }

    AiPrepareResult prepare(const AiPrepareRequest& request, const AiPrepareProgress& progress) override {
        // 编辑器和批量导出可能同时请求处理；两份网络一起跑会把显存占满，所以排队执行。
        std::unique_lock<std::timed_mutex> turn(prepareMutex_, std::defer_lock);
        while (!turn.try_lock_for(std::chrono::milliseconds(100))) {
            if (!progress(1, 0u, 0u)) return {AiPrepareResult::Status::Cancelled, {}};
        }
        sony2fuji_session* raw = nullptr;
        sony2fuji_status status = sony2fuji_session_create(&raw);
        const std::unique_ptr<sony2fuji_session, SessionDeleter> session(raw);
        if (status != SONY2FUJI_STATUS_OK || !session) return failed(nullptr, status);
        if (!request.lensDatabasePath.empty()) {
            (void)sony2fuji_session_set_lens_database(raw, request.lensDatabasePath.c_str());
        }
        status = configureAiSession(raw, request.session);
        if (status != SONY2FUJI_STATUS_OK) return failed(raw, status);

        sony2fuji_render_options_v1 options{};
        options.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        options.struct_size = sizeof(options);
        options.input_type = SONY2FUJI_INPUT_RAW;
        options.input_path = request.photoPath.c_str();
        options.intent = SONY2FUJI_INTENT_FINAL;
        options.size_mode = SONY2FUJI_SIZE_NATIVE;
        options.output_target = SONY2FUJI_TARGET_BUFFER;
        options.output_format = SONY2FUJI_OUTPUT_RGBA8;
        options.jpeg_quality = 92u;

        ProgressContext context{progress};
        if (onProgress(&context, 1, 0u, 0u) == 0) return {AiPrepareResult::Status::Cancelled, {}};
        status = sony2fuji_session_prepare_ai_json(raw, &options, request.editStateJson.c_str(), &onProgress, &context);
        if (context.cancelled || status == SONY2FUJI_STATUS_CANCELLED) return {AiPrepareResult::Status::Cancelled, {}};
        if (status != SONY2FUJI_STATUS_OK) return failed(raw, status);
        return {AiPrepareResult::Status::Ready, {}};
    }

private:
    static AiPrepareResult failed(const sony2fuji_session* session, sony2fuji_status status) {
        return {AiPrepareResult::Status::Failed, aiSessionError(session, status)};
    }

    std::timed_mutex prepareMutex_;
};

}  // namespace

AiDeviceInventory AiDeviceInventory::fromJson(const QByteArray& json) {
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    AiDeviceInventory out;
    out.recommendedId = root.value(QStringLiteral("recommended_id")).toString();
    out.error = root.value(QStringLiteral("error")).toString();
    for (const QJsonValue& value : root.value(QStringLiteral("devices")).toArray()) {
        const QJsonObject item = value.toObject();
        AiDevice device;
        device.id = item.value(QStringLiteral("id")).toString();
        device.name = item.value(QStringLiteral("name")).toString();
        device.error = item.value(QStringLiteral("error")).toString();
        device.integrated = item.value(QStringLiteral("integrated")).toBool();
        device.available = item.value(QStringLiteral("available")).toBool();
        device.memoryBytes = static_cast<uint64_t>(item.value(QStringLiteral("dedicated_memory_bytes")).toDouble());
        if (!device.id.isEmpty()) out.devices.push_back(std::move(device));
    }
    return out;
}

std::shared_ptr<AiDenoiseCore> makeNativeAiDenoiseCore() {
    return std::make_shared<NativeAiDenoiseCore>();
}

sony2fuji_status configureAiSession(sony2fuji_session* session, const AiSessionConfig& config) {
    if (config.enabled) {
        const sony2fuji_status status = sony2fuji_session_set_ai_device(session, config.deviceId.c_str());
        if (status != SONY2FUJI_STATUS_OK) return status;
    }
    sony2fuji_ai_denoise_config native{};
    native.version = SONY2FUJI_AI_DENOISE_CONFIG_VERSION;
    native.struct_size = sizeof(native);
    native.enabled = config.enabled ? 1 : 0;
    native.backend = SONY2FUJI_AI_AUTO;
    native.model_directory = config.modelDirectory.c_str();
    native.cache_directory = config.cacheDirectory.c_str();
    return sony2fuji_session_set_ai_denoise(session, &native);
}

QString aiSessionError(const sony2fuji_session* session, sony2fuji_status status) {
    const QString detail = session != nullptr
        ? QString::fromUtf8(sony2fuji_session_get_ai_error(session)) : QString();
    return detail.isEmpty() ? QString::fromUtf8(sony2fuji_status_message(status)) : detail;
}

bool isAiDeviceMissing(const std::string& deviceId) {
    if (deviceId.empty()) return false;
    const auto inventory = AiDeviceInventory::fromJson(sony2fuji_ai_get_devices());
    return std::none_of(inventory.devices.begin(), inventory.devices.end(), [&deviceId](const AiDevice& device) {
        return device.available && device.id.toStdString() == deviceId;
    });
}

}  // namespace rawlab

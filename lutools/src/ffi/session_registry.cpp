#include "ffi/sony2fuji_c_internal.h"
#include "domain/recipe/bsh_diagnostics.h"
#include "sony2fuji/worker_session.h"

#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>

struct sony2fuji_session_slot {
    bool alive = true;
    bool in_use = false;
    std::unique_ptr<sony2fuji_session> session;
};


namespace {

struct SessionRegistry {
    std::mutex mutex;
    uint64_t next_token = 1;
    std::unordered_map<uintptr_t, std::shared_ptr<sony2fuji_session_slot>> slots;
};

SessionRegistry& sessionRegistry() {
    // 进程生命周期内常驻，避免与宿主线程析构顺序竞争。
    static auto* instance = new SessionRegistry();
    return *instance;
}

} // namespace

// ============================================================================
// Internal Session Lease & HDR Bridge
// ============================================================================

bool SessionLease::acquire(const sony2fuji_session* handle, SessionLease& out, bool allowNull) {
    if (!handle) {
        out.session_ = nullptr;
        out.slot_.reset();
        return allowNull;
    }
    auto& registry = sessionRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto it = registry.slots.find(reinterpret_cast<uintptr_t>(handle));
    if (it == registry.slots.end()) return false;
    const auto& slot = it->second;
    if (!slot || !slot->alive || slot->in_use || !slot->session) return false;
    slot->in_use = true;
    out.slot_ = slot;
    out.session_ = slot->session.get();
    return true;
}

SessionLease::~SessionLease() {
    if (slot_) {
        std::lock_guard<std::mutex> lock(sessionRegistry().mutex);
        slot_->in_use = false;
    }
}

bool SessionReadSnapshot::acquire(const sony2fuji_session* handle, SessionReadSnapshot& out) {
    out.session_ = nullptr;
    out.slot_.reset();
    if (!handle) return false;
    auto& registry = sessionRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto it = registry.slots.find(reinterpret_cast<uintptr_t>(handle));
    if (it == registry.slots.end()) return false;
    const auto& slot = it->second;
    if (!slot || !slot->alive || !slot->session) return false;
    out.slot_ = slot;
    out.session_ = slot->session.get();
    return true;
}

bool hdrSessionForcesGPU(const SessionLease& session) {
    const auto* raw = session.constRaw();
    return raw && raw->pipeline.gpuMode() == sony2fuji::GpuMode::Force;
}

sony2fuji::GpuMode hdrSessionGpuMode(const SessionLease& session) {
    const auto* raw = session.constRaw();
    return raw ? raw->pipeline.gpuMode() : sony2fuji::GpuMode::Auto;
}

bool hdrSessionUsesLegacySonyCrop(const SessionLease& session) {
    const auto* raw = session.constRaw();
    return raw ? raw->pipeline.usesLegacySonyCrop() : true;
}

sony2fuji::ProcessingVersion hdrSessionProcessingVersion(const SessionLease& session) {
    const auto* raw = session.constRaw();
    return raw ? raw->pipeline.processingVersion() : sony2fuji::ProcessingVersion::Legacy;
}

void hdrSessionDidRenderCPU(const SessionLease& session) {
    if (auto* raw = session.raw()) raw->pipeline.didRenderCpu();
}

void hdrSessionDidRenderBackend(const SessionLease& session, sony2fuji::RenderBackend backend) {
    if (auto* raw = session.raw()) raw->pipeline.didRenderBackend(backend);
}

void hdrSessionDidDecodeRaw(const SessionLease& session) {
    if (auto* raw = session.raw()) raw->pipeline.didDecodeRaw();
}

namespace sony2fuji {
void workerSessionRetainCachesAcrossExactRender(sony2fuji_session* handle, bool enabled) {
    SessionLease lease;
    if (SessionLease::acquire(handle, lease)) {
        if (auto* raw = lease.raw()) raw->pipeline.setRetainCachesAcrossExactRender(enabled);
    }
}
}  // namespace sony2fuji

sony2fuji::ProcessingCancellation hdrSessionCancellation(const SessionLease& session) {
    const auto* raw = session.constRaw();
    return raw ? raw->pipeline.getCancellation() : sony2fuji::ProcessingCancellation{};
}

sony2fuji::HdrProgress hdrSessionProgress(const SessionLease& session) {
    const auto* raw = session.constRaw();
    return raw ? raw->pipeline.getHdrProgress() : sony2fuji::HdrProgress{};
}

std::shared_ptr<const sony2fuji::LensCorrectionDatabase> hdrSessionLensDatabase(const SessionLease& lease) {
    auto* raw = lease.raw();
    return raw ? raw->pipeline.lensDatabaseShared() : sony2fuji::LensCorrectionDatabase::load();
}

void hdrSessionPrepareCameraAI(
    const SessionLease& lease, const char* path, uint64_t fileBytes,
    sony2fuji_ai_progress_callback progress, void* context
) {
    sony2fuji::Pipeline::AiProgressCallback cb;
    if (progress) {
        cb = [progress, context](int32_t phase, uint64_t done, uint64_t total) {
            return progress(context, phase, done, total) != 0;
        };
    }
    if (auto* raw = lease.raw()) {
        raw->pipeline.prepareHdrCameraAi(path, fileBytes, cb);
        return;
    }
    sony2fuji::Pipeline dummy;
    dummy.prepareHdrCameraAi(path, fileBytes, cb);
}

std::string hdrSessionCameraAIKey(const SessionLease& lease, const char* path) {
    if (auto* raw = lease.raw()) return raw->pipeline.hdrCameraAiKey(path);
    sony2fuji::Pipeline dummy;
    return dummy.hdrCameraAiKey(path);
}

sony2fuji::RAWBayerOverride hdrSessionLoadCameraAI(
    const SessionLease& lease, const std::string& key, const sony2fuji::RAWBayerSource& metadata
) {
    if (auto* raw = lease.raw()) return raw->pipeline.loadHdrCameraAi(key, metadata);
    sony2fuji::Pipeline dummy;
    return dummy.loadHdrCameraAi(key, metadata);
}

sony2fuji::hdr::RoiSessionCache* hdrSessionRoiCache(const SessionLease& lease) {
    auto* raw = lease.raw();
    if (!raw) return nullptr;
    if (!raw->hdrRoiCache) {
        raw->hdrRoiCache = std::make_shared<sony2fuji::hdr::RoiSessionCache>();
    }
    return raw->hdrRoiCache.get();
}

void hdrSessionClearRoiCache(const SessionLease& lease) {
    if (auto* raw = lease.raw()) {
        raw->hdrRoiCache.reset();
    }
}

bool hdrSessionHasCommittedEditState(const SessionLease& lease) {
    const auto* raw = lease.raw();
    return raw && raw->pipeline.hasCommittedEditState();
}

bool hdrSessionGetCommittedEditState(const SessionLease& lease, sony2fuji::CanonicalEditState& outState) {
    const auto* raw = lease.raw();
    if (!raw) return false;
    return raw->pipeline.getCommittedEditState(outState);
}

sony2fuji_status hdrSessionCommitHdrEditState(
    const SessionLease& lease,
    const sony2fuji::CanonicalEditState& state
) {
    auto* raw = lease.raw();
    if (!raw) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return toFfiStatus(raw->pipeline.applyEditStateHdr(state));
}

sony2fuji_hsl_probe* makeHDRHslProbe(
    sony2fuji::ImageData image, uint64_t sourceRevision, uint64_t requestRevision, bool preview
) {
    const auto quality = preview ? sony2fuji::HslProbeQuality::PreviewCpu
                                 : sony2fuji::HslProbeQuality::ExactCpu;
    return new sony2fuji_hsl_probe{{std::move(image), sourceRevision, requestRevision, quality, true}};
}

namespace sony2fuji {
WaveletCacheDiagnostics waveletCacheDiagnostics(const sony2fuji_session* handle) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return {};
    return lease.constRaw()->pipeline.waveletCacheDiagnostics();
}

PreviewExposureDiagnostics previewExposureDiagnostics(const sony2fuji_session* handle) {
    SessionLease lease;
    if (!SessionLease::acquire(handle, lease)) return {};
    return lease.constRaw()->pipeline.previewExposureDiagnostics();
}
} // namespace sony2fuji


sony2fuji_status sony2fuji_session_create(sony2fuji_session** out_session) {
    if (!out_session) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        auto session = std::make_unique<sony2fuji_session>();
        auto slot = std::make_shared<sony2fuji_session_slot>();
        slot->session = std::move(session);

        auto& registry = sessionRegistry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        uintptr_t handleValue = 0;
        do {
            handleValue = (static_cast<uintptr_t>(registry.next_token++) << 4) + 0x100000ULL;
        } while (handleValue == 0 || registry.slots.count(handleValue) != 0);
        registry.slots.emplace(handleValue, std::move(slot));
        *out_session = reinterpret_cast<sony2fuji_session*>(handleValue);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        *out_session = nullptr;
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        *out_session = nullptr;
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_session_destroy(sony2fuji_session* handle) {
    if (!handle) return SONY2FUJI_STATUS_OK;
    std::shared_ptr<sony2fuji_session_slot> removed;
    {
        auto& registry = sessionRegistry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        const auto it = registry.slots.find(reinterpret_cast<uintptr_t>(handle));
        if (it == registry.slots.end()) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        const auto& slot = it->second;
        if (!slot || !slot->alive || slot->in_use) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        slot->alive = false;
        removed = std::move(it->second);
        registry.slots.erase(it);
    }
    return SONY2FUJI_STATUS_OK;
}


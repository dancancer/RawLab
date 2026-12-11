#include "core/pipeline.h"
#include "core/pipeline_field_caches.h"
#include "core/pipeline_raw_cache.h"
#include "core/pipeline_state.h"

#include "core/display_lens_correction.h"

#include <cstring>
#include <utility>

namespace sony2fuji {

void Pipeline::ensureLensDatabase() {
    if (!state_->lensDatabaseTried) {
        state_->lensDatabaseTried = true;
        state_->lensDatabase = LensCorrectionDatabase::load();
    }
}

std::shared_ptr<const LensCorrectionDatabase> Pipeline::lensDatabaseShared() {
    ensureLensDatabase();
    return state_->lensDatabase;
}

RenderStatus Pipeline::setLensDatabase(const char* path) {
    if (!LensCorrectionDatabase::available()) return RenderStatus::Unsupported;
    try {
        auto database = LensCorrectionDatabase::load(path ? path : "");
        if (!database) return RenderStatus::IoError;
        state_->lensDatabase = std::move(database);
        state_->lensDatabaseTried = true;
        ++state_->lensDatabaseRevision;
        rawCache_->rawKey.clear();
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::IoError;
    }
}

RenderStatus Pipeline::setLensCorrection(
    bool distortion,
    bool tca,
    bool autoCrop,
    bool vignetting,
    const char* profileId,
    size_t maxProfileIdBytes
) {
    if ((distortion || tca || vignetting) && !LensCorrectionDatabase::available()) {
        return RenderStatus::Unsupported;
    }
    try {
        std::string profile = profileId ? profileId : "";
        if (profile.size() >= maxProfileIdBytes) return RenderStatus::InvalidArgument;
        state_->lensCorrection = {distortion, tca, autoCrop, std::move(profile), vignetting};
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

const LensCorrectionReport& Pipeline::lensReport() const noexcept {
    return fieldCaches_->lensReport;
}

RenderStatus Pipeline::inspectLensFile(
    const char* inputPath,
    LensCorrectionReport& report,
    std::vector<LensProfile>* outProfiles
) {
    report = {};
    if (outProfiles) outProfiles->clear();
    if (inputPath == nullptr || inputPath[0] == '\0') return RenderStatus::InvalidArgument;
    try {
        std::string fileKey;
        const bool hasKey = buildFileIdentityKey(inputPath, fileKey);
        if (hasKey && rawCache_ && rawCache_->lensMetadataKey == fileKey) {
            return inspectLensMetadata(rawCache_->cachedLensMetadata, report, outProfiles);
        }
        LensMetadata metadata;
        const auto status = RAWProcessor::readLensMetadata(inputPath, metadata);
        if (status != ErrorCode::Success) return mapErrorCode(status);
        if (hasKey && rawCache_) {
            rawCache_->lensMetadataKey = std::move(fileKey);
            rawCache_->cachedLensMetadata = metadata;
        }
        return inspectLensMetadata(metadata, report, outProfiles);
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::inspectLensMetadata(
    const LensMetadata& metadata,
    LensCorrectionReport& report,
    std::vector<LensProfile>* outProfiles
) {
    report = {};
    if (outProfiles) outProfiles->clear();
    try {
        ensureLensDatabase();
        LensCorrectionReport inspected;
        inspected.metadata = metadata;
        if (!state_->lensDatabase) {
            inspected.state = state_->lensCorrection.active()
                ? LensCorrectionState::NoDatabase
                : LensCorrectionState::Off;
            report = std::move(inspected);
            return RenderStatus::Ok;
        }
        report = state_->lensDatabase->inspect(metadata, state_->lensCorrection);
        if (outProfiles) {
            *outProfiles = state_->lensDatabase->profiles(metadata);
        }
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

void Pipeline::clearDisplayLensMetadata() {
    state_->hasDisplayLensMetadata = false;
    state_->displayLensMetadata = {};
    state_->displayLensOrientation = 1;
}

void Pipeline::setDisplayLensMetadata(LensMetadata metadata, int orientation) {
    state_->displayLensMetadata = std::move(metadata);
    state_->displayLensOrientation = orientation;
    state_->hasDisplayLensMetadata = true;
}

} // namespace sony2fuji

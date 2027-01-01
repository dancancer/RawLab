#include "pipeline/sdr/pipeline.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "pipeline/sdr/pipeline_state.h"

#include "domain/geometry/display_lens_correction.h"

#include <cstring>
#include <utility>

namespace sony2fuji {

void Pipeline::ensureLensDatabase() {
    bool needLoad = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        needLoad = !state_->lensDatabaseTried;
    }
    if (!needLoad) return;
    auto loaded = LensCorrectionDatabase::load();
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (!state_->lensDatabaseTried) {
        state_->lensDatabaseTried = true;
        state_->lensDatabase = std::move(loaded);
    }
}

std::shared_ptr<const LensCorrectionDatabase> Pipeline::lensDatabaseShared() {
    ensureLensDatabase();
    std::lock_guard<std::mutex> lock(stateMutex_);
    return state_->lensDatabase;
}

RenderStatus Pipeline::setLensDatabase(const char* path) {
    if (!LensCorrectionDatabase::available()) return RenderStatus::Unsupported;
    try {
        auto database = LensCorrectionDatabase::load(path ? path : "");
        if (!database) return RenderStatus::IoError;
        std::lock_guard<std::mutex> lock(stateMutex_);
        state_->lensDatabase = std::move(database);
        state_->lensDatabaseTried = true;
        ++state_->lensDatabaseRevision;
        if (state_->lensCorrection.active()) {
            rawCache_->resetDecodedRawCache();
            rawCache_->resetProcessorAndWbValidity();
        }
        rawCache_->resetFocusLensCache();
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
        std::lock_guard<std::mutex> lock(stateMutex_);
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
    fieldCaches_->processingErrorDetail.clear();
    if (outProfiles) outProfiles->clear();
    if (inputPath == nullptr || inputPath[0] == '\0') return RenderStatus::InvalidArgument;
    try {
        std::string fileKey;
        const bool hasKey = buildFileIdentityKey(inputPath, fileKey);
        if (hasKey && rawCache_) {
            bool hit = false;
            LensMetadata cachedMeta{};
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                if (rawCache_->lensMetadataKey == fileKey) {
                    cachedMeta = rawCache_->cachedLensMetadata;
                    hit = true;
                }
            }
            if (hit) {
                return inspectLensMetadata(cachedMeta, report, outProfiles);
            }
        }
        LensMetadata metadata;
        const auto status = RAWProcessor::readLensMetadata(inputPath, metadata);
        if (status != ErrorCode::Success) {
            if (status == ErrorCode::ProcessingError) setProcessingErrorIfEmpty(*fieldCaches_, "inspect_lens_read_metadata_failed");
            return mapErrorCode(status);
        }
        if (hasKey && rawCache_) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            rawCache_->lensMetadataKey = std::move(fileKey);
            rawCache_->cachedLensMetadata = metadata;
        }
        return inspectLensMetadata(metadata, report, outProfiles);
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::exception& e) {
        fieldCaches_->processingErrorDetail = std::string("inspect_lens: ") + e.what();
        return RenderStatus::ProcessingError;
    } catch (...) {
        fieldCaches_->processingErrorDetail = "inspect_lens: unknown_exception";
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
        std::shared_ptr<const LensCorrectionDatabase> db;
        LensCorrectionOptions options;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            db = state_->lensDatabase;
            options = state_->lensCorrection;
        }
        LensCorrectionReport inspected;
        inspected.metadata = metadata;
        if (!db) {
            inspected.state = options.active()
                ? LensCorrectionState::NoDatabase
                : LensCorrectionState::Off;
            report = std::move(inspected);
            return RenderStatus::Ok;
        }
        report = db->inspect(metadata, options);
        if (outProfiles) {
            *outProfiles = db->profiles(metadata);
        }
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::exception& e) {
        fieldCaches_->processingErrorDetail = std::string("inspect_lens_metadata: ") + e.what();
        return RenderStatus::ProcessingError;
    } catch (...) {
        fieldCaches_->processingErrorDetail = "inspect_lens_metadata: unknown_exception";
        return RenderStatus::ProcessingError;
    }
}

void Pipeline::clearDisplayLensMetadata() {
    std::lock_guard<std::mutex> lock(stateMutex_);
    state_->hasDisplayLensMetadata = false;
    state_->displayLensMetadata = {};
    state_->displayLensOrientation = 1;
}

void Pipeline::setDisplayLensMetadata(LensMetadata metadata, int orientation) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    state_->displayLensMetadata = std::move(metadata);
    state_->displayLensOrientation = orientation;
    state_->hasDisplayLensMetadata = true;
}

std::shared_ptr<const LensCorrectionTransform> Pipeline::lensTransformForFocusPoint(
    const char* inputPath,
    uint32_t activeW,
    uint32_t activeH
) {
    if (activeW < 2 || activeH < 2 || !LensCorrectionDatabase::available()) {
        return nullptr;
    }
    try {
        LensCorrectionOptions lensOpts;
        std::string effectivePath;
        std::shared_ptr<const LensCorrectionDatabase> db;
        std::shared_ptr<PipelineRawCache> rawCache;
        bool dbTried = false;
        uint64_t dbRev = 0;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            lensOpts = state_->lensCorrection;
            if (!lensOpts.distortion) {
                return nullptr;
            }
            if (inputPath != nullptr && inputPath[0] != '\0') {
                effectivePath = inputPath;
            } else if (state_->hasCommittedEditState && !state_->committedEditState.inputPath.empty()) {
                effectivePath = state_->committedEditState.inputPath;
            }
            db = state_->lensDatabase;
            dbTried = state_->lensDatabaseTried;
            dbRev = state_->lensDatabaseRevision;
            // 在 stateMutex_ 内取一份 rawCache_ 指针，避免与隔离解码换指针并发竞争。
            rawCache = rawCache_;
        }

        std::string fileKey;
        bool hasKey = false;
        if (!effectivePath.empty()) {
            hasKey = buildFileIdentityKey(effectivePath.c_str(), fileKey);
        }

        bool haveMeta = false;
        LensMetadata meta{};
        if (rawCache) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            const std::string& lookupKey = hasKey ? fileKey : rawCache->focusLensKeyFile;
            if (!lookupKey.empty() &&
                rawCache->focusLensTransform &&
                rawCache->focusLensKeyFile == lookupKey &&
                rawCache->focusLensActiveW == activeW &&
                rawCache->focusLensActiveH == activeH &&
                rawCache->focusLensDbRevision == dbRev &&
                rawCache->focusLensOptions == lensOpts) {
                return rawCache->focusLensTransform;
            }
            if (hasKey && rawCache->lensMetadataKey == fileKey) {
                meta = rawCache->cachedLensMetadata;
                haveMeta = true;
            } else if (!hasKey && effectivePath.empty() && !rawCache->lensMetadataKey.empty()) {
                fileKey = rawCache->lensMetadataKey;
                hasKey = true;
                meta = rawCache->cachedLensMetadata;
                haveMeta = true;
            }
        }

        if (!db && !dbTried) {
            ensureLensDatabase();
            std::lock_guard<std::mutex> lock(stateMutex_);
            db = state_->lensDatabase;
            dbRev = state_->lensDatabaseRevision;
        }
        if (!db) {
            return nullptr;
        }

        if (!haveMeta) {
            if (effectivePath.empty()) {
                return nullptr;
            }
            if (RAWProcessor::readLensMetadata(effectivePath, meta) != ErrorCode::Success) {
                return nullptr;
            }
        }

        auto transform = std::make_shared<LensCorrectionTransform>(
            db, meta, lensOpts, static_cast<int>(activeW), static_cast<int>(activeH), 3);

        if (rawCache && hasKey) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            rawCache->lensMetadataKey = fileKey;
            rawCache->cachedLensMetadata = meta;
            if (state_->lensDatabaseRevision == dbRev) {
                rawCache->focusLensKeyFile = std::move(fileKey);
                rawCache->focusLensActiveW = activeW;
                rawCache->focusLensActiveH = activeH;
                rawCache->focusLensDbRevision = dbRev;
                rawCache->focusLensOptions = std::move(lensOpts);
                rawCache->focusLensTransform = transform;
            }
        }
        return transform;
    } catch (...) {
        return nullptr;
    }
}

}

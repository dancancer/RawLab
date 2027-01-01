#include "SubjectMaskState.h"
#include "SubjectMaskLensMark.h"

#include <algorithm>

namespace rawlab {
namespace {

SubjectMaskNotice noticeFor(SubjectMaskOutcome outcome) {
    switch (outcome) {
        case SubjectMaskOutcome::NoSubject: return SubjectMaskNotice::NoSubject;
        case SubjectMaskOutcome::Unsupported: return SubjectMaskNotice::Unsupported;
        case SubjectMaskOutcome::DeviceMissing: return SubjectMaskNotice::DeviceMissing;
        case SubjectMaskOutcome::OutOfMemory: return SubjectMaskNotice::OutOfMemory;
        case SubjectMaskOutcome::MaskTooLarge: return SubjectMaskNotice::TooComplex;
        default: return SubjectMaskNotice::Failed;
    }
}

SubjectMaskNotice noticeFor(AiModelErrorCode code) {
    switch (code) {
        case AiModelErrorCode::NetworkUnavailable:
        case AiModelErrorCode::NetworkTimeout:
            return SubjectMaskNotice::DownloadInterrupted;
        case AiModelErrorCode::HttpStatus:
        case AiModelErrorCode::InsecureUrl:
        case AiModelErrorCode::InvalidCatalog:
            return SubjectMaskNotice::DownloadUnavailable;
        case AiModelErrorCode::ArchiveSizeMismatch:
        case AiModelErrorCode::ArchiveDigestMismatch:
        case AiModelErrorCode::UnsafeArchive:
        case AiModelErrorCode::PackageVerificationFailed:
            return SubjectMaskNotice::DownloadDamaged;
        case AiModelErrorCode::InsufficientDiskSpace:
            return SubjectMaskNotice::DownloadNoSpace;
        default:
            return SubjectMaskNotice::DownloadNotSaved;
    }
}

}  // namespace

SubjectMaskNotice SubjectMaskState::notice() const noexcept {
    if (unsupported_) return SubjectMaskNotice::Unsupported;
    if (notice_ == SubjectMaskNotice::None && misaligned_ && phase_ == SubjectMaskPhase::Idle) return SubjectMaskNotice::Outdated;
    return notice_;
}

bool SubjectMaskState::canSelect() const {
    return phase_ == SubjectMaskPhase::Idle && !unsupported_ && host_.canSelect();
}

void SubjectMaskState::select(SubjectMaskTarget target) {
    if (!canSelect()) return;
    if (const auto photo = host_.photo()) {
        target_ = target;
        startDetect(*photo, SubjectMaskLevel::Fine);
    }
}

void SubjectMaskState::startDetect(const SubjectMaskPhoto& photo, SubjectMaskLevel limit) {
    const SubjectMaskCancel request = begin(SubjectMaskPhase::Detecting);
    requestPhoto_ = photo;
    limit_ = limit;
    host_.detect(limit, request);
}

void SubjectMaskState::download() {
    if (phase_ != SubjectMaskPhase::NeedsModel) return;
    totalMegabytes_ = megabytes(host_.downloadBytes(missingLevel_));
    doneMegabytes_ = 0;
    const SubjectMaskCancel request = begin(SubjectMaskPhase::Downloading);
    requestPhoto_ = host_.photo();
    host_.download(missingLevel_, request);
}

void SubjectMaskState::cancel() {
    stop();
    end(SubjectMaskPhase::Idle, SubjectMaskNotice::None);
}

void SubjectMaskState::showStackFullNotice() {
    if (phase_ != SubjectMaskPhase::Idle || unsupported_) return;
    end(SubjectMaskPhase::Idle, SubjectMaskNotice::StackFull);
}

void SubjectMaskState::clearStackFullNotice() {
    if (phase_ == SubjectMaskPhase::Idle && notice_ == SubjectMaskNotice::StackFull) {
        end(SubjectMaskPhase::Idle, SubjectMaskNotice::None);
    }
}

void SubjectMaskState::sync(const LocalMaskStackState& masks) {
    const auto photo = host_.photo();
    if (!photo || !shownPhoto_ || !photo->samePhoto(*shownPhoto_)) {
        if (phase_ == SubjectMaskPhase::Detecting || phase_ == SubjectMaskPhase::NeedsModel) {
            stop();
            phase_ = SubjectMaskPhase::Idle;
        }
        notice_ = SubjectMaskNotice::None;
    }
    shownPhoto_ = photo;
    // 上一次的说明针对当时的镜头设置，不能盖住或冒充下面的提醒。
    if (phase_ == SubjectMaskPhase::Idle && photo && noticeMark_ != photo->lensMark) notice_ = SubjectMaskNotice::None;
    misaligned_ = photo && subjectMasksMisaligned(masks, photo->lensMark);
}

void SubjectMaskState::finishDetect(const SubjectMaskCancel& request, const SubjectMaskDetection& result) {
    if (request != request_ || !stillShows()) return;
    switch (result.outcome) {
        case SubjectMaskOutcome::Ok:
            found_ = result.raster;
            tryWrite();
            return;
        case SubjectMaskOutcome::ModelMissing:
            missingLevel_ = result.level;
            lowered_ = result.level < limit_;
            end(SubjectMaskPhase::NeedsModel, SubjectMaskNotice::None);
            return;
        default:
            unsupported_ = result.outcome == SubjectMaskOutcome::Unsupported;
            end(SubjectMaskPhase::Idle, noticeFor(result.outcome));
            return;
    }
}

void SubjectMaskState::tryWrite() {
    if (!found_ || !stillShows() || !host_.canWrite()) return;
    const auto raster = withSubjectLensMark(*found_, requestPhoto_->lensMark);
    const SubjectMaskTarget target = target_;
    // 加图层会通知编辑内容变了，那时这次识别必须已经结束。
    stop();
    phase_ = SubjectMaskPhase::Idle;
    const bool added = host_.addLayer(raster, target);
    end(SubjectMaskPhase::Idle, added ? SubjectMaskNotice::None : SubjectMaskNotice::StackFull);
}

bool SubjectMaskState::stillShows() {
    const auto now = host_.photo();
    if (now && now->samePicture(*requestPhoto_)) return true;
    end(SubjectMaskPhase::Idle, now && now->samePhoto(*requestPhoto_) ? SubjectMaskNotice::Outdated : SubjectMaskNotice::None);
    return false;
}

void SubjectMaskState::reportDownload(const SubjectMaskCancel& request, AiModelInstallStage stage, uint64_t completedBytes) {
    if (request != request_) return;
    const SubjectMaskPhase phase = stage == AiModelInstallStage::Downloading
        ? SubjectMaskPhase::Downloading : SubjectMaskPhase::Installing;
    const int done = std::min(megabytes(completedBytes), totalMegabytes_);
    if (phase == phase_ && done == doneMegabytes_) return;
    phase_ = phase;
    doneMegabytes_ = done;
    host_.changed();
}

void SubjectMaskState::finishDownload(const SubjectMaskCancel& request, const AiModelResult& result) {
    if (request != request_) return;
    if (result) {
        requiredMegabytes_ = megabytes(result->requiredBytes);
        end(SubjectMaskPhase::NeedsModel, noticeFor(result->code));
        return;
    }
    const auto now = host_.photo();
    const bool samePhoto = now && requestPhoto_ && now->samePhoto(*requestPhoto_);
    // 只用刚下载的这一档：下载期间内存可能又够用更细的一档，那样会马上要求再下载一次。
    if (samePhoto && host_.canSelect()) startDetect(*now, missingLevel_);
    else end(SubjectMaskPhase::Idle, SubjectMaskNotice::None);
}

SubjectMaskCancel SubjectMaskState::begin(SubjectMaskPhase phase) {
    stop();
    request_ = std::make_shared<std::atomic<bool>>(false);
    notice_ = SubjectMaskNotice::None;
    phase_ = phase;
    host_.changed();
    return request_;
}

void SubjectMaskState::stop() noexcept {
    if (request_) request_->store(true, std::memory_order_release);
    request_.reset();
    found_.reset();
}

void SubjectMaskState::end(SubjectMaskPhase phase, SubjectMaskNotice notice) {
    request_.reset();
    found_.reset();
    phase_ = phase;
    notice_ = notice;
    const auto photo = host_.photo();
    noticeMark_ = photo ? photo->lensMark : QString();
    host_.changed();
}

}  // namespace rawlab

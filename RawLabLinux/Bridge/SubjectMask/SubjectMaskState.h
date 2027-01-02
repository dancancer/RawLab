#pragma once

#include "SubjectMaskTypes.h"
#include "../AiDenoise/AiModelStore.h"

#include <functional>

namespace rawlab {

enum class SubjectMaskPhase { Idle, Detecting, NeedsModel, Downloading, Installing };

enum class SubjectMaskTarget { Subject, Background };

// 按钮下方的说明，留到下一次操作。
enum class SubjectMaskNotice {
    None,
    Outdated,  // 照片上的蒙版是用别的镜头设置做的，边缘可能错开
    NoSubject, Unsupported, DeviceMissing, OutOfMemory, TooComplex, StackFull, Failed,
    DownloadInterrupted, DownloadUnavailable, DownloadDamaged, DownloadNoSpace, DownloadNotSaved
};

// 识别只对这一份画面有效。
struct SubjectMaskPhoto {
    QString path;
    uint64_t epoch = 0u;
    QString lensMark;
    uint32_t x3fMode = 0u;

    bool samePhoto(const SubjectMaskPhoto& other) const { return path == other.path && epoch == other.epoch; }
    bool samePicture(const SubjectMaskPhoto& other) const {
        return samePhoto(other) && lensMark == other.lensMark && x3fMode == other.x3fMode;
    }
};

struct SubjectMaskHost {
    std::function<std::optional<SubjectMaskPhoto>()> photo;  // 没有打开照片时为空
    // 没有在裁剪、对比、取色或导出，图层也没有满。
    std::function<bool()> canSelect;
    // 用户手上没有做到一半的事，这时写入才会自成一步撤销。
    std::function<bool()> canWrite;
    // 在后台开始，做完后在界面线程调用 finishDetect 或 finishDownload。
    std::function<void(SubjectMaskLevel limit, const SubjectMaskCancel&)> detect;
    std::function<void(SubjectMaskLevel level, const SubjectMaskCancel&)> download;
    std::function<uint64_t(SubjectMaskLevel)> downloadBytes;
    // 加成新图层并选中；图层或蒙版数据超过上限时返回 false，什么都不改。
    std::function<bool(const std::shared_ptr<const RasterMaskParams>&, SubjectMaskTarget)> addLayer;
    std::function<void()> changed;
};

// “选择主体”按钮背后的状态：识别、按需下载模型、等空闲再写入。只在界面线程上读写。
class SubjectMaskState {
public:
    explicit SubjectMaskState(SubjectMaskHost host) : host_(std::move(host)) {}

    SubjectMaskPhase phase() const noexcept { return phase_; }
    SubjectMaskTarget target() const noexcept { return target_; }
    SubjectMaskNotice notice() const noexcept;
    bool canSelect() const;
    SubjectMaskLevel missingLevel() const noexcept { return missingLevel_; }
    // 更细的一档这次放不下，才要求下载小一档的。
    bool levelLowered() const noexcept { return lowered_; }
    int doneMegabytes() const noexcept { return doneMegabytes_; }
    int totalMegabytes() const noexcept { return totalMegabytes_; }
    int requiredMegabytes() const noexcept { return requiredMegabytes_; }
    bool waitingToWrite() const noexcept { return found_ != nullptr; }

    void select(SubjectMaskTarget target = SubjectMaskTarget::Subject);
    void download();
    void cancel();
    void showStackFullNotice();
    void clearStackFullNotice();
    // 照片或编辑内容可能变了时调用。换照片会停下识别；下载继续，但装好后不再自动识别。
    void sync(const LocalMaskStackState& masks);
    // 结果在等用户空下手来时，隔一会儿调用一次。
    void tryWrite();

    void finishDetect(const SubjectMaskCancel& request, const SubjectMaskDetection& result);
    void reportDownload(const SubjectMaskCancel& request, AiModelInstallStage stage, uint64_t completedBytes);
    void finishDownload(const SubjectMaskCancel& request, const AiModelResult& result);

    static int megabytes(uint64_t bytes) noexcept { return static_cast<int>((bytes + 500000u) / 1000000u); }

private:
    SubjectMaskCancel begin(SubjectMaskPhase phase);
    void stop() noexcept;
    void end(SubjectMaskPhase phase, SubjectMaskNotice notice);
    void startDetect(const SubjectMaskPhoto& photo, SubjectMaskLevel limit);
    bool stillShows();

    SubjectMaskHost host_;
    // 取消、换照片都会先清掉或换掉它，迟到的结果据此丢弃。
    SubjectMaskCancel request_;
    std::optional<SubjectMaskPhoto> requestPhoto_;
    SubjectMaskLevel limit_ = SubjectMaskLevel::Fine;
    std::shared_ptr<const RasterMaskParams> found_;

    SubjectMaskPhase phase_ = SubjectMaskPhase::Idle;
    SubjectMaskTarget target_ = SubjectMaskTarget::Subject;
    SubjectMaskNotice notice_ = SubjectMaskNotice::None;
    QString noticeMark_;
    std::optional<SubjectMaskPhoto> shownPhoto_;
    bool misaligned_ = false;
    bool unsupported_ = false;
    bool lowered_ = false;
    SubjectMaskLevel missingLevel_ = SubjectMaskLevel::Fine;
    int doneMegabytes_ = 0;
    int totalMegabytes_ = 0;
    int requiredMegabytes_ = 0;
};

}  // namespace rawlab

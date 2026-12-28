#pragma once

#include "CameraImportStore.h"
#include "CameraTransport.h"
#include "CameraTypes.h"

#include <QObject>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace rawlab {

// 联机会话唯一的状态。允许的转换只在 CameraTetherSession.cpp 的 canEnter() 一处定义。
//
//   Idle ──▶ Scanning ──▶ Idle
//   Idle / Lost ──▶ Connecting ──▶ Ready（失败回到 Idle）
//   Ready ──▶ Listing / Importing / Capturing ──▶ Ready
//   已连接的任一状态 ──▶ Lost（拔线、休眠），或 HoldingCapture（见下），或 Idle（disconnectCamera）
//   HoldingCapture ──▶ Ready（保存成功或放弃）
//   任意状态 ──▶ Closed（shutdown，终态）
enum class CameraPhase {
    Idle,
    Scanning,
    Connecting,
    Ready,      // 已连接：机身快门的新照片自动入库，可开实时取景
    Listing,
    Importing,
    Capturing,  // 已按下快门，等照片
    // 一张只存在于相机内存的照片没能存到磁盘（多半是磁盘满），内容暂存在 RAM。
    // 解决之前不再接收新照片也不能按快门，只接受 setImportFolder / retryHeldCapture / discardHeldCapture。
    HoldingCapture,
    Lost,       // 连接意外断开，原因见 error；重新插好后再 scanCameras / connectCamera
    Closed
};

struct CameraTetherStatus {
    CameraPhase phase = CameraPhase::Idle;
    CameraPort port;      // Connecting 起有效
    CameraInfo camera;    // Ready 起有效
    bool liveView = false;
    int importDone = 0;   // 仅 Importing 时有意义
    int importTotal = 0;
    QString importName;       // 正在接收的卡内照片
    quint64 importBytes = 0;  // 它已收到的字节数，约每 100 毫秒更新一次
    quint64 importSize = 0;
    CameraError error;    // 最近一次失败；下一个操作开始时清空。没装 libgphoto2 也从这里读到
};

struct CameraImportSummary {
    int imported = 0;
    int reused = 0;  // 之前已导入过
    int failed = 0;
    int notStarted = 0;
    CameraError stoppedBy;  // 提前结束的原因（取消、断线、磁盘满）；全部处理完时为 None
};

// 联机拍摄与读卡导入的对外接口，供界面控制器使用。
//
// 线程：在 UI 线程创建和调用。所有命令立即返回，相机与磁盘操作都在内部的一个专用线程上串行执行，
// 结果通过信号送回（接收者在 UI 线程时自动排队，不要用 Qt::DirectConnection）。
// 命令在当前状态下不可用时，以 operationFailed(WrongState / CameraBusy / CapturePending) 答复；
// Closed 之后的命令不再执行。
//
// 典型用法：
//   CameraTetherSession session(std::make_unique<GphotoUsbTransport>(), CameraImportStore::Locations::defaults());
//   session.scanCameras();            → camerasFound
//   session.connectCamera(port);      → statusChanged，phase 变为 Ready
//   session.listCard();               → cardListed
//   session.importFromCard(photos);   → 每张 photoImported / photoFailed，最后 importFinished
//   session.pressShutter();           → shutterFinished；照片本身走 photoImported
//
// 每个写入本机的原件（读卡、遥控、机身快门）都恰好发一次 photoImported。
// 存储卡里的文件从不删除。
//
// 断开与退出会先收完在途的照片，所以可能要等一会儿：
//   - 按过快门、照片还没到（phase 为 Capturing）：最多等 Timing::lastShotGrace，期间 phase 不变；
//     等到就照常入库，等不到则以 shutterFinished(ShotMayBeLost) 报告。
//   - 照片到了却存不下：停在 HoldingCapture 等用户决定，断开的要求作废，退出则在处理完之后继续。
//   - 刚收到一张照片：等 Timing::partnerWait，以免丢掉 RAW+JPEG 的另一张。
//   - 相机一直在连拍：以上合计最多 lastShotGrace + partnerWait，到时不再等；照片只在相机内存里的话，
//     同样以 shutterFinished(ShotMayBeLost) 报告，因为后面可能还有没取走的。
//   - 相机已断线：不再等待，以 shutterFinished(ConnectionLost) 报告。
//   - 还没连上时取消连接，其余情况立即结束。正在传输的一张会先传完，卡内批量导入则直接中断，下次可以重来。
// 析构同样要等以上过程和当前这次相机调用结束；不想让界面卡住就先调 shutdown()，看到 Closed 再析构。
class CameraTetherSession : public QObject {
    Q_OBJECT

public:
    struct Timing {
        std::chrono::milliseconds previewInterval{100};  // 实时取景上限 10 fps
        std::chrono::milliseconds eventPoll{100};  // 也是命令（含快门）的最大等待时间
        std::chrono::milliseconds shutterTimeout{75000};  // 覆盖 30 秒曝光加等长的机内降噪
        std::chrono::milliseconds staleShutter{2000};
        // 按过快门后断开或退出时，最多再等这么久。覆盖常见的曝光、机内处理和传输；
        // 更长的曝光会等不到，以 ShotMayBeLost 报告。
        std::chrono::milliseconds lastShotGrace{15000};
        std::chrono::milliseconds partnerWait{1500};  // 收到一张后等这么久没有下一张，才认为 RAW+JPEG 收齐了
    };

    CameraTetherSession(std::unique_ptr<CameraTransport> transport, CameraImportStore::Locations locations,
                        QObject* parent = nullptr);
    CameraTetherSession(std::unique_ptr<CameraTransport> transport, CameraImportStore::Locations locations,
                        Timing timing, QObject* parent = nullptr);
    ~CameraTetherSession() override;

    CameraTetherStatus status() const;

    // 收尾上次崩溃或断电时中断的导入。每次连接相机前都会自动执行，应用启动时调用可以更早找回照片。
    void recoverInterruptedImports();
    void scanCameras();
    void connectCamera(const CameraPort& port, CaptureTarget target = CaptureTarget::MemoryCard);
    void disconnectCamera();
    void listCard();
    void importFromCard(const QVector<CardPhoto>& photos);
    // 只对正在进行的有效。列卡立即停；导入在当前这张完成后停，Wi-Fi 连接则立即放弃当前这张。
    void cancelCardOperation();
    // 声明当前想看的缩略图，按顺序取，后一次调用整体替换前一次。只在 Ready 且没有别的事时取，结果走 thumbnailReady。
    void setWantedThumbnails(const QVector<CardPhoto>& photos);
    void requestPreview(const CardPhoto& photo);  // 较大的预览，只保留最近一次请求，优先于缩略图
    void pressShutter();
    void setLiveView(bool enabled);
    void setImportFolder(const QString& originalsRoot);  // 只影响之后的照片
    void retryHeldCapture();
    void discardHeldCapture();
    // 收完在途的照片后断开并进入 Closed。有存不下的照片时停在 HoldingCapture，等 retry 或 discard 之后才结束；
    // 析构则只再试存一次，不等决定。
    void shutdown();

    // 取走最新一帧。信箱只留一帧，界面来不及取时旧帧被直接替换。
    std::optional<CameraLiveViewFrame> takeLiveViewFrame();

signals:
    void statusChanged();
    void camerasFound(const QVector<rawlab::CameraPort>& cameras);
    void cardListed(const QVector<rawlab::CardPhoto>& photos);
    void photoImported(const rawlab::ImportedOriginal& original);
    void cardPhotoFinished(const rawlab::CardPhoto& photo, const rawlab::CameraError& error);  // importFromCard 的每一张
    void thumbnailReady(const rawlab::CardPhoto& photo, const QImage& image);  // 相机没有提供时 image 为空
    void previewReady(const rawlab::CardPhoto& photo, const QImage& image);
    void photoFailed(const QString& cameraName, const rawlab::CameraError& error);
    void captureHeld(const QString& cameraName, const rawlab::CameraError& error);  // 每次存不下都发，照片还在内存里
    void importFinished(const rawlab::CameraImportSummary& summary);
    void shutterFinished(const rawlab::CameraError& error);
    void operationFailed(const rawlab::CameraError& error);
    void connectFinished();  // 每次 connectCamera 恰好发一次，不论结果，此前该发的状态和错误都已发出
    void liveViewStopped(const rawlab::CameraError& error);  // 取不到画面，自己关掉了取景
    void liveViewFrameReady();  // 信箱从空变为有帧时发一次，取走后才会再发
    void recoveryFinished(const rawlab::CameraRecoveryReport& report);  // 上次有残留才发，见 recoverInterruptedImports

private:
    using Command = std::function<void()>;  // 在工作线程上执行
    struct HeldCapture { MemoryCapture photo; QByteArray bytes; };

    void enqueue(Command command);
    void run();
    Command nextCommand();  // 没有命令时为空
    Command heldDecision();  // 退出途中等用户处理存不下的照片，正在析构时为空
    void tick();

    void recover();
    void scan();
    std::shared_ptr<std::atomic<bool>> currentAbort();
    void connectTo(const CameraPort& port, CaptureTarget target, std::shared_ptr<const std::atomic<bool>> abort);
    void disconnectNow();
    void closeCamera();
    void list();
    void startImport(std::vector<CardPhoto> photos);
    void fireShutter(std::chrono::steady_clock::time_point pressedAt);
    void switchLiveView(bool enabled);

    void enter(CameraPhase next, const CameraError& error = {});
    void publish();
    void reject(CameraErrorCode code, const char* reason);
    bool leaveIfLost(const CameraError& error);
    void pollCapture();
    bool lostWhilePolling(const CameraError& error);
    void drainCaptures();
    void beginCardOperation(CameraPhase phase);
    void ingest(const CapturedPhoto& photo);
    void saveCardCapture(const CardPhoto& photo);
    void saveMemoryCapture(const MemoryCapture& photo);
    bool storeHeld();
    CameraError importCardPhoto(const CardPhoto& photo, ImportedOriginal* original, const std::atomic<bool>& abort);
    void importNextFromCard();
    void finishImport(const CameraError& stoppedBy);
    void finishShutter(const CameraError& error);
    void previewIfDue();
    bool previewsWanted() const;
    void fetchWantedPreview();
    void reportImportProgress(quint64 received);

    const Timing timing_;

    // 以下由 mutex_ 保护，两个线程共用。
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Command> commands_;
    CameraTetherStatus published_;
    std::optional<CameraLiveViewFrame> mailbox_;
    std::deque<CardPhoto> wantedThumbnails_;
    std::optional<CardPhoto> wantedPreview_;
    // 断开时置位，取消在它之前要求的连接，也让已建立的连接停止重连。置位后再要求的连接用新的一个。
    std::shared_ptr<std::atomic<bool>> connectAbort_;
    bool abandonHeld_ = false;  // 正在析构，不再等用户处理存不下的照片

    std::atomic<bool> stopping_{false};
    std::atomic<bool> cancelCard_{false};

    // 以下只在工作线程访问。
    std::unique_ptr<CameraTransport> transport_;
    std::unique_ptr<CameraImportStore> store_;
    CameraTetherStatus status_;
    std::vector<CardPhoto> importQueue_;
    size_t importNext_ = 0;
    CameraImportSummary importSummary_;
    std::optional<HeldCapture> held_;
    std::chrono::steady_clock::time_point shutterDeadline_{};
    std::chrono::steady_clock::time_point lastCaptureAt_{};
    std::chrono::steady_clock::time_point nextFrameAt_{};
    std::chrono::steady_clock::time_point nextProgressAt_{};
    quint64 frameSequence_ = 0;
    std::shared_ptr<const std::atomic<bool>> abandon_;  // 当前连接的取消标志，连上之后才有
    int eventFailures_ = 0;
    int previewFailures_ = 0;

    std::thread worker_;  // 最后声明：构造完成后才启动
};

}  // namespace rawlab

Q_DECLARE_METATYPE(rawlab::CameraImportSummary)

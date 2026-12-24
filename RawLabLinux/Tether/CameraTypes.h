#pragma once

#include <QImage>
#include <QMetaType>
#include <QString>
#include <QVector>

#include <optional>
#include <variant>

namespace rawlab {

enum class CameraErrorCode {
    None,
    UnsupportedBuild,     // 构建时没有 libgphoto2 头文件
    LibraryMissing,       // 系统没有安装 libgphoto2.so.6
    LibraryIncompatible,  // 版本过旧或缺符号
    NoCamera,             // 该端口上已经没有相机
    DeviceClaimed,        // USB 设备被别的程序占用，占用者见 CameraError::holder
    NoPermission,         // 当前用户没有 USB 设备节点的读写权限
    ConnectionLost,
    CameraBusy,
    NotSupported,
    ShutterTimeout,       // 按了快门但在限时内没有收到照片（常见于合焦失败）
    ShotMayBeLost,        // 断开或退出前没等到已按下快门的那张照片；存到卡里的还在卡上，只存相机内存的可能没了
    Cancelled,
    TransferIncomplete,   // 收到的字节数或校验值与原件不符
    StorageFull,
    StorageUnavailable,   // 目录不可写、磁盘已卸载或文件系统不支持所需操作
    CapturePending,       // 还有一张只存在于内存里的照片没存下来，先 retry 或 discard
    WrongState,
    AccessAuthRequired,   // 相机要求登录，或它的密钥与确认过的不同，见 CameraError::access
    SshClientMissing,     // 相机要求加密连接，但系统没有 ssh 命令
    AddressNotAllowed,    // 不是局域网 IPv4 地址，拒绝连接
    TooManyPhotos,        // 卡里的照片超过一次能列出的上限
    CameraFault           // 其余驱动错误，detail 带 libgphoto2 错误码
};

// 占用 USB 设备的程序。界面据此给出具体的解除办法：
// Gvfs 在“文件”里弹出相机，KioKamera 关闭 Dolphin 的相机窗口，OtherProgram 退出 processName。
struct CameraDeviceHolder {
    enum class Kind { Gvfs, KioKamera, OtherProgram, Unknown };
    Kind kind = Kind::Unknown;
    QString processName;
    qint64 pid = 0;
};

// Sony 相机打开“访问验证”后，连接前要由用户核对的内容。密码不在这里，也不落盘。
struct CameraAccessPrompt {
    QString user;         // 上次用过的用户名，可能为空
    QString fingerprint;  // 相机出示的公钥指纹，形如 SHA256:…，与相机屏幕上的一致才可信
    QString keyType;
    bool changed = false;   // 这个地址以前确认过别的指纹
    bool rejected = false;  // 刚才的用户名或密码不对
};

struct CameraError {
    CameraErrorCode code = CameraErrorCode::None;
    QString detail;  // 诊断信息，不直接展示给用户
    std::optional<CameraDeviceHolder> holder = std::nullopt;
    std::optional<CameraAccessPrompt> access = std::nullopt;

    explicit operator bool() const noexcept { return code != CameraErrorCode::None; }
};

struct CameraPort {
    QString model;
    QString path;  // libgphoto2 端口，如 "usb:001,007"；重新插拔后会变
};

// 遥控拍摄的照片存到哪里。CameraMemory 时照片不进卡，电脑上的文件是唯一一份。
enum class CaptureTarget { MemoryCard, CameraMemory };

struct CameraInfo {
    QString manufacturer;
    QString model;
    QString serial;
    bool canPressShutter = false;
    bool canPreview = false;

    // 原件与清单按它隔离。由型号和序列号摘要组成，不含明文序列号，重新插拔不变。
    QString sourceId() const;
};

// 存储卡里的文件。导入从不删除它，失败可以随时重来。
struct CardPhoto {
    QString folder;
    QString name;
    quint64 size = 0;            // 0 表示相机没有报告
    qint64 modifiedEpochSec = 0;  // 0 表示相机没有报告
    bool imported = false;        // 列卡时本机已有它的原件（文件名、大小、时间都一致）
};

// 只在相机内存（SDRAM）里的拍摄结果。驱动取走它的同时相机就清掉了，没有第二次下载的机会。
struct MemoryCapture {
    QString folder;
    QString name;
    // 以下两项在整张收进 RAM 后由会话填入，崩溃后据此判断落盘的残片是否完整。
    quint64 size = 0;
    QString sha256;
};

using CapturedPhoto = std::variant<CardPhoto, MemoryCapture>;

struct ImportedOriginal {
    QString id;
    QString sourceId;
    QString path;
    QString cameraName;  // 相机给的文件名，只作元数据；不同照片可能同名
    QString sha256;
    quint64 size = 0;
    bool fromCameraMemory = false;
    bool reused = false;  // 这张照片之前已经导入过，path 指向已有的原件
};

struct CameraRecoveryReport {
    QVector<ImportedOriginal> recovered;  // 上次退出前已收全、这次补完落盘的照片
    QStringList damaged;                  // 只收到一半且相机里已经没有的照片，残片保留在这些路径
    int discarded = 0;                    // 清掉的半成品，原件仍在存储卡里
    int unreadableRecords = 0;            // 清单里读不懂的行，只增不减，仅供排查

    // 坏行会一直留在清单里，算进来的话以后每次启动都会误报“有残留”。
    bool isEmpty() const noexcept { return recovered.isEmpty() && damaged.isEmpty() && discarded == 0; }
};

struct CameraLiveViewFrame {
    QImage image;
    quint64 sequence = 0;
};

}  // namespace rawlab

Q_DECLARE_METATYPE(rawlab::CameraError)
Q_DECLARE_METATYPE(rawlab::CameraPort)
Q_DECLARE_METATYPE(rawlab::CardPhoto)
Q_DECLARE_METATYPE(rawlab::ImportedOriginal)
Q_DECLARE_METATYPE(rawlab::CameraRecoveryReport)

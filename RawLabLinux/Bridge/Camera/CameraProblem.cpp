#include "CameraProblem.h"

#include "../LocalizedText.h"

#include <algorithm>

namespace rawlab {
namespace {

QString tr(const char* key) { return localizedText(QString::fromUtf8(key)); }

CameraProblem claimedBy(const std::optional<CameraDeviceHolder>& holder) {
    const QString replug = tr("仍然不行时，拔下相机再插上，并忽略系统弹出的打开提示。");
    switch (holder ? holder->kind : CameraDeviceHolder::Kind::Unknown) {
        case CameraDeviceHolder::Kind::Gvfs:
            return {tr("相机正被桌面的文件管理器占用。"),
                    {tr("在文件管理器的侧边栏中弹出这台相机，然后重试。"),
                     tr("也可以在终端运行：{0}").replace(QStringLiteral("{0}"), QStringLiteral("gio mount -s gphoto2")), replug}};
        case CameraDeviceHolder::Kind::KioKamera:
            return {tr("相机正被桌面的文件管理器占用。"), {tr("关闭正在显示相机内容的 Dolphin 窗口，等几秒再重试。"), replug}};
        case CameraDeviceHolder::Kind::OtherProgram:
            return {tr("相机正被“{0}”占用。").replace(QStringLiteral("{0}"), holder->processName),
                    {tr("退出“{0}”（进程 {1}），然后重试。").replace(QStringLiteral("{0}"), holder->processName)
                         .replace(QStringLiteral("{1}"), QString::number(holder->pid)), replug}};
        case CameraDeviceHolder::Kind::Unknown: break;
    }
    return {tr("相机正被另一个程序占用。"), {tr("关闭其他正在使用相机的程序，例如文件管理器、darktable 或 digiKam，然后重试。"), replug}};
}

}  // namespace

CameraProblem describeNoCamera(bool wifi) {
    if (wifi) return describeCameraProblem({CameraErrorCode::NoCamera, {}}, true);
    return {tr("没有找到 USB 相机。"),
            {tr("用 USB 线连接相机并开机。"), tr("在相机菜单中把 USB 连接方式设为“电脑遥控”或 PTP/MTP，不要选“大容量存储”。"),
             tr("换一根能传数据的 USB 线，或换一个接口再试。")}};
}

CameraProblem describeCameraProblem(const CameraError& error, bool wifi) {
    switch (error.code) {
        case CameraErrorCode::None:
        case CameraErrorCode::Cancelled:
        case CameraErrorCode::AccessAuthRequired: return {};
        case CameraErrorCode::UnsupportedBuild:
            return {tr("此版本未包含 USB 相机支持。"), {tr("Sony 相机可以改用 Wi-Fi 导入。")}};
        case CameraErrorCode::LibraryMissing:
            return {tr("系统缺少 libgphoto2，暂时不能连接 USB 相机。"),
                    {tr("用系统的软件管理器安装 libgphoto2，然后重新查找相机。"), QStringLiteral("Debian / Ubuntu: sudo apt install libgphoto2-6"),
                     QStringLiteral("Fedora: sudo dnf install libgphoto2"), QStringLiteral("Arch: sudo pacman -S libgphoto2")}};
        case CameraErrorCode::LibraryIncompatible:
            return {tr("系统里的 libgphoto2 版本不兼容。"), {tr("用系统的软件管理器更新 libgphoto2，然后重新查找相机。")}};
        case CameraErrorCode::NoCamera:
            if (!wifi) return describeNoCamera(false);
            return {tr("没有连上相机。请保持相机唤醒，再试一次。"),
                    {tr("在系统 Wi-Fi 设置中加入相机显示的网络。没有互联网是正常的。"), tr("核对相机地址。相机自己开热点时，地址通常就是网关。"),
                     tr("关闭手机上正在连接相机的应用。相机同一时间只接受一个连接。")}};
        case CameraErrorCode::DeviceClaimed: return claimedBy(error.holder);
        case CameraErrorCode::NoPermission:
            return {tr("当前用户没有访问这台 USB 相机的权限。"),
                    {tr("安装系统的 libgphoto2 软件包，它自带所需的设备权限规则。"), tr("拔下相机再插上，让规则生效，然后重试。")}};
        case CameraErrorCode::ConnectionLost: return {tr("相机连接已断开。已保存的照片仍可查看。"), {}};
        case CameraErrorCode::CameraBusy:
        case CameraErrorCode::WrongState: return {tr("相机正忙，请稍后再试。"), {}};
        case CameraErrorCode::NotSupported:
            if (!wifi) return {tr("相机未提供这项功能，其他可用功能仍可使用。"), {}};
            return {tr("相机在当前连接方式下不能浏览卡内原件。"), {tr("在相机上改用“智能手机连接”，然后重新连接。")}};
        case CameraErrorCode::ShutterTimeout:
        case CameraErrorCode::ShotMayBeLost: return describeUnsavedShots({}, {error.code}, false);
        case CameraErrorCode::TransferIncomplete: return {tr("照片没有收完整，未保存。请重试。"), {}};
        case CameraErrorCode::StorageFull:
        case CameraErrorCode::StorageUnavailable:
            return {tr("无法保存导入记录或原件。请检查可用空间后重试。"), {tr("也可以换一个保存位置。")}};
        case CameraErrorCode::CapturePending: return {tr("还有一张照片没有保存，请先处理它。"), {}};
        case CameraErrorCode::SshClientMissing:
            return {tr("没有连上相机。请保持相机唤醒，再试一次。"),
                    {tr("如果相机打开了“访问验证”，还需要系统的 ssh 命令。请安装 OpenSSH 客户端后重试。"), tr("核对相机地址。相机自己开热点时，地址通常就是网关。")}};
        case CameraErrorCode::AddressNotAllowed: return {tr("请输入局域网内的相机 IP 地址，例如 192.168.122.1。"), {}};
        case CameraErrorCode::TooManyPhotos: return {tr("存储卡上的照片超过一次能列出的数量（10000 张）。"), {tr("请用读卡器导入，或换一张照片较少的存储卡。")}};
        case CameraErrorCode::CameraFault: break;
    }
    return {tr("相机返回了无法识别的数据。请重新连接后再试。"), {}};
}

CameraProblem describeUnsavedShots(const QStringList& names, const QVector<CameraErrorCode>& reasons, bool quitting) {
    const QString onCard = quitting ? tr("如果相机把它存进了存储卡，它还在卡上。下次打开 RawLab 后重新连接相机，就能从照片列表里导入。")
                                    : tr("如果相机把它存进了存储卡，它还在卡上。连接着相机时刷新照片列表，就能导入。");
    const bool onlyTimeouts = std::all_of(reasons.begin(), reasons.end(), [](CameraErrorCode code) { return code == CameraErrorCode::ShutterTimeout; });
    // 等不到照片多半是没合焦、根本没拍，不能说成照片丢了。
    if (onlyTimeouts) return {tr("快门已按下，但相机没有送来照片。"), {tr("检查相机是否完成对焦，存储卡是否还有空间。"), onCard}};
    CameraProblem problem{tr("有照片没有保存。"), {}};
    if (!names.isEmpty()) {
        // 可能一次攒下上百张，全列出来会把按钮挤出屏幕。
        constexpr qsizetype kShown = 5;
        QStringList shown = names.mid(0, kShown);
        if (names.size() > kShown) shown << localizedCount(QStringLiteral("另有 {0} 张"), static_cast<int>(names.size() - kShown));
        problem.steps << shown.join(QStringLiteral(" · "));
    }
    for (const CameraErrorCode code : reasons) {
        // 断线和等不到照片没有更多可说的，另有一张卡片说明连接断了。
        if (code != CameraErrorCode::ShotMayBeLost && code != CameraErrorCode::ConnectionLost) problem.steps << describeCameraProblem({code, {}}, false).title;
    }
    problem.steps << onCard << tr("如果只存在相机内存里，它可能已经丢失。");
    return problem;
}

}  // namespace rawlab

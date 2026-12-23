#include "GphotoUsbTransport.h"

#include "GphotoLibrary.h"
#include "UsbDeviceHolder.h"
#include "Workspace/WorkspaceFolderModel.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <utility>

namespace rawlab {
namespace {

bool isPhoto(const QString& name) { return QDir::match(WorkspaceFolderModel::supportedPhotoFilters(), name); }

// 用函数表里的释放函数管理 libgphoto2 对象。
template <typename T, typename Release>
class Handle {
public:
    explicit Handle(Release release) : release_(release) {}
    ~Handle() {
        if (value != nullptr) release_(value);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    T* value = nullptr;

private:
    Release release_;
};

GPContextFeedback cancelRequested(GPContext*, void* flag) {
    const auto* abort = static_cast<const std::atomic<bool>*>(flag);
    return abort->load(std::memory_order_acquire) ? GP_CONTEXT_FEEDBACK_CANCEL : GP_CONTEXT_FEEDBACK_OK;
}

int reportNoSize(void*, uint64_t*) { return GP_OK; }

int forwardToSink(void* sink, unsigned char* data, uint64_t* size) {
    (*static_cast<const CameraTransport::ByteSink*>(sink))(reinterpret_cast<const char*>(data), static_cast<size_t>(*size));
    return GP_OK;
}

}  // namespace

struct GphotoUsbTransport::Private {
    QByteArray soname;
    GphotoLibrary gp;
    GPContext* context = nullptr;
    CameraAbilitiesList* drivers = nullptr;
    Camera* camera = nullptr;
    int operations = 0;
    bool ptpDriver = false;
    QSet<QString> memoryShotsInStores;  // 本次连接收到的、被驱动挂在存储卡根目录下的内存拍摄
    QString deviceNode;       // 打开时确实存在的 /dev/bus/usb 节点，消失即已拔线
    QByteArray savedTarget;   // 连接前用户在 libgphoto2 里的 capturetarget 设置
    bool targetChanged = false;
    bool targetLeftOnDisk = false;
    std::optional<CapturedPhoto> readyCapture;

    CameraError prepare() {
        if (context != nullptr) return {};
        if (gp.gp_context_new == nullptr) {
            if (CameraError error = gp.load(soname.constData())) return error;
        }
        CameraAbilitiesList* list = nullptr;
        GPContext* fresh = gp.gp_context_new();
        if (fresh == nullptr || gp.gp_abilities_list_new(&list) < GP_OK || gp.gp_abilities_list_load(list, fresh) < GP_OK) {
            if (list != nullptr) gp.gp_abilities_list_free(list);
            if (fresh != nullptr) gp.gp_context_unref(fresh);
            return {CameraErrorCode::LibraryIncompatible, QStringLiteral("camera drivers could not be loaded"), {}};
        }
        drivers = list;
        context = fresh;
        return {};
    }

    CameraError errorFor(int code, const char* operation) const {
        CameraError error;
        switch (code) {
            case GP_ERROR_IO:
            case GP_ERROR_IO_INIT:
            case GP_ERROR_IO_READ:
            case GP_ERROR_IO_WRITE:
            case GP_ERROR_IO_UPDATE:
            case GP_ERROR_IO_USB_CLEAR_HALT:
            case GP_ERROR_IO_USB_FIND:
            case GP_ERROR_TIMEOUT: error.code = CameraErrorCode::ConnectionLost; break;
            case GP_ERROR_IO_USB_CLAIM:
            case GP_ERROR_IO_LOCK: error.code = CameraErrorCode::DeviceClaimed; break;
            case GP_ERROR_MODEL_NOT_FOUND:
            case GP_ERROR_UNKNOWN_PORT: error.code = CameraErrorCode::NoCamera; break;
            case GP_ERROR_CAMERA_BUSY: error.code = CameraErrorCode::CameraBusy; break;
            case GP_ERROR_NOT_SUPPORTED: error.code = CameraErrorCode::NotSupported; break;
            case GP_ERROR_CANCEL: error.code = CameraErrorCode::Cancelled; break;
            default: error.code = CameraErrorCode::CameraFault; break;
        }
        error.detail = QStringLiteral("%1: %2 (%3)")
            .arg(QLatin1String(operation), QString::fromUtf8(gp.gp_result_as_string(code))).arg(code);
        return error;
    }

    CameraError notConnected() const { return {CameraErrorCode::WrongState, QStringLiteral("camera is not open"), {}}; }

    CameraError portInfo(const QString& path, GPPortInfoList* ports, GPPortInfo* info) const {
        int code = gp.gp_port_info_list_load(ports);
        if (code >= GP_OK) code = gp.gp_port_info_list_lookup_path(ports, path.toUtf8().constData());
        if (code >= GP_OK) code = gp.gp_port_info_list_get_info(ports, code, info);
        return code < GP_OK ? errorFor(code, "find port") : CameraError{};
    }

    QByteArray setting(const char* id, const char* key) const {
        char value[1024] = {};
        return gp.gp_setting_get(const_cast<char*>(id), const_cast<char*>(key), value) < GP_OK ? QByteArray() : QByteArray(value);
    }

    void setSetting(const char* id, const char* key, QByteArray value) const {
        (void)gp.gp_setting_set(const_cast<char*>(id), const_cast<char*>(key), value.data());
    }

    // gp_setting_set 每次都把内存里的整份设置写进 ~/.gphoto/settings，库没有只改内存的办法。
    // 我们的改动只在本次连接内有效：留在文件里的话，崩溃后会被当成用户自己的选择，也会影响其他程序。
    // 所以改完立刻把文件放回原样，只剩这两步之间崩溃会留下痕迹。返回 false 表示没能放回。
    template <typename Change>
    static bool changeInMemoryOnly(Change change) {
        const QString path = QDir(QFile::decodeName(qgetenv("HOME"))).filePath(QStringLiteral(".gphoto/settings"));
        const bool existed = QFile::exists(path);
        QByteArray before;
        if (QFile file(path); existed) {
            if (!file.open(QIODevice::ReadOnly)) {
                change();
                return false;
            }
            before = file.readAll();
        }
        change();
        if (!existed) return QFile::remove(path) || !QFile::exists(path);
        QSaveFile original(path);
        return original.open(QIODevice::WriteOnly) && original.write(before) == before.size() && original.commit();
    }

    // Nikon、Canon、Panasonic 遥控拍摄时 libgphoto2 缺省只存相机内存，这里按用户的选择设定。
    void applyCaptureTarget(CaptureTarget target) {
        savedTarget = setting("ptp2", "capturetarget");
        if (savedTarget.isEmpty()) savedTarget = "sdram";
        const QByteArray wanted = target == CaptureTarget::MemoryCard ? "card" : "sdram";
        if (wanted == savedTarget) return;
        targetChanged = true;
        targetLeftOnDisk = !changeInMemoryOnly([&] {
            // 缺这一项时，libgphoto2 会在第一次缓存照片时补上缺省值并再次写盘，连同我们的改动一起。
            if (setting("libgphoto", "cached-images").isEmpty()) setSetting("libgphoto", "cached-images", "2");
            setSetting("ptp2", "capturetarget", wanted);
        });
    }

    void restoreCaptureTarget() {
        if (!targetChanged) return;
        const auto restore = [&] { setSetting("ptp2", "capturetarget", savedTarget); };
        if (targetLeftOnDisk) restore();
        else (void)changeInMemoryOnly(restore);
        targetChanged = false;
    }

    QString configText(const char* name) const {
        Handle<CameraWidget, decltype(gp.gp_widget_free)> widget(gp.gp_widget_free);
        if (gp.gp_camera_get_single_config(camera, name, &widget.value, context) < GP_OK) return {};
        CameraWidgetType type = GP_WIDGET_WINDOW;
        const char* text = nullptr;
        if (gp.gp_widget_get_type(widget.value, &type) < GP_OK || type != GP_WIDGET_TEXT ||
            gp.gp_widget_get_value(widget.value, &text) < GP_OK || text == nullptr) {
            return {};
        }
        return QString::fromUtf8(text).trimmed();
    }

    CardPhoto cardPhoto(const QString& folder, const QString& name) const {
        CardPhoto photo{folder, name, 0, 0};
        CameraFileInfo info{};
        if (gp.gp_camera_file_get_info(camera, folder.toUtf8().constData(), name.toUtf8().constData(), &info, context) >= GP_OK) {
            if ((info.file.fields & GP_FILE_INFO_SIZE) != 0) photo.size = info.file.size;
            if ((info.file.fields & GP_FILE_INFO_MTIME) != 0) photo.modifiedEpochSec = info.file.mtime;
        }
        return photo;
    }

    // ptp2 驱动把存储卡挂在 /store_xxxxxxxx 下，直接放在根目录的是刚从相机内存取出的文件。
    // 老款 Canon 的内存拍摄则放在 /store_xxxxxxxx/captNNNN.jpg，这个名字是驱动编的：
    // 相机自己存进卡里的文件都在 DCIM 的子目录下。
    // 误把卡里的照片归为 MemoryCapture 只是更保守：立即保存，失败时不放手。
    std::optional<CapturedPhoto> capturedPhoto(const CameraFilePath& path) {
        static const QRegularExpression canonShot(QStringLiteral("^/store_[0-9a-f]{8}/capt[0-9]{4,}\\.jpg$"));
        const QString folder = QString::fromUtf8(path.folder), name = QString::fromUtf8(path.name);
        if (folder == QLatin1String("/")) return MemoryCapture{folder, name, 0, {}};
        const QString fullPath = folder + QLatin1Char('/') + name;
        if (canonShot.match(fullPath).hasMatch()) {
            memoryShotsInStores.insert(fullPath);
            return MemoryCapture{folder, name, 0, {}};
        }
        if (!isPhoto(name)) return std::nullopt;
        return cardPhoto(folder, name);
    }

    bool unplugged() const { return !deviceNode.isEmpty() && !QFile::exists(deviceNode); }

    CameraError listFolder(const QString& folder, std::vector<CardPhoto>* photos, const std::atomic<bool>& cancel, int depth) {
        if (cancel.load(std::memory_order_acquire)) return {CameraErrorCode::Cancelled, {}, {}};
        Handle<CameraList, decltype(gp.gp_list_free)> names(gp.gp_list_free);
        if (gp.gp_list_new(&names.value) < GP_OK) return errorFor(GP_ERROR_NO_MEMORY, "list files");
        const QByteArray path = folder.toUtf8();
        int code = GP_OK;
        // ptp2 的根目录里没有真正的文件，只有已经收过的内存拍摄，而且多半已从驱动缓存里清掉，下载不到。
        // 其他驱动（老相机、disk:）的根目录可能就放着照片。
        const bool onlyMemoryShots = ptpDriver && folder == QLatin1String("/");
        if (!onlyMemoryShots) code = gp.gp_camera_folder_list_files(camera, path.constData(), names.value, context);
        if (code < GP_OK) return errorFor(code, "list files");
        for (int i = 0; i < gp.gp_list_count(names.value); ++i) {
            if (cancel.load(std::memory_order_acquire)) return {CameraErrorCode::Cancelled, {}, {}};
            const char* text = nullptr;
            if (gp.gp_list_get_name(names.value, i, &text) < GP_OK) continue;
            const QString name = QString::fromUtf8(text);
            if (isPhoto(name) && !memoryShotsInStores.contains(folder + QLatin1Char('/') + name)) {
                photos->push_back(cardPhoto(folder, name));
            }
        }
        code = gp.gp_camera_folder_list_folders(camera, path.constData(), names.value, context);
        if (code < GP_OK) return errorFor(code, "list folders");
        for (int i = 0; depth > 0 && i < gp.gp_list_count(names.value); ++i) {
            const char* name = nullptr;
            if (gp.gp_list_get_name(names.value, i, &name) < GP_OK) continue;
            const QString child = QDir(folder).filePath(QString::fromUtf8(name));
            if (CameraError error = listFolder(child, photos, cancel, depth - 1)) return error;
        }
        return {};
    }

    void closeCamera(bool initialized = true) {
        if (camera == nullptr) return;
        if (initialized) (void)gp.gp_camera_exit(camera, context);
        (void)gp.gp_camera_unref(camera);
        camera = nullptr;
        operations = 0;
        memoryShotsInStores.clear();
        deviceNode.clear();
        readyCapture.reset();
        restoreCaptureTarget();
    }
};

GphotoUsbTransport::GphotoUsbTransport(QByteArray soname) : d(std::make_unique<Private>()) { d->soname = std::move(soname); }

GphotoUsbTransport::~GphotoUsbTransport() {
    close();
    if (d->drivers != nullptr) d->gp.gp_abilities_list_free(d->drivers);
    if (d->context != nullptr) d->gp.gp_context_unref(d->context);
}

CameraError GphotoUsbTransport::enumerate(std::vector<CameraPort>* ports) {
    ports->clear();
    if (CameraError error = d->prepare()) return error;
    Handle<GPPortInfoList, decltype(d->gp.gp_port_info_list_free)> portList(d->gp.gp_port_info_list_free);
    Handle<CameraList, decltype(d->gp.gp_list_free)> found(d->gp.gp_list_free);
    int code = d->gp.gp_port_info_list_new(&portList.value);
    if (code >= GP_OK) code = d->gp.gp_port_info_list_load(portList.value);
    if (code >= GP_OK) code = d->gp.gp_list_new(&found.value);
    if (code >= GP_OK) code = d->gp.gp_abilities_list_detect(d->drivers, portList.value, found.value, d->context);
    if (code < GP_OK) return d->errorFor(code, "detect cameras");
    for (int i = 0; i < d->gp.gp_list_count(found.value); ++i) {
        const char* model = nullptr;
        const char* path = nullptr;
        if (d->gp.gp_list_get_name(found.value, i, &model) < GP_OK || d->gp.gp_list_get_value(found.value, i, &path) < GP_OK) continue;
        // 读卡器和 U 盘以 disk: 出现，它们已经挂载成普通文件夹，不需要走相机通道。
        if (std::strncmp(path, "usb:", 4) == 0) ports->push_back({QString::fromUtf8(model), QString::fromUtf8(path)});
    }
    return {};
}

CameraError GphotoUsbTransport::open(const CameraPort& port, CaptureTarget target, CameraInfo* info,
                                     std::shared_ptr<const std::atomic<bool>> abort) {
    close();
    // 驱动的初始化不能中断，只能在开始前看一眼。
    if (abort->load(std::memory_order_acquire)) return {CameraErrorCode::Cancelled, {}, {}};
    if (CameraError error = d->prepare()) return error;
    const GphotoLibrary& gp = d->gp;
    Handle<GPPortInfoList, decltype(gp.gp_port_info_list_free)> ports(gp.gp_port_info_list_free);
    if (gp.gp_port_info_list_new(&ports.value) < GP_OK) return d->errorFor(GP_ERROR_NO_MEMORY, "open");
    GPPortInfo portInfo{};
    if (CameraError error = d->portInfo(port.path, ports.value, &portInfo)) return error;

    CameraAbilities abilities{};
    const int driver = gp.gp_abilities_list_lookup_model(d->drivers, port.model.toUtf8().constData());
    int code = driver < GP_OK ? driver : gp.gp_abilities_list_get_abilities(d->drivers, driver, &abilities);
    if (code < GP_OK) return d->errorFor(code, "find driver");
    d->ptpDriver = std::strcmp(abilities.id, "PTP") == 0;
    if ((code = gp.gp_camera_new(&d->camera)) < GP_OK) return d->errorFor(code, "open");
    d->applyCaptureTarget(target);
    code = gp.gp_camera_set_abilities(d->camera, abilities);
    if (code >= GP_OK) code = gp.gp_camera_set_port_info(d->camera, portInfo);
    if (code >= GP_OK) code = gp.gp_camera_init(d->camera, d->context);
    const QString node = usbDeviceNode(port.path);
    if (code < GP_OK) {
        CameraError error = d->errorFor(code, "connect");
        d->closeCamera(false);
        if (error.code == CameraErrorCode::DeviceClaimed) {
            error.holder = findUsbDeviceHolder(node);
        } else if (error.code == CameraErrorCode::ConnectionLost && !node.isEmpty() &&
                   ::access(QFile::encodeName(node).constData(), R_OK | W_OK) != 0) {
            error.code = errno == EACCES ? CameraErrorCode::NoPermission : CameraErrorCode::NoCamera;
        }
        return error;
    }
    d->deviceNode = QFile::exists(node) ? node : QString();
    if (gp.gp_camera_get_abilities(d->camera, &abilities) >= GP_OK) d->operations = abilities.operations;
    info->manufacturer = d->configText("manufacturer");
    info->model = d->configText("cameramodel");
    if (info->model.isEmpty()) info->model = port.model;
    info->serial = d->configText("serialnumber");
    info->canPressShutter = (d->operations & (GP_OPERATION_CAPTURE_IMAGE | GP_OPERATION_TRIGGER_CAPTURE)) != 0;
    info->canPreview = (d->operations & GP_OPERATION_CAPTURE_PREVIEW) != 0;
    return {};
}

void GphotoUsbTransport::close() { d->closeCamera(); }

CameraError GphotoUsbTransport::listCard(std::vector<CardPhoto>* photos, const std::atomic<bool>& cancel) {
    photos->clear();
    if (d->camera == nullptr) return d->notConnected();
    constexpr int kMaxFolderDepth = 8;
    return d->listFolder(QStringLiteral("/"), photos, cancel, kMaxFolderDepth);
}

CameraError GphotoUsbTransport::readCard(const CardPhoto& photo, quint64 offset, char* buffer, size_t size) {
    if (d->camera == nullptr) return d->notConnected();
    uint64_t length = size;
    const int code = d->gp.gp_camera_file_read(
        d->camera, photo.folder.toUtf8().constData(), photo.name.toUtf8().constData(), GP_FILE_TYPE_NORMAL,
        offset, buffer, &length, d->context);
    if (code < GP_OK) return d->errorFor(code, "read");
    if (length != size) return {CameraErrorCode::TransferIncomplete, QStringLiteral("short read of %1").arg(photo.name), {}};
    return {};
}

CameraError GphotoUsbTransport::download(const CapturedPhoto& photo, const ByteSink& sink, const Progress&,
                                         const std::atomic<bool>& abort) {
    if (d->camera == nullptr) return d->notConnected();
    const GphotoLibrary& gp = d->gp;
    const auto [folder, name] = std::visit(
        [](const auto& p) { return std::make_pair(p.folder.toUtf8(), p.name.toUtf8()); }, photo);

    // 边收边交给 sink，不用 gp_file_new_from_fd：ptp2 分块下载和 disk 驱动都不检查写入结果，
    // 磁盘写满时会照样返回成功。sink 自己记录错误，字节数由 CameraImportStore 核对。
    CameraFileHandler handler{};
    handler.size = reportNoSize;
    handler.write = forwardToSink;
    Handle<CameraFile, decltype(gp.gp_file_unref)> file(gp.gp_file_unref);
    int code = gp.gp_file_new_from_handler(&file.value, &handler, const_cast<ByteSink*>(&sink));
    if (code < GP_OK) return d->errorFor(code, "download");
    gp.gp_context_set_cancel_func(d->context, cancelRequested, const_cast<std::atomic<bool>*>(&abort));
    code = gp.gp_camera_file_get(d->camera, folder.constData(), name.constData(), GP_FILE_TYPE_NORMAL, file.value, d->context);
    gp.gp_context_set_cancel_func(d->context, nullptr, nullptr);
    if (code < GP_OK) return d->errorFor(code, "download");
    // disk 驱动取消后仍返回成功。
    if (abort.load(std::memory_order_acquire)) return {CameraErrorCode::Cancelled, {}, {}};
    return {};
}

CameraError GphotoUsbTransport::cardPreview(const CardPhoto& photo, bool large, QByteArray* jpeg, const std::atomic<bool>& abort) {
    if (d->camera == nullptr) return d->notConnected();
    // 驱动只提供小缩略图。看大图时 JPEG 直接取原文件，RAW 仍用缩略图。
    constexpr quint64 kMaxPreviewBytes = 64ull << 20;
    const bool whole = large && photo.size <= kMaxPreviewBytes &&
        (photo.name.endsWith(QLatin1String(".jpg"), Qt::CaseInsensitive) || photo.name.endsWith(QLatin1String(".jpeg"), Qt::CaseInsensitive));
    const GphotoLibrary& gp = d->gp;
    Handle<CameraFile, decltype(gp.gp_file_unref)> file(gp.gp_file_unref);
    if (gp.gp_file_new(&file.value) < GP_OK) return d->errorFor(GP_ERROR_NO_MEMORY, "preview");
    gp.gp_context_set_cancel_func(d->context, cancelRequested, const_cast<std::atomic<bool>*>(&abort));
    int code = gp.gp_camera_file_get(d->camera, photo.folder.toUtf8().constData(), photo.name.toUtf8().constData(),
                                     whole ? GP_FILE_TYPE_NORMAL : GP_FILE_TYPE_PREVIEW, file.value, d->context);
    gp.gp_context_set_cancel_func(d->context, nullptr, nullptr);
    const char* data = nullptr;
    unsigned long size = 0;
    if (code >= GP_OK) code = gp.gp_file_get_data_and_size(file.value, &data, &size);
    if (code < GP_OK) return d->errorFor(code, "preview");
    *jpeg = QByteArray(data, static_cast<qsizetype>(size));
    return {};
}

CameraError GphotoUsbTransport::pressShutter() {
    if (d->camera == nullptr) return d->notConnected();
    if ((d->operations & GP_OPERATION_TRIGGER_CAPTURE) != 0) {
        const int code = d->gp.gp_camera_trigger_capture(d->camera, d->context);
        return code < GP_OK ? d->errorFor(code, "shutter") : CameraError{};
    }
    CameraFilePath path{};
    const int code = d->gp.gp_camera_capture(d->camera, GP_CAPTURE_IMAGE, &path, d->context);
    if (code < GP_OK) return d->errorFor(code, "shutter");
    d->readyCapture = d->capturedPhoto(path);
    return {};
}

CameraError GphotoUsbTransport::nextCapture(int timeoutMs, std::optional<CapturedPhoto>* photo) {
    photo->reset();
    if (d->camera == nullptr) return d->notConnected();
    if (d->readyCapture) {
        photo->swap(d->readyCapture);
        return {};
    }
    // 属性变化、“拍摄完成”等事件会夹在 RAW 和 JPEG 之间，跳过它们，返回空才表示真的没有照片在排队。
    // 设上限是防止相机不停上报时占住线程。
    constexpr int kMaxSkippedEvents = 32;
    QElapsedTimer elapsed;
    elapsed.start();
    int code = GP_OK;
    CameraEventType type = GP_EVENT_UNKNOWN;
    for (int i = 0; i < kMaxSkippedEvents && code >= GP_OK && type != GP_EVENT_TIMEOUT && !*photo; ++i) {
        void* data = nullptr;
        const int remaining = std::max(0, timeoutMs - static_cast<int>(elapsed.elapsed()));
        code = d->gp.gp_camera_wait_for_event(d->camera, remaining, &type, &data, d->context);
        if (code >= GP_OK && type == GP_EVENT_FILE_ADDED && data != nullptr) {
            *photo = d->capturedPhoto(*static_cast<const CameraFilePath*>(data));
        }
        std::free(data);
    }
    // 照片优先于断线：内存拍摄的数据已经在驱动缓存里，拔线后仍能取出。
    if (*photo) return {};
    if (d->unplugged()) return {CameraErrorCode::ConnectionLost, QStringLiteral("USB device is gone"), {}};
    return code < GP_OK ? d->errorFor(code, "wait for event") : CameraError{};
}

CameraError GphotoUsbTransport::previewFrame(QByteArray* jpeg) {
    if (d->camera == nullptr) return d->notConnected();
    Handle<CameraFile, decltype(d->gp.gp_file_unref)> file(d->gp.gp_file_unref);
    int code = d->gp.gp_file_new(&file.value);
    if (code >= GP_OK) code = d->gp.gp_camera_capture_preview(d->camera, file.value, d->context);
    const char* data = nullptr;
    unsigned long size = 0;
    if (code >= GP_OK) code = d->gp.gp_file_get_data_and_size(file.value, &data, &size);
    if (code < GP_OK) return d->errorFor(code, "live view");
    *jpeg = QByteArray(data, static_cast<qsizetype>(size));
    return {};
}

void GphotoUsbTransport::stopPreview() {
    if (d->camera == nullptr) return;
    // 放下反光镜并恢复机身屏幕。没有 viewfinder 开关的相机（如 Sony）取景不占用机身，无需处理。
    Handle<CameraWidget, decltype(d->gp.gp_widget_free)> widget(d->gp.gp_widget_free);
    if (d->gp.gp_camera_get_single_config(d->camera, "viewfinder", &widget.value, d->context) < GP_OK) return;
    const int off = 0;
    if (d->gp.gp_widget_set_value(widget.value, &off) < GP_OK) return;
    (void)d->gp.gp_camera_set_single_config(d->camera, "viewfinder", widget.value, d->context);
}

}  // namespace rawlab

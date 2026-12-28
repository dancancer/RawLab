#include "LinuxColorMonitor.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>
#include <cstdlib>

#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace rawlab {
namespace {

constexpr qint64 kMaxIccProfileBytes = 16LL * 1024LL * 1024LL;

QColorSpace namedQColorSpaceForExport(uint32_t cs) {
    switch (static_cast<sony2fuji_export_color_space>(cs)) {
        case SONY2FUJI_EXPORT_COLOR_DISPLAY_P3:
            return QColorSpace(QColorSpace::DisplayP3);
        case SONY2FUJI_EXPORT_COLOR_ADOBE_RGB:
            return QColorSpace(QColorSpace::AdobeRgb);
        case SONY2FUJI_EXPORT_COLOR_PROPHOTO_RGB:
            return QColorSpace(QColorSpace::ProPhotoRgb);
        case SONY2FUJI_EXPORT_COLOR_SRGB:
        default:
            return QColorSpace(QColorSpace::SRgb);
    }
}

QByteArray readX11RootIccAtom() {
#if defined(__linux__)
    void* handle = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (handle == nullptr) {
        return {};
    }
    struct DlCloser {
        void* h;
        ~DlCloser() { if (h) dlclose(h); }
    } dlGuard{handle};

    using XOpenDisplayFn = void* (*)(const char*);
    using XCloseDisplayFn = int (*)(void*);
    using XDefaultScreenFn = int (*)(void*);
    using XRootWindowFn = unsigned long (*)(void*, int);
    using XInternAtomFn = unsigned long (*)(void*, const char*, int);
    using XGetWindowPropertyFn = int (*)(
        void*, unsigned long, unsigned long, long, long, int, unsigned long,
        unsigned long*, int*, unsigned long*, unsigned long*, unsigned char**
    );
    using XFreeFn = int (*)(void*);

    auto openFn = reinterpret_cast<XOpenDisplayFn>(dlsym(handle, "XOpenDisplay"));
    auto closeFn = reinterpret_cast<XCloseDisplayFn>(dlsym(handle, "XCloseDisplay"));
    auto screenFn = reinterpret_cast<XDefaultScreenFn>(dlsym(handle, "XDefaultScreen"));
    auto rootFn = reinterpret_cast<XRootWindowFn>(dlsym(handle, "XRootWindow"));
    auto atomFn = reinterpret_cast<XInternAtomFn>(dlsym(handle, "XInternAtom"));
    auto propFn = reinterpret_cast<XGetWindowPropertyFn>(dlsym(handle, "XGetWindowProperty"));
    auto freeFn = reinterpret_cast<XFreeFn>(dlsym(handle, "XFree"));
    if (!openFn || !closeFn || !screenFn || !rootFn || !atomFn || !propFn || !freeFn) {
        return {};
    }

    void* dpy = openFn(nullptr);
    if (dpy == nullptr) {
        return {};
    }
    struct DpyCloser {
        void* d;
        XCloseDisplayFn fn;
        ~DpyCloser() { if (d && fn) fn(d); }
    } dpyGuard{dpy, closeFn};

    const unsigned long atom = atomFn(dpy, "_ICC_PROFILE", 1);
    if (atom == 0UL) {
        return {};
    }
    const unsigned long rootWin = rootFn(dpy, screenFn(dpy));
    unsigned long actualType = 0UL;
    int actualFormat = 0;
    unsigned long itemCount = 0UL;
    unsigned long bytesAfter = 0UL;
    unsigned char* rawData = nullptr;
    // 0L == AnyPropertyType, 1048576L == 4 MB in 32-bit words.
    const int st = propFn(
        dpy, rootWin, atom, 0L, 1048576L, 0, 0UL,
        &actualType, &actualFormat, &itemCount, &bytesAfter, &rawData
    );
    QByteArray out;
    if (st == 0 && rawData != nullptr && actualFormat == 8 && itemCount > 0UL && bytesAfter == 0UL) {
        out = QByteArray(reinterpret_cast<const char*>(rawData), static_cast<qsizetype>(itemCount));
    }
    if (rawData != nullptr) {
        freeFn(rawData);
    }
    return out;
#else
    return {};
#endif
}

QString detectProtocolName() {
    const QString plat = QGuiApplication::platformName();
    if (plat.contains(QStringLiteral("wayland"), Qt::CaseInsensitive)) {
        return QStringLiteral("Wayland");
    }
    if (plat.startsWith(QStringLiteral("xcb"), Qt::CaseInsensitive)) {
        return QStringLiteral("X11");
    }
    return QStringLiteral("Headless");
}

}  // namespace

QImage DisplayColorPipelineConfig::transformToDisplay(QImage src) const {
    if (src.isNull()) {
        return src;
    }
    if (src.format() != QImage::Format_RGBA8888) {
        src = src.convertToFormat(QImage::Format_RGBA8888);
    }
    if (renderedColorSpace.isValid()) {
        src.setColorSpace(renderedColorSpace);
    }
    if (needsProofTransform && customProofColorSpace.isValid()) {
        QImage proofed = src.convertedToColorSpace(customProofColorSpace);
        if (!proofed.isNull()) {
            src = std::move(proofed);
        }
    }
    if (needsMonitorTransform && monitorColorSpace.isValid()) {
        QImage mapped = src.convertedToColorSpace(monitorColorSpace);
        if (!mapped.isNull()) {
            src = std::move(mapped);
        }
    }
    if (src.format() != QImage::Format_RGBA8888) {
        src = src.convertToFormat(QImage::Format_RGBA8888);
    }
    return src;
}

QImage DisplayColorPipelineConfig::transformPreviewSrgbToDisplay(QImage src) const {
    if (src.isNull()) {
        return src;
    }
    if (src.format() != QImage::Format_RGBA8888) {
        src = src.convertToFormat(QImage::Format_RGBA8888);
    }
    src.setColorSpace(QColorSpace(QColorSpace::SRgb));
    if (needsProofTransform && customProofColorSpace.isValid()) {
        QImage proofed = src.convertedToColorSpace(customProofColorSpace);
        if (!proofed.isNull()) {
            src = std::move(proofed);
        }
    }
    if (monitorColorSpace.isValid() && src.colorSpace() != monitorColorSpace) {
        QImage mapped = src.convertedToColorSpace(monitorColorSpace);
        if (!mapped.isNull()) {
            src = std::move(mapped);
        }
    }
    if (src.format() != QImage::Format_RGBA8888) {
        src = src.convertToFormat(QImage::Format_RGBA8888);
    }
    return src;
}

LinuxColorMonitor::LinuxColorMonitor() {
    refreshSystemProfile();
}

void LinuxColorMonitor::setDataDir(const QString& dirPath) {
    if (dataDir_ == dirPath) {
        return;
    }
    dataDir_ = dirPath;
    loadPersistedPrefs();
}

void LinuxColorMonitor::refreshSystemProfile() {
    windowingProtocol_ = detectProtocolName();
    detectedColorSpace_ = QColorSpace(QColorSpace::SRgb);
    detectedProfileName_ = QStringLiteral("sRGB");
    detectedSourceKind_ = QStringLiteral("default");
    hasDetectedCustomIcc_ = false;

    if (const char* envIcc = std::getenv("RAWLAB_DISPLAY_ICC_PROFILE"); envIcc != nullptr && *envIcc != '\0') {
        QColorSpace cs;
        QString desc;
        if (loadIccProfileFile(QString::fromUtf8(envIcc), cs, desc, nullptr)) {
            detectedColorSpace_ = cs;
            detectedProfileName_ = desc;
            detectedSourceKind_ = QStringLiteral("env");
            hasDetectedCustomIcc_ = true;
            return;
        }
    }

    if (windowingProtocol_ == QStringLiteral("X11")) {
        const QByteArray iccBytes = readX11RootIccAtom();
        if (!iccBytes.isEmpty()) {
            const QColorSpace cs = QColorSpace::fromIccProfile(iccBytes);
            if (cs.isValid() && cs.colorModel() == QColorSpace::ColorModel::Rgb) {
                detectedColorSpace_ = cs;
                detectedProfileName_ = cs.description().trimmed().isEmpty()
                    ? QStringLiteral("X11 ICC")
                    : cs.description().trimmed();
                detectedSourceKind_ = QStringLiteral("x11_atom");
                hasDetectedCustomIcc_ = true;
                return;
            }
        }
    } else if (windowingProtocol_ == QStringLiteral("Wayland")) {
        detectedSourceKind_ = QStringLiteral("wayland_compositor");
    }
}

bool LinuxColorMonitor::loadIccProfileFile(
    const QString& path,
    QColorSpace& outColorSpace,
    QString& outDescription,
    QString* errorOut
) {
    const QString clean = QDir::cleanPath(path.trimmed());
    const QFileInfo fi(clean);
    if (clean.isEmpty() || !fi.exists() || !fi.isFile()) {
        if (errorOut) *errorOut = QStringLiteral("无法读取 ICC 配置文件");
        return false;
    }
    if (fi.size() <= 0 || fi.size() > kMaxIccProfileBytes) {
        if (errorOut) *errorOut = QStringLiteral("ICC 配置文件无效或体积超限");
        return false;
    }
    QFile f(clean);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("无法读取 ICC 配置文件");
        return false;
    }
    const QByteArray bytes = f.read(kMaxIccProfileBytes + 1);
    if (bytes.isEmpty() || bytes.size() > kMaxIccProfileBytes) {
        if (errorOut) *errorOut = QStringLiteral("ICC 配置文件无效或体积超限");
        return false;
    }
    const QColorSpace cs = QColorSpace::fromIccProfile(bytes);
    if (!cs.isValid() || cs.colorModel() != QColorSpace::ColorModel::Rgb) {
        if (errorOut) *errorOut = QStringLiteral("不支持的 ICC 配置文件（仅支持 RGB 配置文件）");
        return false;
    }
    outColorSpace = cs;
    const QString desc = cs.description().trimmed();
    outDescription = desc.isEmpty() ? fi.fileName() : desc;
    return true;
}

bool LinuxColorMonitor::setDisplayMode(DisplayProfileMode mode) {
    const int iv = std::clamp(static_cast<int>(mode), 0, 4);
    const auto next = static_cast<DisplayProfileMode>(iv);
    if (next == displayMode_) {
        return false;
    }
    displayMode_ = next;
    lastError_.clear();
    if (displayMode_ == DisplayProfileMode::AutoSystem) {
        refreshSystemProfile();
    }
    savePersistedPrefs();
    return true;
}

bool LinuxColorMonitor::loadCustomDisplayIcc(const QString& path, QString* errorOut) {
    QColorSpace cs;
    QString desc;
    QString err;
    if (!loadIccProfileFile(path, cs, desc, &err)) {
        lastError_ = err;
        if (errorOut) *errorOut = err;
        return false;
    }
    customDisplayIccPath_ = QDir::cleanPath(path.trimmed());
    customDisplayIccName_ = desc;
    customDisplayColorSpace_ = cs;
    displayMode_ = DisplayProfileMode::CustomIcc;
    lastError_.clear();
    savePersistedPrefs();
    return true;
}

void LinuxColorMonitor::setSoftProofEnabled(bool enabled) {
    softProofEnabled_ = enabled;
}

bool LinuxColorMonitor::setSoftProofGamut(SoftProofGamut gamut) {
    const int iv = std::clamp(static_cast<int>(gamut), 0, 4);
    const auto next = static_cast<SoftProofGamut>(iv);
    if (next == softProofGamut_) {
        return false;
    }
    softProofGamut_ = next;
    lastError_.clear();
    savePersistedPrefs();
    return true;
}

bool LinuxColorMonitor::loadCustomProofIcc(const QString& path, QString* errorOut) {
    QColorSpace cs;
    QString desc;
    QString err;
    if (!loadIccProfileFile(path, cs, desc, &err)) {
        lastError_ = err;
        if (errorOut) *errorOut = err;
        return false;
    }
    customProofIccPath_ = QDir::cleanPath(path.trimmed());
    customProofIccName_ = desc;
    customProofColorSpace_ = cs;
    softProofGamut_ = SoftProofGamut::CustomIcc;
    lastError_.clear();
    savePersistedPrefs();
    return true;
}

QString LinuxColorMonitor::activeDisplayLabel() const {
    switch (displayMode_) {
        case DisplayProfileMode::StandardSRgb: return QStringLiteral("sRGB");
        case DisplayProfileMode::DisplayP3: return QStringLiteral("Display P3");
        case DisplayProfileMode::AdobeRgb: return QStringLiteral("Adobe RGB");
        case DisplayProfileMode::CustomIcc:
            return customDisplayColorSpace_.isValid() ? customDisplayIccName_ : QStringLiteral("sRGB");
        case DisplayProfileMode::AutoSystem:
        default:
            return detectedProfileName_;
    }
}

QString LinuxColorMonitor::activeProofLabel() const {
    switch (softProofGamut_) {
        case SoftProofGamut::DisplayP3: return QStringLiteral("Display P3");
        case SoftProofGamut::AdobeRgb: return QStringLiteral("Adobe RGB (1998)");
        case SoftProofGamut::ProPhotoRgb: return QStringLiteral("ProPhoto RGB");
        case SoftProofGamut::CustomIcc:
            return customProofColorSpace_.isValid() ? customProofIccName_ : QStringLiteral("sRGB");
        case SoftProofGamut::SRgb:
        default:
            return QStringLiteral("sRGB");
    }
}

QColorSpace LinuxColorMonitor::resolveEffectiveMonitorColorSpace() const {
    switch (displayMode_) {
        case DisplayProfileMode::StandardSRgb:
            return QColorSpace(QColorSpace::SRgb);
        case DisplayProfileMode::DisplayP3:
            return QColorSpace(QColorSpace::DisplayP3);
        case DisplayProfileMode::AdobeRgb:
            return QColorSpace(QColorSpace::AdobeRgb);
        case DisplayProfileMode::CustomIcc:
            return customDisplayColorSpace_.isValid()
                ? customDisplayColorSpace_
                : QColorSpace(QColorSpace::SRgb);
        case DisplayProfileMode::AutoSystem:
        default:
            return (hasDetectedCustomIcc_ && detectedColorSpace_.isValid())
                ? detectedColorSpace_
                : QColorSpace(QColorSpace::SRgb);
    }
}

DisplayColorPipelineConfig LinuxColorMonitor::buildPipelineConfig() const {
    DisplayColorPipelineConfig cfg{};
    cfg.monitorColorSpace = resolveEffectiveMonitorColorSpace();

    if (softProofEnabled_) {
        if (softProofGamut_ == SoftProofGamut::CustomIcc && customProofColorSpace_.isValid()) {
            cfg.lutoolsExportColorSpace = static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_DISPLAY_P3);
            cfg.renderedColorSpace = QColorSpace(QColorSpace::DisplayP3);
            cfg.customProofColorSpace = customProofColorSpace_;
            cfg.needsProofTransform = true;
            cfg.needsMonitorTransform = (cfg.monitorColorSpace != cfg.customProofColorSpace);
        } else {
            const uint32_t proofCs = (softProofGamut_ == SoftProofGamut::CustomIcc)
                ? static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_SRGB)
                : static_cast<uint32_t>(softProofGamut_);
            cfg.lutoolsExportColorSpace = proofCs;
            cfg.renderedColorSpace = namedQColorSpaceForExport(proofCs);
            cfg.needsProofTransform = false;
            cfg.needsMonitorTransform = (cfg.monitorColorSpace != cfg.renderedColorSpace);
        }
        return cfg;
    }

    if (cfg.monitorColorSpace == QColorSpace(QColorSpace::SRgb)) {
        cfg.lutoolsExportColorSpace = static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_SRGB);
        cfg.renderedColorSpace = QColorSpace(QColorSpace::SRgb);
        cfg.needsMonitorTransform = false;
    } else if (cfg.monitorColorSpace == QColorSpace(QColorSpace::DisplayP3)) {
        cfg.lutoolsExportColorSpace = static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_DISPLAY_P3);
        cfg.renderedColorSpace = QColorSpace(QColorSpace::DisplayP3);
        cfg.needsMonitorTransform = false;
    } else if (cfg.monitorColorSpace == QColorSpace(QColorSpace::AdobeRgb)) {
        cfg.lutoolsExportColorSpace = static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_ADOBE_RGB);
        cfg.renderedColorSpace = QColorSpace(QColorSpace::AdobeRgb);
        cfg.needsMonitorTransform = false;
    } else {
        cfg.lutoolsExportColorSpace = static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_DISPLAY_P3);
        cfg.renderedColorSpace = QColorSpace(QColorSpace::DisplayP3);
        cfg.needsMonitorTransform = (cfg.monitorColorSpace != cfg.renderedColorSpace);
    }
    return cfg;
}

void LinuxColorMonitor::loadPersistedPrefs() {
    displayMode_ = DisplayProfileMode::AutoSystem;
    customDisplayIccPath_.clear();
    customDisplayIccName_.clear();
    customDisplayColorSpace_ = {};
    softProofEnabled_ = false;
    softProofGamut_ = SoftProofGamut::SRgb;
    customProofIccPath_.clear();
    customProofIccName_.clear();
    customProofColorSpace_ = {};
    lastError_.clear();

    if (dataDir_.isEmpty()) return;
    const QString path = QDir(dataDir_).filePath(QStringLiteral("display_color.json"));
    if (!QFileInfo::exists(path) || QFileInfo(path).isSymLink()) return;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return;
    const QJsonObject obj = doc.object();

    const int dm = std::clamp(obj.value(QStringLiteral("displayProfileMode")).toInt(0), 0, 4);
    const QString dispIcc = obj.value(QStringLiteral("customDisplayIccPath")).toString();
    if (!dispIcc.isEmpty()) {
        QColorSpace cs;
        QString desc;
        if (loadIccProfileFile(dispIcc, cs, desc, nullptr)) {
            customDisplayIccPath_ = dispIcc;
            customDisplayIccName_ = desc;
            customDisplayColorSpace_ = cs;
        }
    }
    displayMode_ = (dm == static_cast<int>(DisplayProfileMode::CustomIcc) && !customDisplayColorSpace_.isValid())
        ? DisplayProfileMode::AutoSystem
        : static_cast<DisplayProfileMode>(dm);

    const int pg = std::clamp(obj.value(QStringLiteral("softProofGamut")).toInt(0), 0, 4);
    const QString proofIcc = obj.value(QStringLiteral("customProofIccPath")).toString();
    if (!proofIcc.isEmpty()) {
        QColorSpace cs;
        QString desc;
        if (loadIccProfileFile(proofIcc, cs, desc, nullptr)) {
            customProofIccPath_ = proofIcc;
            customProofIccName_ = desc;
            customProofColorSpace_ = cs;
        }
    }
    softProofGamut_ = (pg == static_cast<int>(SoftProofGamut::CustomIcc) && !customProofColorSpace_.isValid())
        ? SoftProofGamut::SRgb
        : static_cast<SoftProofGamut>(pg);
}

void LinuxColorMonitor::savePersistedPrefs() const {
    if (dataDir_.isEmpty()) return;
    QDir().mkpath(dataDir_);
    const QString path = QDir(dataDir_).filePath(QStringLiteral("display_color.json"));
    if (QFileInfo(path).isSymLink()) return;

    QJsonObject obj;
    obj.insert(QStringLiteral("version"), 1);
    obj.insert(QStringLiteral("displayProfileMode"), static_cast<int>(displayMode_));
    obj.insert(QStringLiteral("customDisplayIccPath"), customDisplayIccPath_);
    obj.insert(QStringLiteral("softProofGamut"), static_cast<int>(softProofGamut_));
    obj.insert(QStringLiteral("customProofIccPath"), customProofIccPath_);

    QSaveFile sf(path);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    sf.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    (void)sf.commit();
}

}  // namespace rawlab

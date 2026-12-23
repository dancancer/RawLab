#include "GphotoLibrary.h"

#include <QVersionNumber>

#include <dlfcn.h>

namespace rawlab {
namespace {

// gp_camera_get_single_config 自 2.5.10 起提供；soname 6 覆盖整个 2.5 系列，结构体布局不变。
const QVersionNumber kMinimumVersion(2, 5, 10);
const QVersionNumber kUnsupportedVersion(2, 6);

}  // namespace

CameraError GphotoLibrary::load(const char* soname) {
    void* handle = ::dlopen(soname, RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) return {CameraErrorCode::LibraryMissing, QString::fromLocal8Bit(::dlerror()), {}};

    GphotoLibrary loaded;
    const char* missing = nullptr;
#define RAWLAB_GPHOTO_RESOLVE(name) \
    loaded.name = reinterpret_cast<decltype(&::name)>(::dlsym(handle, #name)); \
    if (loaded.name == nullptr) missing = #name;
    RAWLAB_GPHOTO_FUNCTIONS(RAWLAB_GPHOTO_RESOLVE)
#undef RAWLAB_GPHOTO_RESOLVE

    QString problem;
    if (missing != nullptr) {
        problem = QStringLiteral("missing symbol %1").arg(QLatin1String(missing));
    } else {
        const char** lines = loaded.gp_library_version(GP_VERSION_SHORT);
        const QString text = QString::fromLatin1(lines != nullptr && lines[0] != nullptr ? lines[0] : "");
        const QVersionNumber version = QVersionNumber::fromString(text);
        if (version < kMinimumVersion || version >= kUnsupportedVersion) {
            problem = QStringLiteral("unsupported version '%1'").arg(text);
        }
    }
    if (!problem.isEmpty()) {
        ::dlclose(handle);
        return {CameraErrorCode::LibraryIncompatible,
                QStringLiteral("%1: %2").arg(QLatin1String(soname), problem), {}};
    }
    *this = loaded;
    return {};
}

}  // namespace rawlab

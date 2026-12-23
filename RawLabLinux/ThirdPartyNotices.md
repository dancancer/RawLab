# Third-party components

RawLabLinux has no release package yet. This file lists what the development build
links, so packaging (Flatpak, see `docs/design/linux-desktop-plan.md`) starts from a
complete inventory.

- Qt 6.8.3 (https://www.qt.io/): QtCore, QtGui, QtQml, QtQmlMeta, QtQmlModels,
  QtQmlWorkerScript, QtQuick, QtNetwork, QtOpenGL and their platform plugins, used
  under `LGPL-3.0-only`. The app links the unmodified official binaries dynamically
  (`libQt6*.so.6`), so users can replace them with their own build of the same Qt
  version. Corresponding source:
  https://download.qt.io/archive/qt/6.8/6.8.3/single/qt-everywhere-src-6.8.3.tar.xz
  The official binaries also carry ICU 73 (`Unicode-3.0`); a package that ships them
  must include the Qt and ICU license texts from the Qt installation.
  Build-time tools (moc, rcc, qmlcachegen, qmltyperegistrar) run under the Qt GPL
  exception for generated code and are not redistributed.
  Modules offered only under GPL or a commercial license, such as QtCharts and
  QtDataVisualization, are not used.

- zlib (https://zlib.net/): loaded as a system library to unpack the AI model archive,
  used under the zlib License.
- `libsony2fuji.so` is RawLab's own core (`GPL-3.0-only` with the exceptions listed in
  `docs/reference/licensing.md`). The components built into it and the system
  libraries it loads on Linux (Lensfun, zlib, libgomp, EGL and GLES) keep the notices
  recorded there.

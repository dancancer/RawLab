# Third-party components

RawLabLinux has no public release package yet. This file lists what the development build
links. The AppImage from `Packaging/build-appimage.sh` also carries libgphoto2 and the
libraries that Qt, Lensfun and libgphoto2 load. Their licence texts must be added
before anyone outside the project receives it.

- Qt 6.11.3 (https://www.qt.io/): QtCore, QtGui, QtQml, QtQmlMeta, QtQmlModels,
  QtQmlWorkerScript, QtQuick, QtNetwork, QtOpenGL and their platform plugins, used
  under `LGPL-3.0-only`. The app links the unmodified official binaries dynamically
  (`libQt6*.so.6`), so users can replace them with their own build of the same Qt
  version. Corresponding source:
  https://download.qt.io/archive/qt/6.11/6.11.3/single/qt-everywhere-src-6.11.3.tar.xz
  The official binaries also carry ICU 73 (`Unicode-3.0`); a package that ships them
  must include the Qt and ICU license texts from the Qt installation.
  Build-time tools (moc, rcc, qmlcachegen, qmltyperegistrar) run under the Qt GPL
  exception for generated code and are not redistributed.
  Modules offered only under GPL or a commercial license, such as QtCharts and
  QtDataVisualization, are not used.

- zlib (https://zlib.net/): loaded as a system library to unpack the AI model archive,
  used under the zlib License.
- libgphoto2 2.5 (http://www.gphoto.org/): USB tethering and card import, used under
  `LGPL-2.1-or-later`. RawLab compiles against the distribution's headers and loads the
  distribution's `libgphoto2.so.6` at run time with `dlopen`; it is not linked and
  not modified, and RawLab starts without it. The AppImage carries the build machine's
  copy. Before public release it must add its license text, its corresponding source and those of the
  libraries it loads (libgphoto2_port, libusb, libexif, libltdl).

- ONNX Runtime 1.28.3 (https://github.com/microsoft/onnxruntime) and its WebGPU plugin
  0.2.1 (`onnxruntime-ep-webgpu`, which contains Dawn): run AI denoise on the GPU through
  Vulkan, used under the MIT License. An AppImage built with AI denoise carries the
  official Linux binaries, checked by SHA-256 in `Packaging/fetch-ai-runtime.sh`, and
  their license and third-party notice files in `usr/share/doc/rawlab`. Packaging only
  changes the library search path of the plugin. These versions do not contain the usage
  reporting to Microsoft that newer official builds turn on by default. The models are not
  included; users download them in the app under the terms in `docs/reference/licensing.md`.

- `libsony2fuji.so` is RawLab's own core (`GPL-3.0-only` with the exceptions listed in
  `docs/reference/licensing.md`). The components built into it and the system
  libraries it loads on Linux (Lensfun, zlib, libgomp, EGL and GLES) keep the notices
  recorded there.

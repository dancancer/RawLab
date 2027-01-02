# Installation

Download packages and [SHA-256 checksums](https://github.com/dancancer/RawLab/releases/download/v0.20.0/SHA256SUMS.txt) from the [latest release](https://github.com/dancancer/RawLab/releases/latest). See [changelog](../../CHANGELOG.md) and [0.20.0 release notes](../releases/v0.20/v0.20.0.md).

## Packages

| Platform | Package | Requirements |
| --- | --- | --- |
| Windows | [0.20.0 Setup](https://github.com/dancancer/RawLab/releases/download/v0.20.0/RawLab.Desktop-stable-Setup.exe), [portable ZIP](https://github.com/dancancer/RawLab/releases/download/v0.20.0/RawLab-Windows-0.20.0-x64.zip) | Windows 10/11 x64 |
| macOS Apple Silicon | [0.20.0 arm64 ZIP](https://github.com/dancancer/RawLab/releases/download/v0.20.0/RawLab-Mac-0.20.0-arm64.zip) | macOS 14+ (HDR requires macOS 15+) |
| macOS Intel | [0.20.0 x86_64 ZIP](https://github.com/dancancer/RawLab/releases/download/v0.20.0/RawLab-Mac-0.20.0-x86_64.zip) | macOS 14+ (HDR requires macOS 15+); no AI denoise |
| Android | [0.20.0 signed APK](https://github.com/dancancer/RawLab/releases/download/v0.20.0/RawLab-Android-0.20.0.apk) | Android 8+, ARM64 or x86_64 |
| iOS | [0.20.0 unsigned IPA](https://github.com/dancancer/RawLab/releases/download/v0.20.0/RawLab-iOS-0.20.0-unsigned.ipa) | iOS 18+; user signing/provisioning required |
| Linux beta | [0.20.0 AppImage](https://github.com/dancancer/RawLab/releases/download/v0.20.0/RawLab-Linux-0.20.0-x86_64.AppImage) | x86_64, glibc 2.39+: Ubuntu 24.04, Debian 13, Fedora 43 or later (from the next release: glibc 2.35+, adding Ubuntu 22.04, Linux Mint 21, and Debian 12); see [what is untested](#linux-beta) |

## Windows

- **Setup installer** (`RawLab.Desktop-stable-Setup.exe`): per-user install with signed manifest auto-updates (upgrading from `0.8.2` requires a manual install of `0.9.0+`).
- **Portable ZIP**: extract and run `RawLab.exe` from the full directory (manual updates only).
- Bundles .NET 8, runtime libraries, LUTs, ExifTool, and DirectML runtime. AI denoise weights download on demand in-app (`~249 MB`, noncommercial use only, requires hardware DirectML/D3D12 GPU); for offline or mirror installation see [AI model installation guide](ai-model-installation.md) ([简体中文](ai-model-installation.zh-CN.md)).
- Not Authenticode-signed: SmartScreen may require **More info → Run anyway**. Automatic update checks are on by default; install-on-quit is opt-in. Source builds: [Windows README](../../RawLabWindows/README.md).

## macOS

- Extract and move `RawLab Mac.app` to a user-writable folder (e.g. `/Applications`).
- Includes the `sony2fuji` CLI at `"/Applications/RawLab Mac.app/Contents/MacOS/sony2fuji"` (keep quotes around the path because of the space). Open the app once before you use it in Terminal.
- Self-signed with Sparkle EdDSA update signatures (not notarized): first launch may require **System Settings → Privacy & Security → Open Anyway**.
- Apple Silicon builds include Core ML AI denoise runtime with on-demand in-app weights (`~124 MB`, noncommercial use only; offline/mirror setup: [AI model installation guide](ai-model-installation.md) · [简体中文](ai-model-installation.zh-CN.md)). Intel builds omit AI denoise and lack physical Intel validation; see [release notes](../releases/v0.20/v0.20.0.md) and [macOS README](../../RawLabMac/README.md).

## Android

- Release-signed APK updates earlier release installs in place.
- Cannot overwrite a differently signed debug build: export unsaved work and uninstall the debug build first. See [Android README](../../RawLabAndroid/README.md).

## iOS

- The unsigned IPA is **not** directly installable and is not an App Store or TestFlight build. Re-sign the app and embedded framework using your own certificate and provisioning profile.
- Step-by-step guide (including AI agent workflow): [iPhone installation guide](ios-installation.md) ([简体中文](ios-installation.zh-CN.md)).
- Development builds of RawLab have been run on an iPhone 14 Pro Max only; an iPad and other iPhones have not been tested. Re-signing and installing the released IPA, and heat during long use, have not been verified. Source builds: [iOS build guide](../../lutools/platform/ios/README.md).

## Linux Beta

The Linux beta is first published with 0.19.0. Earlier releases have no Linux download.

- **Systems**: x86_64 only, with glibc 2.39 or newer. It has been started on Ubuntu 24.04 and 26.04, Debian 13, and Fedora 43. From the next release on, packages require glibc 2.35 or newer (also started on Ubuntu 22.04 and Debian 12, covering Linux Mint 21+).
- **Not tested**: the app window has been tried only with software rendering, not yet on a real graphics card. AI denoise, Select Subject, and Select Object have been tested only on one NVIDIA card (Tesla T10). Select Object has not been tried on a Wayland desktop. AMD graphics, Intel graphics, and computers with two graphics cards have not been tested. Camera import and tethering, over USB or Sony Wi-Fi, have not been tried with a real camera. Some features of the other desktop versions are missing; see the [list in the user manual](user-manual.md#linux-beta-differences).
- **Check the download**: put `SHA256SUMS.txt` from the same release next to the AppImage and run `sha256sum --check --ignore-missing SHA256SUMS.txt`. The AppImage line must end in `OK`.
- **Start**: run `chmod +x RawLab-Linux-*-x86_64.AppImage` once, then `./RawLab-Linux-*-x86_64.AppImage`.
- **If a message mentions FUSE**: install the `fuse3` package, or add `--appimage-extract-and-run` to the start command. The second way leaves about 450 MB of unpacked files in `/tmp`.
- **AI denoise**: models are not in the package and download on demand in-app (`~249 MB`, noncommercial use only). AI denoise, Select Subject, and Select Object stay off when the computer has two graphics cards, unless you choose one; see the [AI model installation guide](ai-model-installation.md#5-linux-beta).
- **Updates**: RawLab only shows a notice and never downloads or replaces itself. It automatically asks GitHub at most once in 24 hours. You can turn this off in **Help → About RawLab**.
- **Your data**: edits, presets, marks, and AI models are in `~/.local/share/RawLab/`. Caches are in `~/.cache/RawLab/` and `~/.cache/rawlab/`.
- **Application menu and removal**: see the [steps in the user manual](user-manual.md#linux-beta-x86_64).

## Source & Licenses

Releases include source, build instructions and, from 0.19.0 on, the pinned dependency sources. Original code is [GPL-3.0-only](../../LICENSE); third-party components and AI models retain their own licenses ([licensing](../reference/licensing.md)). RAW files and signing keys are never bundled.

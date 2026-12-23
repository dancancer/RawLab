# Installation

Download packages and [SHA-256 checksums](https://github.com/dancancer/RawLab/releases/download/v0.18.3/SHA256SUMS.txt) from the [latest release](https://github.com/dancancer/RawLab/releases/latest). See [changelog](../../CHANGELOG.md) and [0.18.3 release notes](../releases/v0.18/v0.18.3.md).

## Packages

| Platform | Package | Requirements |
| --- | --- | --- |
| Windows | [0.18.3 Setup](https://github.com/dancancer/RawLab/releases/download/v0.18.3/RawLab.Desktop-stable-Setup.exe), [portable ZIP](https://github.com/dancancer/RawLab/releases/download/v0.18.3/RawLab-Windows-0.18.3-x64.zip) | Windows 10/11 x64 |
| macOS Apple Silicon | [0.18.3 arm64 ZIP](https://github.com/dancancer/RawLab/releases/download/v0.18.3/RawLab-Mac-0.18.3-arm64.zip) | macOS 14+ (HDR requires macOS 15+) |
| macOS Intel | [0.18.3 x86_64 ZIP](https://github.com/dancancer/RawLab/releases/download/v0.18.3/RawLab-Mac-0.18.3-x86_64.zip) | macOS 14+ (HDR requires macOS 15+); no AI denoise |
| Android | [0.18.3 signed APK](https://github.com/dancancer/RawLab/releases/download/v0.18.3/RawLab-Android-0.18.3.apk) | Android 8+, ARM64 or x86_64 |
| iOS | [0.18.3 unsigned IPA](https://github.com/dancancer/RawLab/releases/download/v0.18.3/RawLab-iOS-0.18.3-unsigned.ipa) | iOS 18+; user signing/provisioning required |

## Windows

- **Setup installer** (`RawLab.Desktop-stable-Setup.exe`): per-user install with signed manifest auto-updates (upgrading from `0.8.2` requires a manual install of `0.9.0+`).
- **Portable ZIP**: extract and run `RawLab.exe` from the full directory (manual updates only).
- Bundles .NET 8, runtime libraries, LUTs, ExifTool, and DirectML runtime. AI denoise weights download on demand in-app (`~249 MB`, noncommercial use only, requires hardware DirectML/D3D12 GPU); for offline or mirror installation see [AI model installation guide](ai-model-installation.md) ([简体中文](ai-model-installation.zh-CN.md)).
- Not Authenticode-signed: SmartScreen may require **More info → Run anyway**. Automatic update checks are on by default; install-on-quit is opt-in. Source builds: [Windows README](../../RawLabWindows/README.md).

## macOS

- Extract and move `RawLab Mac.app` to a user-writable folder (e.g. `/Applications`).
- Self-signed with Sparkle EdDSA update signatures (not notarized): first launch may require **System Settings → Privacy & Security → Open Anyway**.
- Apple Silicon builds include Core ML AI denoise runtime with on-demand in-app weights (`~124 MB`, noncommercial use only; offline/mirror setup: [AI model installation guide](ai-model-installation.md) · [简体中文](ai-model-installation.zh-CN.md)). Intel builds omit AI denoise and lack physical Intel validation; see [release notes](../releases/v0.18/v0.18.3.md) and [macOS README](../../RawLabMac/README.md).

## Android

- Release-signed APK updates earlier release installs in place.
- Cannot overwrite a differently signed debug build: export unsaved work and uninstall the debug build first. See [Android README](../../RawLabAndroid/README.md).

## iOS

- The unsigned IPA is **not** directly installable and is not an App Store or TestFlight build. Re-sign the app and embedded framework using your own certificate and provisioning profile.
- Step-by-step guide (including AI agent workflow): [iPhone installation guide](ios-installation.md) ([简体中文](ios-installation.zh-CN.md)).
- Physical-device installation, memory, and thermal validation remain outstanding. Source builds: [iOS build guide](../../lutools/platform/ios/README.md).

## Source & Licenses

Releases include source, pinned dependency sources, and build instructions. Original code is [GPL-3.0-only](../../LICENSE); third-party components and AI models retain their own licenses ([licensing](../reference/licensing.md)). RAW files and signing keys are never bundled.

# Install RawLab on Your iPhone

[English](ios-installation.md) | [Simplified Chinese](ios-installation.zh-CN.md)

Requires a computer, a USB data cable, and your own Apple Account. **No jailbreak or paid developer membership needed.** Targets iOS 18+ (currently supported on iPhone).

RawLab ships an **unsigned IPA** (not an App Store or TestFlight build). Sign it on your computer before installing. See [installation guide](installation.md).

## Choose a Method

| Situation | Method |
| --- | --- |
| Windows or Mac, want released IPA | **Method 1 (Sideloadly)** — no source build |
| Mac + Xcode, prefer Apple tools or building from source | **Method 2 (Xcode)** |
| iPhone only (no computer) | Unsupported for the current package |

Free Apple Accounts **expire every 7 days** (max 3 sideloaded apps per device, 10 App IDs/week). Re-sign over the existing app using the **same Apple Account and Bundle ID** — never delete the app first or rotate Bundle IDs unnecessarily. See [Apple account limits](https://developer.apple.com/help/account/basics/about-your-developer-account).

## Method 1: Install the Release via Sideloadly

Sideloadly is a third-party desktop tool that signs IPAs with your Apple Account. Enter passwords, 2FA codes, and passcodes yourself — never share them with an AI agent.

1. **Download**: Get the `*iOS*unsigned.ipa` from [GitHub Releases](https://github.com/dancancer/RawLab/releases/tag/v0.20.0) and install [Sideloadly](https://sideloadly.io/) (no third-party mirrors or web signers). On Windows, Sideloadly requires the **web-download** versions of iTunes and iCloud, not Microsoft Store builds.
2. **Connect**: Plug in iPhone via USB, unlock, tap **Trust** if prompted, and select your iPhone in Sideloadly (not your Apple Silicon Mac).
3. **Sign & Install**: Drag the `.ipa` into Sideloadly, enter your Apple ID, keep default normal install mode, click **Start**, and complete 2FA. Do not modify minimum iOS version, inject plugins, or strip embedded frameworks.
4. **Enable Developer Mode**: On iPhone, open **Settings > Privacy & Security > Developer Mode**, enable, restart, and tap **Enable** ([Apple guide](https://developer.apple.com/documentation/xcode/enabling-developer-mode-on-a-device)). If the toggle is missing, start device pairing in Xcode or let Sideloadly begin installing a dev-signed app first.
5. **Trust & Launch**: Open RawLab. If **Untrusted Developer** appears, trust your signing account in **Settings > General > VPN & Device Management** ([Sideloadly FAQ](https://sideloadly.io/faq)). Verify the app stays open; optionally test importing and exporting one RAW photo.
6. **Renew Every 7 Days**: Re-install over the existing app with the same Apple Account and Bundle ID (export finished edits beforehand; Sideloadly's optional background auto-refresh requires your computer to stay reachable).

## Method 2: Build & Install From Source With Xcode (Mac Only)

Do **not** drag an unsigned IPA into Xcode; this builds from source.

1. Install full **Xcode 27.1+** (requires iOS 27.1+ SDK for iPhone Duo display; minimum deployment target remains **iOS 18.0**; Command Line Tools alone are insufficient).
2. Clone and build the core `xcframework` (`brew install cmake` if CMake is missing):

```bash
git clone https://github.com/dancancer/RawLab.git RawLab-source && cd RawLab-source
bash lutools/build.sh ios
bash lutools/platform/ios/verify-framework.sh
```

3. Run `open RawLab/RawLab.xcodeproj` and sign in at **Xcode > Settings > Apple Accounts**.
4. Under **RawLab target > Signing & Capabilities**, enable **Automatically manage signing**, pick your **Team** (`Personal Team` for free accounts), and set a unique **Bundle Identifier** (e.g. `com.yourname.rawlab`). Do not commit local signing changes.
5. Connect your iPhone via USB, select the **RawLab** scheme and your physical iPhone (not Simulator or `Any iOS Device`), enable **Developer Mode** on iPhone, and click **Run**.

**Sony Camera Wi-Fi Entitlements**: Default configurations leave **Code Signing Entitlements** empty so free Personal Teams can sign; join the camera hotspot manually in iOS Settings and tap **Connected, continue**. Paid teams with **Hotspot Configuration** + **Access Wi-Fi Information** enabled may set **Code Signing Entitlements** to `RawLab/RawLab/Resources/RawLab.entitlements` ([capabilities table](https://developer.apple.com/help/account/reference/supported-capabilities-ios)). See [iOS build guide](../../lutools/platform/ios/README.md) and [Apple device docs](https://developer.apple.com/documentation/xcode/running-your-app-on-simulated-or-physical-devices).

## Instructions for AI Agents

Act only when the user explicitly requests installation; pause whenever user input, passwords, 2FA, Trust, or Developer Mode confirmation is needed.

### Boundaries

- Confirm OS (Windows/macOS), target iPhone (iOS 18+), and Release vs. Source once.
- Never read/request passwords, 2FA, or passcodes; never buy memberships, use TestFlight/enterprise profiles, jailbreak, disable SIP/Gatekeeper, uninstall apps/certs unasked, switch/reset branches, or commit signing settings.

### Release Workflow (Sideloadly)

1. Download matching `RawLab-iOS-<ver>-unsigned.ipa` and `SHA256SUMS.txt` from Releases; verify SHA-256 (`shasum -a 256` on Mac, `Get-FileHash -Algorithm SHA256` in PowerShell) and abort on mismatch.
2. Operate Sideloadly via desktop UI (there is no `sideloadly install` CLI), handing control to the user for login/2FA and Developer Mode/Trust prompts.
3. Confirm RawLab opens on-device and record the Bundle ID for 7-day renewals (never echo full IDs/accounts in chat). If lacking UI access, report the verified IPA path and manual steps only.

### Source CLI Workflow (Mac)

If `xcode-select` points elsewhere, set `export DEVELOPER_DIR="/Applications/Xcode.app/Contents/Developer"`. Check SDKs and devices from repo root:

```bash
xcodebuild -version
bash scripts/ci/check-ios-sdk.sh
cmake --version
xcodebuild -list -project RawLab/RawLab.xcodeproj
xcodebuild -showdestinations -project RawLab/RawLab.xcodeproj -scheme RawLab
xcrun devicectl list devices
```

Export real values (no placeholders) and run each block strictly after exit code `0`:

```bash
: "${TEAM_ID:?Set confirmed Team ID}"
: "${BUNDLE_ID:?Set unique Bundle ID}"
: "${DEVICE_UDID:?Set physical iPhone destination ID}"
: "${DEVICE_ID:?Set devicectl device Identifier}"

bash lutools/build.sh ios
bash lutools/platform/ios/verify-framework.sh
```

```bash
xcodebuild \
  -project RawLab/RawLab.xcodeproj \
  -scheme RawLab \
  -configuration Release \
  -destination "platform=iOS,id=${DEVICE_UDID}" \
  -derivedDataPath build/ios-personal-install \
  -allowProvisioningUpdates \
  -allowProvisioningDeviceRegistration \
  DEVELOPMENT_TEAM="${TEAM_ID}" \
  PRODUCT_BUNDLE_IDENTIFIER="${BUNDLE_ID}" \
  CODE_SIGN_STYLE=Automatic \
  CODE_SIGNING_ALLOWED=YES \
  build
```

Verify signature, install `.app` (never unsigned IPA), and verify launch:

```bash
APP_PATH="$PWD/build/ios-personal-install/Build/Products/Release-iphoneos/RawLab.app"
test -d "$APP_PATH"
codesign --verify --deep --strict "$APP_PATH"
xcrun devicectl device install app --device "$DEVICE_ID" "$APP_PATH"
xcrun devicectl device info apps --device "$DEVICE_ID"
xcrun devicectl device process launch --device "$DEVICE_ID" "$BUNDLE_ID"
```

Report **build/signing, install, and first-screen launch** separately; simulator/unsigned builds do not prove physical-device install. Remind the user of the 7-day renewal window.

## Troubleshooting

| Problem | Fix |
| --- | --- |
| Tapping IPA on iPhone does nothing | Unsigned IPA cannot install directly; use Method 1 or Method 2 |
| Phone not detected | Unlock, tap Trust, use a USB data cable; check Windows iTunes/iCloud web builds |
| Developer Mode missing | Start installing a dev-signed app or pair in Xcode first |
| Stops opening after 7 days | Re-sign over the existing app with the same Apple Account & Bundle ID |
| Free account limit reached | Free accounts allow 10 App IDs, 3 devices, and 3 installed apps per device (7-day expiry); user decides whether to remove other apps |
| `sony2fuji.xcframework` missing | Run `bash lutools/build.sh ios && bash lutools/platform/ios/verify-framework.sh` |
| Xcode does not support phone iOS | Update Xcode/device support; do not lower minimum iOS version |
| TestFlight requested | Current package is unsigned; maintainer would need a separate TestFlight build |

Installation steps checked 2026-10-13. As of 0.19.0, development builds of RawLab have been run on an iPhone 14 Pro Max only; an iPad and other iPhones have not been tested. Re-signing and installing the released IPA, and heat during long use, have not been verified ([release limitations](../releases/v0.19/v0.19.0.md)).

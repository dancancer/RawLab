# 将 RawLab 安装到自己的 iPhone

[English](ios-installation.md) | [简体中文](ios-installation.zh-CN.md)

需要一台电脑、一根支持数据传输的 USB 线和自己的 Apple Account。**无需越狱或付费开发者账号。** 要求 iOS 18+，目前支持 iPhone。

RawLab 发布的是 **未签名 IPA**（非 App Store 或 TestFlight 构建），需先在电脑上签名后再安装。见[项目安装说明](installation.md)。

## 选择安装方式

| 你的情况 | 方式 |
| --- | --- |
| Windows 或 Mac，安装发布版 | **方法一（Sideloadly）** — 无需编译源码 |
| Mac + Xcode，不想用第三方工具或安装源码 | **方法二（Xcode）** |
| 只有 iPhone（无电脑） | 当前发布包不支持纯手机安装 |

免费账号签名 **7 天过期**（每台设备最多 3 个同类应用，每周 10 个 App ID）。续签时用**同一账号和同一 Bundle ID** 覆盖安装，切勿先卸载或频繁改 ID。见 [Apple 免费账号限制](https://developer.apple.com/help/account/basics/about-your-developer-account)。

## 方法一：用 Sideloadly 安装发布版

Sideloadly 为第三方工具，需在软件内登录 Apple Account。密码、验证码和锁屏密码务必由你亲自输入，勿发给 AI agent。

1. **下载**：在 [GitHub Releases](https://github.com/dancancer/RawLab/releases/tag/v0.20.0) 下载名称含 `iOS` 与 `unsigned.ipa` 的文件，并从 [Sideloadly 官网](https://sideloadly.io/)安装客户端（勿用不明镜像或网页签名）。Windows 需使用官网注明支持的**网页下载版** iTunes 与 iCloud，不可用 Microsoft Store 版。
2. **连接**：USB 连接并解锁 iPhone，若提示 **要信任此电脑吗** 请点击信任，并在 Sideloadly 设备栏选中你的 iPhone（勿误选 Apple Silicon Mac 本身）。
3. **签名安装**：拖入 `.ipa`，填写 Apple ID，保持默认普通安装模式并点击 `Start` 完成双重认证。勿改最低系统版本、注入插件或删除内嵌框架。
4. **开启开发者模式**：手机打开 **设置 > 隐私与安全性 > 开发者模式**，开启并重启后点击 **启用**（[Apple 说明](https://developer.apple.com/documentation/xcode/enabling-developer-mode-on-a-device)）。若看不到开关，先尝试安装开发签名应用或用 Xcode 配对设备。
5. **信任与启动**：打开 RawLab。仅在弹出 **未受信任的开发者** 时前往 **设置 > 通用 > VPN 与设备管理** 信任对应账号（[Sideloadly FAQ](https://sideloadly.io/faq)）。确认停留在主界面；可选导入一张测试 RAW 导出 JPEG 检验。
6. **七天续签**：先导出重要成片，不卸载直接用同账号和同 Bundle ID 覆盖安装（Sideloadly 自动刷新需电脑在线且可通过 USB/Wi-Fi 连通手机）。

## 方法二：用 Xcode 编译安装源码版（仅限 Mac）

**不是把未签名 IPA 拖进 Xcode**，本流程直接从源码编译。

1. 安装完整 **Xcode 27.1+**（源码构建需 iOS 27.1+ SDK 适配 iPhone Duo 全屏；最低支持设备系统仍为 **iOS 18.0**；仅 Command Line Tools 不够）。
2. 拉取源码并构建核心框架（缺少 CMake 且已有 Homebrew 时可运行 `brew install cmake`）：

```bash
git clone https://github.com/dancancer/RawLab.git RawLab-source && cd RawLab-source
bash lutools/build.sh ios
bash lutools/platform/ios/verify-framework.sh
```

3. 运行 `open RawLab/RawLab.xcodeproj`，在 **Xcode > Settings > Apple Accounts** 登录账号。
4. 进入 **RawLab target > Signing & Capabilities**，开启 `Automatically manage signing`，选自己的 **Team**（免费账号显示为 `Personal Team`），并设置唯一 **Bundle Identifier**（如 `com.yourname.rawlab`）。勿提交本机签名设置。
5. USB 连接 iPhone，顶部选择 **RawLab scheme 和真实 iPhone**（勿选模拟器或 `Any iOS Device`），确认手机开启开发者模式后点击运行。

**Sony 相机 Wi-Fi 权限配置**：默认配置将 **Code Signing Entitlements** 留空以适配免费 Personal Team；连接相机时先在 iOS Wi-Fi 设置加入相机热点，再回应用点击 **已连接，继续**。具备 **Hotspot Configuration** 与 **Access Wi-Fi Information** 权限的付费团队，可在 Build Settings 将对应配置的 **Code Signing Entitlements** 设为 `RawLab/RawLab/Resources/RawLab.entitlements`（[能力说明](https://developer.apple.com/help/account/reference/supported-capabilities-ios)）。详见 [iOS 构建指南](../../lutools/platform/ios/README.md)与 [Apple 真机运行文档](https://developer.apple.com/documentation/xcode/running-your-app-on-simulated-or-physical-devices)。

## 给 AI agent 的执行步骤

仅在用户明确要求安装时执行；遇到密码、验证码、锁屏密码、信任电脑或开发者模式确认时暂停等待用户。

### 边界条件

- 一次性确认电脑系统（Windows/macOS）、目标 iPhone（iOS 18+）及安装方式（发布版/源码版）。
- 不索取或记录密码/验证码；不购买会员、不传 TestFlight/企业描述文件、不越狱、不关 SIP/Gatekeeper、不擅自卸载应用/证书、不切换或重置分支、不提交签名配置。

### 发布版流程（Sideloadly）

1. 从 Releases 下载同版本的 `unsigned.ipa` 与 `SHA256SUMS.txt` 并校验 SHA-256（Mac 用 `shasum -a 256`，Windows 用 `Get-FileHash -Algorithm SHA256`），不匹配即终止。
2. 通过桌面 UI 操作 Sideloadly（无 `sideloadly install` CLI），认证与设备确认交由用户。
3. 核实手机端可停留主界面并记录实际 Bundle ID 供续签（不在聊天公布账号或完整设备 ID）。无界面工具时仅完成校验并给出文件位置与手动步骤。

### 源码命令行流程（Mac）

若默认工具链非 Xcode 27.1+，先执行 `export DEVELOPER_DIR="/Applications/Xcode.app/Contents/Developer"`。从仓库根目录检查环境与设备：

```bash
xcodebuild -version
bash scripts/ci/check-ios-sdk.sh
cmake --version
xcodebuild -list -project RawLab/RawLab.xcodeproj
xcodebuild -showdestinations -project RawLab/RawLab.xcodeproj -scheme RawLab
xcrun devicectl list devices
```

设置真实环境变量（勿传占位符），前一步退出码为 `0` 才继续：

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

验签、安装 `.app`（勿传 unsigned IPA）并核对启动：

```bash
APP_PATH="$PWD/build/ios-personal-install/Build/Products/Release-iphoneos/RawLab.app"
test -d "$APP_PATH"
codesign --verify --deep --strict "$APP_PATH"
xcrun devicectl device install app --device "$DEVICE_ID" "$APP_PATH"
xcrun devicectl device info apps --device "$DEVICE_ID"
xcrun devicectl device process launch --device "$DEVICE_ID" "$BUNDLE_ID"
```

分别报告 **构建/签名、安装、首次启动** 结果；模拟器或未签名构建不代表真机安装成功，并提醒 7 天续签限制。

## 常见问题

| 问题 | 处理方式 |
| --- | --- |
| 手机上点 IPA 无反应 | 未签名 IPA 不可直接安装，请用方法一或方法二 |
| 找不到手机 | 解锁并信任电脑，换 USB 数据线；Windows 检查官网版 iTunes/iCloud |
| 看不到开发者模式 | 先安装开发签名应用或用 Xcode 配对设备后再查设置 |
| 七天后打不开 | 用原账号与原 Bundle ID 覆盖续签，勿先删除应用 |
| 免费账号额度已满 | 最多 10 个 App ID、3 台设备、每设备 3 个应用（7 天过期）；由用户决定是否清理其他应用 |
| 找不到 `sony2fuji.xcframework` | 从仓库根目录执行 `bash lutools/build.sh ios && bash lutools/platform/ios/verify-framework.sh` |
| Xcode 不支持手机系统 | 更新 Xcode 与设备支持组件，勿降低最低 iOS 版本 |
| 想用 TestFlight | 当前非 TestFlight 构建，需维护者另行分发 |

安装步骤核对日期：2026-10-13。截至 0.19.0，RawLab 的开发版只在 iPhone 14 Pro Max 上实际运行过，iPad 和其他 iPhone 没有测过。发布的 IPA 重新签名后安装，以及长时间使用时的发热，都还没有验证（见[发布版限制](../releases/v0.19/v0.19.0.md)）。

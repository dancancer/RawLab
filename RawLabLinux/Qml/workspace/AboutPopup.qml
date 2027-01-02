import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "aboutPopup"

    required property var controller
    required property UpdateController updates
    property bool linkFailed: false

    function openReleasePage() {
        linkFailed = !Qt.openUrlExternally(updates.releaseUrl)
        if (linkFailed) open()
    }

    onClosed: linkFailed = false

    width: 360
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    padding: 18

    background: Rectangle {
        color: Theme.popupSurface
        border.width: 1
        border.color: Theme.outline
        radius: Theme.radiusPopup
    }

    contentItem: ColumnLayout {
        spacing: 8
        Text {
            text: root.controller.trKey("关于 RawLab")
            color: Theme.foreground
            font.pixelSize: Theme.titleSize
            font.weight: Font.DemiBold
        }
        Text {
            text: "RawLab Linux " + root.controller.appVersion
            color: Theme.accent
            font.family: "monospace"
            font.pixelSize: Theme.bodySize
        }
        Text {
            Layout.fillWidth: true
            text: "Qt 6.11 Quick (LGPL-3.0-only) · libsony2fuji C ABI"
            color: Theme.muted
            font.pixelSize: Theme.captionSize
            wrapMode: Text.WordWrap
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 4
            Layout.bottomMargin: 4
            implicitHeight: 1
            color: Theme.divider
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("自动检查更新")
                color: Theme.foreground
                font.pixelSize: Theme.bodySize
                wrapMode: Text.WordWrap
            }
            DarkSwitch {
                objectName: "updateAutomaticSwitch"
                checkedState: root.updates ? root.updates.automatic : false
                onToggled: if (root.updates) root.updates.automatic = checked
            }
        }
        Text {
            objectName: "updateStatusText"
            Layout.fillWidth: true
            text: {
                if (!root.updates) return ""
                switch (root.updates.status) {
                case UpdateController.Checking: return root.controller.trKey("正在检查更新…")
                case UpdateController.Current: return root.controller.trKey("未发现适用于 Linux 的新版本")
                case UpdateController.Available: return root.controller.trKey("RawLab {0} 已发布").replace("{0}", root.updates.availableVersion)
                case UpdateController.Failed: return root.controller.trKey("检查失败，请稍后重试或访问 GitHub 仓库")
                default: return root.controller.trKey("尚未检查更新")
                }
            }
            color: (root.updates && root.updates.status === UpdateController.Failed) ? "#ffb09b" : "#b1b1bc"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Flow {
            Layout.fillWidth: true
            spacing: 6
            AiActionButton {
                objectName: "updateDownloadButton"
                primary: true
                visible: root.updates !== null && root.updates.availableVersion.length > 0
                text: root.updates ? root.controller.trKey("前往下载 {0}").replace("{0}", root.updates.availableVersion) : ""
                onClicked: root.openReleasePage()
            }
            AiActionButton {
                objectName: "updateCheckButton"
                enabled: root.updates !== null && root.updates.status !== UpdateController.Checking
                text: root.controller.trKey("检查更新")
                onClicked: if (root.updates) root.updates.check(true)
            }
        }
        Text {
            objectName: "updateLinkFailedText"
            Layout.fillWidth: true
            visible: root.linkFailed
            text: root.controller.trKey("无法打开链接，请安装或启用浏览器。")
            color: "#ffb09b"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        AiActionButton {
            Layout.alignment: Qt.AlignRight
            text: root.controller.trKey("关闭")
            onClicked: root.close()
        }
    }
}

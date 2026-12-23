import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "aiDenoiseCard"

    required property var controller
    readonly property var ai: controller.ai
    readonly property bool modelBusy: ai.phase === AiDenoiseController.Downloading ||
                                      ai.phase === AiDenoiseController.Verifying ||
                                      ai.phase === AiDenoiseController.Installing
    signal manageModelRequested()

    implicitHeight: column.implicitHeight + 20
    radius: 6
    color: "#212124"
    border.width: 1
    border.color: ai.requested ? "#55f2ce48" : "#36363b"

    function activateIfVisible() {
        if (visible) ai.activate()
    }
    onVisibleChanged: activateIfVisible()
    Component.onCompleted: activateIfVisible()

    component Note: Text {
        Layout.fillWidth: true
        Layout.preferredWidth: 0
        color: "#a5a5b0"
        font.pixelSize: 11
        wrapMode: Text.Wrap
    }

    ColumnLayout {
        id: column
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 10
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            EditorIcon {
                Layout.preferredWidth: 14
                Layout.preferredHeight: 14
                kind: "Denoise"
                color: root.ai.requested ? "#f2ce48" : "#b1b1bc"
            }
            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("AI 降噪（实验）")
                color: root.ai.requested ? "#f2ce48" : "#eeeef2"
                font.pixelSize: 12
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }
            ToolbarIconButton {
                objectName: "aiManageModelButton"
                implicitWidth: 22
                implicitHeight: 22
                iconKind: "More"
                iconSize: 13
                visible: root.ai.phase !== AiDenoiseController.UnavailableBuild
                tooltipText: root.controller.trKey("AI 降噪模型管理")
                onClicked: root.manageModelRequested()
            }
            DarkSwitch {
                objectName: "aiDenoiseSwitch"
                checkedState: root.ai.requested
                enabled: root.ai.canStart || root.ai.requested
                onToggled: root.ai.setEnabled(checked)
            }
        }

        Note {
            objectName: "aiStatusText"
            text: root.ai.photoStatusText
            color: root.ai.failed ? "#ffb09b" : "#a5a5b0"
        }
        Note {
            objectName: "aiDetailText"
            visible: text.length > 0
            text: root.ai.detailText
            font.pixelSize: 10
        }

        AiProgressBar {
            objectName: "aiProgressBar"
            Layout.fillWidth: true
            visible: root.ai.working
            progress: root.ai.progress
        }

        Note {
            objectName: "aiLicenseNotice"
            visible: root.ai.canInstall
            text: root.controller.trKey("模型各自沿用上游许可（Ansel GPL-3.0、NAFNet MIT、DualDn 仅限非商业用途）。")
        }

        Flow {
            Layout.fillWidth: true
            spacing: 6
            visible: root.ai.canInstall || root.modelBusy || root.ai.canRetry ||
                     root.ai.phase === AiDenoiseController.Preparing

            AiActionButton {
                objectName: "aiDownloadButton"
                primary: true
                visible: root.ai.canInstall
                enabled: !root.controller.exporting
                text: root.controller.trKey(root.ai.failed ? "重试" : "下载模型")
                onClicked: root.ai.downloadModel()
            }
            AiActionButton {
                objectName: "aiLicenseButton"
                visible: root.ai.canInstall
                text: root.controller.trKey("查看许可")
                onClicked: root.manageModelRequested()
            }
            AiActionButton {
                objectName: "aiCancelModelButton"
                visible: root.modelBusy
                text: root.controller.trKey("取消")
                onClicked: root.ai.cancelModelTask()
            }
            AiActionButton {
                objectName: "aiRetryButton"
                primary: true
                visible: root.ai.canRetry
                text: root.controller.trKey("重试")
                onClicked: root.ai.retry()
            }
            AiActionButton {
                objectName: "aiCancelPrepareButton"
                visible: root.ai.phase === AiDenoiseController.Preparing
                text: root.controller.trKey("取消")
                onClicked: root.ai.cancelPrepare()
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.ai.canStart || root.ai.requested
            spacing: 4
            Text {
                text: root.controller.trKey("AI 降噪模式")
                color: "#b1b1bc"
                font.pixelSize: 11
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                enabled: root.ai.phase !== AiDenoiseController.Preparing && !root.controller.exporting
                opacity: enabled ? 1.0 : 0.45
                Repeater {
                    model: [
                        { quality: false, label: "标准（极速）" },
                        { quality: true, label: "极致细节" }
                    ]
                    delegate: AiActionButton {
                        required property var modelData
                        objectName: modelData.quality ? "aiModeQualityButton" : "aiModeFastButton"
                        Layout.fillWidth: true
                        leftPadding: 4
                        rightPadding: 4
                        opacity: 1.0
                        primary: root.ai.qualityMode === modelData.quality
                        text: root.controller.trKey(modelData.label)
                        onClicked: root.ai.setQualityMode(modelData.quality)
                    }
                }
            }
            Note {
                visible: root.ai.qualityMode
                text: root.controller.trKey("极致细节模式用于 Bayer RAW，速度较慢但细节更细腻；其他格式自动使用极速模型。")
            }
        }

        ParameterRow {
            objectName: "aiStrengthSliderRow"
            Layout.fillWidth: true
            visible: root.ai.active
            enabled: root.ai.applied
            label: root.controller.trKey("AI 降噪强度")
            value: root.ai.strength
            from: 0.0
            to: 100.0
            stepSize: 1.0
            defaultValue: 100.0
            decimals: 0
            unit: "%"
            onValueEdited: function(newValue, interactive) {
                root.ai.setStrength(newValue, interactive)
            }
        }

        Note {
            objectName: "aiTakeoverNotice"
            visible: root.ai.active
            text: root.controller.trKey(root.ai.applied
                ? "AI 已接管降噪，普通降噪参数会保留。白平衡变化需要重新处理。"
                : "普通降噪参数已保留，关闭 AI 降噪即可恢复。")
        }
        AiActionButton {
            objectName: "aiTurnOffButton"
            visible: root.ai.previewBlocked && root.ai.phase !== AiDenoiseController.Preparing
            text: root.controller.trKey("关闭 AI 降噪")
            onClicked: root.ai.setEnabled(false)
        }
    }
}

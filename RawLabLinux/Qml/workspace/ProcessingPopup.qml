import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "processingPopup"

    required property var controller
    signal jumpToDetailRequested()
    width: 280
    modal: true
    focus: true
    padding: 14
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    Overlay.modal: Rectangle { color: "transparent" }

    background: Rectangle {
        color: Theme.popupSurface
        border.width: 1
        border.color: Theme.outline
        radius: Theme.radiusPopup
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("照片处理")
                color: Theme.foreground
                font.pixelSize: Theme.bodySize
                font.weight: Font.DemiBold
            }
            Text {
                text: root.controller.processingSummaryText
                color: Theme.accent
                font.family: "monospace"
                font.pixelSize: Theme.captionSize
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.divider
        }

        // Processing version (v5 .. v1)
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 5

            Text {
                text: root.controller.trKey("处理版本")
                color: Theme.muted
                font.pixelSize: Theme.captionSize
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                Repeater {
                    model: [5, 4, 3, 2, 1]
                    delegate: FlatButton {
                        required property int modelData
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        compact: true
                        monospace: true
                        selected: root.controller.processingVersion === modelData
                        text: "v" + modelData
                        onClicked: root.controller.setProcessingVersion(modelData)
                    }
                }
            }
        }

        // Capture Sharpening / RAW Detail
        ColumnLayout {
            Layout.fillWidth: true
            visible: root.controller.supportsCaptureSharpening && root.controller.supportsRawFrontEndV4
            spacing: 4

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Text {
                    Layout.fillWidth: true
                    text: root.controller.trKey("捕获锐化")
                    color: Theme.foreground
                    font.pixelSize: Theme.bodySize
                }

                DarkSwitch {
                    objectName: "rawDetailSwitch"
                    checkedState: root.controller.captureSharpeningEnabled
                    onToggled: root.controller.setCaptureSharpeningEnabled(checked)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Text {
                    Layout.fillWidth: true
                    text: root.controller.captureSharpeningAutoCaption.length > 0
                          ? root.controller.captureSharpeningAutoCaption
                          : root.controller.trKey("在“细节”面板精细调整")
                    color: Theme.muted
                    font.pixelSize: Theme.captionSize
                    elide: Text.ElideRight
                }

                FlatButton {
                    objectName: "popupJumpToDetailButton"
                    compact: true
                    selected: true
                    implicitHeight: 24
                    text: root.controller.trKey("前往细节")
                    onClicked: root.jumpToDetailRequested()
                }
            }
        }

        // Exposure mode (RAW only)
        ColumnLayout {
            Layout.fillWidth: true
            visible: !root.controller.isRasterPhoto
            spacing: 5

            Text {
                text: root.controller.trKey("曝光基准")
                color: Theme.muted
                font.pixelSize: Theme.captionSize
            }

            DarkComboBox {
                id: expModeCombo
                objectName: "exposureModeCombo"
                compact: true
                Layout.fillWidth: true
                readonly property var modeOrder: [0, 3, 2, 1]
                function displayIndexForMode(mode) {
                    const idx = modeOrder.indexOf(mode)
                    return idx >= 0 ? idx : 1
                }
                model: [
                    root.controller.trKey("标准显影"),
                    root.controller.trKey("匹配内嵌预览"),
                    root.controller.trKey("传感器基准"),
                    root.controller.trKey("匹配内嵌预览（旧版）")
                ]
                Component.onCompleted: currentIndex = displayIndexForMode(root.controller.exposureMode)
                onActivated: function(index) {
                    root.controller.setExposureMode(index >= 0 && index < modeOrder.length ? modeOrder[index] : 3)
                }
                Connections {
                    target: root.controller
                    function onAdjustmentsChanged() {
                        const targetIndex = expModeCombo.displayIndexForMode(root.controller.exposureMode)
                        if (expModeCombo.currentIndex !== targetIndex) {
                            expModeCombo.currentIndex = targetIndex
                        }
                    }
                }
            }
        }

        // X3F mode (X3F RAW only)
        ColumnLayout {
            Layout.fillWidth: true
            visible: root.controller.isX3fPhoto
            spacing: 5

            Text {
                text: root.controller.trKey("X3F 模式")
                color: Theme.muted
                font.pixelSize: Theme.captionSize
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                FlatButton {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    selected: root.controller.x3fMode === 0
                    text: root.controller.trKey("传统")
                    onClicked: root.controller.setX3fMode(0)
                }

                FlatButton {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    compact: true
                    selected: root.controller.x3fMode === 1
                    text: root.controller.trKey("标准")
                    onClicked: root.controller.setX3fMode(1)
                }
            }
        }
    }
}

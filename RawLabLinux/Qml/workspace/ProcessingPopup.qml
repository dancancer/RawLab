import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "processingPopup"

    required property var controller
    width: 280
    modal: true
    focus: true
    padding: 14
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    Overlay.modal: Rectangle { color: "transparent" }

    background: Rectangle {
        color: "#292c32"
        border.width: 1
        border.color: "#444449"
        radius: 6
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("照片处理")
                color: "#eeeef2"
                font.pixelSize: 13
                font.weight: Font.DemiBold
            }
            Text {
                text: root.controller.processingSummaryText
                color: "#f2ce48"
                font.family: "monospace"
                font.pixelSize: 11
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: "#444449"
        }

        // Processing version (v4 .. v1)
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 5

            Text {
                text: root.controller.trKey("处理版本")
                color: "#b1b1bc"
                font.pixelSize: 11
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 4

                Repeater {
                    model: [4, 3, 2, 1]
                    delegate: Button {
                        required property int modelData
                        readonly property bool selected: root.controller.processingVersion === modelData
                        Layout.fillWidth: true
                        implicitHeight: 26
                        focusPolicy: Qt.NoFocus
                        onClicked: root.controller.setProcessingVersion(modelData)

                        contentItem: Text {
                            text: "v" + modelData
                            color: parent.selected ? "#252110" : "#eeeef2"
                            font.family: "monospace"
                            font.pixelSize: 11
                            font.weight: parent.selected ? Font.DemiBold : Font.Medium
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            radius: 4
                            color: parent.selected ? "#f2ce48" : (parent.hovered ? "#3a3c43" : "#212124")
                            border.width: 1
                            border.color: parent.selected ? "#f2ce48" : "#444449"
                        }
                    }
                }
            }
        }

        // RAW Detail (v4 + RAW only)
        RowLayout {
            Layout.fillWidth: true
            visible: !root.controller.isRasterPhoto && root.controller.processingVersion === 4
            spacing: 8

            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("RAW 细节")
                color: "#eeeef2"
                font.pixelSize: 12
            }

            Switch {
                objectName: "rawDetailSwitch"
                checked: root.controller.rawDetail
                focusPolicy: Qt.NoFocus
                onToggled: root.controller.setRawDetail(checked)
            }
        }

        // Exposure mode (RAW only)
        ColumnLayout {
            Layout.fillWidth: true
            visible: !root.controller.isRasterPhoto
            spacing: 5

            Text {
                text: root.controller.trKey("曝光基准")
                color: "#b1b1bc"
                font.pixelSize: 11
            }

            ComboBox {
                id: expModeCombo
                objectName: "exposureModeCombo"
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                focusPolicy: Qt.NoFocus
                model: [
                    root.controller.trKey("标准显影"),
                    root.controller.trKey("匹配内嵌预览"),
                    root.controller.trKey("传感器基准")
                ]
                Component.onCompleted: currentIndex = root.controller.exposureMode
                onActivated: function(index) {
                    root.controller.setExposureMode(index)
                }
                Connections {
                    target: root.controller
                    function onAdjustmentsChanged() {
                        if (expModeCombo.currentIndex !== root.controller.exposureMode) {
                            expModeCombo.currentIndex = root.controller.exposureMode
                        }
                    }
                }
                contentItem: Text {
                    leftPadding: 8
                    rightPadding: 22
                    text: expModeCombo.displayText
                    color: "#eeeef2"
                    font.pixelSize: 11
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                }
                background: Rectangle {
                    radius: 4
                    color: expModeCombo.hovered ? "#2a2b30" : "#212124"
                    border.width: 1
                    border.color: expModeCombo.popup.visible ? "#f2ce48" : "#444449"
                }
                delegate: ItemDelegate {
                    width: Math.max(0, expModeCombo.width - 8)
                    height: 28
                    highlighted: expModeCombo.highlightedIndex === index
                    contentItem: Text {
                        text: modelData
                        color: highlighted ? "#f2ce48" : "#eeeef2"
                        font.pixelSize: 11
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        color: highlighted ? "#41454d" : "transparent"
                    }
                }
                popup: Popup {
                    y: expModeCombo.height + 2
                    width: expModeCombo.width
                    padding: 4
                    contentItem: ListView {
                        clip: true
                        implicitHeight: contentHeight
                        model: expModeCombo.popup.visible ? expModeCombo.delegateModel : null
                        currentIndex: expModeCombo.highlightedIndex
                    }
                    background: Rectangle {
                        radius: 5
                        color: "#292c32"
                        border.width: 1
                        border.color: "#444449"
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
                color: "#b1b1bc"
                font.pixelSize: 11
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Button {
                    Layout.fillWidth: true
                    implicitHeight: 26
                    focusPolicy: Qt.NoFocus
                    readonly property bool selected: root.controller.x3fMode === 0
                    onClicked: root.controller.setX3fMode(0)
                    contentItem: Text {
                        text: root.controller.trKey("传统")
                        color: parent.selected ? "#252110" : "#eeeef2"
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.selected ? "#f2ce48" : "#212124"
                        border.width: 1
                        border.color: parent.selected ? "#f2ce48" : "#444449"
                    }
                }

                Button {
                    Layout.fillWidth: true
                    implicitHeight: 26
                    focusPolicy: Qt.NoFocus
                    readonly property bool selected: root.controller.x3fMode === 1
                    onClicked: root.controller.setX3fMode(1)
                    contentItem: Text {
                        text: root.controller.trKey("标准")
                        color: parent.selected ? "#252110" : "#eeeef2"
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.selected ? "#f2ce48" : "#212124"
                        border.width: 1
                        border.color: parent.selected ? "#f2ce48" : "#444449"
                    }
                }
            }
        }
    }
}

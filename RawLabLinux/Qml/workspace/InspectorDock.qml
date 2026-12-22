import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "inspectorDock"

    required property var controller
    property string activeGroup: "light"

    color: "#272729"
    clip: true

    readonly property var groups: [
        { id: "looks", labelKey: "外观", modified: false },
        { id: "light", labelKey: "光线", modified: root.controller.lightGroupModified },
        { id: "color", labelKey: "颜色", modified: root.controller.colorGroupModified },
        { id: "effects", labelKey: "效果", modified: false },
        { id: "detail", labelKey: "细节", modified: false },
        { id: "geometry", labelKey: "几何", modified: false }
    ]

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Inspector header
        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 34
            Layout.leftMargin: 10
            Layout.rightMargin: 6
            spacing: 4

            Text {
                Layout.fillWidth: true
                text: root.controller.trKey("调整栏")
                color: "#eeeef2"
                font.pixelSize: 12
                font.weight: Font.DemiBold
                verticalAlignment: Text.AlignVCenter
            }

            ToolbarIconButton {
                objectName: "resetAdjustmentsButton"
                implicitWidth: 28
                implicitHeight: 28
                iconKind: "Reset"
                iconSize: 16
                enabled: root.controller.hasPhoto && root.controller.hasModifiedAdjustments
                tooltipText: root.controller.trKey("重置调整")
                onClicked: root.controller.resetAdjustments()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: "#444449"
        }

        // 6 SDR group tabs
        Flow {
            Layout.fillWidth: true
            Layout.margins: 8
            spacing: 4

            Repeater {
                model: root.groups

                delegate: Button {
                    id: groupBtn
                    required property var modelData
                    readonly property bool isActive: root.activeGroup === modelData.id

                    implicitHeight: 27
                    leftPadding: 7
                    rightPadding: 7
                    hoverEnabled: true
                    focusPolicy: Qt.NoFocus
                    onClicked: root.activeGroup = modelData.id

                    contentItem: Row {
                        spacing: 4
                        anchors.centerIn: parent

                        Text {
                            text: root.controller.trKey(modelData.labelKey)
                            color: groupBtn.isActive ? "#f2ce48" : "#eeeef2"
                            font.pixelSize: 12
                            font.weight: groupBtn.isActive ? Font.DemiBold : Font.Medium
                            verticalAlignment: Text.AlignVCenter
                        }

                        Rectangle {
                            visible: modelData.modified
                            width: 4
                            height: 4
                            radius: 2
                            anchors.verticalCenter: parent.verticalCenter
                            color: "#f2ce48"
                        }
                    }

                    background: Rectangle {
                        radius: 4
                        color: groupBtn.isActive
                               ? "#21f2ce48"
                               : (groupBtn.hovered ? "#41454d" : "transparent")
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: "#444449"
        }

        // Scrollable adjustment tools
        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ColumnLayout {
                width: Math.max(0, root.width - 20)
                x: 10
                y: 10
                spacing: 12

                // Light group (live RFB1 parameters)
                ColumnLayout {
                    Layout.fillWidth: true
                    visible: root.activeGroup === "light"
                    spacing: 12

                    ParameterRow {
                        objectName: "exposureSliderRow"
                        Layout.fillWidth: true
                        enabled: root.controller.hasPhoto
                        iconKind: "Exposure"
                        label: root.controller.trKey("曝光")
                        value: root.controller.exposureEv
                        from: root.controller.exposureMinEv
                        to: root.controller.exposureMaxEv
                        stepSize: 0.05
                        defaultValue: 0.0
                        decimals: 2
                        unit: "EV"
                        onValueEdited: function(newValue, interactive) {
                            root.controller.setExposureEv(newValue, interactive)
                        }
                    }

                    ParameterRow {
                        objectName: "contrastSliderRow"
                        Layout.fillWidth: true
                        enabled: root.controller.hasPhoto
                        iconKind: "Contrast"
                        label: root.controller.trKey("对比度")
                        value: root.controller.contrast * 100.0
                        from: -100.0
                        to: 100.0
                        stepSize: 1.0
                        defaultValue: 0.0
                        decimals: 1
                        unit: "%"
                        onValueEdited: function(newValue, interactive) {
                            root.controller.setContrast(newValue / 100.0, interactive)
                        }
                    }

                    ParameterRow {
                        objectName: "highlightsSliderRow"
                        Layout.fillWidth: true
                        enabled: root.controller.hasPhoto
                        iconKind: "Highlights"
                        label: root.controller.trKey("高光")
                        value: root.controller.highlights * 100.0
                        from: -100.0
                        to: 100.0
                        stepSize: 1.0
                        defaultValue: 0.0
                        decimals: 1
                        unit: "%"
                        onValueEdited: function(newValue, interactive) {
                            root.controller.setHighlights(newValue / 100.0, interactive)
                        }
                    }

                    ParameterRow {
                        objectName: "shadowsSliderRow"
                        Layout.fillWidth: true
                        enabled: root.controller.hasPhoto
                        iconKind: "Shadows"
                        label: root.controller.trKey("阴影")
                        value: root.controller.shadows * 100.0
                        from: -100.0
                        to: 100.0
                        stepSize: 1.0
                        defaultValue: 0.0
                        decimals: 1
                        unit: "%"
                        onValueEdited: function(newValue, interactive) {
                            root.controller.setShadows(newValue / 100.0, interactive)
                        }
                    }
                }

                // Color group (live RFB1 saturation)
                ColumnLayout {
                    Layout.fillWidth: true
                    visible: root.activeGroup === "color"
                    spacing: 12

                    ParameterRow {
                        objectName: "saturationSliderRow"
                        Layout.fillWidth: true
                        enabled: root.controller.hasPhoto
                        iconKind: "Saturation"
                        label: root.controller.trKey("饱和度")
                        value: root.controller.saturation * 100.0
                        from: -100.0
                        to: 100.0
                        stepSize: 1.0
                        defaultValue: 0.0
                        decimals: 1
                        unit: "%"
                        onValueEdited: function(newValue, interactive) {
                            root.controller.setSaturation(newValue / 100.0, interactive)
                        }
                    }
                }

                // Other groups scheduled for P1-F
                Rectangle {
                    Layout.fillWidth: true
                    visible: root.activeGroup !== "light" && root.activeGroup !== "color"
                    implicitHeight: noticeText.implicitHeight + 20
                    radius: 5
                    color: "#212124"
                    border.width: 1
                    border.color: "#36363b"

                    Text {
                        id: noticeText
                        anchors.fill: parent
                        anchors.margins: 10
                        text: root.controller.trKey("中性")
                        color: "#b1b1bc"
                        font.pixelSize: 11
                        wrapMode: Text.WordWrap
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: "#444449"
        }

        // Bottom active look footer
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 44
            color: "#252528"

            Column {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                spacing: 2

                Text {
                    text: root.controller.trKey("当前外观")
                    color: "#b1b1bc"
                    font.pixelSize: 10
                }

                Text {
                    text: root.controller.trKey("中性")
                    color: "#eeeef2"
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    width: parent.width
                }
            }
        }
    }
}

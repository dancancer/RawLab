import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "colorGradingCard"

    required property var controller
    property int activeZone: 0   // 0=Shadows, 1=Midtones, 2=Highlights, 3=Global

    Layout.fillWidth: true
    implicitHeight: cardCol.implicitHeight + 20
    radius: 6
    color: "#22242a"
    border.width: 1
    border.color: "#383a42"
    clip: true

    readonly property var zoneMeta: [
        { idx: 0, key: "阴影" },
        { idx: 1, key: "中间调" },
        { idx: 2, key: "高光" },
        { idx: 3, key: "全局" }
    ]

    function wheelForZone(zoneIdx) {
        if (zoneIdx === 0) return root.controller.gradingShadows
        if (zoneIdx === 1) return root.controller.gradingMidtones
        if (zoneIdx === 2) return root.controller.gradingHighlights
        return root.controller.gradingGlobal
    }

    readonly property var activeWheel: wheelForZone(activeZone)

    ColumnLayout {
        id: cardCol
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 10
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            EditorIcon {
                kind: "ColorGrading"
                Layout.preferredWidth: 15
                Layout.preferredHeight: 15
                color: root.controller.colorGradingModified ? "#f2ce48" : "#c6c6d0"
            }

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("色彩分级")
                color: "#eeeef2"
                font.pixelSize: 12
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }

            Rectangle {
                visible: root.controller.colorGradingModified
                Layout.preferredWidth: 6
                Layout.preferredHeight: 6
                radius: 3
                color: "#f2ce48"
            }

            Button {
                objectName: "resetColorGradingButton"
                visible: root.controller.colorGradingModified
                enabled: root.controller.hasPhoto
                implicitHeight: 22
                leftPadding: 6
                rightPadding: 6
                focusPolicy: Qt.NoFocus
                onClicked: root.controller.resetColorGrading()

                contentItem: Text {
                    text: root.controller.trKey("重置")
                    color: "#d4d4de"
                    font.pixelSize: 10
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 4
                    color: parent.hovered ? "#3a3d46" : "#2c2e36"
                    border.width: 1
                    border.color: "#444750"
                }
            }
        }

        // 3-Way simultaneous interactive color wheels (Shadows / Midtones / Highlights)
        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Repeater {
                model: 3
                delegate: ColumnLayout {
                    required property int index
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    spacing: 3
                    readonly property var wState: root.wheelForZone(index)

                    ColorWheelItem {
                        objectName: "gradingMiniWheel_" + index
                        Layout.alignment: Qt.AlignHCenter
                        Layout.preferredWidth: 72
                        Layout.preferredHeight: 72
                        compact: true
                        hue: wState.hue || 0.0
                        saturation: wState.saturation || 0.0
                        selectedZone: root.activeZone === index
                        interactiveEnabled: root.controller.hasPhoto
                        onWheelClicked: root.activeZone = index
                        onWheelEdited: function(h, s, interactive) {
                            root.activeZone = index
                            root.controller.setGradingWheel(index, h, s, interactive)
                        }
                        onWheelResetRequested: root.controller.resetGradingWheel(index)
                    }

                    Text {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        text: root.controller.trKey(root.zoneMeta[index].key)
                        color: root.activeZone === index ? "#f2ce48" : "#b8b8c4"
                        font.pixelSize: 10
                        font.weight: root.activeZone === index ? Font.DemiBold : Font.Normal
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                    }
                }
            }
        }

        // 4-Zone selector pills (Shadows / Midtones / Highlights / Global)
        RowLayout {
            Layout.fillWidth: true
            spacing: 4

            Repeater {
                model: root.zoneMeta
                delegate: Button {
                    required property var modelData
                    objectName: "gradingZoneTab_" + modelData.idx
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    implicitHeight: 23
                    focusPolicy: Qt.NoFocus
                    readonly property bool selected: root.activeZone === modelData.idx
                    readonly property bool zoneMod: root.wheelForZone(modelData.idx).modified === true
                    onClicked: root.activeZone = modelData.idx

                    contentItem: RowLayout {
                        spacing: 3
                        Text {
                            Layout.fillWidth: true
                            Layout.preferredWidth: 0
                            text: root.controller.trKey(modelData.key)
                            color: selected ? "#252110" : "#d8d8e2"
                            font.pixelSize: 10
                            font.weight: selected ? Font.DemiBold : Font.Medium
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            elide: Text.ElideRight
                        }
                        Rectangle {
                            visible: zoneMod && !selected
                            Layout.preferredWidth: 4
                            Layout.preferredHeight: 4
                            radius: 2
                            color: "#f2ce48"
                        }
                    }
                    background: Rectangle {
                        radius: 4
                        color: selected ? "#f2ce48" : (parent.hovered ? "#343740" : "#1c1e24")
                        border.width: 1
                        border.color: selected ? "#f2ce48" : "#3c3e47"
                    }
                }
            }
        }

        // Dedicated Global wheel when Global zone is selected
        ColorWheelItem {
            objectName: "gradingGlobalWheel"
            visible: root.activeZone === 3
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 112
            Layout.preferredHeight: 112
            compact: false
            hue: root.controller.gradingGlobal.hue || 0.0
            saturation: root.controller.gradingGlobal.saturation || 0.0
            selectedZone: true
            interactiveEnabled: root.controller.hasPhoto
            onWheelEdited: function(h, s, interactive) {
                root.controller.setGradingWheel(3, h, s, interactive)
            }
            onWheelResetRequested: root.controller.resetGradingWheel(3)
        }

        // Fine sliders for the selected zone
        ParameterRow {
            objectName: "gradingHueSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            iconKind: "ColorGrading"
            label: root.controller.trKey("色相")
            value: root.activeWheel.hue || 0.0
            from: 0.0
            to: 359.0
            stepSize: 1.0
            defaultValue: 0.0
            decimals: 0
            unit: "°"
            onValueEdited: function(v, interactive) {
                root.controller.setGradingWheel(root.activeZone, v, root.activeWheel.saturation || 0.0, interactive)
            }
        }

        ParameterRow {
            objectName: "gradingSatSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            iconKind: "Saturation"
            label: root.controller.trKey("饱和度")
            value: root.activeWheel.saturation || 0.0
            from: 0.0
            to: 100.0
            stepSize: 1.0
            defaultValue: 0.0
            decimals: 1
            unit: "%"
            onValueEdited: function(v, interactive) {
                root.controller.setGradingWheel(root.activeZone, root.activeWheel.hue || 0.0, v, interactive)
            }
        }

        ParameterRow {
            objectName: "gradingLumSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            iconKind: "Exposure"
            label: root.controller.trKey("明度")
            value: root.activeWheel.luminance || 0.0
            from: -100.0
            to: 100.0
            stepSize: 1.0
            defaultValue: 0.0
            decimals: 1
            unit: "%"
            onValueEdited: function(v, interactive) {
                root.controller.setGradingWheelLuminance(root.activeZone, v, interactive)
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: "#333640"
        }

        // Blending & Balance
        ParameterRow {
            objectName: "gradingBlendingSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            iconKind: "ColorGrading"
            label: root.controller.trKey("混合")
            value: root.controller.gradingBlending
            from: 0.0
            to: 100.0
            stepSize: 1.0
            defaultValue: 50.0
            decimals: 1
            unit: "%"
            onValueEdited: function(v, interactive) {
                root.controller.setGradingBlending(v, interactive)
            }
        }

        ParameterRow {
            objectName: "gradingBalanceSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            iconKind: "ColorGrading"
            label: root.controller.trKey("平衡")
            value: root.controller.gradingBalance
            from: -100.0
            to: 100.0
            stepSize: 1.0
            defaultValue: 0.0
            decimals: 1
            unit: ""
            onValueEdited: function(v, interactive) {
                root.controller.setGradingBalance(v, interactive)
            }
        }
    }
}

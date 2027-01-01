import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 无外框颜色分级编辑区（承载在 ColorPanel 的“颜色分级”分区内）。
ColumnLayout {
    id: root
    objectName: "colorGradingCard"

    required property var controller
    property int activeZone: 0   // 0=Shadows, 1=Midtones, 2=Highlights, 3=Global
    spacing: 8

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
                    color: root.activeZone === index ? Theme.accent : Theme.muted
                    font.pixelSize: Theme.captionSize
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
                implicitHeight: Theme.compactHeight
                hoverEnabled: true
                focusPolicy: Qt.NoFocus
                readonly property bool selected: root.activeZone === modelData.idx
                readonly property bool zoneMod: root.wheelForZone(modelData.idx).modified === true
                onClicked: root.activeZone = modelData.idx

                contentItem: Row {
                    anchors.centerIn: parent
                    spacing: 3
                    Text {
                        text: root.controller.trKey(modelData.key)
                        color: selected ? Theme.accent : Theme.foreground
                        font.pixelSize: Theme.captionSize
                        font.weight: selected ? Font.DemiBold : Font.Normal
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Rectangle {
                        visible: zoneMod && !selected
                        width: 4
                        height: 4
                        radius: 2
                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.accent
                    }
                }
                background: Rectangle {
                    radius: Theme.radiusControl
                    color: parent.down
                           ? Theme.pressedSurface
                           : (selected
                              ? Theme.selectedSurface
                              : (parent.hovered ? Theme.hoverSurface : Theme.raisedSurface))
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
        label: root.controller.trKey("色相")
        value: root.activeWheel.hue || 0.0
        from: 0.0; to: 359.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: "°"
        onValueEdited: function(v, interactive) {
            root.controller.setGradingWheel(root.activeZone, v, root.activeWheel.saturation || 0.0, interactive)
        }
    }

    ParameterRow {
        objectName: "gradingSatSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        label: root.controller.trKey("饱和度")
        value: root.activeWheel.saturation || 0.0
        from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 1; unit: "%"
        onValueEdited: function(v, interactive) {
            root.controller.setGradingWheel(root.activeZone, root.activeWheel.hue || 0.0, v, interactive)
        }
    }

    ParameterRow {
        objectName: "gradingLumSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        label: root.controller.trKey("明度")
        value: root.activeWheel.luminance || 0.0
        from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 1; unit: "%"
        onValueEdited: function(v, interactive) {
            root.controller.setGradingWheelLuminance(root.activeZone, v, interactive)
        }
    }

    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: 1
        color: Theme.divider
    }

    // Blending & Balance
    ParameterRow {
        objectName: "gradingBlendingSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        label: root.controller.trKey("混合")
        value: root.controller.gradingBlending
        from: 0.0; to: 100.0; stepSize: 1.0; defaultValue: 50.0; decimals: 1; unit: "%"
        onValueEdited: function(v, interactive) {
            root.controller.setGradingBlending(v, interactive)
        }
    }

    ParameterRow {
        objectName: "gradingBalanceSliderRow"
        Layout.fillWidth: true
        enabled: root.controller.hasPhoto
        label: root.controller.trKey("平衡")
        value: root.controller.gradingBalance
        from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 1; unit: ""
        onValueEdited: function(v, interactive) {
            root.controller.setGradingBalance(v, interactive)
        }
    }
}

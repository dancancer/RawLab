import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 无外框 HSL 混色编辑区（承载在 ColorPanel 的“HSL”分区内），复用统一的可直接输入 ParameterRow。
ColumnLayout {
    id: hslCard
    objectName: "hslMixerCard"

    required property var controller
    property int activeTab: 0         // 0=Hue, 1=Saturation, 2=Lightness, 3=ByColor
    property int selectedChannel: 0   // 0..7
    readonly property var activeAxisValues: controller
        ? (activeTab === 0
           ? controller.hslHueValues
           : (activeTab === 1 ? controller.hslSaturationValues : controller.hslLightnessValues))
        : []
    spacing: 8

    readonly property var channels: [
        { idx: 0, key: "红",   swatch: "#e5484d" },
        { idx: 1, key: "橙",   swatch: "#f76b15" },
        { idx: 2, key: "黄",   swatch: "#e5c100" },
        { idx: 3, key: "绿",   swatch: "#46a758" },
        { idx: 4, key: "浅绿", swatch: "#00b4d8" },
        { idx: 5, key: "蓝",   swatch: "#3e7bfa" },
        { idx: 6, key: "紫",   swatch: "#8e5bf6" },
        { idx: 7, key: "洋红", swatch: "#e93d82" }
    ]

    readonly property var tabMeta: [
        { idx: 0, key: "色相" },
        { idx: 1, key: "饱和度" },
        { idx: 2, key: "明度" },
        { idx: 3, key: "单色" }
    ]

    // Axis tabs
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Repeater {
            model: hslCard.tabMeta
            delegate: Button {
                required property var modelData
                objectName: "hslTabButton_" + modelData.idx
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                implicitHeight: Theme.compactHeight
                hoverEnabled: true
                focusPolicy: Qt.NoFocus
                readonly property bool selected: hslCard.activeTab === modelData.idx
                readonly property bool axisMod: {
                    const _ = hslCard.controller.hslModified
                    return modelData.idx < 3 && hslCard.controller.hslAxisModified(modelData.idx)
                }
                onClicked: {
                    ParameterInputGuard.cancelAll()
                    hslCard.activeTab = modelData.idx
                }

                contentItem: Row {
                    anchors.centerIn: parent
                    spacing: 3
                    Text {
                        text: hslCard.controller.trKey(modelData.key)
                        color: selected ? Theme.accent : Theme.foreground
                        font.pixelSize: Theme.captionSize
                        font.weight: selected ? Font.DemiBold : Font.Normal
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Rectangle {
                        visible: axisMod && !selected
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

    // 8-channel view for selected axis (Hue / Saturation / Lightness)
    ColumnLayout {
        Layout.fillWidth: true
        visible: hslCard.activeTab < 3
        spacing: 6

        Repeater {
            model: hslCard.channels
            delegate: ParameterRow {
                required property var modelData
                objectName: "hslAxisChannelRow_" + modelData.idx
                Layout.fillWidth: true
                enabled: hslCard.controller.hasPhoto
                swatchColor: modelData.swatch
                label: hslCard.controller.trKey(modelData.key)
                from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
                value: (hslCard && hslCard.activeAxisValues && modelData.idx < hslCard.activeAxisValues.length)
                    ? hslCard.activeAxisValues[modelData.idx]
                    : 0.0
                onValueEdited: function(v, interactive) {
                    hslCard.controller.setHslValue(hslCard.activeTab, modelData.idx, v, interactive)
                }
            }
        }
    }

    // Single-color swatch selector view
    ColumnLayout {
        Layout.fillWidth: true
        visible: hslCard.activeTab === 3
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 4

            Repeater {
                model: hslCard.channels
                delegate: Item {
                    required property var modelData
                    Layout.fillWidth: true
                    implicitHeight: 28
                    readonly property bool selected: hslCard.selectedChannel === modelData.idx
                    readonly property bool mod: {
                        const _ = hslCard.controller.hslModified
                        return hslCard.controller.hslChannelModified(modelData.idx)
                    }

                    Rectangle {
                        width: 20
                        height: 20
                        radius: 10
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.top: parent.top
                        color: modelData.swatch
                        border.width: selected ? 2 : 1
                        border.color: selected ? Theme.accent : Theme.canvasSurface

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                ParameterInputGuard.cancelAll()
                                hslCard.selectedChannel = modelData.idx
                            }
                        }
                    }

                    Rectangle {
                        visible: mod
                        width: 4
                        height: 4
                        radius: 2
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.bottom: parent.bottom
                        color: Theme.accent
                    }
                }
            }
        }

        ParameterRow {
            objectName: "hslSingleHueRow"
            Layout.fillWidth: true
            enabled: hslCard.controller.hasPhoto
            swatchColor: hslCard.channels[hslCard.selectedChannel].swatch
            label: hslCard.controller.trKey("色相")
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
            value: hslCard.controller.hslHueValues[hslCard.selectedChannel] || 0.0
            onValueEdited: function(v, interactive) { hslCard.controller.setHslValue(0, hslCard.selectedChannel, v, interactive) }
        }
        ParameterRow {
            objectName: "hslSingleSatRow"
            Layout.fillWidth: true
            enabled: hslCard.controller.hasPhoto
            swatchColor: hslCard.channels[hslCard.selectedChannel].swatch
            label: hslCard.controller.trKey("饱和度")
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
            value: hslCard.controller.hslSaturationValues[hslCard.selectedChannel] || 0.0
            onValueEdited: function(v, interactive) { hslCard.controller.setHslValue(1, hslCard.selectedChannel, v, interactive) }
        }
        ParameterRow {
            objectName: "hslSingleLumRow"
            Layout.fillWidth: true
            enabled: hslCard.controller.hasPhoto
            swatchColor: hslCard.channels[hslCard.selectedChannel].swatch
            label: hslCard.controller.trKey("明度")
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 0; unit: ""
            value: hslCard.controller.hslLightnessValues[hslCard.selectedChannel] || 0.0
            onValueEdited: function(v, interactive) { hslCard.controller.setHslValue(2, hslCard.selectedChannel, v, interactive) }
        }
    }
}

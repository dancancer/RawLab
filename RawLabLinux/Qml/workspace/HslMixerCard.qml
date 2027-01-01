import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 无外框 HSL 混色编辑区（承载在 ColorPanel 的“HSL”分区内）。
ColumnLayout {
    id: root
    objectName: "hslMixerCard"

    required property var controller
    property int activeTab: 0         // 0=Hue, 1=Saturation, 2=Lightness, 3=ByColor
    property int selectedChannel: 0   // 0..7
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

    component HslChannelSliderRow: ColumnLayout {
        id: rowRoot
        property color swatchColor: "#e5484d"
        property string label: ""
        property real value: 0.0
        signal edited(real newValue, bool interactive)

        Layout.fillWidth: true
        spacing: 2

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Rectangle {
                Layout.preferredWidth: 8
                Layout.preferredHeight: 8
                radius: 4
                color: rowRoot.swatchColor
            }

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: rowRoot.label
                color: Theme.foreground
                font.pixelSize: Theme.bodySize
                elide: Text.ElideRight

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onDoubleClicked: rowRoot.edited(0.0, false)
                }
            }

            Rectangle {
                Layout.preferredWidth: 44
                Layout.preferredHeight: 20
                radius: Theme.radiusSmall
                color: Theme.inputSurface

                Text {
                    anchors.fill: parent
                    anchors.leftMargin: 5
                    anchors.rightMargin: 5
                    text: (rowRoot.value > 0.05 ? "+" : "") + Math.round(rowRoot.value).toString()
                    color: Math.abs(rowRoot.value) > 0.05 ? Theme.accent : Theme.foreground
                    font.family: "monospace"
                    font.pixelSize: Theme.captionSize
                    horizontalAlignment: Text.AlignRight
                    verticalAlignment: Text.AlignVCenter
                }

                MouseArea {
                    anchors.fill: parent
                    onDoubleClicked: rowRoot.edited(0.0, false)
                }
            }
        }

        Slider {
            id: hslSlider
            Layout.fillWidth: true
            implicitHeight: 16
            from: -100.0
            to: 100.0
            stepSize: 1.0
            enabled: rowRoot.enabled
            focusPolicy: Qt.NoFocus

            Binding {
                target: hslSlider
                property: "value"
                value: rowRoot.value
                when: !hslSlider.pressed
                restoreMode: Binding.RestoreNone
            }

            onMoved: rowRoot.edited(value, true)
            onPressedChanged: {
                if (!pressed) {
                    rowRoot.edited(value, false)
                }
            }

            background: Rectangle {
                x: hslSlider.leftPadding
                y: hslSlider.topPadding + hslSlider.availableHeight / 2 - height / 2
                width: hslSlider.availableWidth
                height: Theme.sliderTrackHeight
                radius: Theme.sliderTrackHeight / 2.0
                color: Theme.outline

                Rectangle {
                    x: Math.round(parent.width * 0.5) - 2.5
                    anchors.verticalCenter: parent.verticalCenter
                    width: 5
                    height: 5
                    radius: 2.5
                    color: Theme.muted
                }
            }

            handle: Rectangle {
                x: hslSlider.leftPadding + hslSlider.visualPosition * (hslSlider.availableWidth - width)
                y: hslSlider.topPadding + hslSlider.availableHeight / 2 - height / 2
                width: Theme.sliderThumbSize
                height: Theme.sliderThumbSize
                radius: Theme.sliderThumbSize / 2.0
                color: hslSlider.pressed ? "#ffffff" : Theme.foreground
                border.width: 1
                border.color: Theme.canvasSurface
            }
        }
    }

    // Axis tabs
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Repeater {
            model: root.tabMeta
            delegate: Button {
                required property var modelData
                objectName: "hslTabButton_" + modelData.idx
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                implicitHeight: Theme.compactHeight
                hoverEnabled: true
                focusPolicy: Qt.NoFocus
                readonly property bool selected: root.activeTab === modelData.idx
                readonly property bool axisMod: {
                    const _ = root.controller.hslModified
                    return modelData.idx < 3 && root.controller.hslAxisModified(modelData.idx)
                }
                onClicked: root.activeTab = modelData.idx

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
        visible: root.activeTab < 3
        spacing: 6

        Repeater {
            model: root.channels
            delegate: HslChannelSliderRow {
                required property var modelData
                objectName: "hslAxisChannelRow_" + modelData.idx
                enabled: root.controller.hasPhoto
                swatchColor: modelData.swatch
                label: root.controller.trKey(modelData.key)
                value: {
                    const vals = root.activeTab === 0
                        ? root.controller.hslHueValues
                        : (root.activeTab === 1 ? root.controller.hslSaturationValues : root.controller.hslLightnessValues)
                    return vals && modelData.idx < vals.length ? vals[modelData.idx] : 0.0
                }
                onEdited: function(v, interactive) {
                    root.controller.setHslValue(root.activeTab, modelData.idx, v, interactive)
                }
            }
        }
    }

    // Single-color swatch selector view
    ColumnLayout {
        Layout.fillWidth: true
        visible: root.activeTab === 3
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 4

            Repeater {
                model: root.channels
                delegate: Item {
                    required property var modelData
                    Layout.fillWidth: true
                    implicitHeight: 28
                    readonly property bool selected: root.selectedChannel === modelData.idx
                    readonly property bool mod: {
                        const _ = root.controller.hslModified
                        return root.controller.hslChannelModified(modelData.idx)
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
                            onClicked: root.selectedChannel = modelData.idx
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

        HslChannelSliderRow {
            enabled: root.controller.hasPhoto
            swatchColor: root.channels[root.selectedChannel].swatch
            label: root.controller.trKey("色相")
            value: root.controller.hslHueValues[root.selectedChannel] || 0.0
            onEdited: function(v, interactive) { root.controller.setHslValue(0, root.selectedChannel, v, interactive) }
        }
        HslChannelSliderRow {
            enabled: root.controller.hasPhoto
            swatchColor: root.channels[root.selectedChannel].swatch
            label: root.controller.trKey("饱和度")
            value: root.controller.hslSaturationValues[root.selectedChannel] || 0.0
            onEdited: function(v, interactive) { root.controller.setHslValue(1, root.selectedChannel, v, interactive) }
        }
        HslChannelSliderRow {
            enabled: root.controller.hasPhoto
            swatchColor: root.channels[root.selectedChannel].swatch
            label: root.controller.trKey("明度")
            value: root.controller.hslLightnessValues[root.selectedChannel] || 0.0
            onEdited: function(v, interactive) { root.controller.setHslValue(2, root.selectedChannel, v, interactive) }
        }
    }
}

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "hslMixerCard"

    required property var controller
    property int activeTab: 0         // 0=Hue, 1=Saturation, 2=Lightness, 3=ByColor
    property int selectedChannel: 0   // 0..7

    Layout.fillWidth: true
    implicitHeight: cardCol.implicitHeight + 20
    radius: 6
    color: "#22242a"
    border.width: 1
    border.color: "#383a42"
    clip: true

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
                color: Math.abs(rowRoot.value) > 0.05 ? "#eeeef2" : "#c4c4d0"
                font.pixelSize: 11
                elide: Text.ElideRight

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onDoubleClicked: rowRoot.edited(0.0, false)
                }
            }

            Text {
                text: (rowRoot.value > 0.05 ? "+" : "") + Math.round(rowRoot.value).toString()
                color: Math.abs(rowRoot.value) > 0.05 ? "#f2ce48" : "#a8a8b4"
                font.family: "monospace"
                font.pixelSize: 11
                horizontalAlignment: Text.AlignRight
            }
        }

        Slider {
            id: hslSlider
            Layout.fillWidth: true
            implicitHeight: 18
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
                height: 3
                radius: 1.5
                color: "#383b44"

                Rectangle {
                    readonly property real zeroPos: 0.5
                    readonly property real curPos: hslSlider.visualPosition
                    x: Math.min(zeroPos, curPos) * parent.width
                    width: Math.abs(curPos - zeroPos) * parent.width
                    height: parent.height
                    radius: 1.5
                    color: rowRoot.swatchColor
                }

                Rectangle {
                    x: parent.width * 0.5 - 0.5
                    y: -2
                    width: 1
                    height: 7
                    color: "#6a6e7a"
                }
            }

            handle: Rectangle {
                x: hslSlider.leftPadding + hslSlider.visualPosition * (hslSlider.availableWidth - width)
                y: hslSlider.topPadding + hslSlider.availableHeight / 2 - height / 2
                width: 11
                height: 11
                radius: 5.5
                color: hslSlider.pressed ? "#f2ce48" : "#eeeef2"
                border.width: 1
                border.color: "#1b1d22"
            }
        }
    }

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
                kind: "Hsl"
                Layout.preferredWidth: 15
                Layout.preferredHeight: 15
                color: root.controller.hslModified ? "#f2ce48" : "#c6c6d0"
            }

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("混色器") + " (HSL)"
                color: "#eeeef2"
                font.pixelSize: 12
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }

            Rectangle {
                visible: root.controller.hslModified
                Layout.preferredWidth: 6
                Layout.preferredHeight: 6
                radius: 3
                color: "#f2ce48"
            }

            Button {
                objectName: "resetHslButton"
                visible: root.controller.hslModified
                enabled: root.controller.hasPhoto
                implicitHeight: 22
                leftPadding: 6
                rightPadding: 6
                focusPolicy: Qt.NoFocus
                onClicked: root.controller.resetHslAll()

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
                    implicitHeight: 24
                    focusPolicy: Qt.NoFocus
                    readonly property bool selected: root.activeTab === modelData.idx
                    readonly property bool axisMod: {
                        const _ = root.controller.hslModified
                        return modelData.idx < 3 && root.controller.hslAxisModified(modelData.idx)
                    }
                    onClicked: root.activeTab = modelData.idx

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
                            visible: axisMod && !selected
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

        // 8-channel view for selected axis (Hue / Saturation / Lightness)
        ColumnLayout {
            Layout.fillWidth: true
            visible: root.activeTab < 3
            spacing: 5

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
                            border.color: selected ? "#f2ce48" : "#181a1e"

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
                            color: "#f2ce48"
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
}

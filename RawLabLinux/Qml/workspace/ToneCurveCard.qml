import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

// 无外框色调曲线编辑区（承载在 LightPanel 的“曲线”分区内）。
ColumnLayout {
    id: root
    objectName: "toneCurveCard"

    required property var controller
    property bool parametricMode: false
    spacing: 8

    readonly property var channelMeta: [
        { idx: 0, label: "RGB", tint: "#eeeef2" },
        { idx: 1, label: "R",   tint: "#ef5a5a" },
        { idx: 2, label: "G",   tint: "#62d47e" },
        { idx: 3, label: "B",   tint: "#52a8fa" }
    ]

    // Point vs Parametric mode tabs
    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        FlatButton {
            objectName: "pointCurveTabButton"
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            compact: true
            selected: !root.parametricMode
            text: root.controller.trKey("多点曲线")
            onClicked: root.parametricMode = false
        }

        FlatButton {
            objectName: "parametricCurveTabButton"
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            compact: true
            selected: root.parametricMode
            text: root.controller.trKey("参数曲线")
            onClicked: root.parametricMode = true
        }
    }

    // Channel pills (Point mode)
    RowLayout {
        Layout.fillWidth: true
        visible: !root.parametricMode
        spacing: 4

        Repeater {
            model: root.channelMeta
            delegate: Button {
                required property var modelData
                objectName: "curveChannelButton_" + modelData.label
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                implicitHeight: 24
                focusPolicy: Qt.NoFocus
                hoverEnabled: true
                readonly property bool selected: root.controller.activeToneCurveChannel === modelData.idx
                readonly property bool modified: {
                    const _ = root.controller.toneCurveModified
                    const __ = root.controller.activeToneCurvePoints
                    return root.controller.toneCurveChannelModified(modelData.idx)
                }
                onClicked: root.controller.setActiveToneCurveChannel(modelData.idx)

                contentItem: Row {
                    anchors.centerIn: parent
                    spacing: 4
                    Rectangle {
                        width: 7
                        height: 7
                        radius: 3.5
                        anchors.verticalCenter: parent.verticalCenter
                        color: modelData.tint
                    }
                    Text {
                        text: modelData.label
                        color: selected ? Theme.accent : Theme.foreground
                        font.pixelSize: Theme.captionSize
                        font.weight: selected ? Font.DemiBold : Font.Normal
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Rectangle {
                        visible: modified
                        width: 4
                        height: 4
                        radius: 2
                        anchors.verticalCenter: parent.verticalCenter
                        color: Theme.accent
                    }
                }
                background: Rectangle {
                    radius: Theme.radiusSmall
                    color: selected
                           ? Theme.selectedSurface
                           : (parent.hovered ? Theme.hoverSurface : Theme.raisedSurface)
                }
            }
        }
    }

    // Interactive Curve Canvas backed by sony2fuji_sample_tone_curve_v2
    ToneCurveCanvasItem {
        id: curveCanvas
        objectName: "toneCurveCanvas"
        Layout.fillWidth: true
        Layout.preferredHeight: 196
        controller: root.controller
        activeChannel: root.controller.activeToneCurveChannel
        parametricMode: root.parametricMode
        interactiveEnabled: root.controller.hasPhoto
    }

    // Point curve options
    RowLayout {
        Layout.fillWidth: true
        visible: !root.parametricMode
        spacing: 6

        Text {
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            text: root.controller.trKey("仅作用于明度")
            color: Theme.foreground
            font.pixelSize: Theme.bodySize
            elide: Text.ElideRight
        }

        DarkSwitch {
            objectName: "curveLuminositySwitch"
            enabled: root.controller.hasPhoto
            checkedState: root.controller.toneCurveApplyToLuminosity
            onToggled: root.controller.setToneCurveApplyToLuminosity(checked)
        }
    }

    RowLayout {
        Layout.fillWidth: true
        visible: !root.parametricMode
        spacing: 6

        Text {
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            text: root.controller.trKey("单击添加控制点 · 双击或右键删除")
            color: Theme.subtle
            font.pixelSize: Theme.captionSize
            wrapMode: Text.WordWrap
        }

        FlatButton {
            objectName: "resetToneCurveChannelButton"
            visible: {
                const _ = root.controller.toneCurveModified
                const __ = root.controller.activeToneCurvePoints
                return root.controller.toneCurveChannelModified(root.controller.activeToneCurveChannel)
            }
            enabled: root.controller.hasPhoto
            compact: true
            implicitHeight: 22
            leftPadding: 7
            rightPadding: 7
            text: root.controller.trKey("重置当前通道")
            onClicked: root.controller.resetToneCurveChannel(root.controller.activeToneCurveChannel)
        }
    }

    // Parametric curve controls
    ColumnLayout {
        Layout.fillWidth: true
        visible: root.parametricMode
        spacing: 8

        ParameterRow {
            objectName: "paramHighlightsSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("高光")
            value: root.controller.parametricHighlights
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 1; unit: "%"
            onValueEdited: function(v, interactive) { root.controller.setParametricHighlights(v, interactive) }
        }

        ParameterRow {
            objectName: "paramLightsSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("亮调")
            value: root.controller.parametricLights
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 1; unit: "%"
            onValueEdited: function(v, interactive) { root.controller.setParametricLights(v, interactive) }
        }

        ParameterRow {
            objectName: "paramDarksSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("暗调")
            value: root.controller.parametricDarks
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 1; unit: "%"
            onValueEdited: function(v, interactive) { root.controller.setParametricDarks(v, interactive) }
        }

        ParameterRow {
            objectName: "paramShadowsSliderRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("阴影")
            value: root.controller.parametricShadows
            from: -100.0; to: 100.0; stepSize: 1.0; defaultValue: 0.0; decimals: 1; unit: "%"
            onValueEdited: function(v, interactive) { root.controller.setParametricShadows(v, interactive) }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.divider
        }

        ParameterRow {
            objectName: "paramSplitShadowRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("阴影拆分")
            value: root.controller.parametricSplitShadow * 100.0
            from: 5.0; to: 45.0; stepSize: 1.0; defaultValue: 25.0; decimals: 0; unit: "%"
            onValueEdited: function(v, interactive) { root.controller.setParametricSplitShadow(v / 100.0, interactive) }
        }

        ParameterRow {
            objectName: "paramSplitMidtoneRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("中间调拆分")
            value: root.controller.parametricSplitMidtone * 100.0
            from: 25.0; to: 75.0; stepSize: 1.0; defaultValue: 50.0; decimals: 0; unit: "%"
            onValueEdited: function(v, interactive) { root.controller.setParametricSplitMidtone(v / 100.0, interactive) }
        }

        ParameterRow {
            objectName: "paramSplitHighlightRow"
            Layout.fillWidth: true
            enabled: root.controller.hasPhoto
            label: root.controller.trKey("高光拆分")
            value: root.controller.parametricSplitHighlight * 100.0
            from: 55.0; to: 95.0; stepSize: 1.0; defaultValue: 75.0; decimals: 0; unit: "%"
            onValueEdited: function(v, interactive) { root.controller.setParametricSplitHighlight(v / 100.0, interactive) }
        }
    }
}

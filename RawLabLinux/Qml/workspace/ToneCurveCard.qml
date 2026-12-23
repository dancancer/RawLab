import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Rectangle {
    id: root
    objectName: "toneCurveCard"

    required property var controller
    property bool parametricMode: false

    Layout.fillWidth: true
    implicitHeight: cardCol.implicitHeight + 20
    radius: 6
    color: "#22242a"
    border.width: 1
    border.color: "#383a42"
    clip: true

    readonly property var channelMeta: [
        { idx: 0, label: "RGB", tint: "#eeeef2" },
        { idx: 1, label: "R",   tint: "#ef5a5a" },
        { idx: 2, label: "G",   tint: "#62d47e" },
        { idx: 3, label: "B",   tint: "#52a8fa" }
    ]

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
                kind: "ToneCurve"
                Layout.preferredWidth: 15
                Layout.preferredHeight: 15
                color: root.controller.toneCurveModified ? "#f2ce48" : "#c6c6d0"
            }

            Text {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                text: root.controller.trKey("色调曲线")
                color: "#eeeef2"
                font.pixelSize: 12
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }

            Rectangle {
                visible: root.controller.toneCurveModified
                Layout.preferredWidth: 6
                Layout.preferredHeight: 6
                radius: 3
                color: "#f2ce48"
            }

            Button {
                objectName: "resetToneCurveButton"
                visible: root.controller.toneCurveModified
                enabled: root.controller.hasPhoto
                implicitHeight: 22
                leftPadding: 6
                rightPadding: 6
                focusPolicy: Qt.NoFocus
                onClicked: root.controller.resetToneCurveAll()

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

        // Point vs Parametric mode tabs
        RowLayout {
            Layout.fillWidth: true
            spacing: 4

            Button {
                objectName: "pointCurveTabButton"
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                implicitHeight: 24
                focusPolicy: Qt.NoFocus
                readonly property bool selected: !root.parametricMode
                onClicked: root.parametricMode = false

                contentItem: Text {
                    text: root.controller.trKey("多点曲线")
                    color: parent.selected ? "#252110" : "#d8d8e2"
                    font.pixelSize: 11
                    font.weight: parent.selected ? Font.DemiBold : Font.Medium
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                }
                background: Rectangle {
                    radius: 4
                    color: parent.selected ? "#f2ce48" : (parent.hovered ? "#343740" : "#1c1e24")
                    border.width: 1
                    border.color: parent.selected ? "#f2ce48" : "#3c3e47"
                }
            }

            Button {
                objectName: "parametricCurveTabButton"
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                implicitHeight: 24
                focusPolicy: Qt.NoFocus
                readonly property bool selected: root.parametricMode
                onClicked: root.parametricMode = true

                contentItem: Text {
                    text: root.controller.trKey("参数曲线")
                    color: parent.selected ? "#252110" : "#d8d8e2"
                    font.pixelSize: 11
                    font.weight: parent.selected ? Font.DemiBold : Font.Medium
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                }
                background: Rectangle {
                    radius: 4
                    color: parent.selected ? "#f2ce48" : (parent.hovered ? "#343740" : "#1c1e24")
                    border.width: 1
                    border.color: parent.selected ? "#f2ce48" : "#3c3e47"
                }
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
                    implicitHeight: 23
                    focusPolicy: Qt.NoFocus
                    readonly property bool selected: root.controller.activeToneCurveChannel === modelData.idx
                    readonly property bool modified: {
                        // Bind reactively to adjustmentsChanged via toneCurveModified/activeToneCurvePoints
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
                            color: selected ? "#eeeef2" : "#b8b8c4"
                            font.pixelSize: 11
                            font.weight: selected ? Font.DemiBold : Font.Normal
                            anchors.verticalCenter: parent.verticalCenter
                        }
                        Rectangle {
                            visible: modified
                            width: 4
                            height: 4
                            radius: 2
                            anchors.verticalCenter: parent.verticalCenter
                            color: "#f2ce48"
                        }
                    }
                    background: Rectangle {
                        radius: 4
                        color: selected ? "#353944" : (parent.hovered ? "#2c2f38" : "#1b1d22")
                        border.width: 1
                        border.color: selected ? modelData.tint : "#3a3c45"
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
                color: "#c8c8d4"
                font.pixelSize: 11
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
                color: "#888894"
                font.pixelSize: 10
                wrapMode: Text.WordWrap
            }

            Button {
                objectName: "resetToneCurveChannelButton"
                visible: {
                    const _ = root.controller.toneCurveModified
                    const __ = root.controller.activeToneCurvePoints
                    return root.controller.toneCurveChannelModified(root.controller.activeToneCurveChannel)
                }
                enabled: root.controller.hasPhoto
                implicitHeight: 20
                leftPadding: 6
                rightPadding: 6
                focusPolicy: Qt.NoFocus
                onClicked: root.controller.resetToneCurveChannel(root.controller.activeToneCurveChannel)

                contentItem: Text {
                    text: root.controller.trKey("重置当前通道")
                    color: "#d4d4de"
                    font.pixelSize: 10
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    radius: 3
                    color: parent.hovered ? "#3a3d46" : "#2a2c34"
                    border.width: 1
                    border.color: "#43464f"
                }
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
                iconKind: "Highlights"
                label: root.controller.trKey("高光")
                value: root.controller.parametricHighlights
                from: -100.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 1
                unit: "%"
                onValueEdited: function(v, interactive) { root.controller.setParametricHighlights(v, interactive) }
            }

            ParameterRow {
                objectName: "paramLightsSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Highlights"
                label: root.controller.trKey("亮调")
                value: root.controller.parametricLights
                from: -100.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 1
                unit: "%"
                onValueEdited: function(v, interactive) { root.controller.setParametricLights(v, interactive) }
            }

            ParameterRow {
                objectName: "paramDarksSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Shadows"
                label: root.controller.trKey("暗调")
                value: root.controller.parametricDarks
                from: -100.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 1
                unit: "%"
                onValueEdited: function(v, interactive) { root.controller.setParametricDarks(v, interactive) }
            }

            ParameterRow {
                objectName: "paramShadowsSliderRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "Shadows"
                label: root.controller.trKey("阴影")
                value: root.controller.parametricShadows
                from: -100.0
                to: 100.0
                stepSize: 1.0
                defaultValue: 0.0
                decimals: 1
                unit: "%"
                onValueEdited: function(v, interactive) { root.controller.setParametricShadows(v, interactive) }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: "#333640"
            }

            ParameterRow {
                objectName: "paramSplitShadowRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "ToneCurve"
                label: root.controller.trKey("阴影拆分")
                value: root.controller.parametricSplitShadow * 100.0
                from: 5.0
                to: 45.0
                stepSize: 1.0
                defaultValue: 25.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) { root.controller.setParametricSplitShadow(v / 100.0, interactive) }
            }

            ParameterRow {
                objectName: "paramSplitMidtoneRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "ToneCurve"
                label: root.controller.trKey("中间调拆分")
                value: root.controller.parametricSplitMidtone * 100.0
                from: 25.0
                to: 75.0
                stepSize: 1.0
                defaultValue: 50.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) { root.controller.setParametricSplitMidtone(v / 100.0, interactive) }
            }

            ParameterRow {
                objectName: "paramSplitHighlightRow"
                Layout.fillWidth: true
                enabled: root.controller.hasPhoto
                iconKind: "ToneCurve"
                label: root.controller.trKey("高光拆分")
                value: root.controller.parametricSplitHighlight * 100.0
                from: 55.0
                to: 95.0
                stepSize: 1.0
                defaultValue: 75.0
                decimals: 0
                unit: "%"
                onValueEdited: function(v, interactive) { root.controller.setParametricSplitHighlight(v / 100.0, interactive) }
            }
        }
    }
}

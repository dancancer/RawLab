import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Item {
    id: root
    // 保留 iconKind 属性兼容已有调用方，界面上不再在名称前显示图标。
    property string iconKind: ""
    property string label: ""
    property real value: 0.0
    property real from: -100.0
    property real to: 100.0
    property real stepSize: 0.5
    property real defaultValue: 0.0
    property int decimals: 1
    property string unit: ""
    property bool interactiveEnabled: true
    property bool wrapLabel: false

    signal valueEdited(real newValue, bool interactive)

    readonly property bool modified: Math.abs(value - defaultValue) > 0.005
    readonly property real originRatio: (to > from)
        ? Math.max(0.0, Math.min(1.0, (defaultValue - from) / (to - from)))
        : 0.0
    readonly property real valueRatio: (to > from)
        ? Math.max(0.0, Math.min(1.0, (slider.value - from) / (to - from)))
        : 0.0

    implicitHeight: col.implicitHeight
    opacity: enabled ? 1.0 : 0.4

    function formatNumber(v) {
        const factor = Math.pow(10, decimals)
        const rounded = Math.round(v * factor) / factor
        const clean = Math.abs(rounded) < 0.0005 ? 0.0 : rounded
        const prefix = (clean > 0.0005 && from < 0) ? "+" : ""
        return prefix + Number(clean).toFixed(decimals)
    }

    function formatValue(v) {
        const num = formatNumber(v)
        return unit.length > 0 ? (num + " " + unit) : num
    }

    ColumnLayout {
        id: col
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 4

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Item {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                implicitHeight: Math.max(22, labelText.implicitHeight)

                Text {
                    id: labelText
                    objectName: "parameterRowLabel"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.label
                    elide: root.wrapLabel ? Text.ElideNone : Text.ElideRight
                    wrapMode: root.wrapLabel ? Text.Wrap : Text.NoWrap
                    font.pixelSize: Theme.bodySize
                    // 名称始终保持白色，改过时只让数值变黄。
                    color: Theme.foreground
                }

                MouseArea {
                    anchors.fill: parent
                    enabled: root.enabled
                    onDoubleClicked: root.valueEdited(root.defaultValue, false)
                }
            }

            RowLayout {
                spacing: 4
                Layout.alignment: Qt.AlignVCenter

                Rectangle {
                    objectName: "parameterRowValueBox"
                    Layout.preferredWidth: 54
                    Layout.preferredHeight: 22
                    radius: Theme.radiusSmall
                    color: Theme.inputSurface
                    border.width: 1
                    border.color: Theme.outline

                    Text {
                        objectName: "parameterRowValueText"
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        text: root.formatNumber(slider.value)
                        color: root.modified ? Theme.accent : Theme.foreground
                        font.family: "monospace"
                        font.pixelSize: Theme.captionSize
                        horizontalAlignment: Text.AlignRight
                        verticalAlignment: Text.AlignVCenter
                    }

                    MouseArea {
                        anchors.fill: parent
                        enabled: root.enabled
                        onDoubleClicked: root.valueEdited(root.defaultValue, false)
                    }
                }

                Text {
                    objectName: "parameterRowUnitText"
                    visible: root.unit.length > 0
                    text: root.unit
                    color: Theme.muted
                    font.pixelSize: Theme.captionSize
                    Layout.minimumWidth: 14
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }

        Slider {
            id: slider
            property bool movedDuringDrag: false
            Layout.fillWidth: true
            implicitHeight: 16
            from: root.from
            to: root.to
            stepSize: root.stepSize
            enabled: root.enabled && root.interactiveEnabled
            focusPolicy: Qt.NoFocus

            Binding {
                target: slider
                property: "value"
                value: root.value
                when: !slider.pressed
                restoreMode: Binding.RestoreNone
            }

            onMoved: {
                movedDuringDrag = true
                root.valueEdited(slider.value, true)
            }
            onPressedChanged: {
                if (pressed) {
                    movedDuringDrag = false
                } else if (movedDuringDrag) {
                    movedDuringDrag = false
                    root.valueEdited(slider.value, false)
                }
            }

            background: Item {
                x: slider.leftPadding
                y: slider.topPadding + slider.availableHeight / 2 - height / 2
                width: slider.availableWidth
                height: 12

                // 灰色轨道（不画黄色填充段），默认值位置留一个小圆点。
                Rectangle {
                    id: track
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width
                    height: Theme.sliderTrackHeight
                    radius: Theme.sliderTrackHeight / 2.0
                    color: Theme.outline

                    Rectangle {
                        objectName: "parameterRowOriginDot"
                        x: Math.round(root.originRatio * parent.width) - 2.5
                        anchors.verticalCenter: parent.verticalCenter
                        width: 5
                        height: 5
                        radius: 2.5
                        color: Theme.muted
                    }
                }
            }

            handle: Rectangle {
                x: slider.leftPadding + slider.visualPosition * (slider.availableWidth - width)
                y: slider.topPadding + slider.availableHeight / 2 - height / 2
                width: Theme.sliderThumbSize
                height: Theme.sliderThumbSize
                radius: Theme.sliderThumbSize / 2.0
                color: slider.pressed ? "#ffffff" : Theme.foreground
                border.width: 1
                border.color: Theme.canvasSurface
            }
        }
    }
}

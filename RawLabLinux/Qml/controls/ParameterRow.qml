import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Item {
    id: root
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

    function formatValue(v) {
        const factor = Math.pow(10, decimals)
        const rounded = Math.round(v * factor) / factor
        const clean = Math.abs(rounded) < 0.0005 ? 0.0 : rounded
        const prefix = (clean > 0.0005 && from < 0) ? "+" : ""
        const num = Number(clean).toFixed(decimals)
        return unit.length > 0 ? (prefix + num + " " + unit) : (prefix + num)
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
                implicitHeight: labelRow.implicitHeight

                Row {
                    id: labelRow
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 5

                    EditorIcon {
                        visible: root.iconKind.length > 0
                        width: 14
                        height: 14
                        anchors.verticalCenter: parent.verticalCenter
                        kind: root.iconKind
                        color: root.modified ? "#f2ce48" : "#b1b1bc"
                    }

                    Text {
                        text: root.label
                        width: Math.min(implicitWidth, labelRow.parent.width - x - (root.modified ? 9 : 0))
                        elide: root.wrapLabel ? Text.ElideNone : Text.ElideRight
                        wrapMode: root.wrapLabel ? Text.Wrap : Text.NoWrap
                        anchors.verticalCenter: parent.verticalCenter
                        font.pixelSize: 12
                        color: root.modified ? "#f2ce48" : "#eeeef2"
                    }

                    Rectangle {
                        visible: root.modified
                        width: 4
                        height: 4
                        radius: 2
                        anchors.verticalCenter: parent.verticalCenter
                        color: "#f2ce48"
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    enabled: root.enabled
                    onDoubleClicked: root.valueEdited(root.defaultValue, false)
                }
            }

            Rectangle {
                Layout.preferredWidth: 72
                Layout.preferredHeight: 22
                radius: 4
                color: "#212124"
                border.width: 1
                border.color: root.modified ? "#73f2ce48" : "#444449"

                Text {
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    text: root.formatValue(slider.value)
                    color: root.modified ? "#f2ce48" : "#eeeef2"
                    font.family: "monospace"
                    font.pixelSize: 11
                    horizontalAlignment: Text.AlignRight
                    verticalAlignment: Text.AlignVCenter
                }

                MouseArea {
                    anchors.fill: parent
                    enabled: root.enabled
                    onDoubleClicked: root.valueEdited(root.defaultValue, false)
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

                Rectangle {
                    id: track
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width
                    height: 3
                    radius: 1.5
                    color: "#4c4c54"

                    Rectangle {
                        x: Math.round(root.originRatio * parent.width)
                        y: -3
                        width: 1
                        height: 9
                        color: "#848490"
                    }

                    Rectangle {
                        readonly property real lo: Math.min(root.originRatio, root.valueRatio)
                        readonly property real hi: Math.max(root.originRatio, root.valueRatio)
                        x: lo * parent.width
                        width: Math.max(0, (hi - lo) * parent.width)
                        height: parent.height
                        radius: 1.5
                        color: "#f2ce48"
                    }
                }
            }

            handle: Rectangle {
                x: slider.leftPadding + slider.visualPosition * (slider.availableWidth - width)
                y: slider.topPadding + slider.availableHeight / 2 - height / 2
                width: 14
                height: 14
                radius: 7
                color: slider.pressed ? "#ffffff" : "#ececf2"
                border.width: 1
                border.color: "#1c1c1e"
            }
        }
    }
}

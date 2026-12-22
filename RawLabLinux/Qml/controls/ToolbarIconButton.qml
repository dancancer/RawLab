import QtQuick
import QtQuick.Controls
import RawLabLinux

Button {
    id: control
    property string iconKind: "Film"
    property int iconSize: 20
    property bool active: false
    property bool compact: false
    property string tooltipText: ""

    implicitWidth: compact ? 24 : 36
    implicitHeight: 36
    padding: 0
    hoverEnabled: true
    focusPolicy: Qt.NoFocus
    opacity: enabled ? 1.0 : 0.4

    ToolTip.visible: hovered && tooltipText.length > 0
    ToolTip.delay: 450
    ToolTip.text: tooltipText

    contentItem: Item {
        EditorIcon {
            anchors.centerIn: parent
            width: control.iconSize
            height: control.iconSize
            kind: control.iconKind
            color: control.active ? "#f2ce48" : "#eeeef2"
        }
    }

    background: Rectangle {
        radius: 5
        color: control.down
               ? "#515662"
               : (control.active
                  ? "#34332d"
                  : (control.hovered ? "#41454d" : "transparent"))
        border.width: control.active ? 1 : 0
        border.color: control.active ? "#8cf2ce48" : "transparent"
    }
}

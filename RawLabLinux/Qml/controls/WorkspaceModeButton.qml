import QtQuick
import QtQuick.Controls
import RawLabLinux

Button {
    id: control
    property string iconKind: "Adjust"
    property bool active: false
    property string tooltipText: ""

    implicitHeight: 32
    leftPadding: 11
    rightPadding: 11
    topPadding: 0
    bottomPadding: 0
    hoverEnabled: true
    focusPolicy: Qt.NoFocus

    ToolTip.visible: hovered && tooltipText.length > 0
    ToolTip.delay: 450
    ToolTip.text: tooltipText

    contentItem: Row {
        spacing: 6
        anchors.centerIn: parent

        EditorIcon {
            width: 16
            height: 16
            anchors.verticalCenter: parent.verticalCenter
            kind: control.iconKind
            color: control.active ? "#f2ce48" : (control.hovered ? "#eeeef2" : "#b1b1bc")
        }

        Text {
            text: control.text
            anchors.verticalCenter: parent.verticalCenter
            font.pixelSize: 12
            font.weight: control.active ? Font.DemiBold : Font.Medium
            color: control.active ? "#f2ce48" : (control.hovered ? "#eeeef2" : "#b1b1bc")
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
        border.color: control.active ? "#99f2ce48" : "transparent"
    }
}

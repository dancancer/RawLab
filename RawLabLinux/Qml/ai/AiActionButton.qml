import QtQuick
import QtQuick.Controls

Button {
    id: control
    property bool primary: false
    property bool destructive: false

    implicitHeight: 24
    leftPadding: 10
    rightPadding: 10
    focusPolicy: Qt.NoFocus
    opacity: enabled ? 1.0 : 0.45

    contentItem: Text {
        text: control.text
        color: control.primary ? "#252110" : (control.destructive ? "#ffb09b" : "#eeeef2")
        font.pixelSize: 11
        font.weight: control.primary ? Font.DemiBold : Font.Medium
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
    background: Rectangle {
        radius: 4
        color: control.primary ? (control.hovered ? "#f7da6b" : "#f2ce48") : (control.hovered ? "#3a3c43" : "#1c1c1f")
        border.width: 1
        border.color: control.primary ? "#f2ce48" : (control.destructive ? "#7a4448" : "#444449")
    }
}

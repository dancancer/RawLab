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

    contentItem: Text {
        text: control.text
        // 禁用时换颜色而不是整体变淡，否则处理期间看不清选中的是哪个模式。
        color: control.enabled ? (control.primary ? "#252110" : (control.destructive ? "#ffb09b" : "#eeeef2"))
                               : (control.primary ? "#d6c98f" : "#8e919e")
        font.pixelSize: 11
        font.weight: control.primary ? Font.DemiBold : Font.Medium
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
    background: Rectangle {
        radius: 4
        color: control.primary ? (!control.enabled ? "#4a4326" : control.hovered ? "#f7da6b" : "#f2ce48")
                               : (control.enabled && control.hovered ? "#3a3c43" : "#1c1c1f")
        border.width: 1
        border.color: control.primary ? (control.enabled ? "#f2ce48" : "#6b6136")
                                      : (control.destructive && control.enabled ? "#7a4448" : "#444449")
    }
}

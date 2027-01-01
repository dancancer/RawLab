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
            color: control.active ? Theme.accent : (control.hovered ? Theme.foreground : Theme.muted)
        }

        Text {
            text: control.text
            anchors.verticalCenter: parent.verticalCenter
            font.pixelSize: Theme.bodySize
            font.weight: control.active ? Font.DemiBold : Font.Normal
            color: control.active ? Theme.accent : (control.hovered ? Theme.foreground : Theme.muted)
        }
    }

    background: Rectangle {
        radius: Theme.radiusControl
        // 对齐 Windows：选中时暗黄底加黄字，不加外框。
        color: control.down
               ? Theme.pressedSurface
               : (control.active
                  ? Theme.selectedSurface
                  : (control.hovered ? Theme.hoverSurface : "transparent"))
    }
}

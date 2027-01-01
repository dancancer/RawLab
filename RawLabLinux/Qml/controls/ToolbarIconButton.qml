import QtQuick
import QtQuick.Controls
import RawLabLinux

Button {
    id: control
    property string iconKind: "Film"
    property int iconSize: 20
    property bool active: false
    property bool compact: false
    property bool busy: false
    property string tooltipText: ""

    implicitWidth: compact ? 24 : 36
    implicitHeight: 36
    padding: 0
    hoverEnabled: true
    focusPolicy: Qt.NoFocus
    opacity: (enabled || busy) ? 1.0 : 0.4

    ToolTip.visible: hovered && tooltipText.length > 0
    ToolTip.delay: 450
    ToolTip.text: tooltipText

    contentItem: Item {
        EditorIcon {
            anchors.centerIn: parent
            width: control.iconSize
            height: control.iconSize
            kind: control.iconKind
            color: control.active ? Theme.accent : Theme.foreground
            opacity: control.busy ? 0 : 1
        }

        // 计算时原地显示小转圈，图标保持在布局内避免按钮宽度跳动。
        BusyIndicator {
            objectName: control.objectName.length > 0 ? (control.objectName + "Spinner") : ""
            anchors.centerIn: parent
            width: control.iconSize
            height: control.iconSize
            visible: control.busy
            running: control.busy
            padding: 0
            palette.dark: Theme.foreground
        }
    }

    background: Rectangle {
        radius: Theme.radiusControl
        color: control.enabled && control.down
               ? Theme.pressedSurface
               : (control.active
                  ? Theme.selectedSurface
                  : (control.enabled && control.hovered ? Theme.hoverSurface : "transparent"))
    }
}

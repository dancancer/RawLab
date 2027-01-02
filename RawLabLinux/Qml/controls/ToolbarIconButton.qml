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
            color: control.active ? Theme.accent : Theme.foreground
        }
    }

    background: Rectangle {
        radius: Theme.radiusControl
        color: control.down
               ? Theme.pressedSurface
               : (control.active
                  ? Theme.selectedSurface
                  : (control.hovered ? Theme.hoverSurface : "transparent"))
    }
}

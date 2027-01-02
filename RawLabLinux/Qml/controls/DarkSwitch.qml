import QtQuick
import QtQuick.Controls
import RawLabLinux

Switch {
    id: control
    property bool checkedState: false
    implicitWidth: 34
    implicitHeight: 18
    padding: 0
    focusPolicy: Qt.NoFocus

    Component.onCompleted: checked = checkedState

    Binding {
        target: control
        property: "checked"
        value: control.checkedState
        restoreMode: Binding.RestoreNone
    }

    indicator: Rectangle {
        implicitWidth: 34
        implicitHeight: 18
        x: control.leftPadding
        y: (control.height - height) * 0.5
        radius: 9
        color: control.checked ? Theme.accent : (control.hovered ? Theme.hoverSurface : Theme.raisedSurface)
        border.width: 1
        border.color: control.checked ? Theme.accent : Theme.outline
        opacity: control.enabled ? 1.0 : 0.45

        Rectangle {
            x: control.checked ? (parent.width - width - 2) : 2
            anchors.verticalCenter: parent.verticalCenter
            width: 14
            height: 14
            radius: 7
            color: control.checked ? Theme.canvasSurface : Theme.foreground

            Behavior on x {
                NumberAnimation { duration: 100 }
            }
        }
    }
}

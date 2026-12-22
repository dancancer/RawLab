import QtQuick
import QtQuick.Controls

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
        color: control.checked ? "#f2ce48" : (control.hovered ? "#444750" : "#34363d")
        border.width: 1
        border.color: control.checked ? "#f2ce48" : "#555760"
        opacity: control.enabled ? 1.0 : 0.45

        Rectangle {
            x: control.checked ? (parent.width - width - 2) : 2
            anchors.verticalCenter: parent.verticalCenter
            width: 14
            height: 14
            radius: 7
            color: control.checked ? "#1c1c1e" : "#d8d8e0"

            Behavior on x {
                NumberAnimation { duration: 100 }
            }
        }
    }
}

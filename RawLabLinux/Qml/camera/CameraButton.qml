import QtQuick
import QtQuick.Controls
import RawLabLinux

// 相机工作区里的文字按钮。可以用 Tab 走到，空格或回车按下。
Button {
    id: control

    property bool primary: false
    property bool danger: false
    property string iconKind: ""

    implicitHeight: 32
    leftPadding: 14
    rightPadding: 14
    hoverEnabled: true
    focusPolicy: Qt.StrongFocus
    opacity: enabled ? 1.0 : 0.45
    Accessible.name: text
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()

    readonly property color ink: primary ? "#252110" : (danger ? "#ff8c8c" : "#eeeef2")

    contentItem: Row {
        spacing: 7
        EditorIcon {
            visible: control.iconKind.length > 0
            anchors.verticalCenter: parent.verticalCenter
            width: 15
            height: 15
            kind: control.iconKind
            color: control.ink
        }
        Text {
            anchors.verticalCenter: parent.verticalCenter
            text: control.text
            color: control.ink
            font.pixelSize: 12
            font.weight: control.primary ? Font.DemiBold : Font.Medium
        }
    }

    background: Rectangle {
        radius: 5
        color: control.primary
               ? (control.down ? "#d9b73c" : (control.hovered ? "#f7da6b" : "#f2ce48"))
               : (control.down ? "#515662" : (control.hovered ? "#41454d" : "#212124"))
        border.width: control.visualFocus ? 2 : (control.primary ? 0 : 1)
        border.color: control.visualFocus ? "#7cb4f8" : (control.danger ? "#7a4040" : "#444449")
    }
}

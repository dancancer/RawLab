import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RawLabLinux

Popup {
    id: root
    objectName: "aboutPopup"

    required property var controller

    width: 360
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    padding: 18

    background: Rectangle {
        color: "#292c32"
        border.width: 1
        border.color: "#444449"
        radius: 6
    }

    contentItem: ColumnLayout {
        spacing: 8
        Text {
            text: root.controller.trKey("关于 RawLab")
            color: "#eeeef2"
            font.pixelSize: 15
            font.weight: Font.DemiBold
        }
        Text {
            text: "RawLab Linux " + root.controller.appVersion
            color: "#f2ce48"
            font.family: "monospace"
            font.pixelSize: 12
        }
        Text {
            Layout.fillWidth: true
            text: "Qt 6.11 Quick (LGPL-3.0-only) · libsony2fuji C ABI"
            color: "#b1b1bc"
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        Button {
            Layout.alignment: Qt.AlignRight
            focusPolicy: Qt.NoFocus
            text: root.controller.trKey("关闭")
            onClicked: root.close()
        }
    }
}

import QtQuick
import QtQuick.Layouts
import RawLabLinux

// 停用的图层仍会显示蒙版区域，不说明的话，调了参数没有反应会让人以为坏了。
RowLayout {
    id: root
    objectName: "maskLayerOffNotice"
    required property var controller
    readonly property var lt: controller.localTools

    spacing: 6

    Text {
        Layout.fillWidth: true
        Layout.preferredWidth: 0
        text: root.controller.trKey("此图层已停用，调整不会生效。")
        color: "#ffb09b"
        font.pixelSize: 11
        wrapMode: Text.Wrap
    }
    AiActionButton {
        objectName: "maskLayerTurnOnButton"
        text: root.controller.trKey("启用")
        onClicked: root.lt.setLayerEnabled(root.lt.selectedLayerIndex, true)
    }
}

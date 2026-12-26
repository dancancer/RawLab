import QtQuick
import QtQuick.Layouts
import RawLabLinux

// 打开「选择物体」时照片上方的提示：放大以后怎样移动照片。
Rectangle {
    id: root
    objectName: "objectPanTip"
    required property var controller

    implicitWidth: row.implicitWidth + 20
    implicitHeight: row.implicitHeight + 14
    radius: 8
    color: "#eb24262b"
    border.width: 1
    border.color: "#444449"

    // 点在卡片上不会落到照片上，旁边照常。
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        cursorShape: Qt.ArrowCursor
    }

    RowLayout {
        id: row
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.leftMargin: 12
        anchors.rightMargin: 8
        spacing: 10

        EditorIcon {
            Layout.preferredWidth: 14
            Layout.preferredHeight: 14
            kind: "Info"
            color: "#f2ce48"
        }
        Text {
            objectName: "objectPanTipText"
            Layout.fillWidth: true
            text: root.controller.trKey("放大后想移动照片：按住空格键或鼠标中键拖动。")
            color: "#eeeef2"
            font.pixelSize: 12
            wrapMode: Text.Wrap
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }
        AiActionButton {
            objectName: "objectPanTipNeverButton"
            text: root.controller.trKey("不再提醒")
            onClicked: root.controller.localTools.object.closePanTip(true)
        }
        ToolbarIconButton {
            objectName: "objectPanTipCloseButton"
            implicitWidth: 22
            implicitHeight: 22
            iconKind: "Dismiss"
            iconSize: 12
            tooltipText: root.controller.trKey("关闭提示")
            Accessible.name: tooltipText
            onClicked: root.controller.localTools.object.closePanTip()
        }
    }
}

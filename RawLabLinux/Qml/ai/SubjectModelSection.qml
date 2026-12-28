import QtQuick
import QtQuick.Layouts
import RawLabLinux

// 选择主体的识别模型在蒙版面板里按需下载，这里只显示占用的空间和删除按钮。
ColumnLayout {
    id: root
    objectName: "subjectModelSection"
    required property var controller
    readonly property var subject: controller.localTools.subject
    property bool confirmingRemoval: false

    visible: subject.modelsText.length > 0
    spacing: 8

    function refresh() {
        confirmingRemoval = false
        subject.refreshModels()
    }

    component Note: Text {
        Layout.fillWidth: true
        Layout.preferredWidth: 0
        color: "#a5a5b0"
        font.pixelSize: 11
        wrapMode: Text.Wrap
    }

    Text {
        Layout.fillWidth: true
        Layout.preferredWidth: 0
        text: root.controller.trKey("选择主体的识别模型")
        color: "#f2ce48"
        font.pixelSize: 12
        font.weight: Font.DemiBold
        wrapMode: Text.Wrap
    }
    Note {
        objectName: "subjectModelStatus"
        color: root.subject.removeFailed ? "#ffb09b" : "#a5a5b0"
        text: root.subject.removeFailed ? root.controller.trKey("无法删除已下载的模型文件，请重试。") : root.subject.modelsText
    }
    AiActionButton {
        objectName: "subjectModelRemoveButton"
        destructive: true
        visible: !root.confirmingRemoval
        enabled: root.subject.canRemoveModels
        text: root.controller.trKey("删除已下载模型")
        onClicked: root.confirmingRemoval = true
    }
    Rectangle {
        objectName: "subjectModelRemoveConfirm"
        Layout.fillWidth: true
        visible: root.confirmingRemoval
        implicitHeight: confirmColumn.implicitHeight + 20
        radius: 6
        color: "#2b2122"
        border.width: 1
        border.color: "#7a4448"
        ColumnLayout {
            id: confirmColumn
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            spacing: 8
            Note { text: root.subject.removeConfirmText }
            RowLayout {
                spacing: 6
                AiActionButton {
                    objectName: "subjectModelRemoveConfirmButton"
                    destructive: true
                    enabled: root.subject.canRemoveModels
                    text: root.controller.trKey("删除")
                    onClicked: {
                        root.confirmingRemoval = false
                        root.subject.removeModels()
                    }
                }
                AiActionButton {
                    text: root.controller.trKey("取消")
                    onClicked: root.confirmingRemoval = false
                }
            }
        }
    }
}

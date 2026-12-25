import QtQuick
import QtQuick.Layouts
import RawLabLinux

// 「选择物体」按钮与打开后的提示/操作区，内容都来自 ObjectMaskController。
ColumnLayout {
    id: root
    objectName: "objectSelectRow"
    required property var controller
    readonly property var object: controller.localTools.object

    signal manageAiModelRequested()

    spacing: 6

    component Note: Text {
        Layout.fillWidth: true
        Layout.preferredWidth: 0
        color: "#b1b1bc"
        font.pixelSize: 11
        wrapMode: Text.Wrap
    }

    AiActionButton {
        objectName: "selectObjectButton"
        Layout.fillWidth: true
        implicitHeight: 28
        visible: !root.object.open
        enabled: root.object.canSelect
        text: root.controller.trKey("选择物体")
        onClicked: root.object.select()
    }

    // 固定最小高度：一行和两行提示切换时下面的按钮不跟着跳。
    Item {
        Layout.fillWidth: true
        visible: root.object.open
        implicitHeight: Math.max(32, hintLabel.implicitHeight)
        Layout.minimumHeight: 32

        Text {
            id: hintLabel
            objectName: "objectHintText"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            color: root.object.deviceMissing ? "#ffb09b" : "#eeeef2"
            font.pixelSize: 11
            wrapMode: Text.Wrap
            text: root.object.hintText
        }
    }

    AiProgressBar {
        objectName: "objectProgressBar"
        Layout.fillWidth: true
        visible: root.object.open && root.object.working
        progress: root.object.downloading ? root.object.downloadProgress : -1
    }

    Flow {
        Layout.fillWidth: true
        spacing: 6
        visible: root.object.open

        AiActionButton {
            objectName: "objectDownloadButton"
            primary: true
            visible: root.object.needsModel && !root.object.downloading
            text: root.controller.trKey("下载模型")
            onClicked: root.object.downloadModel()
        }
        AiActionButton {
            objectName: "objectStepBackButton"
            visible: !root.object.needsModel
            enabled: root.object.canStepBack
            text: root.controller.trKey("退一步")
            onClicked: root.object.stepBack()
        }
        AiActionButton {
            objectName: "objectCancelButton"
            text: root.controller.trKey("取消")
            onClicked: root.object.cancel()
        }
        AiActionButton {
            objectName: "objectDoneButton"
            primary: true
            visible: !root.object.needsModel
            enabled: root.object.canFinish
            text: root.controller.trKey("完成")
            onClicked: root.object.finish()
        }
        AiActionButton {
            objectName: "objectChooseDeviceButton"
            visible: root.object.deviceMissing
            text: root.controller.trKey("AI 降噪显卡") + "…"
            onClicked: root.manageAiModelRequested()
        }
    }

    // 工具关闭后保留的说明（边缘未修细、不支持、额度满等）。
    Note {
        objectName: "objectNoticeText"
        visible: !root.object.open && text.length > 0
        color: "#ffb09b"
        text: root.object.noticeText
    }
}
